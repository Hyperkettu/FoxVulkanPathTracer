// BC7 texture compression on the GPU: each block of 4 x 4 texels becomes 128 bits (one byte a texel, a quarter of
// RGBA8), which the texture units decode by themselves. See Graphics/Vulkan/TextureCompressor.h. Compiled once per
// pass (PASS):
//
//   0 compress  per block: the best of three of the format's modes, written to a buffer the image is copied from
//   1 check     per block (FOX_TEXTURE_CHECK=1): the compressed image as the hardware decodes it against the original,
//               and against the error the compressor counted on (they differ if a block were written wrong)
//
// The modes tried:
//   6  one line of colours through the block, all four channels, 16 steps along it: smooth blocks and alpha
//   1  the block split in two by one of 64 shapes, a line of 8 steps for each part, opaque only: edges, detail
//   5  one channel on a line of its own, the other three on another, 4 steps each: channels that do not follow each
//      other (normal maps, packed occlusion / roughness / metallic, cut-outs)
//
// Each fits its line by the main axis of the texels' spread, then improves the ends by least squares.

struct Constants
{
    uint width;   // Of this mip level, in texels
    uint height;
    uint level;
    uint firstBlock; // In gBlocks
    uint srgb;    // The image is sRGB: the texels are encoded again, as the format interpolates encoded values
};
[[vk::push_constant]] ConstantBuffer<Constants> constants;

[[vk::binding(0, 0)]] Texture2D<float4> gSource;
[[vk::binding(1, 0)]] RWStructuredBuffer<uint4> gBlocks;
[[vk::binding(2, 0)]] Texture2D<float4> gCompressed;
// Per workgroup the squared error, and in the check the blocks that decode otherwise than expected, and the blocks of mode 6 and 1
[[vk::binding(3, 0)]] RWStructuredBuffer<uint4> gCheck;

static const int WEIGHTS2[4] = { 0, 21, 43, 64 };
static const int WEIGHTS3[8] = { 0, 9, 18, 27, 37, 46, 55, 64 };
static const int WEIGHTS4[16] = { 0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64 };

// The shapes that split a block in two: bit i set, texel i is in the second part
static const uint SHAPES[64] = {
    0xCCCC, 0x8888, 0xEEEE, 0xECC8, 0xC880, 0xFEEC, 0xFEC8, 0xEC80, 0xC800, 0xFFEC, 0xFE80, 0xE800, 0xFFE8, 0xFF00, 0xFFF0, 0xF000,
    0xF710, 0x008E, 0x7100, 0x08CE, 0x008C, 0x7310, 0x3100, 0x8CCE, 0x088C, 0x3110, 0x6666, 0x366C, 0x17E8, 0x0FF0, 0x718E, 0x399C,
    0xAAAA, 0xF0F0, 0x5A5A, 0x33CC, 0x3C3C, 0x55AA, 0x9696, 0xA55A, 0x73CE, 0x13C8, 0x324C, 0x3BDC, 0x6996, 0xC33C, 0x9966, 0x0660,
    0x0272, 0x04E4, 0x4E40, 0x2720, 0xC936, 0x936C, 0x39C6, 0x639C, 0x9336, 0x9CC6, 0x817E, 0xE718, 0xCCF0, 0x0FCC, 0x7744, 0xEE22 };
// The second part's texel whose step is stored a bit short
static const uint ANCHORS[64] = {
    15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 2, 8, 2, 2, 8, 8, 15, 2, 8, 2, 2, 8, 8, 2, 2,
    15, 15, 6, 8, 2, 8, 15, 15, 2, 8, 2, 2, 2, 15, 15, 6, 6, 2, 6, 8, 15, 15, 2, 2, 15, 15, 15, 15, 15, 2, 2, 15 };

static float4 texels[16]; // 0..255
static uint4 block;
static uint at;

void Put(uint value, uint bits)
{
    const uint word = at >> 5, shift = at & 31;
    block[word] |= value << shift;
    if (shift + bits > 32)
    {
        block[word + 1] |= value >> (32 - shift);
    }
    at += bits;
}

int4 Between(int4 a, int4 b, int weight)
{
    return ((64 - weight) * a + weight * b + 32) >> 6;
}

float Squared(float4 v)
{
    return dot(v, v);
}

// The mean of the texels in the part, the main axis of their spread, and the squared distance left off that line
void MainAxis(uint part, float4 channels, out float4 mean, out float4 axis, out float left)
{
    mean = 0.0f;
    float count = 0.0f;
    for (uint i = 0; i < 16; i++)
    {
        if (((part >> i) & 1) != 0)
        {
            mean += texels[i];
            count += 1.0f;
        }
    }
    mean *= channels / max(count, 1.0f);
    float4 row0 = 0.0f, row1 = 0.0f, row2 = 0.0f, row3 = 0.0f;
    for (uint j = 0; j < 16; j++)
    {
        if (((part >> j) & 1) != 0)
        {
            const float4 d = texels[j] * channels - mean;
            row0 += d * d.x;
            row1 += d * d.y;
            row2 += d * d.z;
            row3 += d * d.w;
        }
    }
    const float4 spread = float4(row0.x, row1.y, row2.z, row3.w);
    const float most = max(max(spread.x, spread.y), max(spread.z, spread.w));
    axis = most == spread.x ? row0 : most == spread.y ? row1 : most == spread.z ? row2 : row3;
    float length2 = 0.0f;
    for (uint k = 0; k < 4; k++)
    {
        length2 = dot(axis, axis);
        if (length2 < 1e-6f)
        {
            break;
        }
        axis /= sqrt(length2);
        axis = float4(dot(row0, axis), dot(row1, axis), dot(row2, axis), dot(row3, axis));
    }
    const float along = length(axis);
    axis = along > 1e-6f ? axis / along : float4(0.0f);
    left = max(dot(spread, float4(1.0f)) - along, 0.0f);
}

void LineEnds(uint part, float4 channels, out float4 a, out float4 b)
{
    float4 mean, axis;
    float left;
    MainAxis(part, channels, mean, axis, left);
    float low = 0.0f, high = 0.0f;
    for (uint i = 0; i < 16; i++)
    {
        if (((part >> i) & 1) != 0)
        {
            const float t = dot(texels[i] * channels - mean, axis);
            low = min(low, t);
            high = max(high, t);
        }
    }
    a = clamp(mean + axis * low, 0.0f, 255.0f);
    b = clamp(mean + axis * high, 0.0f, 255.0f);
}

// The ends that fit the texels best with the steps they have now (least squares). False: every texel on one step
bool FitEnds(uint part, int weights[16], inout float4 a, inout float4 b)
{
    float aa = 0.0f, ab = 0.0f, bb = 0.0f;
    float4 sumA = 0.0f, sumB = 0.0f;
    for (uint i = 0; i < 16; i++)
    {
        if (((part >> i) & 1) != 0)
        {
            const float w = weights[i] / 64.0f;
            aa += (1.0f - w) * (1.0f - w);
            ab += w * (1.0f - w);
            bb += w * w;
            sumA += (1.0f - w) * texels[i];
            sumB += w * texels[i];
        }
    }
    const float det = aa * bb - ab * ab;
    if (det < 1e-4f)
    {
        return false;
    }
    a = clamp((bb * sumA - ab * sumB) / det, 0.0f, 255.0f);
    b = clamp((aa * sumB - ab * sumA) / det, 0.0f, 255.0f);
    return true;
}

// --- Mode 6 ---

struct Mode6
{
    int4 a, b;      // 7 bits a channel
    uint pa, pb;    // Their lowest bit, one for all four channels
    uint steps[16];
    float error;
};

Mode6 TryMode6(bool opaque)
{
    Mode6 best;
    best.error = 1e30f;
    float4 ea, eb;
    LineEnds(0xFFFF, float4(1.0f), ea, eb);
    for (uint round6 = 0; round6 < 3; round6++)
    {
        for (uint p = opaque ? 3 : 0; p < 4; p++) // Opaque stays exactly opaque: only an odd alpha can be 255
        {
            Mode6 tried;
            tried.pa = p & 1;
            tried.pb = p >> 1;
            tried.a = clamp(int4(round((ea - tried.pa) * 0.5f)), 0, 127);
            tried.b = clamp(int4(round((eb - tried.pb) * 0.5f)), 0, 127);
            if (opaque)
            {
                tried.a.w = tried.b.w = 127;
            }
            const int4 a = tried.a * 2 + int(tried.pa), b = tried.b * 2 + int(tried.pb);
            float4 colours[16];
            for (uint s = 0; s < 16; s++)
            {
                colours[s] = float4(Between(a, b, WEIGHTS4[s]));
            }
            tried.error = 0.0f;
            for (uint i = 0; i < 16; i++)
            {
                float nearest = 1e30f;
                for (uint s = 0; s < 16; s++)
                {
                    const float d = Squared(colours[s] - texels[i]);
                    if (d < nearest)
                    {
                        nearest = d;
                        tried.steps[i] = s;
                    }
                }
                tried.error += nearest;
            }
            if (tried.error < best.error)
            {
                best = tried;
            }
        }
        int weights[16];
        for (uint i = 0; i < 16; i++)
        {
            weights[i] = WEIGHTS4[best.steps[i]];
        }
        if (best.error == 0.0f || !FitEnds(0xFFFF, weights, ea, eb))
        {
            break;
        }
    }
    return best;
}

void Write(Mode6 m)
{
    if (m.steps[0] >= 8) // The first texel's step is stored without its top bit
    {
        const int4 a = m.a;
        m.a = m.b;
        m.b = a;
        const uint p = m.pa;
        m.pa = m.pb;
        m.pb = p;
        for (uint i = 0; i < 16; i++)
        {
            m.steps[i] = 15 - m.steps[i];
        }
    }
    Put(1 << 6, 7);
    for (uint c = 0; c < 4; c++)
    {
        Put(uint(m.a[c]), 7);
        Put(uint(m.b[c]), 7);
    }
    Put(m.pa, 1);
    Put(m.pb, 1);
    for (uint i = 0; i < 16; i++)
    {
        Put(m.steps[i], i == 0 ? 3 : 4);
    }
}

// --- Mode 1 ---

struct Part1
{
    int4 a, b;  // 6 bits a channel (red, green, blue)
    uint p;     // The next bit down, shared by both ends
    float error;
};

struct Mode1
{
    uint shape;
    Part1 parts[2];
    uint steps[16];
    float error;
};

int4 Expand1(int4 six, uint p)
{
    const int4 seven = six * 2 + int(p);
    int4 eight = (seven << 1) | (seven >> 6);
    eight.w = 255;
    return eight;
}

Part1 TryPart1(uint part, inout uint steps[16])
{
    Part1 best;
    best.error = 1e30f;
    const float4 rgb = float4(1.0f, 1.0f, 1.0f, 0.0f);
    float4 ea, eb;
    LineEnds(part, rgb, ea, eb);
    for (uint round1 = 0; round1 < 3; round1++)
    {
        for (uint p = 0; p < 2; p++)
        {
            Part1 tried;
            tried.p = p;
            tried.a = clamp(int4(round((ea * (127.0f / 255.0f) - p) * 0.5f)), 0, 63);
            tried.b = clamp(int4(round((eb * (127.0f / 255.0f) - p) * 0.5f)), 0, 63);
            const int4 a = Expand1(tried.a, p), b = Expand1(tried.b, p);
            float4 colours[8];
            for (uint s = 0; s < 8; s++)
            {
                colours[s] = float4(Between(a, b, WEIGHTS3[s]));
            }
            uint found[16];
            tried.error = 0.0f;
            for (uint i = 0; i < 16; i++)
            {
                found[i] = 0;
                if (((part >> i) & 1) != 0)
                {
                    float nearest = 1e30f;
                    for (uint s = 0; s < 8; s++)
                    {
                        const float d = Squared(colours[s] - texels[i]);
                        if (d < nearest)
                        {
                            nearest = d;
                            found[i] = s;
                        }
                    }
                    tried.error += nearest;
                }
            }
            if (tried.error < best.error)
            {
                best = tried;
                for (uint i = 0; i < 16; i++)
                {
                    if (((part >> i) & 1) != 0)
                    {
                        steps[i] = found[i];
                    }
                }
            }
        }
        int weights[16];
        for (uint i = 0; i < 16; i++)
        {
            weights[i] = WEIGHTS3[steps[i]];
        }
        if (best.error == 0.0f || !FitEnds(part, weights, ea, eb))
        {
            break;
        }
    }
    return best;
}

Mode1 TryMode1()
{
    // The shapes that leave the least off the two lines are tried in full
    const uint TRIED = 4;
    float leftOver[4] = { 1e30f, 1e30f, 1e30f, 1e30f };
    uint shapes[4] = { 0, 0, 0, 0 };
    const float4 rgb = float4(1.0f, 1.0f, 1.0f, 0.0f);
    for (uint shape = 0; shape < 64; shape++)
    {
        float4 mean, axis;
        float left0, left1;
        MainAxis(SHAPES[shape], rgb, mean, axis, left1);
        MainAxis(~SHAPES[shape] & 0xFFFF, rgb, mean, axis, left0);
        float left = left0 + left1;
        uint candidate = shape;
        for (uint t = 0; t < TRIED; t++) // Kept sorted
        {
            if (left < leftOver[t])
            {
                const float l = leftOver[t];
                const uint s = shapes[t];
                leftOver[t] = left;
                shapes[t] = candidate;
                left = l;
                candidate = s;
            }
        }
    }
    Mode1 best;
    best.error = 1e30f;
    for (uint t = 0; t < TRIED; t++)
    {
        Mode1 tried;
        tried.shape = shapes[t];
        for (uint i = 0; i < 16; i++)
        {
            tried.steps[i] = 0;
        }
        tried.parts[0] = TryPart1(~SHAPES[tried.shape] & 0xFFFF, tried.steps);
        tried.parts[1] = TryPart1(SHAPES[tried.shape], tried.steps);
        tried.error = tried.parts[0].error + tried.parts[1].error;
        if (tried.error < best.error)
        {
            best = tried;
        }
    }
    return best;
}

void Write(Mode1 m)
{
    const uint second = SHAPES[m.shape];
    const uint anchor = ANCHORS[m.shape];
    for (uint part = 0; part < 2; part++)
    {
        if (m.steps[part == 0 ? 0 : anchor] >= 4)
        {
            const int4 a = m.parts[part].a;
            m.parts[part].a = m.parts[part].b;
            m.parts[part].b = a;
            for (uint i = 0; i < 16; i++)
            {
                if (((second >> i) & 1) == part)
                {
                    m.steps[i] = 7 - m.steps[i];
                }
            }
        }
    }
    Put(1 << 1, 2);
    Put(m.shape, 6);
    for (uint c = 0; c < 3; c++)
    {
        for (uint part = 0; part < 2; part++)
        {
            Put(uint(m.parts[part].a[c]), 6);
            Put(uint(m.parts[part].b[c]), 6);
        }
    }
    Put(m.parts[0].p, 1);
    Put(m.parts[1].p, 1);
    for (uint i = 0; i < 16; i++)
    {
        Put(m.steps[i], i == 0 || i == anchor ? 2 : 3);
    }
}

// --- Mode 5 ---

struct Mode5
{
    uint rotation;     // The channel on its own: 0 alpha, 1 red, 2 green, 3 blue (alpha takes its place)
    int4 a, b;         // Red, green, blue: 7 bits; alpha: 8
    uint colourSteps[16];
    uint alphaSteps[16];
    float error;
};

float4 Rotated(float4 v, uint rotation)
{
    return rotation == 1 ? v.wyzx : rotation == 2 ? v.xwzy : rotation == 3 ? v.xywz : v;
}

Mode5 TryMode5(uint rotation)
{
    float4 kept[16];
    for (uint i = 0; i < 16; i++)
    {
        kept[i] = texels[i];
        texels[i] = Rotated(texels[i], rotation);
    }

    Mode5 best;
    best.rotation = rotation;
    float bestColour = 1e30f, bestAlpha = 1e30f;
    float4 ca, cb;
    LineEnds(0xFFFF, float4(1.0f, 1.0f, 1.0f, 0.0f), ca, cb);
    float low = 255.0f, high = 0.0f;
    for (uint i = 0; i < 16; i++)
    {
        low = min(low, texels[i].w);
        high = max(high, texels[i].w);
    }
    ca.w = low;
    cb.w = high;
    for (uint round5 = 0; round5 < 3; round5++)
    {
        int4 a = clamp(int4(round(ca * (127.0f / 255.0f))), 0, 127), b = clamp(int4(round(cb * (127.0f / 255.0f))), 0, 127);
        a.w = clamp(int(round(ca.w)), 0, 255);
        b.w = clamp(int(round(cb.w)), 0, 255);
        int4 a8 = (a << 1) | (a >> 6), b8 = (b << 1) | (b >> 6);
        a8.w = a.w;
        b8.w = b.w;
        float4 colours[4];
        for (uint s = 0; s < 4; s++)
        {
            colours[s] = float4(Between(a8, b8, WEIGHTS2[s]));
        }
        uint colourSteps[16], alphaSteps[16];
        float colourError = 0.0f, alphaError = 0.0f;
        for (uint i = 0; i < 16; i++)
        {
            float nearestColour = 1e30f, nearestAlpha = 1e30f;
            for (uint s = 0; s < 4; s++)
            {
                const float4 d = colours[s] - texels[i];
                const float dc = dot(d.xyz, d.xyz), da = d.w * d.w;
                if (dc < nearestColour)
                {
                    nearestColour = dc;
                    colourSteps[i] = s;
                }
                if (da < nearestAlpha)
                {
                    nearestAlpha = da;
                    alphaSteps[i] = s;
                }
            }
            colourError += nearestColour;
            alphaError += nearestAlpha;
        }
        if (colourError < bestColour)
        {
            bestColour = colourError;
            best.a.xyz = a.xyz;
            best.b.xyz = b.xyz;
            best.colourSteps = colourSteps;
        }
        if (alphaError < bestAlpha)
        {
            bestAlpha = alphaError;
            best.a.w = a.w;
            best.b.w = b.w;
            best.alphaSteps = alphaSteps;
        }
        int weights[16];
        float4 ta = ca, tb = cb;
        for (uint i = 0; i < 16; i++)
        {
            weights[i] = WEIGHTS2[best.colourSteps[i]];
        }
        if (FitEnds(0xFFFF, weights, ta, tb))
        {
            ca.xyz = ta.xyz;
            cb.xyz = tb.xyz;
        }
        for (uint i = 0; i < 16; i++)
        {
            weights[i] = WEIGHTS2[best.alphaSteps[i]];
        }
        if (FitEnds(0xFFFF, weights, ta, tb))
        {
            ca.w = ta.w;
            cb.w = tb.w;
        }
    }
    best.error = bestColour + bestAlpha;
    for (uint i = 0; i < 16; i++)
    {
        texels[i] = kept[i];
    }
    return best;
}

void Write(Mode5 m)
{
    if (m.colourSteps[0] >= 2)
    {
        const int3 a = m.a.xyz;
        m.a.xyz = m.b.xyz;
        m.b.xyz = a;
        for (uint i = 0; i < 16; i++)
        {
            m.colourSteps[i] = 3 - m.colourSteps[i];
        }
    }
    if (m.alphaSteps[0] >= 2)
    {
        const int a = m.a.w;
        m.a.w = m.b.w;
        m.b.w = a;
        for (uint i = 0; i < 16; i++)
        {
            m.alphaSteps[i] = 3 - m.alphaSteps[i];
        }
    }
    Put(1 << 5, 6);
    Put(m.rotation, 2);
    for (uint c = 0; c < 4; c++)
    {
        Put(uint(m.a[c]), c == 3 ? 8 : 7);
        Put(uint(m.b[c]), c == 3 ? 8 : 7);
    }
    for (uint i = 0; i < 16; i++)
    {
        Put(m.colourSteps[i], i == 0 ? 1 : 2);
    }
    for (uint i = 0; i < 16; i++)
    {
        Put(m.alphaSteps[i], i == 0 ? 1 : 2);
    }
}

// --- The block ---

float4 Texel(Texture2D<float4> image, uint2 texel)
{
    float4 v = saturate(image.Load(int3(int2(texel), int(constants.level))));
    if (constants.srgb != 0)
    {
        const float3 c = v.xyz;
        v.xyz = select(c <= 0.0031308f, c * 12.92f, 1.055f * pow(max(c, 1e-6f), 1.0f / 2.4f) - 0.055f);
    }
    return round(v * 255.0f);
}

// Writes the block; returns the squared error it will have, and its mode
float Compress(out uint mode)
{
    block = 0;
    at = 0;
    bool opaque = true;
    for (uint i = 0; i < 16; i++)
    {
        opaque = opaque && texels[i].w == 255.0f;
    }

    const Mode6 six = TryMode6(opaque);
    Mode5 five = TryMode5(0);
    for (uint rotation = 1; rotation < 4; rotation++)
    {
        const Mode5 tried = TryMode5(rotation);
        if (tried.error < five.error)
        {
            five = tried;
        }
    }
    float error = min(six.error, five.error);
    if (opaque && error > 0.0f)
    {
        const Mode1 one = TryMode1();
        if (one.error < error)
        {
            mode = 1;
            Write(one);
            return one.error;
        }
    }
    if (six.error <= five.error)
    {
        mode = 6;
        Write(six);
        return six.error;
    }
    mode = 5;
    Write(five);
    return five.error;
}

[numthreads(8, 8, 1)]
[shader("compute")]
void main(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID)
{
    const uint2 blocks = (uint2(constants.width, constants.height) + 3) / 4;
    if (any(id.xy >= blocks))
    {
        return;
    }
    const uint2 last = uint2(constants.width, constants.height) - 1;
    for (uint i = 0; i < 16; i++)
    {
        texels[i] = Texel(gSource, min(id.xy * 4 + uint2(i & 3, i >> 2), last)); // Past the edge: the edge again
    }
    uint mode;
    const float expected = Compress(mode);
#if PASS == 0
    gBlocks[constants.firstBlock + id.y * blocks.x + id.x] = block;
    if (constants.level == 0) // How much is lost: too much, and the texture is left as it was
    {
        InterlockedAdd(gCheck[group.y * ((blocks.x + 7) / 8) + group.x].x, uint(min(expected, 6.0e7f)));
    }
#else
    float seen = 0.0f, inside = 0.0f;
    bool whole = true;
    for (uint i = 0; i < 16; i++)
    {
        const uint2 texel = id.xy * 4 + uint2(i & 3, i >> 2);
        if (all(texel <= last))
        {
            inside += Squared(Texel(gCompressed, texel) - texels[i]);
        }
        else
        {
            whole = false;
        }
    }
    seen = inside;
    const uint slot = constants.firstBlock + group.y * ((blocks.x + 7) / 8) + group.x;
    InterlockedAdd(gCheck[slot].x, uint(min(seen, 6.0e7f))); // 64 blocks fit
    InterlockedAdd(gCheck[slot].y, whole && abs(seen - expected) > 0.5f ? 1 : 0);
    InterlockedAdd(gCheck[slot].z, mode == 6 ? 1 : 0);
    InterlockedAdd(gCheck[slot].w, mode == 1 ? 1 : 0);
#endif
}
