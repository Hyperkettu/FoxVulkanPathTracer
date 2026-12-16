// Terrain surfaces (Scene/Terrain, MainRayTracingScene::PlaceTerrain): up to 32 ground types blended by blend
// maps, each layer's textures projected along the three axes (triplanar), so that steep slopes do not
// stretch them the way a single top-down projection would.
//
// The terrain's material: the blend maps (RGBA = weights of four layers each, over the whole terrain by the vertex
// uv) in baseColorTexture (layers 0..3), metallicRoughnessTexture (4..7), normalTexture (8..11) and emissiveTexture
// (12..15), -1 past the last; layerMaterial = the first layer material, occlusionStrength = blend softness,
// occlusionTexture = the material holding blend maps 5..8 (layers 16..31) in the same four textures, -1 for none.
// A layer material: baseColor = tint, baseColorTexture = albedo, normalTexture + normalScale, metallicRoughnessTexture
// = packed occlusion (R) / roughness (G) / metallic (B) with the roughness and metallic factors, occlusionStrength =
// the occlusion's share (0: no ao map), occlusionTexture = emissive map (-1: none) times emissive, emissiveTexture =
// height map (R), uvScale.x = texture repeats per meter, uvRotation = 1 for a DirectX normal map (green down).
// The terrain material's lightIndex: TERRAIN_GLOW_LIGHT_INDEX when its glow is also sampled as lights.

#ifndef FOX_TERRAIN_SLANG
#define FOX_TERRAIN_SLANG

#include "common.slang"

static const int TERRAIN_BLEND_MAPS = 8;
// Layers sampled at one point: the strongest there. Painting fades the others out, so a point rarely has more.
static const int TERRAIN_ACTIVE_LAYERS = 4;

struct TerrainSurface
{
    float3 baseColor;
    float3 normal;     // Terrain (object) space
    float roughness;
    float metallic;
    float occlusion;
    float3 emission;
};

// Projection weights: mostly the axis the surface faces, sharpened so the blend zone on slopes stays narrow
float3 TriplanarWeights(float3 n)
{
    float3 w = pow(abs(n), 4.0f);
    w /= (w.x + w.y + w.z);
    // Projections that barely contribute are skipped (saves their texture reads)
    w = select(w < 0.02f, 0.0f, w);
    return w / (w.x + w.y + w.z);
}

// The UV gradients of the three projections: a pixel's footprint (TextureFootprint) projected as each projection
// maps positions to UV. [0]: across, [1]: along
struct TriplanarGradients
{
    float2 x[2];
    float2 y[2];
    float2 z[2];
};

// A texture sampled with the three projections and blended
float4 SampleTriplanar(int texture, float2 uvX, float2 uvY, float2 uvZ, float3 w, float4 fallback, TriplanarGradients g)
{
    if (texture < 0)
        return fallback;
    float4 result = 0.0f;
    if (w.x > 0.0f) result += SampleTextureGrad(texture, uvX, g.x[0], g.x[1]) * w.x;
    if (w.y > 0.0f) result += SampleTextureGrad(texture, uvY, g.y[0], g.y[1]) * w.y;
    if (w.z > 0.0f) result += SampleTextureGrad(texture, uvZ, g.z[0], g.z[1]) * w.z;
    return result;
}

float3 UnpackLayerNormal(int texture, float2 uv, Material layer, float2 gradAcross, float2 gradAlong)
{
    float3 t = SampleTextureGrad(texture, uv, gradAcross, gradAlong).xyz * 2.0f - 1.0f;
    if (layer.uvRotation > 0.5f)
        t.y = -t.y; // DirectX convention
    t.xy *= layer.normalScale;
    return t;
}

struct LayerSample
{
    float3 albedo;
    float3 normal;
    float roughness;
    float metallic;
    float occlusion;
    float height;
    float3 emission;
};

LayerSample SampleLayer(Material layer, float3 position, float3 n, float3 w, TextureFootprint footprint)
{
    // Each projection is mirrored on the negative side of its axis, so the textures read the right way round
    float3 axisSign = select(n < 0.0f, -1.0f, 1.0f);
    float3 p = position * layer.uvScale.x;
    float2 uvX = float2(p.z * axisSign.x, p.y);
    float2 uvY = float2(p.x * axisSign.y, p.z);
    float2 uvZ = float2(-p.x * axisSign.z, p.y);

    // The footprint's two vectors through the same mappings
    TriplanarGradients g;
    float3 f[2] = { footprint.across * layer.uvScale.x, footprint.along * layer.uvScale.x };
    [unroll]
    for (int k = 0; k < 2; k++)
    {
        g.x[k] = float2(f[k].z * axisSign.x, f[k].y);
        g.y[k] = float2(f[k].x * axisSign.y, f[k].z);
        g.z[k] = float2(-f[k].x * axisSign.z, f[k].y);
    }

    LayerSample s;
    s.albedo = layer.baseColor.rgb * SampleTriplanar(layer.baseColorTexture, uvX, uvY, uvZ, w, float4(1.0f), g).rgb;

    float3 orm = SampleTriplanar(layer.metallicRoughnessTexture, uvX, uvY, uvZ, w, float4(1.0f, 1.0f, 0.0f, 1.0f), g).rgb;
    s.roughness = saturate(layer.roughness * orm.g);
    s.metallic = saturate(layer.metallic * orm.b);
    s.occlusion = lerp(1.0f, orm.r, saturate(layer.occlusionStrength));
    s.emission = layer.occlusionTexture >= 0
        ? layer.emissive * SampleTriplanar(layer.occlusionTexture, uvX, uvY, uvZ, w, float4(0.0f), g).rgb : float3(0.0f);
    s.height = SampleTriplanar(layer.emissiveTexture, uvX, uvY, uvZ, w, float4(0.5f), g).r;

    // Normal maps per projection, combined with the surface normal ("whiteout" blend, after Ben Golus)
    s.normal = n;
    if (layer.normalTexture >= 0)
    {
        float3 absN = abs(n);
        float3 sum = 0.0f;
        if (w.x > 0.0f)
        {
            float3 t = UnpackLayerNormal(layer.normalTexture, uvX, layer, g.x[0], g.x[1]);
            t.x *= axisSign.x;
            t = float3(t.xy + n.zy, absN.x * t.z);
            t.z *= axisSign.x;
            sum += t.zyx * w.x;
        }
        if (w.y > 0.0f)
        {
            float3 t = UnpackLayerNormal(layer.normalTexture, uvY, layer, g.y[0], g.y[1]);
            t.x *= axisSign.y;
            t = float3(t.xy + n.xz, absN.y * t.z);
            t.z *= axisSign.y;
            sum += t.xzy * w.y;
        }
        if (w.z > 0.0f)
        {
            float3 t = UnpackLayerNormal(layer.normalTexture, uvZ, layer, g.z[0], g.z[1]);
            t.x *= -axisSign.z;
            t = float3(t.xy + n.xy, absN.z * t.z);
            t.z *= axisSign.z;
            sum += t.xyz * w.z;
        }
        if (dot(sum, sum) > 1e-12f)
            s.normal = normalize(sum);
    }
    return s;
}

// position, normal: terrain space, interpolated; blendUV: the vertex uv; footprint: a pixel's, terrain space
TerrainSurface EvaluateTerrain(Material terrain, float3 position, float3 normal, float2 blendUV, TextureFootprint footprint)
{
    // The strongest layers here, from all the blend maps (kept sorted, strongest first)
    int maps[TERRAIN_BLEND_MAPS] = { terrain.baseColorTexture, terrain.metallicRoughnessTexture, terrain.normalTexture, terrain.emissiveTexture,
        -1, -1, -1, -1 };
    if (terrain.emissiveTexture >= 0 && terrain.occlusionTexture >= 0)
    {
        Material more = gAllMaterials[terrain.occlusionTexture];
        maps[4] = more.baseColorTexture;
        maps[5] = more.metallicRoughnessTexture;
        maps[6] = more.normalTexture;
        maps[7] = more.emissiveTexture;
    }
    int layers[TERRAIN_ACTIVE_LAYERS];
    float weights[TERRAIN_ACTIVE_LAYERS];
    [unroll]
    for (int k = 0; k < TERRAIN_ACTIVE_LAYERS; k++)
    {
        layers[k] = -1;
        weights[k] = 0.0f;
    }
    float sum = 0.0f;
    [unroll]
    for (int m = 0; m < TERRAIN_BLEND_MAPS; m++)
    {
        if (maps[m] < 0)
            break;
        float4 mapWeights = SampleTexture(maps[m], blendUV);
        [unroll]
        for (int c = 0; c < 4; c++)
        {
            float weight = mapWeights[c];
            sum += weight;
            if (weight <= 0.004f || weight <= weights[TERRAIN_ACTIVE_LAYERS - 1])
                continue;
            int layer = m * 4 + c;
            [unroll]
            for (int k = 0; k < TERRAIN_ACTIVE_LAYERS; k++)
            {
                if (weight > weights[k])
                {
                    float swapWeight = weights[k];
                    int swapLayer = layers[k];
                    weights[k] = weight;
                    layers[k] = layer;
                    weight = swapWeight;
                    layer = swapLayer;
                }
            }
        }
    }
    [unroll]
    for (int k = 0; k < TERRAIN_ACTIVE_LAYERS; k++)
        weights[k] /= max(sum, 1e-4f);

    float3 w = TriplanarWeights(normal);

    // Each layer present here, then blended by height: where two layers mix, the one whose height map is
    // higher at a point shows there (stones poke out of grass) instead of a uniform crossfade
    LayerSample samples[TERRAIN_ACTIVE_LAYERS];
    float levels[TERRAIN_ACTIVE_LAYERS];
    float top = -1e9f;
    [unroll]
    for (int i = 0; i < TERRAIN_ACTIVE_LAYERS; i++)
    {
        levels[i] = -1e9f;
        if (layers[i] >= 0)
        {
            samples[i] = SampleLayer(gAllMaterials[terrain.layerMaterial + layers[i]], position, normal, w, footprint);
            levels[i] = samples[i].height + weights[i];
            top = max(top, levels[i]);
        }
        else
        {
            samples[i] = (LayerSample)0;
        }
    }

    float softness = max(terrain.occlusionStrength, 0.001f);
    TerrainSurface result = (TerrainSurface)0;
    float total = 0.0f;
    float3 blendedNormal = 0.0f;
    [unroll]
    for (int i = 0; i < TERRAIN_ACTIVE_LAYERS; i++)
    {
        float b = max(levels[i] - (top - softness), 0.0f);
        if (b <= 0.0f)
            continue;
        result.baseColor += samples[i].albedo * b;
        blendedNormal += samples[i].normal * b;
        result.roughness += samples[i].roughness * b;
        result.metallic += samples[i].metallic * b;
        result.occlusion += samples[i].occlusion * b;
        result.emission += samples[i].emission * b;
        total += b;
    }

    if (total <= 0.0f)
    {
        result.baseColor = float3(0.5f);
        result.normal = normal;
        result.roughness = 1.0f;
        result.occlusion = 1.0f;
        return result;
    }
    result.baseColor /= total;
    result.roughness /= total;
    result.metallic /= total;
    result.occlusion /= total;
    result.emission /= total;
    result.normal = dot(blendedNormal, blendedNormal) > 1e-12f ? normalize(blendedNormal) : normal;
    return result;
}

#endif
