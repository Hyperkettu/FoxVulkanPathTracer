// Bloom: bright light bleeding into a soft glow around it, as in a camera lens or the eye.
// A chain of images, each half the size of the one before (PostProcessor). Compiled three times:
//   PASS 0 (bloom_prefilter): the HDR image -> the first level, averaging so a lone bright pixel (path tracing
//                             noise) cannot make a big blotch
//   PASS 1 (bloom_down):      level i - 1 -> level i
//   PASS 2 (bloom_up):        level i += the level below it, blurred up (from the smallest level to the first)
// The tone mapping pass mixes the first level into the image (tonemapping_frag.slang).
// The filters are Jimenez's (Next Generation Post Processing in Call of Duty: Advanced Warfare, 2014).

#ifndef PASS
#define PASS 1
#endif

[[vk::binding(0, 0)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> gTarget; // The level written
[[vk::binding(1, 0)]] Sampler2D gSource;                                           // The level (or image) read, bilinear

float Luma(float3 color)
{
    return dot(color, float3(0.2126f, 0.7152f, 0.0722f));
}

float3 Fetch(float2 uv)
{
    float3 color = gSource.SampleLevel(uv, 0.0f).rgb;
    // Nothing negative, infinite or not a number reaches the chain: it would spread over the whole image
    return all(isfinite(color)) ? clamp(color, 0.0f, 65000.0f) : float3(0.0f);
}

#if PASS == 0
// A group of four samples, weighted down by its brightness (Karis average): fireflies barely count
float3 KarisGroup(float3 a, float3 b, float3 c, float3 d, float weight, inout float total)
{
    float3 average = (a + b + c + d) * 0.25f;
    float w = weight / (1.0f + Luma(average));
    total += w;
    return average * w;
}
#endif

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint3 dispatchId : SV_DispatchThreadID)
{
    uint2 pixel = dispatchId.xy;
    uint width, height;
    gTarget.GetDimensions(width, height);
    if (pixel.x >= width || pixel.y >= height)
        return;

    float2 uv = (float2(pixel) + 0.5f) / float2(width, height);
    float sourceWidth, sourceHeight, sourceLevels;
    gSource.GetDimensions(0, sourceWidth, sourceHeight, sourceLevels);
    float2 texel = 1.0f / float2(sourceWidth, sourceHeight);

#if PASS == 0 || PASS == 1
    // 13 bilinear samples around the pixel: 4 overlapping boxes of the source and one in the middle
    float3 a = Fetch(uv + texel * float2(-2.0f, -2.0f));
    float3 b = Fetch(uv + texel * float2( 0.0f, -2.0f));
    float3 c = Fetch(uv + texel * float2( 2.0f, -2.0f));
    float3 d = Fetch(uv + texel * float2(-2.0f,  0.0f));
    float3 e = Fetch(uv);
    float3 f = Fetch(uv + texel * float2( 2.0f,  0.0f));
    float3 g = Fetch(uv + texel * float2(-2.0f,  2.0f));
    float3 h = Fetch(uv + texel * float2( 0.0f,  2.0f));
    float3 i = Fetch(uv + texel * float2( 2.0f,  2.0f));
    float3 j = Fetch(uv + texel * float2(-1.0f, -1.0f));
    float3 k = Fetch(uv + texel * float2( 1.0f, -1.0f));
    float3 l = Fetch(uv + texel * float2(-1.0f,  1.0f));
    float3 m = Fetch(uv + texel * float2( 1.0f,  1.0f));

#if PASS == 0
    float total = 0.0f;
    float3 color = KarisGroup(j, k, l, m, 0.5f, total)
                 + KarisGroup(a, b, d, e, 0.125f, total)
                 + KarisGroup(b, c, e, f, 0.125f, total)
                 + KarisGroup(d, e, g, h, 0.125f, total)
                 + KarisGroup(e, f, h, i, 0.125f, total);
    color /= max(total, 1e-6f);
#else
    float3 color = e * 0.125f
                 + (a + c + g + i) * 0.03125f
                 + (b + d + f + h) * 0.0625f
                 + (j + k + l + m) * 0.125f;
#endif
    gTarget[pixel] = float4(color, 1.0f);
#else
    // 3x3 tent over the smaller level, added to this one
    float3 up = Fetch(uv) * 4.0f;
    up += (Fetch(uv + texel * float2(-1.0f, 0.0f)) + Fetch(uv + texel * float2(1.0f, 0.0f))
         + Fetch(uv + texel * float2(0.0f, -1.0f)) + Fetch(uv + texel * float2(0.0f, 1.0f))) * 2.0f;
    up += Fetch(uv + texel * float2(-1.0f, -1.0f)) + Fetch(uv + texel * float2(1.0f, -1.0f))
        + Fetch(uv + texel * float2(-1.0f, 1.0f)) + Fetch(uv + texel * float2(1.0f, 1.0f));
    gTarget[pixel] = float4(gTarget[pixel].rgb + up / 16.0f, 1.0f);
#endif
}
