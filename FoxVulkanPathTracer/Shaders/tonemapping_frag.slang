// Tone mapping pass: linear HDR radiance -> display-referred LDR written to the swapchain.

struct VertexOutput
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
};

// The denoised output of the path tracer
[[vk::binding(0, 0)]] Sampler2D hdrBuffer;
// The bloom's first level (bloom.slang): the glow of bright light, at half the display's size
[[vk::binding(1, 0)]] Sampler2D bloomBuffer;
// The path tracer's G-buffer: xyz the world space shading normal of the surface seen, w its depth (<= 0: the sky).
// Read only by the normal views.
[[vk::binding(2, 0)]] Sampler2D normalDepthBuffer;

// Mirrors ToneMappingConstants in PostProcess.cpp
struct ToneMappingConstants
{
    float exposure;   // Linear scale applied before the tone curve
    float brightness; // Added to the display encoded image: -1..1, 0 leaves it
    float contrast;   // Around mid grey: 1 leaves it, 0 flat grey, 2 twice as steep
    float saturation; // 1 leaves it, 0 grey, 2 twice as colourful
    float bloom;      // How much of the image is the glow: 0 none (bloomBuffer is not read)
    float bloomScale; // 1 / the levels added up in bloomBuffer
    float zoomBlur;   // Zoom blur: how far towards its centre the image is smeared (0 off, 0.1 a dash, 0.3 a warp)
    float zoomCenterX; // Its centre: 0..1 of the screen from the top left
    float zoomCenterY;
    // What is shown (PostProcessor::View): 0 the image, 1 the surfaces' normals in world space, 2 in view space
    float view;
    // The camera's axes in world space, for the view space normals
    float rightX, rightY, rightZ;
    float upX, upY, upZ;
    float forwardX, forwardY, forwardZ;
};

[[vk::push_constant]] ToneMappingConstants constants;

// ------------------------------------------------------------------------------------------------
// AgX (Troy Sobotka), using the compact fit by Benjamin Wrensch.
// Compared to ACES it keeps hues stable and lets very bright colours roll off towards white
// instead of clipping to saturated primaries, which suits path traced skies and light sources.
// ------------------------------------------------------------------------------------------------

static const float AGX_MIN_EV = -12.47393f;
static const float AGX_MAX_EV = 4.026069f;

float3 AgXContrastCurve(float3 x)
{
    float3 x2 = x * x;
    float3 x4 = x2 * x2;

    return 15.5f * x4 * x2
         - 40.14f * x4 * x
         + 31.96f * x4
         - 6.868f * x2 * x
         + 0.4298f * x2
         + 0.1191f * x
         - 0.00232f;
}

// Linear sRGB -> AgX log encoding with the base contrast curve applied
float3 AgX(float3 color)
{
    const float3x3 inset = float3x3(
        0.842479062253094f,  0.0784335999999992f, 0.0792237451477643f,
        0.0423282422610123f, 0.878468636469772f,  0.0791661274605434f,
        0.0423756549057051f, 0.0784336f,          0.879142973793104f);

    color = mul(inset, color);
    color = clamp(log2(max(color, 1e-10f)), AGX_MIN_EV, AGX_MAX_EV);
    color = (color - AGX_MIN_EV) / (AGX_MAX_EV - AGX_MIN_EV);

    return AgXContrastCurve(color);
}

// Creative grade on the AgX encoded image: a touch more contrast and saturation than the neutral base
float3 AgXLook(float3 color)
{
    const float power = 1.25f;
    const float saturation = 1.35f;

    float luma = dot(color, float3(0.2126f, 0.7152f, 0.0722f));
    color = pow(max(color, 0.0f), power);
    return luma + saturation * (color - luma);
}

// Back to display primaries. The result is already display encoded (2.2 gamma).
float3 AgXOutput(float3 color)
{
    const float3x3 outset = float3x3(
         1.19687900512017f,   -0.0980208811401368f, -0.0990297440797205f,
        -0.0528968517574562f,  1.15190312990417f,   -0.0989611768448433f,
        -0.0529716355144438f, -0.0980434501171241f,  1.15107367264116f);

    return saturate(mul(outset, color));
}

// The user's grade (the Environment window's Image section), on the display encoded image where its sliders behave
// as in a photo editor: saturation against the luma, contrast about mid grey, then brightness
float3 Grade(float3 color)
{
    float luma = dot(color, float3(0.2126f, 0.7152f, 0.0722f));
    color = luma + constants.saturation * (color - luma);
    color = (color - 0.5f) * constants.contrast + 0.5f;
    color += constants.brightness;
    return saturate(color);
}

// Hides banding in smooth gradients (sky) after quantizing to 8 bits
float3 Dither(float3 color, float2 pixel)
{
    float noise = frac(52.9829189f * frac(dot(pixel, float2(0.06711056f, 0.00583715f)))); // Interleaved gradient noise
    return color + (noise - 0.5f) / 255.0f;
}

// The linear light at a point of the screen, the bloom mixed in
float3 SceneLight(float2 uv)
{
    float3 color = hdrBuffer.SampleLevel(uv, 0.0f).rgb;
    if (constants.bloom > 0.0f)
    {
        // Energy conserving: a share of each pixel's light is spread around it
        float3 glow = bloomBuffer.SampleLevel(uv, 0.0f).rgb * constants.bloomScale;
        color = lerp(color, glow, constants.bloom);
    }
    return color;
}

// Zoom blur: the light along the line from the pixel towards the centre, averaged in linear light (before the tone
// curve, so bright lamps streak). The smear grows with the distance from the centre: the centre stays sharp, as in a
// dash or a camera zoomed while the shutter is open. Steps start at a per pixel offset (interleaved gradient noise),
// which turns the banding of a few samples into fine grain.
static const int ZOOM_BLUR_SAMPLES = 24;
float3 ZoomBlur(float2 uv, float2 pixel)
{
    const float2 toCenter = float2(constants.zoomCenterX, constants.zoomCenterY) - uv;
    const float offset = frac(52.9829189f * frac(dot(pixel, float2(0.06711056f, 0.00583715f))));
    float3 sum = 0.0f;
    for (int i = 0; i < ZOOM_BLUR_SAMPLES; i++)
    {
        const float t = (float(i) + offset) / float(ZOOM_BLUR_SAMPLES);
        sum += SceneLight(uv + toCenter * (constants.zoomBlur * t));
    }
    return sum / float(ZOOM_BLUR_SAMPLES);
}

// The normal views: the normal of the surface seen at each pixel as a colour, x red, y green, z blue (n * 0.5 + 0.5).
// In world space +x is red, +y (up) green and +z blue; in view space right is red, up green and towards the camera
// blue, so surfaces facing the camera are blue-violet. The sky is black. Shading normals: normal maps and decals
// included, turned to face the viewer (every surface is double sided), and what a mirror or glass shows.
float4 NormalView(float2 uv)
{
    uint width, height;
    normalDepthBuffer.GetDimensions(width, height);
    const int2 texel = int2(min(uv * float2(width, height), float2(width - 1, height - 1)));
    const float4 normalDepth = normalDepthBuffer.Load(int3(texel, 0));
    if (normalDepth.w <= 0.0f)
        return float4(0.0f, 0.0f, 0.0f, 1.0f);
    float3 n = normalize(normalDepth.xyz);
    if (constants.view > 1.5f)
    {
        n = float3(dot(n, float3(constants.rightX, constants.rightY, constants.rightZ)),
                   dot(n, float3(constants.upX, constants.upY, constants.upZ)),
                  -dot(n, float3(constants.forwardX, constants.forwardY, constants.forwardZ)));
    }
    return float4(n * 0.5f + 0.5f, 1.0f);
}

[shader("fragment")]
float4 main(VertexOutput input) : SV_Target
{
    if (constants.view > 0.5f)
        return NormalView(input.uv);

    float3 color = constants.zoomBlur > 0.0f ? ZoomBlur(input.uv, input.position.xy) : SceneLight(input.uv);
    color *= constants.exposure;

    color = Grade(AgXOutput(AgXLook(AgX(color))));

    // The swapchain uses a UNORM format, so the display encoded value is written as is
    return float4(Dither(color, input.position.xy), 1.0f);
}
