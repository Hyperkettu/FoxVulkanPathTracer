// The outline around an object's silhouette (Graphics/Vulkan/OutlineRenderer.h), over the finished image: a crisp line
// along its border and a soft glow around it, fading outwards. Nothing is drawn on the object itself, or where
// something nearer hides it.

// x covered, y 1 / distance along the view direction, z index (outline_mask_frag.slang), at the display's resolution
[[vk::binding(0, 0)]] Sampler2D mask;
// The path tracer's G-buffer (w: distance along the view direction, <= 0 the sky), at the render resolution
[[vk::binding(1, 0)]] Sampler2D normalDepthBuffer;

struct OutlineConstants
{
    float4 color;  // Display encoded; a: strength
    float2 texel;  // 1 / display size
    float glow;    // Pixels the glow reaches
    float lineWidth; // Pixels
    float index;   // Of this outline in the mask
};
[[vk::push_constant]] ConstantBuffer<OutlineConstants> constants;

static const float GOLDEN_ANGLE = 2.39996323f;
static const float OCCLUSION_DISTANCE = 0.12f; // Metres nearer than the object before something hides its outline

// x: 1 where this outline's object covers the point, y: 1 / its distance there
float2 Coverage(float2 uv)
{
    const float3 m = mask.SampleLevel(uv, 0.0f).xyz;
    if (m.x <= 0.0f || abs(m.z / m.x - constants.index) > 0.5f)
        return float2(0.0f);
    return m.xy;
}

// The share of a disc around the point the object covers, its middle counting most: 1/2 at a straight border, falling
// smoothly to 0 a radius away from it. y: the sum of 1 / distance
float2 Disc(float2 uv, float radius, int samples)
{
    float2 sum = 0.0f;
    float weights = 0.0f;
    for (int i = 0; i < samples; i++)
    {
        const float r = sqrt((float(i) + 0.5f) / float(samples));
        const float angle = float(i) * GOLDEN_ANGLE;
        const float weight = exp(-1.8f * r * r);
        sum += Coverage(uv + float2(cos(angle), sin(angle)) * (r * radius) * constants.texel) * weight;
        weights += weight;
    }
    return sum / weights;
}

[shader("fragment")]
float4 main(float4 position : SV_Position, [[vk::location(0)]] float2 uv : TEXCOORD0) : SV_Target
{
    const float2 wide = Disc(uv, constants.glow, 96);
    if (wide.x <= 0.0f)
        discard;

    const float inside = Disc(uv, 1.2f, 8).x; // The mask's own border, smoothed
    const float near = Disc(uv, constants.lineWidth, 24).x;
    const float edge = smoothstep(0.02f, 0.2f, near);
    // Small or thin objects fill little of the wide disc: a narrower one keeps their glow as strong
    const float narrow = Disc(uv, constants.glow * 0.5f, 40).x;
    const float halo = saturate(max(pow(saturate(wide.x * 2.0f), 0.85f) * 0.85f, pow(saturate(narrow * 2.5f), 0.8f) * 0.9f));
    float alpha = max(edge, halo) * (1.0f - inside);

    // Hidden by what is nearer than the object: compared with the object's nearest distance around here
    uint width, height;
    normalDepthBuffer.GetDimensions(width, height);
    const int2 texel = int2(min(uv * float2(width, height), float2(width - 1, height - 1)));
    const float scene = normalDepthBuffer.Load(int3(texel, 0)).w;
    const float object = wide.x / max(wide.y, 1e-6f);
    if (scene > 0.0f)
        alpha *= saturate(1.0f - (object - OCCLUSION_DISTANCE - scene) / OCCLUSION_DISTANCE);

    // The line a little whiter than the glow, as if it were its source
    const float3 color = lerp(constants.color.rgb, float3(1.0f), 0.45f * edge);
    return float4(color, saturate(alpha * constants.color.a));
}
