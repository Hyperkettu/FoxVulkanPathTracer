// Ray generation: the path tracer.
//
// For every pixel it
//   1. finds the surface the denoiser should see (the G-buffer), looking through mirrors and glass
//   2. traces `samplesPerPixel` light paths. Each bounce combines light sampling (environment map
//      and one analytic light) with BSDF sampling through multiple importance sampling.
//
// Paths are iterative: the closest hit shader only describes the surface, so rays never recurse.
//
// Two pipelines (camera.hybrid):
//   - real-time path tracing: the camera's rays are traced like all the others
//   - the hybrid path tracer: the first hit comes from the visibility buffer the raster pass drew (Nanite style, see
//     HybridRasterPass), described by the same code as a ray's hit (surface.slang). Lights, shadows and bounces are
//     traced. The first bounce looks in the previous frame's image first (a screen trace, Lumen style): where it finds
//     what the bounce hits there, that light is taken and the path ends; elsewhere the ray is traced.

#include "common.slang"
#include "bsdf.slang"
#include "lighting.slang"

[[vk::binding(0, 0)]] RaytracingAccelerationStructure tlas;
[[vk::binding(2, 0)]] ConstantBuffer<Camera> camera;

#include "volumes.slang"
#include "surface.slang"
#include "hybrid_common.slang"

// The hybrid path tracer's raster results (HybridRasterPass)
[[vk::binding(16, 0)]] [[vk::image_format("rg32ui")]] RWTexture2D<uint2> gVisibility; // 1 + draw, scene-wide triangle; 0: nothing
[[vk::binding(17, 0)]] StructuredBuffer<DrawInfo> gDrawInfos;
[[vk::binding(18, 0)]] StructuredBuffer<TlasInstance> gRasterInstances;               // This frame's top level instances
[[vk::binding(19, 0)]] Sampler2D gPreviousImage;  // The previous frame's denoised image (screen traces)
[[vk::binding(20, 0)]] Sampler2D gDepthPyramid;   // Level 0: reversed depth (near / distance), 0 where nothing was drawn

// Decals (Fox::Scene::RayTracing::RayTracingScene::GpuDecal): entry 0's flags is how many follow
struct Decal
{
    float4 rows[3];     // World to its box: x, y, z each -0.5 .. 0.5 inside
    float4 color;       // Tint, opacity
    float4 axisZ;       // Its +Z (where it projects from), X and Y in the world
    float4 axisX;
    float4 axisY;
    int imageTexture;
    int normalTexture;
    float roughness;
    float metallic;
    float normalStrength;
    float cosMaxAngle;
    float depthFade;
    uint flags;         // 1 paints roughness, 2 metallic
};
[[vk::binding(21, 0)]] StructuredBuffer<Decal> gDecals;

// Paints the decals whose boxes the point is in over the surface: colour, roughness, metallic and normal, by their
// image's alpha, faded where the surface turns away from the projection and towards the box's front and back
void ApplyDecals(inout HitPayload hit, float3 position)
{
    uint count = gDecals[0].flags;
    if (count == 0 || hit.transmission > 0.5f)
        return;
    for (uint i = 1; i <= count; i++)
    {
        Decal decal = gDecals[i];
        float3 local = float3(dot(decal.rows[0].xyz, position) + decal.rows[0].w,
                              dot(decal.rows[1].xyz, position) + decal.rows[1].w,
                              dot(decal.rows[2].xyz, position) + decal.rows[2].w);
        if (any(abs(local) > 0.5f))
            continue;
        // Facing the projection (either side of a thin surface counts: the normal seen from its +Z)
        float facing = abs(dot(hit.geometricNormal, decal.axisZ.xyz));
        float weight = smoothstep(decal.cosMaxAngle - 0.15f, decal.cosMaxAngle, facing);
        float edge = max(decal.depthFade, 1e-3f);
        weight *= smoothstep(0.5f, 0.5f - edge, abs(local.z));
        if (weight <= 0.0f)
            continue;
        float2 uv = float2(local.x + 0.5f, 0.5f - local.y);
        float4 image = decal.imageTexture >= 0 ? SampleTexture(decal.imageTexture, uv) : float4(1.0f);
        float alpha = saturate(image.a * decal.color.a * weight);
        if (alpha <= 0.001f)
            continue;
        if (decal.imageTexture >= 0)
            hit.baseColor = lerp(hit.baseColor, image.rgb * decal.color.rgb, alpha);
        if ((decal.flags & 1u) != 0u)
            hit.roughness = lerp(hit.roughness, decal.roughness, alpha);
        if ((decal.flags & 2u) != 0u)
            hit.metallic = lerp(hit.metallic, decal.metallic, alpha);
        if (decal.normalTexture >= 0)
        {
            // Bumps along its own axes, tilting the surface's normal (the side of the surface the ray sees)
            float3 bump = SampleTexture(decal.normalTexture, uv).xyz * 2.0f - 1.0f;
            float3 tilt = (decal.axisX.xyz * bump.x + decal.axisY.xyz * bump.y) * decal.normalStrength * alpha;
            hit.shadingNormal = normalize(hit.shadingNormal + tilt * (dot(hit.shadingNormal, decal.axisZ.xyz) >= 0.0f ? 1.0f : -1.0f));
        }
    }
}

// G-buffer of the current frame, consumed by the denoiser (see GBuffer.h for the exact contents)
[[vk::binding(1, 0)]]  [[vk::image_format("rgba16f")]] RWTexture2D<float4> gRadiance;
[[vk::binding(8, 0)]]  [[vk::image_format("rgba16f")]] RWTexture2D<float4> gAlbedo;
[[vk::binding(9, 0)]]  [[vk::image_format("rgba32f")]] RWTexture2D<float4> gNormalDepth;
[[vk::binding(10, 0)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> gMotion;
[[vk::binding(11, 0)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> gSpecular;

// Per acceleration structure instance: world space now -> world space in the previous frame (3x4, row major).
// Moved objects get motion vectors from it. Mirrors RayTracingScene::InstanceMotion.
struct InstanceMotion
{
    float4 rows[3];
    int4 lights; // x: what to add to a hit's light index (the lights of the instance's object, see closest_hit.slang);
                 // y: 1 = its skinned mesh kept its shape this frame (wind level of detail): no deformation motion;
                 // z: 1 = drawn as wireframe too
};
[[vk::binding(13, 0)]] StructuredBuffer<InstanceMotion> gInstanceMotion;

// Object picking: x = instance index + 1 of the object seen at camera.pickPixel (0 = sky), y = distance
[[vk::binding(14, 0)]] RWStructuredBuffer<uint2> gPickResult;

// Bounces after the first hit: at most MAX_BOUNCES, camera.maxBounces of them (the render preset). Longer paths are
// also cut probabilistically (Russian roulette). Deeper bounces add little light outdoors but cost as much as the
// first ones.
static const int MAX_BOUNCES = 4;
static const int ROULETTE_START_BOUNCE = 1;

// Mirror reflections and refractions do not count as bounces, up to this many: light reaching a
// surface through a glass ball has crossed two of them, and inside glass it may reflect a few times
static const int MAX_DELTA_EVENTS = 6;

// Scattering in fog, clouds and smoke, on top of the surface bounces: clouds need several to look bright
static const int MAX_VOLUME_BOUNCES = 4;

// See EnvironmentSelectionProbability()
static const float ENVIRONMENT_LIGHT_PROBABILITY = 0.5f;
// Lights looked at for the first hit's shadow ray. The sun has a third of the chances (BuildLightSelection) and the
// candidates are spread evenly over them, so at 6 every pixel looks at the sun in every frame, however many lamps.
static const int LIGHT_CANDIDATES = 6;

// Rougher surfaces do not trace a ray for the specular hit distance (see FindPrimarySurface)
static const float SPECULAR_DISTANCE_MAX_ROUGHNESS = 0.5f;

// Upper bound for the brightness one indirect light path may contribute. Rare, extremely bright
// paths ("fireflies") would otherwise take very long to average out. Slightly darkens caustics.
static const float INDIRECT_RADIANCE_CLAMP = 12.0f;

// How many mirrors / glass surfaces in a row the G-buffer looks through (a glass ball is two, and
// the glossy ground under a ball reflects the ball again)
static const int MAX_LOOK_THROUGH = 6;

// Glossy surfaces up to this roughness count as mirrors for the G-buffer, as long as the
// reflection dominates their look: the denoiser then keeps the edges of what is reflected.
static const float LOOK_THROUGH_ROUGHNESS = 0.2f;

static const float RAY_OFFSET = 1e-3f;
static const float RAY_MAX_DISTANCE = 1e4f;

// ------------------------------------------------------------------------------------------------
// Ray helpers
// ------------------------------------------------------------------------------------------------

// The current ray's cone (texture level of detail, see TextureFootprint): its width where it starts (metres) and how
// fast it widens (radians). A camera ray starts as a point widening by a pixel's angle; each hit carries the width on,
// and rough surfaces spread it further (what a blurred reflection or a diffuse bounce sees needs less detail).
static float gConeWidth = 0.0f;
static float gConeSpread = 0.0f;

// The angle one pixel spans
float PixelSpreadAngle()
{
    return 2.0f * camera.tanHalfFov / max(camera.resolution.y, 1.0f);
}

// reorder: the rays of neighbouring threads go in unrelated directions (bounces after a diffuse or
// rough hit). With shader execution reordering (FOX_SER, the raygen_ser variant, chosen when the
// GPU supports it) the threads are first regrouped by what they hit, so the closest hit shader and
// the shading after it run on coherent groups: same material, same textures, same branches.
// mask: what it can hit; rays other than the camera's do not see the screen's 3D text
HitPayload TraceSurface(float3 origin, float3 direction, bool reorder = false, uint mask = INSTANCE_MASK_ALL & ~INSTANCE_MASK_UI)
{
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = 0.0f;
    ray.TMax = RAY_MAX_DISTANCE;

    HitPayload payload;
    payload.hitT = -1.0f;
    payload.edgeDistance = 1e30f; // Surfaces that do not report it (water, particles): no edges
    payload.coneWidth = gConeWidth;
    payload.coneSpread = gConeSpread;

#if FOX_SER
    if (reorder) {
        HitObject hitObject = HitObject::TraceRay(tlas, RAY_FLAG_NONE, mask, 0, 0, 0, ray, payload);
        ReorderThread(hitObject);
        HitObject::Invoke(tlas, hitObject, payload);
        return payload;
    }
#endif

    // Opaque geometry is flagged as such in the acceleration structures; alpha tested geometry (leaves)
    // runs the any-hit shader where its opacity micromap cannot decide
    TraceRay(tlas, RAY_FLAG_NONE, mask, 0, 0, 0, ray, payload);
    return payload;
}

// Fraction of a light's radiance that reaches origin from `direction` (0 = in shadow).
//   - Opaque surfaces block it.
//   - Thin glass (windows) lets it through unchanged.
//   - Solid glass refracts: the light that gets through arrives from other directions, which the
//     paths find themselves (a ray refracted through a glass ball reaches the sky). So shadow rays
//     towards the sky are blocked by it. Analytic lights (the sun) cannot be found that way, since a
//     scattered direction never hits them exactly: their shadow rays pass straight through solid glass
//     (throughSolidGlass), tinted and absorbed by it. The light is not focused into caustics.
float3 ShadowTransmittance(float3 origin, float3 direction, float distance, bool throughSolidGlass)
{
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = 0.0f;
    ray.TMax = distance;

    // Inline ray query: no shader is invoked and the path tracer's state stays in registers,
    // which makes this much cheaper than a TraceRay call for a yes/no answer.
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
    query.TraceRayInline(tlas, RAY_FLAG_NONE, throughSolidGlass ? INSTANCE_MASK_OPAQUE : INSTANCE_MASK_OPAQUE | INSTANCE_MASK_SOLID_GLASS, ray);

    // Alpha tested surfaces (leaves) come back as candidates where their opacity micromap is undecided:
    // test the texture here, as the any-hit shader does for traced rays
    while (query.Proceed())
    {
#ifdef FOX_CLUSTERS
        // (Not Slang's CandidateClusterID: Vulkan SDK 1.4.313's slangc does not have it.) The instruction was renamed in
        // SPIR-V: slangc of SDK 1.4.313 knows only OpRayQueryGetClusterIdNV, newer ones OpRayQueryGetIntersectionClusterIdNV
        // (the same opcode). The build tries the new name first and, if slangc rejects it, compiles again with
        // FOX_SPIRV_OLD_CLUSTER_NAMES (FoxVulkanPathTracer.vcxproj, Shaders/compile_shaders_slang.bat).
        int clusterID = spirv_asm
        {
            OpCapability RayTracingClusterAccelerationStructureNV;
            OpExtension "SPV_NV_cluster_acceleration_structure";
#ifdef FOX_SPIRV_OLD_CLUSTER_NAMES
            result:$$int = OpRayQueryGetClusterIdNV &query $(uint(0)); // 0: the candidate's
#else
            result:$$int = OpRayQueryGetIntersectionClusterIdNV &query $(uint(0)); // 0: the candidate's
#endif
        };
#else
        int clusterID = -1;
#endif
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE
            && !IsAlphaHole(SubmeshOfHit(query.CandidateInstanceID(), query.CandidateGeometryIndex(), clusterID), query.CandidatePrimitiveIndex(), query.CandidateTriangleBarycentrics(),
                AlphaNoise(origin, direction, query.CandidateTriangleRayT(), query.CandidatePrimitiveIndex())))
        {
            query.CommitNonOpaqueTriangleHit();
        }
    }

    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
        return float3(0.0f);
    if (!throughSolidGlass)
        return float3(1.0f);

    // Every crossing of a solid glass surface: as non-opaque candidates that are never committed,
    // the query reports all of them
    RayQuery<RAY_FLAG_FORCE_NON_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> glass;
    glass.TraceRayInline(tlas, RAY_FLAG_NONE, INSTANCE_MASK_SOLID_GLASS, ray);

    float3 transmittance = float3(1.0f);
    float3 absorption = float3(0.0f);
    float nearest = distance;
    float farthest = 0.0f;
    uint crossings = 0;

    while (glass.Proceed())
    {
        Submesh submesh = gAllSubmeshes[glass.CandidateInstanceID() + glass.CandidateGeometryIndex()];
        Material material = gAllMaterials[submesh.materialIndex];

        // Tinted, minus what the surface reflects (at normal incidence)
        float iorF0 = (material.ior - 1.0f) / (material.ior + 1.0f);
        transmittance *= material.baseColor.rgb * (saturate(material.transmission) * (1.0f - iorF0 * iorF0));
        absorption = max(absorption, float3(material.absorptionR, material.absorptionG, material.absorptionB));

        float t = glass.CandidateTriangleRayT();
        nearest = min(nearest, t);
        farthest = max(farthest, t);
        crossings++;

        if (MaxComponent(transmittance) < 1e-3f)
        {
            glass.Abort();
            return float3(0.0f);
        }
    }

    // Distance travelled inside glass: between the first and the last crossing, or from the
    // origin when it starts inside (an odd number of crossings)
    float inside = crossings == 0 ? 0.0f : (crossings % 2 == 0 ? farthest - nearest : farthest);
    return transmittance * exp(-absorption * inside);
}

// Offsets a ray origin off the surface, to the side the ray leaves towards
float3 OffsetRayOrigin(float3 position, float3 geometricNormal, float3 direction)
{
    // Scale with the distance from the origin: float precision gets coarser far away
    float offset = RAY_OFFSET * max(1.0f, MaxComponent(abs(position)) * 0.01f);
    return position + geometricNormal * (dot(geometricNormal, direction) >= 0.0f ? offset : -offset);
}

// Makes both normals face the viewer (all surfaces are double sided)
void OrientNormals(HitPayload hit, float3 V, out float3 geometricNormal, out float3 N)
{
    geometricNormal = dot(hit.geometricNormal, V) >= 0.0f ? hit.geometricNormal : -hit.geometricNormal;
    N = dot(hit.shadingNormal, geometricNormal) >= 0.0f ? hit.shadingNormal : -hit.shadingNormal;

    // A bumped normal can end up pointing away from the viewer at grazing angles
    if (dot(N, V) <= 0.0f)
    {
        N = normalize(N - V * (dot(N, V) - 1e-3f));
    }
}

float3 PrimaryRayDirection(float2 pixelPosition)
{
    float2 d = (pixelPosition / camera.resolution) * 2.0f - 1.0f;
    d.y = -d.y;
    d *= camera.tanHalfFov;
    d.x *= camera.resolution.x / camera.resolution.y;

    return normalize(camera.camForward + d.x * camera.camRight + d.y * camera.camUp);
}

// Where a point (given relative to the previous camera position) was on screen last frame, in pixels.
// depth receives its distance along the previous view direction.
float2 ProjectToPreviousFrame(float3 fromPrevCamera, out float depth)
{
    depth = dot(fromPrevCamera, camera.prevCamForward);

    float2 d = float2(dot(fromPrevCamera, camera.prevCamRight), dot(fromPrevCamera, camera.prevCamUp)) / max(depth, 1e-6f);
    d /= camera.tanHalfFov;
    d.x /= camera.resolution.x / camera.resolution.y;
    d.y = -d.y;

    return (d * 0.5f + 0.5f) * camera.resolution;
}

// ------------------------------------------------------------------------------------------------
// The hybrid path tracer
// ------------------------------------------------------------------------------------------------

float3x3 Inverse(float3x3 m)
{
    float3 c0 = cross(m[1], m[2]);
    float3 c1 = cross(m[2], m[0]);
    float3 c2 = cross(m[0], m[1]);
    float det = dot(m[0], c0);
    return transpose(float3x3(c0, c1, c2)) / (abs(det) > 1e-20f ? det : 1e-20f);
}

// The surface the pixel's camera ray meets, from the visibility buffer: the triangle the raster pass found there,
// met by the jittered ray (the same as the real-time pipeline traces). Near a triangle's edge the ray may just miss
// it: the point is clamped onto the triangle.
HitPayload RasterizedHit(uint2 pixel, float3 direction)
{
    HitPayload payload;
    payload.hitT = -1.0f;
    payload.edgeDistance = 1e30f;
    payload.coneWidth = 0.0f; // A camera ray
    payload.coneSpread = PixelSpreadAngle();
    uint2 visible = gVisibility[pixel];
    if (visible.x == 0)
        return payload; // Nothing drawn: sky

    DrawInfo info = gDrawInfos[visible.x - 1];
    TlasInstance instance = gRasterInstances[info.tlasInstance];
    Submesh submesh = gAllSubmeshes[info.submesh];
    uint primitive = visible.y - submesh.indexOffset / 3;
    uint base = submesh.indexOffset + primitive * 3;
    float3 p0 = TransformPoint(instance.rows, gAllVertices[gAllIndices[base + 0]].position.xyz);
    float3 p1 = TransformPoint(instance.rows, gAllVertices[gAllIndices[base + 1]].position.xyz);
    float3 p2 = TransformPoint(instance.rows, gAllVertices[gAllIndices[base + 2]].position.xyz);

    // The ray against the triangle (Moller-Trumbore)
    float3 e1 = p1 - p0;
    float3 e2 = p2 - p0;
    float3 pv = cross(direction, e2);
    float det = dot(e1, pv);
    float3 barycentrics = float3(1.0f / 3.0f);
    if (abs(det) > 1e-14f)
    {
        float inv = 1.0f / det;
        float3 s = camera.camPos - p0;
        float u = dot(s, pv) * inv;
        float v = dot(direction, cross(s, e1)) * inv;
        barycentrics = max(float3(1.0f - u - v, u, v), float3(0.0f));
        barycentrics /= max(barycentrics.x + barycentrics.y + barycentrics.z, 1e-6f);
    }
    float3 position = p0 * barycentrics.x + p1 * barycentrics.y + p2 * barycentrics.z;
    float hitT = max(dot(position - camera.camPos, direction), 0.0f);

    float3x3 objectToWorld = float3x3(instance.rows[0].xyz, instance.rows[1].xyz, instance.rows[2].xyz);
    DescribeSurface(payload, info.submesh, primitive, barycentrics, objectToWorld, Inverse(objectToWorld), position, info.tlasInstance, hitT,
        direction);
    return payload;
}

// Screen traces: a bounce's ray marched through this frame's depth (the visibility buffer's, in screen space), and
// where it goes behind a surface there, the light that surface sends: the previous frame's image at the point (a
// path traced and denoised there, so this carries on its own bounces too). Rays that leave the screen, pass behind
// everything, or meet a light (emissive: the light sampling finds those) are traced instead.
static const int SCREEN_TRACE_STEPS = 24;
static const float SCREEN_TRACE_DISTANCE = 30.0f;

// Where a point is in the visibility buffer (pixels, as its texels: the jittered rays' grid) and its depth along the view
bool ProjectToScreen(float3 p, out float2 pixel, out float viewDepth)
{
    float3 relative = p - camera.camPos;
    viewDepth = dot(relative, camera.camForward);
    pixel = float2(0.0f);
    if (viewDepth <= camera.nearPlane)
        return false;
    float2 d = float2(dot(relative, camera.camRight), dot(relative, camera.camUp)) / viewDepth / camera.tanHalfFov;
    d.x /= camera.resolution.x / camera.resolution.y;
    d.y = -d.y;
    // The ray of pixel p goes through p + 0.5 + jitter
    pixel = (d * 0.5f + 0.5f) * camera.resolution - camera.jitter;
    return true;
}

bool ScreenTrace(float3 origin, float3 direction, inout uint rng, out float3 radiance)
{
    radiance = float3(0.0f);
    if (camera.historyValid == 0)
        return false;

    // As far as SCREEN_TRACE_DISTANCE, but staying in front of the camera
    float tEnd = SCREEN_TRACE_DISTANCE;
    float towards = dot(direction, camera.camForward);
    float startDepth = dot(origin - camera.camPos, camera.camForward);
    if (towards < 0.0f)
        tEnd = min(tEnd, (startDepth - 2.0f * camera.nearPlane) / -towards);
    if (tEnd <= 0.05f)
        return false;

    float2 a, b;
    float za, zb;
    if (!ProjectToScreen(origin, a, za) || !ProjectToScreen(origin + direction * tEnd, b, zb))
        return false;
    float2 delta = b - a;
    float pixels = length(delta);
    if (pixels < 2.0f)
        return false;

    float offset = NextRandomFloat(rng);
    for (int i = 0; i < SCREEN_TRACE_STEPS; i++)
    {
        float s = (float(i) + offset) / float(SCREEN_TRACE_STEPS);
        if (s * pixels < 1.5f)
            continue; // Still on the surface it leaves
        float2 pixel = a + delta * s;
        if (any(pixel < 0.0f) || any(pixel >= camera.resolution))
            return false; // Off the screen: traced
        // Depth along the view is linear in 1 / depth across the screen
        float rayDepth = 1.0f / lerp(1.0f / za, 1.0f / zb, s);
        float2 texel = floor(pixel) + 0.5f;
        float sceneDepth = gDepthPyramid.SampleLevel(texel / camera.resolution, 0.0f).r;
        if (sceneDepth <= 0.0f)
            continue; // Sky there
        float sceneZ = camera.nearPlane / sceneDepth;
        float thickness = max(0.15f, sceneZ * 0.03f);
        if (rayDepth > sceneZ + 0.02f && rayDepth < sceneZ + thickness)
        {
            uint2 q = uint2(pixel);
            uint2 visible = gVisibility[q];
            if (visible.x == 0)
                return false;
            Material material = gAllMaterials[gAllSubmeshes[gDrawInfos[visible.x - 1].submesh].materialIndex];
            if (MaxComponent(material.emissive) > 0.0f)
                return false; // A light: the light sampling counts it (with multiple importance sampling)

            // The point, and where it was in the previous frame's image
            float3 viewRay = PrimaryRayDirection(float2(q) + 0.5f + camera.jitter);
            float3 point = camera.camPos + viewRay * (sceneZ / max(dot(viewRay, camera.camForward), 1e-4f));
            float previousDepth;
            float2 previous = ProjectToPreviousFrame(point - camera.prevCamPos, previousDepth);
            if (previousDepth <= 0.0f || any(previous < 0.0f) || any(previous >= camera.resolution))
                return false;
            radiance = gPreviousImage.SampleLevel(previous / camera.resolution, 0.0f).rgb;
            return all(isfinite(radiance));
        }
    }
    return false;
}

// ------------------------------------------------------------------------------------------------
// Path tracing
// ------------------------------------------------------------------------------------------------

// Chance that light sampling picks the environment rather than one of the analytic lights.
// One shadow ray per bounce instead of one per light type: shadow rays towards the sky point in
// all directions, which makes them expensive, and the sky is also found by the BSDF samples.
float EnvironmentSelectionProbability()
{
    return camera.lightCount > 0 ? ENVIRONMENT_LIGHT_PROBABILITY : 1.0f;
}

// A light picked for its shadow ray out of a few candidates
struct LightPick
{
    float3 L;
    float distance;
    float3 light;      // What it would send towards V, unshadowed
    float importance;
    float sum;         // Of all the candidates' weights
    bool isEnvironment;
};

// Resampled importance sampling: each candidate replaces the pick with a chance in proportion to what it would bring.
// (The square root of that: the sun outshines every lamp and the sky, but where it is blocked they are all there is,
// and must not be found too rarely.)
void AddCandidate(inout LightPick pick, Surface surface, float3 geometricNormal, float3 V, float3 L, float distance,
    float3 radiance, float samplePdf, float misPdf, bool isDelta, bool isEnvironment, inout uint rng)
{
    if (samplePdf <= 0.0f || dot(geometricNormal, L) <= 0.0f)
        return;
    float bsdfPdf;
    float3 light = EvalBsdf(surface, V, L, bsdfPdf) * radiance * (isDelta ? 1.0f : PowerHeuristic(misPdf, bsdfPdf));
    float importance = sqrt(max(MaxComponent(light), 0.0f));
    if (!(importance > 0.0f))
        return;
    float weight = importance / samplePdf;
    pick.sum += weight;
    if (NextRandomFloat(rng) * pick.sum < weight)
    {
        pick.L = L;
        pick.distance = distance;
        pick.light = light;
        pick.importance = importance;
        pick.isEnvironment = isEnvironment;
    }
}

float3 ShadePick(LightPick pick, float3 position, float3 geometricNormal, inout uint rng)
{
    if (pick.sum <= 0.0f)
        return float3(0.0f);
    float3 shadowOrigin = OffsetRayOrigin(position, geometricNormal, pick.L);
    float3 transmittance = ShadowTransmittance(shadowOrigin, pick.L, pick.distance, !pick.isEnvironment);
    if (MaxComponent(transmittance) <= 0.0f)
        return float3(0.0f);
    if (VolumesOn())
        // Cloud shadows from the sun and lamps; light from the sky is not marched through the clouds (too costly
        // for what it adds: the sky dims a little under them)
        transmittance *= MediaTransmittance(shadowOrigin, pick.L, pick.distance, camera.cloudShadows != 0 && !pick.isEnvironment, rng);
    return pick.light * transmittance * (pick.sum / pick.importance);
}

// Light arriving at a surface point directly from the light sources, reflected towards V, with a single shadow ray.
// For what the camera sees, the ray goes to one of a few candidates (the sky and some lights), picked by what they would
// bring. Picked blindly, most pixels were black in any one frame, and a temporal denoiser given so little kept showing
// what had been there before (a trail behind whatever moves) and lost the shadows. Further hits take one at random.
// occlusion: the surface's ambient occlusion, applied to light from the sky (not to the sun and lamps)
float3 DirectLighting(Surface surface, float3 position, float3 geometricNormal, float3 V, float occlusion, bool firstHit, inout uint rng)
{
    const float environmentProbability = EnvironmentSelectionProbability();

    // Candidate 0 is the sky, the others are lights
    int first = 0;
    int last = 0;
    float chance = 1.0f; // That these candidates are the ones looked at
    if (firstHit)
        last = camera.lightCount > 0 ? LIGHT_CANDIDATES : 0;
    else if (NextRandomFloat(rng) < environmentProbability)
        chance = environmentProbability;
    else
    {
        first = last = 1;
        chance = 1.0f - environmentProbability;
    }
    const float lightCandidates = float(max(last, 1));

    LightPick pick = (LightPick)0;
    [loop]
    for (int i = first; i <= last; i++)
    {
        LightSample light;
        float samplePdf, misPdf;
        const bool isEnvironment = i == 0;
        if (isEnvironment)
        {
            light.L = SampleEnvironment(rng, samplePdf);
            light.distance = RAY_MAX_DISTANCE;
            light.radiance = EnvironmentRadiance(light.L) * occlusion;
            light.isDelta = false;
            misPdf = samplePdf * environmentProbability;
        }
        else
        {
            // Each candidate from its own part of the lights' chances
            const float u = (float(i - 1) + NextRandomFloat(rng)) / lightCandidates;
            light = SampleLight(position, camera.lightCount, u, rng);
            // Stop just short of the light's own surface
            light.distance = light.distance * (1.0f - 1e-3f) - RAY_OFFSET;
            samplePdf = light.valid ? light.pdf * lightCandidates : 0.0f;
            misPdf = light.pdf * (1.0f - environmentProbability);
        }
        AddCandidate(pick, surface, geometricNormal, V, light.L, light.distance, light.radiance, samplePdf, misPdf,
            light.isDelta, isEnvironment, rng);
    }
    return ShadePick(pick, position, geometricNormal, rng) / chance;
}

// The sun and lamps seen in a mirror-smooth surface. A mirror's reflection is only followed as a ray, and rays never
// hit these lights (light sampling finds them, but cannot evaluate a mirror), so without this a chrome ball would
// not show the sun. One light is picked as light sampling picks them; if the mirrored direction meets it (the
// sun's disc, a lamp's bulb), its light comes in, dimmed by whatever lies in between. Area lights and emissive
// surfaces are left out: the reflected ray finds them itself.
float3 MirrorLightReflection(Surface surface, float3 position, float3 geometricNormal, float3 V, inout uint rng)
{
    if (!surface.isMirror || surface.pSpecular <= 0.0f || camera.lightCount == 0)
        return float3(0.0f);
    float3 R = reflect(-V, surface.N);
    if (dot(R, geometricNormal) <= 0.0f)
        return float3(0.0f);

    uint index = PickLight(camera.lightCount, NextRandomFloat(rng));
    Light light = gAllLights[index];
    if (light.selection <= 0.0f)
        return float3(0.0f);

    float3 radiance;
    float distance;
    if (!AnalyticLightAlongRay(light, position, R, radiance, distance))
        return float3(0.0f);

    float3 reflectance = FresnelSchlick(surface.NdotV, surface.F0, surface.f90) * surface.specularScale;
    float3 origin = OffsetRayOrigin(position, geometricNormal, R);
    float3 transmittance = ShadowTransmittance(origin, R, distance * (1.0f - 1e-3f) - RAY_OFFSET, true);
    if (MaxComponent(transmittance) <= 0.0f)
        return float3(0.0f);
    return reflectance * radiance * transmittance / light.selection;
}

// The sun and lamps glinting on water. Its reflection and refraction are followed as rays, which never hit these
// lights, so without this water would show no glitter at all. One light is picked as light sampling picks them; area
// lights and emissive surfaces are left out: the reflected rays find them themselves.
float3 WaterGlint(Surface surface, float3 position, float3 geometricNormal, float3 V, inout uint rng)
{
    if (camera.lightCount == 0 || !surface.entering || surface.transmission <= 0.0f)
        return float3(0.0f);
    LightSample light = SampleLight(position, camera.lightCount, NextRandomFloat(rng), rng);
    if (!light.valid || !light.isDelta || dot(geometricNormal, light.L) <= 0.0f)
        return float3(0.0f);
    float NdotL = dot(surface.N, light.L);
    if (NdotL <= 0.0f)
        return float3(0.0f);

    float3 H = normalize(V + light.L);
    float alpha = max(surface.alpha, 0.015f); // Never so sharp that a glint is a lone, blinding pixel
    float F = FresnelDielectric(saturate(dot(V, H)), surface.eta);
    float brdf = F * GGX_D(saturate(dot(surface.N, H)), alpha) * GGX_Visibility(NdotL, surface.NdotV, alpha);
    float3 glint = light.radiance * (brdf * NdotL * surface.transmission / light.pdf);
    if (MaxComponent(glint) <= 1e-4f)
        return float3(0.0f);
    return glint * ShadowTransmittance(OffsetRayOrigin(position, geometricNormal, light.L), light.L,
        light.distance * (1.0f - 1e-3f) - RAY_OFFSET, true);
}

// Light arriving at a point in fog, clouds or smoke directly from the light sources, scattered on along the
// direction travelled (the phase function in place of a BSDF). One light sample, as DirectLighting.
float3 DirectLightingInMedium(float3 position, float3 travel, float g, bool inCloud, inout uint rng)
{
    const float environmentProbability = EnvironmentSelectionProbability();

    float3 L;
    float distance;
    float3 radiance;
    float lightPdf;
    bool isDelta = false;
    bool isEnvironment = false;

    if (NextRandomFloat(rng) < environmentProbability)
    {
        float environmentPdf;
        L = SampleEnvironment(rng, environmentPdf);
        if (environmentPdf <= 0.0f)
            return float3(0.0f);
        distance = RAY_MAX_DISTANCE;
        radiance = EnvironmentRadiance(L);
        lightPdf = environmentPdf * environmentProbability;
        isEnvironment = true;
    }
    else
    {
        LightSample light = SampleLight(position, camera.lightCount, NextRandomFloat(rng), rng);
        if (!light.valid)
            return float3(0.0f);
        L = light.L;
        distance = light.distance * (1.0f - 1e-3f) - RAY_OFFSET;
        radiance = light.radiance;
        lightPdf = light.pdf * (1.0f - environmentProbability);
        isDelta = light.isDelta;
    }

    float phase = PhaseHG(dot(travel, L), g);
    if (MaxComponent(radiance) * phase <= 0.0f)
        return float3(0.0f);

    float3 transmittance = ShadowTransmittance(position, L, distance, !isEnvironment);
    if (MaxComponent(transmittance) <= 0.0f)
        return float3(0.0f);
    float2 depth = MediaOpticalDepth(position, L, distance, true, rng);
    // In a cloud: the light its many scattering events would bring (the path itself stops after a few)
    float scattered = inCloud ? CloudMultipleScattering(depth.x, dot(travel, L), g) : exp(-depth.x) * phase;
    transmittance *= exp(-depth.y);

    float weight = isDelta ? 1.0f : PowerHeuristic(lightPdf, phase);
    return radiance * transmittance * (scattered * weight / lightPdf);
}

float3 ClampIndirect(float3 radiance)
{
    float brightest = MaxComponent(radiance);
    return brightest > INDIRECT_RADIANCE_CLAMP ? radiance * (INDIRECT_RADIANCE_CLAMP / brightest) : radiance;
}

// Radiance arriving at origin from direction. firstHit is the result of tracing that ray when the
// caller already has it (hasFirstHit), which saves tracing the primary ray twice.
// split: at a first hit on water, follow only its reflection (and only that: the other path gathers all the rest) or
// only what is not reflected.
float3 TracePath(float3 origin, float3 direction, inout uint rng, HitPayload firstHit, bool hasFirstHit, int split = SPLIT_NONE)
{
    float3 radiance = float3(0.0f);
    float3 throughput = float3(1.0f);
    const bool reflectionOnly = split == SPLIT_REFLECTION;

    // How the current direction was chosen, to weight lights that the path runs into
    float bsdfPdf = 0.0f;
    bool sampledDelta = true; // Camera rays and mirror bounces: light sampling could not have found this
    bool isIndirect = false;  // True once the path has scattered diffusely or glossily

    float3 mediumAbsorption = float3(0.0f); // Inside a solid: its absorption per meter

    // bounce counts diffuse and glossy scattering; mirror reflections and refractions are extra, and so is
    // scattering in the media
    int bounce = 0;
    int volumeBounce = 0;
    const bool media = VolumesOn();
    bool screenTraceable = false; // The hybrid path tracer: this ray leaves the first hit by reflection
    gConeWidth = 0.0f; // From the camera
    gConeSpread = PixelSpreadAngle();
    for (int segment = 0; segment <= MAX_BOUNCES + MAX_DELTA_EVENTS + MAX_VOLUME_BOUNCES; segment++)
    {
        // The first bounce: from the previous frame's image, where the screen shows what it hits
        if (screenTraceable)
        {
            screenTraceable = false;
            float3 screenRadiance;
            if (ScreenTrace(origin, direction, rng, screenRadiance))
            {
                float3 contribution = throughput * screenRadiance;
                radiance += isIndirect ? ClampIndirect(contribution) : contribution;
                break;
            }
        }

        HitPayload hit = (segment == 0 && hasFirstHit) ? firstHit : TraceSurface(origin, direction, segment > 0);

        // --- Fog, clouds, smoke: scattered on the way to the surface (or out of the scene)? ---
        if (media && reflectionOnly && segment == 0)
        {
            throughput *= MediaTransmittance(origin, direction, hit.hitT, true, rng);
        }
        else if (media)
        {
            MediumHit medium = SampleMedia(origin, direction, hit.hitT < 0.0f ? VOLUME_FAR : hit.hitT, bounce + volumeBounce > 1, rng);

            // Flames give off their light all along the way through them
            if (any(medium.glowAlong > 0.0f))
            {
                float3 flame = throughput * medium.glowAlong;
                radiance += isIndirect ? ClampIndirect(flame) : flame;
            }
            if (medium.valid)
            {
                throughput *= exp(-mediumAbsorption * medium.t);
                float3 position = origin + direction * medium.t;

                // Glowing smoke gives off its light where the path meets it
                float3 glow = throughput * medium.emission;
                radiance += isIndirect ? ClampIndirect(glow) : glow;

                if (volumeBounce == MAX_VOLUME_BOUNCES)
                    break;
                volumeBounce++;

                throughput *= medium.albedo;
                float3 direct = throughput * DirectLightingInMedium(position, direction, medium.g, medium.kind == MEDIUM_CLOUD, rng);
                radiance += isIndirect ? ClampIndirect(direct) : direct;

                // Fog scatters on once; after that only its direct light is gathered (more adds little light to
                // thin fog, and nearly every ray meets fog)
                if (medium.kind == MEDIUM_FOG && isIndirect)
                    break;

                float phasePdf;
                float3 next = SamplePhaseHG(direction, medium.g, NextRandomFloat2(rng), phasePdf);
                // Sampled in proportion to the phase function: the weight is 1
                bsdfPdf = phasePdf;
                sampledDelta = false;
                isIndirect = true;
                origin = position;
                direction = next;

                float survival = clamp(MaxComponent(throughput), 0.05f, 0.95f);
                if (NextRandomFloat(rng) >= survival)
                    break;
                throughput /= survival;
                continue;
            }
        }

        // --- Left the scene: environment ---
        if (hit.hitT < 0.0f)
        {
            float weight = sampledDelta ? 1.0f : PowerHeuristic(bsdfPdf, EnvironmentSelectionProbability() * EnvironmentPdf(direction));
            float3 contribution = throughput * EnvironmentRadiance(direction) * weight;
            radiance += isIndirect ? ClampIndirect(contribution) : contribution;
            break;
        }

        // Absorbed inside glass on the way here (Beer-Lambert)
        throughput *= exp(-mediumAbsorption * hit.hitT);

        float3 position = origin + direction * hit.hitT;
        float3 V = -direction;
        ApplyDecals(hit, position);

        float3 geometricNormal, N;
        OrientNormals(hit, V, geometricNormal, N);

        // --- Emission ---
        int emitterLight = hit.lightIndex >= 0 ? hit.lightIndex + gInstanceMotion[hit.instanceIndex].lights.x : -1;
        // An area light panel glows on its front only (seen from behind it is dark, as it lights nothing there)
        bool emitterBehind = emitterLight >= 0 && emitterLight < int(camera.lightCount)
            && gAllLights[emitterLight].oneSided > 0.5f && dot(hit.geometricNormal, V) <= 0.0f;
        bool glowSampled = hit.lightIndex == TERRAIN_GLOW_LIGHT_INDEX && !sampledDelta;
        if (MaxComponent(hit.emission) > 0.0f && !emitterBehind && !glowSampled)
        {
            float weight = 1.0f;
            // Light sampling could have found it too (an emissive quad or triangle): weigh the two
            int lightIndex = emitterLight;
            if (!sampledDelta && lightIndex >= 0 && lightIndex < int(camera.lightCount))
            {
                float lightPdf = (1.0f - EnvironmentSelectionProbability())
                    * AreaLightPdf(lightIndex, hit.hitT, abs(dot(hit.geometricNormal, V)));
                weight = PowerHeuristic(bsdfPdf, lightPdf);
            }

            float3 contribution = throughput * hit.emission * weight;
            radiance += isIndirect ? ClampIndirect(contribution) : contribution;
        }

        // The last bounce ends the path. With a single one (the lightest presets, a hot laptop) the light falling
        // on what it hit is still gathered: without it no light at all came back from lit ground and leaves, and
        // whatever the sun did not reach was black.
        const int maxBounces = clamp(int(camera.maxBounces), 1, MAX_BOUNCES);
        const bool lastBounce = bounce >= maxBounces;
        if ((lastBounce && maxBounces > 1) || segment == MAX_BOUNCES + MAX_DELTA_EVENTS)
            break;

        Surface surface = MakeSurface(hit, N, V);

        // --- Direct light ---
        const bool split0 = split != SPLIT_NONE && segment == 0;
        if (!(split0 && reflectionOnly))
        {
            float3 direct = throughput * DirectLighting(surface, position, geometricNormal, V, hit.occlusion, segment == 0, rng);
            radiance += isIndirect ? ClampIndirect(direct) : direct;
            // The sun and lamps in a mirror-smooth surface
            float3 mirrored = throughput * MirrorLightReflection(surface, position, geometricNormal, V, rng);
            radiance += isIndirect ? ClampIndirect(mirrored) : mirrored;
            if (hit.lightIndex == WATER_LIGHT_INDEX && segment == 0)
                radiance += ClampIndirect(throughput * WaterGlint(surface, position, geometricNormal, V, rng));
        }

        if (lastBounce)
            break;

        // --- Continue the path ---
        BsdfSample scatter = SampleBsdf(surface, V, rng, split0 ? split : SPLIT_NONE);
        if (!scatter.valid)
            break;

        // Reflections must stay above the real surface and refractions below it, or light leaks through
        if (scatter.isRefraction ? dot(geometricNormal, scatter.L) >= 0.0f
            : !scatter.isTransmission && dot(geometricNormal, scatter.L) <= 0.0f)
            break;

        throughput *= scatter.weight;

        // Light gathered from the surroundings (the next bounces) is what ambient occlusion darkens.
        // Mirror-like reflections are left alone: they show a specific direction, not the surroundings.
        if (!scatter.isDelta)
            throughput *= hit.occlusion;

        if (scatter.isRefraction)
        {
            // Into the solid, or back out of it
            mediumAbsorption = surface.entering ? hit.absorption : float3(0.0f);
            sampledDelta = true;
            isIndirect = isIndirect || !surface.isMirror;
        }
        else if (!scatter.isTransmission)
        {
            // (Passing straight through a window does not change how the direction was sampled)
            bsdfPdf = scatter.pdf;
            sampledDelta = scatter.isDelta;
            isIndirect = isIndirect || !scatter.isDelta;
        }

        if (!scatter.isDelta)
            bounce++;

        // The cone goes on from here, wider after a rough surface
        gConeWidth += gConeSpread * hit.hitT;
        if (!scatter.isDelta)
            gConeSpread += 2.0f * hit.roughness * hit.roughness;

        origin = OffsetRayOrigin(position, geometricNormal, scatter.L);
        direction = scatter.L;
        screenTraceable = segment == 0 && hasFirstHit && camera.screenTraces != 0 && !media
            && !scatter.isTransmission && !scatter.isRefraction;

        // Russian roulette: end dim paths early, boost the survivors to stay unbiased
        if (segment >= ROULETTE_START_BOUNCE)
        {
            float survival = clamp(MaxComponent(throughput), 0.05f, 0.95f);
            if (NextRandomFloat(rng) >= survival)
                break;
            throughput /= survival;
        }
    }

    return radiance;
}

// ------------------------------------------------------------------------------------------------
// G-buffer
// ------------------------------------------------------------------------------------------------

struct PrimarySurface
{
    bool isFirstHit;       // The surface the camera ray hit, not one seen through glass or in a mirror
    float3 normal;
    float distance;        // Path length from the camera, negative for the sky
    float3 diffuseAlbedo;
    float3 specularAlbedo;
    float roughness;
    float specularHitDistance; // Distance from the surface to what its mirror reflection shows
};

// Finds the surface the denoiser should treat as visible along a primary ray. Normally that is the
// first hit. Windows are always looked through. What happens at mirrors depends on the denoiser:
//
//  - Filters that only know one surface per pixel (SVGF) get the surface seen *in* the mirror, as
//    if the mirror was a window. Otherwise they would blur everything visible in it, since the
//    mirror itself is perfectly smooth.
//  - Denoisers that track reflections themselves (DLSS Ray Reconstruction) get the mirror, plus
//    the distance to the reflected surface.
//
// firstHit is the result of tracing the primary ray, which the caller reuses for the path.
PrimarySurface FindPrimarySurface(float3 origin, float3 direction, HitPayload firstHit)
{
    PrimarySurface result;
    result.normal = float3(0.0f);
    result.distance = -1.0f;
    result.diffuseAlbedo = float3(1.0f);
    result.specularAlbedo = float3(0.0f);
    result.roughness = 1.0f;
    result.specularHitDistance = 65504.0f; // "Nothing reflected", the largest 16-bit float
    result.isFirstHit = false;

    const bool followReflections = camera.gbufferFollowsReflections != 0;

    float3 tint = float3(1.0f); // Colour picked up from the mirrors and panes on the way
    float pathLength = 0.0f;
    float3 mediumAbsorption = float3(0.0f);

    // The last reflector passed, used when its reflection turns out to show only sky
    PrimarySurface reflector = result;

    for (int i = 0; i <= MAX_LOOK_THROUGH; i++)
    {
        HitPayload hit = i == 0 ? firstHit : TraceSurface(origin, direction);
        // Sky. If it is seen in a reflection, describe the reflecting surface instead: sky
        // pixels are not denoised, but a glossy reflection of the sky is noisy and must be.
        if (hit.hitT < 0.0f)
            return reflector;

        float3 position = origin + direction * hit.hitT;
        float3 V = -direction;
        ApplyDecals(hit, position);
        pathLength += hit.hitT;
        gConeWidth += gConeSpread * hit.hitT; // What it looks through or at in a mirror: as far again
        tint *= exp(-mediumAbsorption * hit.hitT);

        float3 geometricNormal, N;
        OrientNormals(hit, V, geometricNormal, N);
        Surface surface = MakeSurface(hit, N, V);

        bool isGlass = surface.pTransmission > 0.5f;

        // Curved glass solids (a ball) are not looked through for denoisers that follow reflections
        // (SVGF): the view through them shifts a lot with the sub-pixel jitter, which would make the
        // filter reject its history every frame. The glass surface itself is stable to filter on.
        bool opaqueToDenoiser = isGlass && surface.isSolid && followReflections;
        isGlass = isGlass && !opaqueToDenoiser;

        // Water, for a denoiser that tracks reflections (DLSS): the surface itself, with the bed seen through it as
        // its colour. Described as its bed, like other glass, it would be a still surface to the denoiser, and the
        // waves moving over it noise to average away.
        if (isGlass && !followReflections && surface.entering && hit.lightIndex == WATER_LIGHT_INDEX)
        {
            float3 refracted = refract(direction, N, surface.eta);
            float3 bedColor = float3(0.1f);
            if (dot(refracted, refracted) > 1e-6f)
            {
                refracted = normalize(refracted);
                HitPayload bed = TraceSurface(OffsetRayOrigin(position, geometricNormal, refracted), refracted);
                if (bed.hitT >= 0.0f)
                {
                    float3 bedGeometricNormal, bedN;
                    OrientNormals(bed, -refracted, bedGeometricNormal, bedN);
                    bedColor = MakeSurface(bed, bedN, -refracted).diffuseColor * exp(-hit.absorption * bed.hitT);
                }
            }
            float2 envBRDF = EnvironmentBRDF(surface.roughness, surface.NdotV);
            float3 reflectance = surface.F0 * envBRDF.x + envBRDF.y;
            result.isFirstHit = i == 0;
            result.normal = N;
            result.distance = pathLength;
            result.roughness = surface.roughness;
            result.specularAlbedo = reflectance * tint;
            // Never quite black: the denoiser divides by it
            result.diffuseAlbedo = max(surface.diffuseColor + surface.transmitColor * bedColor * (1.0f - reflectance), 0.01f) * tint;
            float3 reflected = reflect(direction, N);
            if (dot(reflected, geometricNormal) > 0.0f)
            {
                HitPayload reflection = TraceSurface(OffsetRayOrigin(position, geometricNormal, reflected), reflected);
                if (reflection.hitT >= 0.0f)
                    result.specularHitDistance = reflection.hitT;
            }
            return result;
        }

        bool isMirror = followReflections && surface.roughness < LOOK_THROUGH_ROUGHNESS
            && Luminance(surface.specularAlbedo) > Luminance(surface.diffuseColor);

        if ((isGlass || isMirror) && i < MAX_LOOK_THROUGH)
        {
            if (isMirror)
            {
                reflector.normal = N;
                reflector.distance = pathLength;
                reflector.diffuseAlbedo = surface.diffuseColor * tint;
                reflector.specularAlbedo = surface.specularAlbedo * tint;
                reflector.roughness = surface.roughness;
            }

            // Through glass: straight on through a pane, refracted into and out of a solid (or reflected
            // inside it, past the critical angle). The view through a glass ball is what gets denoised.
            float3 next = isGlass ? direction : reflect(direction, N);
            if (isGlass && surface.isSolid)
            {
                float3 refracted = refract(direction, N, surface.eta);
                bool totalInternalReflection = dot(refracted, refracted) < 1e-6f;
                next = totalInternalReflection ? reflect(direction, N) : normalize(refracted);
                if (!totalInternalReflection)
                    mediumAbsorption = surface.entering ? hit.absorption : float3(0.0f);
            }
            tint *= isGlass ? surface.transmitColor : FresnelSchlick(surface.NdotV, surface.F0, surface.f90);

            origin = OffsetRayOrigin(position, geometricNormal, next);
            direction = next;
            continue;
        }

        // Out of look-through steps on glass or a mirror: describe the last mirror passed if there was
        // one. Otherwise this surface, with its transmission or reflection as the albedo: denoisers
        // divide by the albedo, and clear glass has no diffuse colour at all.
        bool exhausted = isGlass || isMirror;
        if (exhausted && reflector.distance >= 0.0f)
            return reflector;

        result.isFirstHit = i == 0;
        result.normal = N;
        result.distance = pathLength;
        result.diffuseAlbedo = (opaqueToDenoiser ? surface.transmitColor
            : exhausted ? (isGlass ? surface.transmitColor : surface.specularAlbedo)
            : surface.diffuseColor) * tint;
        result.specularAlbedo = surface.specularAlbedo * tint;
        result.roughness = surface.roughness;

        // The distance to what the reflection shows lets DLSS move reflections correctly. It only
        // matters where reflections are sharp enough to see; rough surfaces skip the extra ray.
        if (!followReflections && surface.roughness < SPECULAR_DISTANCE_MAX_ROUGHNESS)
        {
            float3 reflected = reflect(direction, N);
            if (dot(reflected, geometricNormal) > 0.0f)
            {
                HitPayload reflection = TraceSurface(OffsetRayOrigin(position, geometricNormal, reflected), reflected);
                if (reflection.hitT >= 0.0f)
                    result.specularHitDistance = reflection.hitT;
            }
        }

        return result;
    }

    return result;
}

[shader("raygeneration")]
void main()
{
    uint2 pixel = DispatchRaysIndex().xy;
    uint rng = InitializePixelSeed(pixel, camera.frameIndex);

    // --- G-buffer ---
    float2 primaryPosition = float2(pixel) + 0.5f + camera.jitter;
    float3 primaryDirection = PrimaryRayDirection(primaryPosition);

    // Traced once (or, in the hybrid path tracer, read from the visibility buffer), used for both the G-buffer and
    // the paths through the same sub-pixel position
    gConeWidth = 0.0f;
    gConeSpread = PixelSpreadAngle();
    HitPayload primaryHit = camera.hybrid != 0 ? RasterizedHit(pixel, primaryDirection)
                                               : TraceSurface(camera.camPos, primaryDirection, false, INSTANCE_MASK_ALL);

    PrimarySurface primary = FindPrimarySurface(camera.camPos, primaryDirection, primaryHit);

    // Clouds, smoke or thick fog where there is only sky: sky is not denoised, but light scattered in them is
    // noisy. Described to the denoiser as a surface facing the camera where they begin, its albedo their opacity
    // along the ray: the denoiser smooths the light in them and multiplies the opacity back in, so their wisps
    // and edges stay sharp.
    if (primary.distance < 0.0f && VolumesOn())
    {
        float cloudStart = -1.0f;
        float opticalDepth = 0.0f;
        float t0, t1, depth;
        if (CloudInterval(camera.camPos, primaryDirection, VOLUME_FAR, t0, t1))
        {
            float t = March(-1, camera.camPos, primaryDirection, t0, t1, 16, 1e30f, 0.5f, depth);
            opticalDepth += depth;
            if (depth > 0.03f)
            {
                cloudStart = March(-1, camera.camPos, primaryDirection, t0, t1, 16, 0.03f, 0.5f, depth);
            }
        }
        for (uint v = 0; v < camera.volumeCount; v++)
        {
            if (VolumeInterval(camera.volumes[v], camera.camPos, primaryDirection, VOLUME_FAR, t0, t1))
            {
                March(int(v), camera.camPos, primaryDirection, t0, t1, 8, 1e30f, 0.5f, depth);
                opticalDepth += depth;
                float t = depth > 0.03f ? March(int(v), camera.camPos, primaryDirection, t0, t1, 8, 0.03f, 0.5f, depth) : -1.0f;
                if (t >= 0.0f && (cloudStart < 0.0f || t < cloudStart))
                    cloudStart = t;
            }
        }
        float fogStart = -1.0f;
        if (FogOn())
        {
            fogStart = FogCollision(camera.camPos, primaryDirection, 0.05f);
            opticalDepth += FogOpticalDepth(camera.camPos, primaryDirection, VOLUME_FAR);
        }
        float start = cloudStart >= 0.0f && (fogStart < 0.0f || cloudStart < fogStart) ? cloudStart : fogStart;
        if (start >= 0.0f && start < VOLUME_FAR)
        {
            primary.distance = start;
            primary.normal = -primaryDirection;
            primary.diffuseAlbedo = float3(max(1.0f - exp(-opticalDepth), 0.05f));
            primary.specularAlbedo = float3(0.0f);
            primary.roughness = 1.0f;
            primary.isFirstHit = false;
        }
    }
    bool isSky = primary.distance < 0.0f;

    // Motion vector: the scene is static, so only the camera moves. The sky is treated as infinitely
    // far away. For surfaces seen in a mirror, the distance is the unfolded path length, which places
    // the point behind the mirror - exactly where its reflection appears to be for a flat mirror.
    float3 primaryPoint = camera.camPos + primaryDirection * primary.distance;

    // Moving objects: where the point was last frame. Only for surfaces hit directly; what is seen
    // through glass or in a mirror moves with the camera only.
    if (!isSky && primary.isFirstHit)
    {
        // Deforming surfaces first (where the point was on the mesh), then the object's own movement
        InstanceMotion motion = gInstanceMotion[primaryHit.instanceIndex];
        float3 deformation = motion.lights.y != 0 ? float3(0.0f) : primaryHit.skinnedMotion;
        float4 p = float4(primaryPoint + deformation, 1.0f);
        primaryPoint = float3(dot(motion.rows[0], p), dot(motion.rows[1], p), dot(motion.rows[2], p));
    }

    float prevDepth;
    float2 prevPosition = isSky
        ? ProjectToPreviousFrame(primaryDirection, prevDepth)
        : ProjectToPreviousFrame(primaryPoint - camera.prevCamPos, prevDepth);

    // Object picking for the editor gizmos
    if (all(int2(pixel) == camera.pickPixel))
    {
        bool hit = primaryHit.hitT >= 0.0f;
        gPickResult[camera.pickSlot] = uint2(hit ? primaryHit.instanceIndex + 1 : 0, asuint(hit ? primaryHit.hitT : -1.0f));
    }

    float depth = isSky ? -1.0f : primary.distance * dot(primaryDirection, camera.camForward);

    // --- Radiance ---
    float3 color = float3(0.0f);

    for (uint i = 0; i < camera.samplesPerPixel; i++)
    {
        // Spread the remaining paths over the pixel for anti-aliasing, unless the denoiser
        // wants every path at the same sub-pixel position
        if (i > 0 && camera.jitterAllSamples == 0)
        {
            float3 direction = PrimaryRayDirection(float2(pixel) + NextRandomFloat2(rng));
            color += TracePath(camera.camPos, direction, rng, primaryHit, false);
        }
        else
        {
            // Water: a path for its reflection and one for what is seen through it
            bool splits = primaryHit.hitT >= 0.0f && primaryHit.lightIndex == WATER_LIGHT_INDEX
                && dot(primaryHit.geometricNormal, primaryDirection) < 0.0f && primaryHit.transmission > 0.05f;
            // Both are followed with Render > High Quality Water, otherwise one of the two, picked by how much it reflects but neither too
            // rarely, which would be noisy: a second path takes nearly as long as the first.
            const bool both = splits && camera.cloudShape.y > 0.5f;
            int split = splits ? SPLIT_REFRACTION : SPLIT_NONE;
            float share = 1.0f;
            if (splits && !both)
            {
                float reflects = FresnelDielectric(abs(dot(primaryHit.shadingNormal, primaryDirection)), 1.0f / max(primaryHit.ior, 1.0f));
                float chance = clamp(2.0f * reflects, 0.5f, 0.75f);
                bool reflection = NextRandomFloat(rng) < chance;
                split = reflection ? SPLIT_REFLECTION : SPLIT_REFRACTION;
                share = reflection ? chance : 1.0f - chance;
            }
            color += TracePath(camera.camPos, primaryDirection, rng, primaryHit, true, split) / share;
            if (both)
                color += TracePath(camera.camPos, primaryDirection, rng, primaryHit, true, SPLIT_REFLECTION);
        }
    }

    color /= float(max(camera.samplesPerPixel, 1u));

    // Keep the 16-bit float target finite
    if (any(isnan(color)) || any(isinf(color)))
        color = float3(0.0f);

    color = min(color, float3(60000.0f));

    // Wireframe (meshes and terrain set to it): how much of the pixel a triangle edge covers, about a pixel wide,
    // kept in the albedo's alpha for the tone mapping pass to draw over the finished image (so the lines stay crisp
    // and unlit). Seen at a slant an edge comes closer on the screen: the distance shrinks with the angle.
    float wire = 0.0f;
    if (primaryHit.hitT >= 0.0f && gInstanceMotion[primaryHit.instanceIndex].lights.z != 0)
    {
        float slant = max(abs(dot(primaryHit.geometricNormal, primaryDirection)), 0.2f);
        float footprint = max(PixelSpreadAngle() * primaryHit.hitT, 1e-6f);
        wire = 1.0f - smoothstep(0.2f, 0.75f, primaryHit.edgeDistance * slant / footprint);
    }

    gRadiance[pixel] = float4(color, 1.0f);
    gAlbedo[pixel] = float4(primary.diffuseAlbedo, wire);
    gSpecular[pixel] = float4(primary.specularAlbedo, primary.roughness);
    gNormalDepth[pixel] = float4(primary.normal, depth);
    gMotion[pixel] = float4(prevPosition - primaryPosition, prevDepth, primary.specularHitDistance);
}
