// Linear blend skinning: places the vertices of a skinned mesh from their bind pose and the joint matrices
// of this frame. Writes the scene's vertex buffers in place (the copy the closest hit shader reads, and the
// acceleration structure's input), and keeps where each vertex was in the previous frame (motion vectors).
// See SkinningPass.cpp and RayTracingScene::RecordFrameUpdate.

// Mirrors Fox::Graphics::Vulkan::Vertex (Vertex.h)
struct Vertex
{
    float4 position;
    float4 normal;
    float2 uv;
    float2 padding;
    float4 tangent;
};

// Mirrors RayTracingScene::SkinVertex
struct SkinVertex
{
    float4 position;
    float4 normal;
    float4 tangent;   // xyz + handedness
    uint4 joints;
    float4 weights;
    float4 growth;    // A leaf: xyz its stem, w 1 + its distance along the tree; w 0: grows with its bones only
};

// Mirrors RayTracingScene::MorphDelta: one vertex's offset by one morph target (bind pose)
struct MorphDelta
{
    float4 position;
    float4 normal;
};

// Mirrors RayTracingScene::JointMatrix: pose * inverse(bind), 3x4 row major
struct JointMatrix
{
    float4 rows[3];
};

struct SkinningConstants
{
    uint firstVertex;    // In the scene's vertex buffers
    uint vertexCount;
    uint firstSkinVertex; // In gBindPose and gPreviousPositions
    uint firstJoint;
    float leafFront;  // Leaves whose stem is less than this far along the tree have unfolded...
    float leafSpan;   // ...over this distance (metres)
    float buildInput; // 1: also write the acceleration structure's input (refitted meshes; not cluster traced ones)
    uint morphTargets;     // 0: no morph targets
    uint firstMorphDelta;  // Target t's offset of slot s at firstMorphDelta + t * morphVertexCount + s
    uint firstMorphWeight;
    uint firstMorphSlot;   // Vertex v's slot at firstMorphSlot + v (0xFFFFFFFF: no target moves it)
    uint morphVertexCount;
};

[[vk::binding(0, 0)]] StructuredBuffer<SkinVertex> gBindPose;
[[vk::binding(1, 0)]] StructuredBuffer<JointMatrix> gJoints;
[[vk::binding(2, 0)]] RWStructuredBuffer<Vertex> gVertices;        // Read by the closest hit shader
[[vk::binding(3, 0)]] RWStructuredBuffer<Vertex> gBuildVertices;   // Acceleration structure input
[[vk::binding(4, 0)]] RWStructuredBuffer<float4> gPreviousPositions;
[[vk::binding(5, 0)]] StructuredBuffer<MorphDelta> gMorphDeltas;
[[vk::binding(6, 0)]] StructuredBuffer<float> gMorphWeights;
[[vk::binding(7, 0)]] StructuredBuffer<uint> gMorphSlots;

[[vk::push_constant]] ConstantBuffer<SkinningConstants> constants;

float3x4 JointTransform(uint joint)
{
    JointMatrix m = gJoints[constants.firstJoint + joint];
    return float3x4(m.rows[0], m.rows[1], m.rows[2]);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= constants.vertexCount)
        return;

    SkinVertex bind = gBindPose[constants.firstSkinVertex + id.x];

    float3x4 skin = JointTransform(bind.joints.x) * bind.weights.x
                  + JointTransform(bind.joints.y) * bind.weights.y
                  + JointTransform(bind.joints.z) * bind.weights.z
                  + JointTransform(bind.joints.w) * bind.weights.w;

    // A growing leaf unfolds from its stem: its card scaled about it (all of it at the stem until its turn)
    float3 bindPosition = bind.position.xyz;
    if (bind.growth.w > 0.0f)
    {
        float grown = saturate((constants.leafFront - (bind.growth.w - 1.0f)) / constants.leafSpan);
        grown = grown * grown * (3.0f - 2.0f * grown);
        bindPosition = bind.growth.xyz + (bindPosition - bind.growth.xyz) * grown;
    }

    // Morph targets (blend shapes): the bind pose moved by each target as far as its weight, before the skinning
    float3 bindNormal = bind.normal.xyz;
    const uint slot = constants.morphTargets > 0 ? gMorphSlots[constants.firstMorphSlot + id.x] : 0xFFFFFFFFu;
    for (uint t = 0; t < constants.morphTargets && slot != 0xFFFFFFFFu; t++)
    {
        float weight = gMorphWeights[constants.firstMorphWeight + t];
        if (weight != 0.0f)
        {
            MorphDelta delta = gMorphDeltas[constants.firstMorphDelta + t * constants.morphVertexCount + slot];
            bindPosition += delta.position.xyz * weight;
            bindNormal += delta.normal.xyz * weight;
        }
    }
    if (slot != 0xFFFFFFFFu)
        bindNormal = dot(bindNormal, bindNormal) > 1e-24f ? normalize(bindNormal) : bind.normal.xyz;

    // Joints rotate, translate and (growing trees) scale uniformly, so normals transform like directions. A bone
    // not grown yet has scale 0: its vertices collapse and keep their bind normal.
    float3 position = mul(skin, float4(bindPosition, 1.0f));
    float3 skinnedNormal = mul(skin, float4(bindNormal, 0.0f));
    float3 normal = dot(skinnedNormal, skinnedNormal) > 1e-24f ? normalize(skinnedNormal) : bindNormal;
    float3 tangent = mul(skin, float4(bind.tangent.xyz, 0.0f));
    tangent = dot(tangent, tangent) > 1e-12f ? normalize(tangent) : tangent;

    uint index = constants.firstVertex + id.x;

    // Before overwriting: this is where the vertex was in the previous frame
    gPreviousPositions[constants.firstSkinVertex + id.x] = float4(gVertices[index].position.xyz, 1.0f);

    // Only the fields that change (the texture coordinates and the rest stay): much less memory traffic
    gVertices[index].position = float4(position, 1.0f);
    gVertices[index].normal = float4(normal, 0.0f);
    gVertices[index].tangent = float4(tangent, bind.tangent.w);
    if (constants.buildInput > 0.5f)
        gBuildVertices[index].position = float4(position, 1.0f); // A refit reads positions only
}
