// The silhouettes of outlined objects (Graphics/Vulkan/OutlineRenderer.h), first pass: their triangles as seen by the
// camera, without the path tracer's sub-pixel jitter
struct MaskConstants
{
    float4 toClip[4]; // Object space -> clip space, its rows; w: distance along the view direction
    float index;     // Which outline it belongs to
};
[[vk::push_constant]] ConstantBuffer<MaskConstants> constants;

struct VertexOutput
{
    float4 position : SV_Position;
    [[vk::location(0)]] float depth : DEPTH;
};

[shader("vertex")]
VertexOutput main([[vk::location(0)]] float3 position : POSITION)
{
    VertexOutput output;
    const float4 p = float4(position, 1.0f);
    output.position = float4(dot(constants.toClip[0], p), dot(constants.toClip[1], p), dot(constants.toClip[2], p), dot(constants.toClip[3], p));
    output.depth = output.position.w;
    return output;
}
