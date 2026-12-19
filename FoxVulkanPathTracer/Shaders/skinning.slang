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

// Mirrors RayTracingScene::SkinVertex (64 bytes)
struct SkinVertex
{
    float4 position;  // xyz; w: a leaf's 1 + its distance along the tree (0: grows with its bones only)
    uint normal;      // Octahedral, 2 x snorm16
    uint tangent;     // Octahedral, 2 x snorm16
    uint2 joints;     // 4 x uint16
    uint2 weights;    // 4 x unorm16
    uint flags;       // Bit 0: tangent handedness negative; bit 1: no tangent (written as zero)
    uint padding0;
    float3 growth;    // A leaf's stem (offset 48: a float3 aligns to 16)
    uint padding1;
};

// Mirrors RayTracingScene::MorphDelta: one vertex's offset by one morph target (bind pose). Half floats:
// x position.xy, y position.z normal.x, z normal.yz; w the target, bit 31 set on the vertex's last.
struct MorphDelta
{
    uint4 data;
};

float2 UnpackSnorm2(uint v)
{
    int2 s = int2(int(v << 16) >> 16, int(v) >> 16);
    return max(float2(s) / 32767.0f, -1.0f);
}

float3 UnpackOctahedral(uint v)
{
    float2 p = UnpackSnorm2(v);
    float3 n = float3(p, 1.0f - abs(p.x) - abs(p.y));
    float t = saturate(-n.z);
    n.x += n.x >= 0.0f ? -t : t;
    n.y += n.y >= 0.0f ? -t : t;
    return normalize(n);
}

float2 UnpackHalf2(uint v)
{
    return float2(f16tof32(v & 0xFFFFu), f16tof32(v >> 16));
}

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
    uint firstMorphDelta;  // A vertex's first offset at firstMorphDelta + its slot, the rest after it
    uint firstMorphWeight;
    uint firstMorphSlot;   // Vertex v's slot at firstMorphSlot + v (0xFFFFFFFF: no target moves it)
    uint padding;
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

    uint4 joints = uint4(bind.joints.x & 0xFFFFu, bind.joints.x >> 16, bind.joints.y & 0xFFFFu, bind.joints.y >> 16);
    float4 weights = float4(bind.weights.x & 0xFFFFu, bind.weights.x >> 16, bind.weights.y & 0xFFFFu, bind.weights.y >> 16) / 65535.0f;
    float3x4 skin = JointTransform(joints.x) * weights.x;
    if (weights.y > 0.0f) skin += JointTransform(joints.y) * weights.y;
    if (weights.z > 0.0f) skin += JointTransform(joints.z) * weights.z;
    if (weights.w > 0.0f) skin += JointTransform(joints.w) * weights.w;

    // A growing leaf unfolds from its stem: its card scaled about it (all of it at the stem until its turn)
    float3 bindPosition = bind.position.xyz;
    if (bind.position.w > 0.0f)
    {
        float grown = saturate((constants.leafFront - (bind.position.w - 1.0f)) / constants.leafSpan);
        grown = grown * grown * (3.0f - 2.0f * grown);
        bindPosition = bind.growth.xyz + (bindPosition - bind.growth.xyz) * grown;
    }

    // Morph targets (blend shapes): the bind pose moved by each target as far as its weight, before the skinning
    const float3 restNormal = UnpackOctahedral(bind.normal);
    float3 bindNormal = restNormal;
    const uint slot = constants.morphTargets > 0 ? gMorphSlots[constants.firstMorphSlot + id.x] : 0xFFFFFFFFu;
    if (slot != 0xFFFFFFFFu)
    {
        // The targets that move this vertex, one after the other up to the one marked last
        bool moved = false;
        for (uint e = constants.firstMorphDelta + slot; ; e++)
        {
            uint4 delta = gMorphDeltas[e].data;
            float weight = gMorphWeights[constants.firstMorphWeight + (delta.w & 0x7FFFFFFFu)];
            if (weight != 0.0f)
            {
                float2 a = UnpackHalf2(delta.x);
                float2 b = UnpackHalf2(delta.y);
                float2 c = UnpackHalf2(delta.z);
                bindPosition += float3(a, b.x) * weight;
                bindNormal += float3(b.y, c) * weight;
                moved = true;
            }
            if ((delta.w & 0x80000000u) != 0u)
                break;
        }
        if (moved)
            bindNormal = dot(bindNormal, bindNormal) > 1e-24f ? normalize(bindNormal) : restNormal;
    }

    // Joints rotate, translate and (growing trees) scale uniformly, so normals transform like directions. A bone
    // not grown yet has scale 0: its vertices collapse and keep their bind normal.
    float3 position = mul(skin, float4(bindPosition, 1.0f));
    float3 skinnedNormal = mul(skin, float4(bindNormal, 0.0f));
    float3 normal = dot(skinnedNormal, skinnedNormal) > 1e-24f ? normalize(skinnedNormal) : bindNormal;
    float3 tangent = float3(0.0f, 0.0f, 0.0f);
    float handedness = 0.0f;
    if ((bind.flags & 2u) == 0u)
    {
        tangent = mul(skin, float4(UnpackOctahedral(bind.tangent), 0.0f));
        tangent = dot(tangent, tangent) > 1e-12f ? normalize(tangent) : tangent;
        handedness = (bind.flags & 1u) != 0u ? -1.0f : 1.0f;
    }

    uint index = constants.firstVertex + id.x;

    // Before overwriting: this is where the vertex was in the previous frame
    gPreviousPositions[constants.firstSkinVertex + id.x] = float4(gVertices[index].position.xyz, 1.0f);

    // Only the fields that change (the texture coordinates and the rest stay): much less memory traffic
    gVertices[index].position = float4(position, 1.0f);
    gVertices[index].normal = float4(normal, 0.0f);
    gVertices[index].tangent = float4(tangent, handedness);
    if (constants.buildInput > 0.5f)
        gBuildVertices[index].position = float4(position, 1.0f); // A refit reads positions only
}
