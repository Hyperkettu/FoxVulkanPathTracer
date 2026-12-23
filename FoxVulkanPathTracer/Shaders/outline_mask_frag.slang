// The silhouettes of outlined objects: x 1 (covered), y 1 / the distance along the view direction, z the outline's
// index. Blended with max, so the nearest surface's distance stays.
struct MaskConstants
{
    float4 toClip[4];
    float index;
};
[[vk::push_constant]] ConstantBuffer<MaskConstants> constants;

[shader("fragment")]
float4 main(float4 position : SV_Position, [[vk::location(0)]] float depth : DEPTH) : SV_Target
{
    return float4(1.0f, 1.0f / max(depth, 1e-3f), constants.index, 1.0f);
}
