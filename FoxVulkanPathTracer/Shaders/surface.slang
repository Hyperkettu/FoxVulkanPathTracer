// The surface at a point of a triangle: geometry, material, water, wetness. What the closest hit shader reports to
// the path tracer, and what the hybrid path tracer finds for the triangles it rasterized (raygen.slang): both describe
// a hit with the same function, so the two pipelines see the same surfaces.
//
// Include after declaring `camera` (binding 2), with common.slang.

#ifndef FOX_SURFACE_SLANG
#define FOX_SURFACE_SLANG

#include "common.slang"
#include "terrain.slang"
#include "water_waves.slang"

// Where the vertices of skinned meshes were in the previous frame, mesh space (see skinning.slang)
[[vk::binding(15, 0)]] StructuredBuffer<float4> gPreviousSkinnedPositions;

// submeshIndex: the instance's first submesh + the geometry index; primitive: the triangle in the submesh;
// barycentrics: of vertices 0, 1, 2; position: the world space point (water's ripples); hitT: the ray's distance;
// rayDirection: the ray's (world). payload.coneWidth and coneSpread: the ray's cone (texture level of detail)
// Specular anti-aliasing (DescribeSurface): how much the normal's turn over a pixel's footprint adds to the squared
// GGX alpha, and the most it adds (alpha 0.4, about roughness 0.63: what a far, finely bumped mirror averages to)
static const float SPECULAR_AA_VARIANCE = 0.5f;
static const float SPECULAR_AA_MAX = 0.16f;

void DescribeSurface(inout HitPayload payload, uint submeshIndex, uint primitive, float3 barycentrics,
                     float3x3 objectToWorld, float3x3 worldToObject, float3 position, uint instanceIndex, float hitT,
                     float3 rayDirection)
{
    Submesh submesh = gAllSubmeshes[submeshIndex];
    Material material = gAllMaterials[submesh.materialIndex];

    uint baseIndex = submesh.indexOffset + primitive * 3;

    uint3 vertexIndices = uint3(gAllIndices[baseIndex + 0], gAllIndices[baseIndex + 1], gAllIndices[baseIndex + 2]);
    Vertex v0 = gAllVertices[vertexIndices.x];
    Vertex v1 = gAllVertices[vertexIndices.y];
    Vertex v2 = gAllVertices[vertexIndices.z];

    // --- Geometry ---
    float3 edge1 = v1.position.xyz - v0.position.xyz;
    float3 edge2 = v2.position.xyz - v0.position.xyz;

    // Normals transform with the inverse transpose, which keeps them perpendicular under non-uniform scale
    float3 geometricNormal = normalize(mul(cross(edge1, edge2), worldToObject));

    float3 localNormal = v0.normal.xyz * barycentrics.x + v1.normal.xyz * barycentrics.y + v2.normal.xyz * barycentrics.z;
    float3 N = dot(localNormal, localNormal) > 0.0f ? normalize(mul(localNormal, worldToObject)) : geometricNormal;

    // The geometric normal faces the same way as the authored normals (outwards on closed meshes),
    // whatever the triangle winding: refraction relies on it to tell entering from leaving a solid
    if (dot(geometricNormal, N) < 0.0f)
        geometricNormal = -geometricNormal;

    float2 uv0 = TransformUV(v0.uv, material);
    float2 uv1 = TransformUV(v1.uv, material);
    float2 uv2 = TransformUV(v2.uv, material);
    float2 uv = uv0 * barycentrics.x + uv1 * barycentrics.y + uv2 * barycentrics.z;

    // --- What one pixel covers here: the ray cone's footprint, in the textures' UV ---
    float coneWidth = max(payload.coneWidth + payload.coneSpread * hitT, 0.0f);
    TextureFootprint footprint = MakeFootprint(coneWidth, rayDirection, geometricNormal);
    float3 worldEdge1 = mul(objectToWorld, edge1);
    float3 worldEdge2 = mul(objectToWorld, edge2);

    // Wireframe: the distance to the nearest edge, each corner's weight times its height over the opposite edge
    // (twice the area over that edge's length)
    float doubleArea = length(cross(worldEdge1, worldEdge2));
    payload.edgeDistance = doubleArea * min(barycentrics.x / max(length(worldEdge2 - worldEdge1), 1e-8f),
        min(barycentrics.y / max(length(worldEdge2), 1e-8f), barycentrics.z / max(length(worldEdge1), 1e-8f)));
    float2 gradAcross = PlaneToUV(footprint.across, worldEdge1, worldEdge2, uv1 - uv0, uv2 - uv0);
    float2 gradAlong = PlaneToUV(footprint.along, worldEdge1, worldEdge2, uv1 - uv0, uv2 - uv0);

    float3 baseColor;
    float roughness;
    float metallic;
    float occlusion;
    float3 emission;

    if (material.layerMaterial >= 0)
    {
        // --- Terrain: blended layers, projected from the position (see terrain.slang) ---
        float3 localPosition = v0.position.xyz * barycentrics.x + v1.position.xyz * barycentrics.y + v2.position.xyz * barycentrics.z;
        float3 smoothNormal = dot(localNormal, localNormal) > 0.0f ? normalize(localNormal) : float3(0.0f, 1.0f, 0.0f);
        float2 blendUV = v0.uv * barycentrics.x + v1.uv * barycentrics.y + v2.uv * barycentrics.z;
        // The footprint in the terrain's own space, where its layers are projected
        TextureFootprint localFootprint;
        localFootprint.across = mul(worldToObject, footprint.across);
        localFootprint.along = mul(worldToObject, footprint.along);
        TerrainSurface terrain = EvaluateTerrain(material, localPosition, smoothNormal, blendUV, localFootprint);

        N = normalize(mul(terrain.normal, worldToObject));
        baseColor = terrain.baseColor;
        roughness = terrain.roughness;
        metallic = terrain.metallic;
        occlusion = terrain.occlusion;
        emission = terrain.emission;
    }
    else
    {
        // --- Normal mapping ---
        if (material.normalTexture >= 0)
        {
            float4 localTangent = v0.tangent * barycentrics.x + v1.tangent * barycentrics.y + v2.tangent * barycentrics.z;

            float3 tangent;
            float handedness;

            if (dot(localTangent.xyz, localTangent.xyz) > 1e-8f)
            {
                tangent = mul(objectToWorld, localTangent.xyz);
                handedness = localTangent.w < 0.0f ? -1.0f : 1.0f;
            }
            else
            {
                // No tangents in the mesh: derive the direction of increasing U from the triangle itself
                float2 duv1 = uv1 - uv0;
                float2 duv2 = uv2 - uv0;
                float det = duv1.x * duv2.y - duv2.x * duv1.y;

                tangent = mul(objectToWorld, (edge1 * duv2.y - edge2 * duv1.y) * (abs(det) > 1e-12f ? 1.0f / det : 1.0f));
                handedness = det < 0.0f ? -1.0f : 1.0f;
            }

            // Gram-Schmidt: make the tangent perpendicular to the normal
            tangent = tangent - N * dot(N, tangent);

            if (dot(tangent, tangent) > 1e-12f)
            {
                tangent = normalize(tangent);
                float3 bitangent = cross(N, tangent) * handedness;

                float3 mapped = SampleTextureGrad(material.normalTexture, uv, gradAcross, gradAlong).xyz * 2.0f - 1.0f;
                mapped.xy *= material.normalScale;

                N = normalize(tangent * mapped.x + bitangent * mapped.y + N * mapped.z);
            }
        }

        // --- Material ---
        baseColor = material.baseColor.rgb;
        if (material.baseColorTexture >= 0)
        {
            float3 texel = SampleTextureGrad(material.baseColorTexture, uv, gradAcross, gradAlong).rgb;
            if (material.uvFlowBlend > 0.0f)
                texel = lerp(texel, SampleTextureGrad(material.baseColorTexture, FlowUV(uv, material), gradAcross, gradAlong).rgb, material.uvFlowBlend);
            baseColor *= texel;
        }

        roughness = material.roughness;
        metallic = material.metallic;
        if (material.metallicRoughnessTexture >= 0)
        {
            // glTF packing: G = roughness, B = metallic
            float3 roughnessMetallic = SampleTextureGrad(material.metallicRoughnessTexture, uv, gradAcross, gradAlong).rgb;
            roughness *= roughnessMetallic.g;
            metallic *= roughnessMetallic.b;
        }

        // Ambient occlusion: only for light from the surroundings (applied in raygen.slang)
        occlusion = 1.0f;
        if (material.occlusionTexture >= 0)
        {
            occlusion = lerp(1.0f, SampleTextureGrad(material.occlusionTexture, uv, gradAcross, gradAlong).r, saturate(material.occlusionStrength));
        }

        emission = material.emissive;
        if (material.emissiveTexture >= 0)
        {
            float3 texel = SampleTextureGrad(material.emissiveTexture, uv, gradAcross, gradAlong).rgb;
            if (material.uvFlowBlend > 0.0f)
                texel = lerp(texel, SampleTextureGrad(material.emissiveTexture, FlowUV(uv, material), gradAcross, gradAlong).rgb, material.uvFlowBlend);
            emission *= texel;
        }

        // Particles: each its own brightness and heat
        if (material.layerMaterial == PARTICLE_MATERIAL)
        {
            float2 glow = v0.padding * barycentrics.x + v1.padding * barycentrics.y + v2.padding * barycentrics.z;
            if (glow.y <= PARTICLE_TINTED)
            {
                // A colour of its own (the emitter's colour over its life): lit and glowing in it
                float3 tint = UnpackParticleColor(v0.normal.w);
                baseColor *= tint;
                emission *= tint;
            }
            else if (glow.y >= 0.0f)
            {
                emission *= FireColor(glow.y);
            }
            else
            {
                // Between its two colours (orbs: each its own shade)
                float3 second = material.baseColor.rgb * MaxComponent(material.emissive);
                if (material.emissiveTexture >= 0)
                    second *= SampleTexture(material.emissiveTexture, uv).rgb;
                emission = lerp(emission, second, saturate(-1.0f - glow.y));
            }
            emission *= max(glow.x, 0.0f);
        }
    }

    // --- Water: the wind's ripples, finer than its simulation, and foam ---
    float transmission = material.transmission;
    if (material.layerMaterial == WATER_MATERIAL)
    {
        float footprint = length(position - camera.camPos) * 2.0f * camera.tanHalfFov / max(camera.resolution.y, 1.0f);
        float2 wind = float2(material.uvScale[0], material.uvScale[1]);
        // What a pixel covers, stretched along the view by the slant (half as much as it truly is, so that water seen
        // at a low angle keeps some of its waves instead of turning smooth)
        float3 toPoint = position - camera.camPos;
        float2 viewing = length(toPoint.xz) > 1e-3f ? normalize(toPoint.xz) : float2(1.0f, 0.0f);
        float slant = clamp(2.0f * abs(toPoint.y) / max(length(toPoint), 1e-3f), 0.15f, 1.0f);
        float2 across = float2(-viewing.y, viewing.x) * footprint;
        float2 along = viewing * (footprint / slant);
        // Its fine waves where the camera sees it, but not for rays that meet it later (most are on their way up from
        // its bed): they show little there and take as long. Everywhere with Render > High Quality Water.
        const bool fine = payload.coneWidth <= 0.0f || camera.cloudShape.y > 0.5f;
        if (fine)
            N = WaterRipples(N, position, wind, material.normalScale, camera.time, across, along, roughness);
        // A current (the simulation's, in the tangent's x and z): its ripples, carried downstream
        float2 flow = v0.tangent.xy * barycentrics.x + v1.tangent.xy * barycentrics.y + v2.tangent.xy * barycentrics.z;
        if (fine)
            N = WaterFlowRipples(N, position, flow, material.normalScale, camera.time, across, along, roughness);

        // Foam is a froth of bubbles: it scatters light every way, so it is white, rough and opaque
        float foamAmount = v0.padding.x * barycentrics.x + v1.padding.x * barycentrics.y + v2.padding.x * barycentrics.z;
        float coverage = WaterFoamCoverage(foamAmount, position, wind, camera.time, footprint);
        if (fine)
            coverage = max(coverage, WaterFlowStreaks(position, flow, camera.time, footprint));
        baseColor = lerp(baseColor, float3(0.92f, 0.93f, 0.94f), coverage);
        roughness = lerp(roughness, 0.85f, coverage);
        transmission *= 1.0f - coverage;
    }

    // --- Wet (rain): water in the pores darkens a surface, a film of it on top makes it glossy. Tops get wettest,
    // walls some, undersides little. Not water itself, glass or particles.
    if (camera.wetness > 0.0f && material.layerMaterial != WATER_MATERIAL && material.layerMaterial != PARTICLE_MATERIAL && transmission < 0.5f)
    {
        float exposure = saturate(N.y * 0.75f + 0.35f);
        float wet = camera.wetness * exposure;
        baseColor *= lerp(1.0f, 0.55f, wet);
        roughness = lerp(roughness, 0.06f, wet * 0.85f);
    }

    // --- Specular anti-aliasing (Kaplanyan et al. 2016, with the ray cone in place of screen derivatives) ---
    // Where the surface bends more within what one pixel covers than its roughness spreads light, the pixel would
    // show whichever tiny facet a sample hits: a finely detailed mirror sparkles with single bright pixels (the sky
    // at a grazing angle, where Fresnel turns every metal white). The bend over the footprint is added as roughness,
    // so the pixel shows the facets' average. How fast the normal turns: the vertex normals' difference along the
    // triangle's edges. Flat and gently curved surfaces (and those seen up close) keep their own roughness.
    if (material.layerMaterial != WATER_MATERIAL)
    {
        float3 n0 = normalize(v0.normal.xyz + 1e-12f), n1 = normalize(v1.normal.xyz + 1e-12f), n2 = normalize(v2.normal.xyz + 1e-12f);
        float3 worldEdge3 = worldEdge2 - worldEdge1;
        float curvature = max(max(length(n1 - n0) * rsqrt(max(dot(worldEdge1, worldEdge1), 1e-16f)),
                                  length(n2 - n0) * rsqrt(max(dot(worldEdge2, worldEdge2), 1e-16f))),
                              length(n2 - n1) * rsqrt(max(dot(worldEdge3, worldEdge3), 1e-16f)));
        // The footprint is longer along the view on a slanted surface
        float slant = max(abs(dot(geometricNormal, rayDirection)), 0.1f);
        float bend = curvature * coneWidth * rsqrt(slant);
        float alpha = roughness * roughness;
        float filtered = alpha * alpha + min(SPECULAR_AA_VARIANCE * bend * bend, SPECULAR_AA_MAX);
        roughness = sqrt(sqrt(filtered));
    }

    payload.hitT = hitT;
    payload.geometricNormal = geometricNormal;
    payload.shadingNormal = N;
    payload.baseColor = baseColor;
    payload.metallic = metallic;
    payload.roughness = roughness;
    payload.transmission = transmission;
    payload.ior = material.ior;
    payload.absorption = float3(material.absorptionR, material.absorptionG, material.absorptionB);
    payload.specularWeight = material.specularWeight;
    payload.emission = emission;
    // Emissive triangles are lights each, in order from the submesh's first (pad2 - 1). The index is that of the
    // mesh's first object; raygen adds the offset of this instance's object.
    payload.lightIndex = submesh.pad2 > 0 ? int(submesh.pad2 - 1 + primitive) : material.lightIndex;
    if (material.layerMaterial == WATER_MATERIAL)
        payload.lightIndex = WATER_LIGHT_INDEX; // No light; tells raygen it is water
    payload.instanceIndex = instanceIndex;
    payload.occlusion = occlusion;

    // Skinned surfaces move by themselves: how far this point moved since the previous frame
    payload.skinnedMotion = float3(0.0f);
    if (submesh.previousPositions > 0)
    {
        uint3 previous = (submesh.previousPositions - 1) + (vertexIndices - submesh.vertexOffset);
        float3 previousPosition = gPreviousSkinnedPositions[previous.x].xyz * barycentrics.x
                                + gPreviousSkinnedPositions[previous.y].xyz * barycentrics.y
                                + gPreviousSkinnedPositions[previous.z].xyz * barycentrics.z;
        float3 currentPosition = v0.position.xyz * barycentrics.x + v1.position.xyz * barycentrics.y + v2.position.xyz * barycentrics.z;
        payload.skinnedMotion = mul(objectToWorld, previousPosition - currentPosition);
    }
}

#endif
