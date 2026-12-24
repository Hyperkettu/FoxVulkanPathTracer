// Declarations shared by the ray tracing stages (raygen, closest hit, miss).
// Included with #include, so everything here must be safe to repeat per stage.

#ifndef FOX_COMMON_SLANG
#define FOX_COMMON_SLANG

static const float PI = 3.14159265359f;

// Instance visibility bits, must match RayTracingScene::INSTANCE_MASK_* (RaytracingScene.h)
static const uint INSTANCE_MASK_OPAQUE = 0x01;
static const uint INSTANCE_MASK_GLASS = 0x02;       // Thin glass (windows)
static const uint INSTANCE_MASK_SOLID_GLASS = 0x04; // Refracting solids
static const uint INSTANCE_MASK_EFFECT = 0x08;      // Glowing particles (fire, magic): seen and lit by, never in shadow rays
static const uint INSTANCE_MASK_UI = 0x10;          // 3D text on the screen: only rays from the camera see it
static const uint INSTANCE_MASK_ALL = 0xFF;

// Material.layerMaterial of particles (ParticleComponent): the vertices' padding scales the emission (x: brightness 0..1)
// and, from 0 up, colours it as fire of that heat (y: 1 white hot .. 0 out). Below 0 it blends from the material's emissive
// colour (y = -1) to its second colour, baseColor at the emissive's strength (y = -2). At -10 and below (PARTICLE_TINTED)
// the particle has a colour of its own, in its first vertex's normal.w (UnpackParticleColor): base colour and
// emission are multiplied by it. A particle's opacity is its vertices' position.w (1: as its image).
static const int PARTICLE_MATERIAL = -3;
static const float PARTICLE_TINTED = -9.5f;

// A particle's colour: 8 bits each of linear red, green and blue as a whole number (red + 256 green + 65536 blue,
// exact in a float; no bit pattern of it is a NaN, which could be lost on the way)
float3 UnpackParticleColor(float value)
{
    // (No + 0.5 to round: from 2^23 on that rounds an odd number up to the next, and full red turns into none)
    uint packed = uint(clamp(value, 0.0f, 16777215.0f));
    return float3(float(packed & 0xffu), float((packed >> 8u) & 0xffu), float(packed >> 16u)) / 255.0f;
}

// Fire's colour by heat: white-yellow, orange, deep red, then nothing (soot)
float3 FireColor(float heat)
{
    heat = saturate(heat);
    float3 red = float3(0.55f, 0.06f, 0.01f);
    float3 orange = float3(1.0f, 0.38f, 0.07f);
    float3 yellow = float3(1.0f, 0.82f, 0.45f);
    float3 color = heat < 0.5f ? lerp(red * saturate(heat * 4.0f), orange, saturate((heat - 0.25f) * 4.0f)) : lerp(orange, yellow, (heat - 0.5f) * 2.0f);
    return color * (0.4f + 1.6f * heat * heat);
}

// What the closest hit shader reports back to the path tracer in raygen.slang: a description
// of the surface at the hit point. All shading happens in the ray generation shader, so rays
// never recurse (the pipeline is created with a recursion depth of 1).
struct HitPayload
{
    float hitT;              // Distance along the ray, negative if the ray left the scene

    float3 geometricNormal;  // World space normal of the triangle
    float3 shadingNormal;    // World space normal after interpolation and normal mapping

    float3 baseColor;
    float metallic;
    float roughness;         // Perceptual roughness as authored (0 = mirror, 1 = fully rough)
    float transmission;      // 1 = clear glass
    float ior;               // Index of refraction of a solid; 0 = thin walled (a window pane)
    float3 absorption;       // Per meter inside a solid
    float specularWeight;    // Scales the dielectric specular reflection

    float3 emission;         // Emitted radiance
    int lightIndex;          // Entry in the light buffer if this surface is sampled as a light, else -1 (of the mesh's first object)

    uint instanceIndex;      // Acceleration structure instance that was hit (an object, see RayTracingScene)
    float3 skinnedMotion;    // Deforming (skinned) surfaces: previous minus current position, world space
    float occlusion;         // Ambient occlusion texture: 1 = open, 0 = fully occluded

    // In: the ray's cone (Akenine-Moller's ray cones), for how much texture detail a hit can show: its width at the
    // ray's origin (metres) and how fast it widens (radians). Both 0: the finest level
    float coneWidth;
    float coneSpread;

    // Out: how far the hit point is from its triangle's nearest edge (metres), for wireframe (raygen.slang)
    float edgeDistance;
};

// HitPayload.lightIndex of water (the Water component's): its surface is what moves, so it is treated apart
static const int WATER_LIGHT_INDEX = -2;
// HitPayload.lightIndex of glowing terrain whose glow light sampling also finds (as triangles over it, not these): only
// rays light sampling could not stand in for (camera rays, mirror bounces) count its emission, the others would add it twice
static const int TERRAIN_GLOW_LIGHT_INDEX = -3;

// Mirrors Fox::Graphics::Vulkan::Submesh (Vertex.h)
struct Submesh
{
    uint vertexOffset;
    uint indexOffset;
    uint vertexCount;
    uint indexCount;
    uint materialIndex;
    uint previousPositions; // Skinned: 1 + its first entry of gPreviousSkinnedPositions; 0 = not skinned
    uint pad1;
    uint pad2;
};

// Mirrors Fox::Graphics::Vulkan::Material (Material.h)
struct Material
{
    float4 baseColor;

    float3 emissive;
    float normalScale;

    float roughness;
    float metallic;
    float transmission;
    float specularWeight;

    int baseColorTexture;
    int metallicRoughnessTexture;
    int normalTexture;
    int emissiveTexture;

    float2 uvScale;
    float uvRotation;
    int lightIndex;

    // Separate floats: a float3 would be aligned to 16 bytes here, unlike in C++
    float ior;
    float absorptionR;
    float absorptionG;
    float absorptionB;

    int occlusionTexture;     // Red channel
    float occlusionStrength;
    float alphaCutoff;        // > 0: alpha tested (leaves), surfaces where base colour alpha < this are holes
    int layerMaterial;        // >= 0: terrain, its first layer material (see terrain.slang); -2: water (see water_waves.slang)

    float2 uvOffset;          // Scrolling textures: where uvScroll has slid them by now (set every frame)
    float2 uvScroll;          // Texture repeats per second (read on the CPU)

    float2 uvFlowOffset;      // Flowing textures: the second copy's slide (the first's is uvOffset)
    float uvFlowBlend;        // The second copy's weight; 0: not flowing
    float uvFlowPeriod;       // Seconds each copy slides for (read on the CPU)
};

// Mirrors Fox::Graphics::Vulkan::Vertex (Vertex.h)
struct Vertex
{
    float4 position;
    float4 normal;
    float2 uv;
    float2 padding;
    float4 tangent; // xyz + handedness, all zero if the mesh has no tangents
};

[[vk::binding(3, 0)]] StructuredBuffer<Vertex> gAllVertices;
[[vk::binding(4, 0)]] StructuredBuffer<uint> gAllIndices;

// Every texture of the scene (bindless)
[[vk::binding(1, 1)]] Sampler2D gTextures[];

float4 SampleTexture(int index, float2 uv)
{
    return gTextures[NonUniformResourceIndex(index)].SampleLevel(uv, 0.0f);
}

// --- Texture level of detail: a pixel's footprint where its ray cone meets a surface ---
// Two vectors on the surface (world space) spanning what one pixel sees there: across the view (the cone's width)
// and along it (stretched by how slanted the surface is). Texture samples take their UV gradients from them, so the
// sampler picks the mip level and filters anisotropically as a rasterizer's would: distant and slanted textures are
// filtered instead of aliasing into grain and shimmer.
struct TextureFootprint
{
    float3 across;
    float3 along;
};

// width: the cone's width at the hit; direction: the ray's; normal: the surface's (world)
TextureFootprint MakeFootprint(float width, float3 direction, float3 normal)
{
    TextureFootprint f;
    float3 across = cross(normal, direction);
    if (dot(across, across) < 1e-10f)
        across = abs(normal.y) < 0.9f ? cross(normal, float3(0.0f, 1.0f, 0.0f)) : cross(normal, float3(1.0f, 0.0f, 0.0f));
    across = normalize(across);
    float3 along = normalize(cross(across, normal));
    float slant = max(abs(dot(normal, direction)), 0.06f); // At most ~16x longer than wide (the sampler's limit)
    f.across = across * width;
    f.along = along * (width / slant);
    return f;
}

// A vector in a triangle's plane in UV: the triangle's edges e1, e2 (world) map to duv1, duv2
float2 PlaneToUV(float3 v, float3 e1, float3 e2, float2 duv1, float2 duv2)
{
    float g11 = dot(e1, e1), g12 = dot(e1, e2), g22 = dot(e2, e2);
    float det = g11 * g22 - g12 * g12;
    if (abs(det) < 1e-20f)
        return float2(0.0f, 0.0f);
    float b1 = dot(v, e1), b2 = dot(v, e2);
    float s = (g22 * b1 - g12 * b2) / det;
    float t = (g11 * b2 - g12 * b1) / det;
    return s * duv1 + t * duv2;
}

// A level finer than the footprint asks for: the denoiser (DLSS) gathers the jittered samples of many frames into a
// pixel, which then sees the detail of several samples (the bias DLSS recommends for rasterized textures)
static const float TEXTURE_LOD_SCALE = 0.5f; // 2^-1

// Sampled with UV gradients (the footprint's): the mip level and anisotropic filtering they call for
float4 SampleTextureGrad(int index, float2 uv, float2 gradientAcross, float2 gradientAlong)
{
    return gTextures[NonUniformResourceIndex(index)].SampleGrad(uv, gradientAcross * TEXTURE_LOD_SCALE, gradientAlong * TEXTURE_LOD_SCALE);
}

// KHR_texture_transform: scale, then rotate, then the scroll's offset
float2 TransformUV(float2 uv, Material material)
{
    uv *= material.uvScale;

    if (material.uvRotation != 0.0f)
    {
        float s = sin(material.uvRotation);
        float c = cos(material.uvRotation);
        uv = float2(c * uv.x + s * uv.y, -s * uv.x + c * uv.y);
    }

    return uv + material.uvOffset;
}

// Flowing textures: where the second copy is, for a UV TransformUV gave
float2 FlowUV(float2 transformedUV, Material material)
{
    return transformedUV - material.uvOffset + material.uvFlowOffset;
}


// Shared by the closest hit shader and raygen (shadow rays through glass)
[[vk::binding(5, 0)]] StructuredBuffer<Submesh> gAllSubmeshes;
[[vk::binding(6, 0)]] StructuredBuffer<Material> gAllMaterials;

// The submesh a ray hit: the instance's custom index is its first, the geometry index which of them. In a tree traced
// through clusters (a submesh each, all geometry 0) the cluster ID is which; it is -1 for other hits.
uint SubmeshOfHit(uint instanceID, uint geometryIndex, int clusterID)
{
    return instanceID + geometryIndex + uint(max(clusterID, 0));
}

// The hit's cluster ID, in the closest hit and any hit shaders. Only the _clusters variants of the shaders (FOX_CLUSTERS,
// used on GPUs with cluster acceleration structures) may ask for it.
#ifdef FOX_CLUSTERS
// (Not Slang's GetClusterID: slangc 2025.17 leaves out the capability and the extension it needs)
int HitClusterID()
{
    return spirv_asm
    {
        OpCapability RayTracingClusterAccelerationStructureNV;
        OpExtension "SPV_NV_cluster_acceleration_structure";
        result:$$int = OpLoad builtin(ClusterIDNV:int);
    };
}
#define HIT_CLUSTER_ID HitClusterID()
#else
#define HIT_CLUSTER_ID (-1)
#endif

// Alpha testing: is this point of a triangle a hole (alpha below the material's cutoff)? Used by the
// any-hit shader and by shadow ray queries, for the parts of leaves the opacity micromaps leave undecided.
// submeshIndex: as SubmeshOfHit gives; barycentrics: of vertices 1 and 2.
// A negative cutoff makes it soft (smoke, flames): the point is there with the probability of its alpha, decided
// by noise (AlphaNoise: different for every ray and every layer along it), so over many samples a ray sees
// through it in proportion to how transparent it is, and layers of it blend in any order.
bool IsAlphaHole(uint submeshIndex, uint primitive, float2 barycentrics, float noise)
{
    Submesh submesh = gAllSubmeshes[submeshIndex];
    Material material = gAllMaterials[submesh.materialIndex];
    if (material.alphaCutoff == 0.0f)
        return false;

    uint baseIndex = submesh.indexOffset + primitive * 3;
    float2 uv0 = gAllVertices[gAllIndices[baseIndex + 0]].uv;
    float2 uv1 = gAllVertices[gAllIndices[baseIndex + 1]].uv;
    float2 uv2 = gAllVertices[gAllIndices[baseIndex + 2]].uv;
    float2 uv = TransformUV(uv0 * (1.0f - barycentrics.x - barycentrics.y) + uv1 * barycentrics.x + uv2 * barycentrics.y, material);

    float alpha = material.baseColor.a;
    if (material.baseColorTexture >= 0)
        alpha *= SampleTexture(material.baseColorTexture, uv).a;
    if (material.layerMaterial == PARTICLE_MATERIAL)
        alpha *= gAllVertices[gAllIndices[baseIndex]].position.w; // The particle's own opacity (fading in and out)
    if (material.alphaCutoff < 0.0f)
        return alpha <= noise;
    return alpha < material.alphaCutoff;
}


// Mirrors Fox::Graphics::Vulkan::CameraUBO (ConstantBuffers.h).
// A smoke volume (VolumeComponent), mirrors Fox::Graphics::Vulkan::VolumeGPU (ConstantBuffers.h)
struct VolumeData
{
    float4 rows[3];      // World to its own space, where it fills -0.5..0.5 (3x4, row major)
    float4 colorDensity; // Scattering albedo, density (extinction per metre)
    float4 emission;     // Emitted radiance, phase anisotropy
    float4 motion;       // Drift of its noise (m/s), noise size (metres)
    float4 shape;        // Noise strength, edge softness, 1: round (0: box), unused
};

static const uint MAX_VOLUMES = 8;

struct Camera
{
    float3 camPos;
    float3 camForward;
    float3 camRight;
    float3 camUp;

    // The same vectors for the previous frame, used to compute motion vectors
    float3 prevCamPos;
    float3 prevCamForward;
    float3 prevCamRight;
    float3 prevCamUp;

    float2 resolution;
    float2 jitter;          // Sub-pixel offset of the primary ray from the pixel center, in pixels
    uint frameIndex;        // Monotonic frame counter, used to decorrelate the RNG between frames
    uint lightCount;        // Number of valid entries in the light buffer
    float tanHalfFov;       // tan(vertical field of view / 2)
    uint samplesPerPixel;   // Paths traced per pixel and frame
    uint jitterAllSamples;  // 1: every path uses `jitter`, 0: paths after the first are spread over the pixel
    uint gbufferFollowsReflections; // 1: the G-buffer describes what is seen in a mirror instead of the mirror

    int2 pickPixel;         // Report the object seen at this pixel in gPickResult; negative: none
    uint pickSlot;          // Entry of gPickResult to write (the frame in flight)
    float time;             // Seconds since start (animated surfaces: water)

    // Participating media (volumes.slang)
    float4 fog;             // Density per metre at the base, falloff per metre above it, base height, anisotropy
    float4 fogColor;        // Scattering albedo, w: 1 = on
    float4 cloudLayer;      // Bottom, top (metres), coverage 0..1, density per metre
    float4 cloudShape;      // Noise size (metres), y: 1 = high quality water (Render menu), anisotropy, w: 1 = on
    float4 cloudWind;       // Drift (m/s), w: scattering albedo
    uint volumeCount;       // Smoke volumes in use
    uint cloudShadows;      // 1: the clouds shade surfaces
    uint maxBounces;        // Diffuse and glossy bounces after the first hit (the render preset: 1..4)
    float wetness;          // Rain: 0 dry .. 1 soaked (surfaces darken and turn glossy)
    uint hybrid;            // 1: the hybrid path tracer (first hits from the visibility buffer, see raygen.slang)
    uint screenTraces;      // 1: bounces from the first hit look in the previous frame's image first
    float nearPlane;        // The visibility buffer's: reversed depth = nearPlane / distance along the view
    uint historyValid;      // 1: the previous frame's image shows (nearly) this view
    VolumeData volumes[MAX_VOLUMES];
};

// Core PCG hash function (transforms a 32-bit state)
uint PCG_Hash(uint state)
{
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

// Noise for soft alpha (IsAlphaHole), in [0, 1): from the ray and how far along it the surface is, so each ray, and
// each layer one ray passes through, decides on its own
float AlphaNoise(float3 origin, float3 direction, float t, uint primitive)
{
    uint h = PCG_Hash(asuint(origin.x) ^ 0x9e3779b9u);
    h = PCG_Hash(h ^ asuint(origin.y));
    h = PCG_Hash(h ^ asuint(origin.z));
    h = PCG_Hash(h ^ asuint(direction.x));
    h = PCG_Hash(h ^ asuint(direction.y));
    h = PCG_Hash(h ^ asuint(direction.z));
    h = PCG_Hash(h ^ asuint(t));
    h = PCG_Hash(h ^ (primitive * 2654435761u));
    return float(h >> 8u) * (1.0f / 16777216.0f);
}

// Advances the LCG step and returns a pseudo-random uint
uint NextRandomUInt(inout uint state)
{
    state = state * 747796405u + 289133645u;
    return PCG_Hash(state);
}

// Returns a uniform float in [0.0, 1.0)
float NextRandomFloat(inout uint state)
{
    // Use the top 24 bits so the result is exactly representable and never rounds up to 1.0
    return float(NextRandomUInt(state) >> 8u) * (1.0f / 16777216.0f);
}

float2 NextRandomFloat2(inout uint state)
{
    float a = NextRandomFloat(state);
    float b = NextRandomFloat(state);
    return float2(a, b);
}

// Hashes the pixel coordinate and frame index into an initial RNG state
uint InitializePixelSeed(uint2 pixel, uint frameIndex)
{
    uint seed = pixel.x * 3266489917u + pixel.y * 668265263u + frameIndex * 4294967291u;

    seed = (seed ^ (seed >> 16u)) * 747796405u;
    seed = (seed ^ (seed >> 16u)) * 747796405u;
    return seed ^ (seed >> 16u);
}

float Luminance(float3 color)
{
    return dot(color, float3(0.2126f, 0.7152f, 0.0722f));
}

float MaxComponent(float3 v)
{
    return max(v.x, max(v.y, v.z));
}

// Builds an orthonormal basis around a unit vector (Duff et al., "Building an Orthonormal Basis, Revisited")
void BuildBasis(float3 n, out float3 tangent, out float3 bitangent)
{
    float s = n.z >= 0.0f ? 1.0f : -1.0f;
    float a = -1.0f / (s + n.z);
    float b = n.x * n.y * a;
    tangent = float3(1.0f + s * n.x * n.x * a, s * b, -s * n.x);
    bitangent = float3(b, s + n.y * n.y * a, -n.y);
}

// Balance between two sampling strategies for multiple importance sampling
float PowerHeuristic(float pdfA, float pdfB)
{
    float a = pdfA * pdfA;
    float b = pdfB * pdfB;
    return a / max(a + b, 1e-12f);
}

#endif
