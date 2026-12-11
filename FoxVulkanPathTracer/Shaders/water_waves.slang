// The wind's ripples on water: waves finer than the simulation's cells (Scene/WaterSimulation.h simulates the
// rest), added to the shading normal where a ray hits water.
//
// A sum of waves whose lengths run from capillary ripples (1.5 cm) to short gravity waves (60 cm), spread
// around the wind's direction (short ones more widely). Each travels at its own speed, from the dispersion
// relation of waves on deep water with surface tension:
//
//     omega^2 = g k + (sigma / rho) k^3
//
// Short ripples rise in the lightest wind; longer waves need more. Waves shorter than a few pixels at the hit's
// distance are left out (they would only flicker) and their slopes added to the roughness instead, so distant
// water keeps the same broad sheen (as LEAN mapping does for normal maps).

#ifndef WATER_WAVES_SLANG
#define WATER_WAVES_SLANG

static const int WATER_MATERIAL = -2; // Material.layerMaterial of water

// --- Noise (gusts, foam) ---
float WaterFoamHash(float2 p)
{
    p = frac(p * float2(0.1031f, 0.1030f));
    p += dot(p, p.yx + 33.33f);
    return frac((p.x + p.y) * p.x);
}

float WaterFoamNoise(float2 p)
{
    float2 i = floor(p);
    float2 f = frac(p);
    float2 w = f * f * (3.0f - 2.0f * f);
    float a = WaterFoamHash(i);
    float b = WaterFoamHash(i + float2(1.0f, 0.0f));
    float c = WaterFoamHash(i + float2(0.0f, 1.0f));
    float d = WaterFoamHash(i + float2(1.0f, 1.0f));
    return lerp(lerp(a, b, w.x), lerp(c, d, w.x), w.y);
}

// --- Gusts (cat's paws): patches of ruffled water between calmer ones, tens of metres down to a few, running over
// the water with the wind. They are what shows the wind from afar, where the ripples themselves are too fine to see.
// Returns how much of the ripples are there: 0.3 (a lull) .. 1.6. Scene/WaterSimulation.cpp computes the same.
float WaterGust(float2 p, float2 wind, float time)
{
    float speed = length(wind);
    if (speed < 0.05f)
        return 1.0f;
    float2 q = p - wind * (max(speed, 1.5f) / speed * 0.8f * time);
    float n = 0.6f * WaterFoamNoise(q * 0.11f) + 0.4f * WaterFoamNoise(q * 0.31f + 40.0f);
    return lerp(0.3f, 1.6f, smoothstep(0.28f, 0.72f, n));
}

// --- Waves: those long enough for the simulation's mesh (a metre and more), which the shallow water equations do not
// make themselves (they have no wind waves: every length travels at one speed). Added to the mesh, so they have
// height, silhouettes and motion vectors; Scene/WaterSimulation.cpp computes the same for what floats.
//
// A sum of waves around the wind's direction, their lengths from `shortest` (what the mesh can show) to `longest`,
// each at its own speed (omega^2 = g k). A current carries them (a flow map: two phases, each fading out before the
// differing speeds along the water stretch it). Returns the height (metres); slope: its gradient along x and z.
static const int WATER_SWELLS = 12;
static const float WATER_FLOW_PERIOD = 1.6f;

float WaterSwell(float2 position, float2 flow, float2 wind, float strength, float shortest, float longest, float time, out float2 slope)
{
    slope = float2(0.0f, 0.0f);
    float speed = length(wind);
    if (strength <= 0.0f || speed < 0.05f)
        return 0.0f;
    float2 direction = wind / speed;
    // The water's mean slope grows with the wind (Cox and Munk), up to where waves break
    float steepness = strength * min(0.13f + 0.014f * speed, 0.28f) / sqrt(float(WATER_SWELLS));
    float height = 0.0f;
    bool flows = dot(flow, flow) > 0.0025f;
    for (int phase = 0; phase < (flows ? 2 : 1); phase++)
    {
        float cycle = frac(time / WATER_FLOW_PERIOD + 0.5f * phase);
        float weight = flows ? 1.0f - abs(2.0f * cycle - 1.0f) : 1.0f;
        float2 p = flows ? position - flow * ((cycle - 0.5f) * WATER_FLOW_PERIOD) : position;
        for (int w = 0; w < WATER_SWELLS; w++)
        {
            float t = (w + 0.5f) / WATER_SWELLS;
            float k = 2.0f * 3.14159265f / (shortest * pow(longest / shortest, t));
            float omega = sqrt(9.81f * k);
            float spread = frac(w * 0.61803399f + 0.37f) - 0.5f;
            float offset = frac(w * 0.75487767f + 0.21f) * 6.2831853f;
            float angle = spread * lerp(2.8f, 1.5f, t);
            float2 d = float2(direction.x * cos(angle) - direction.y * sin(angle), direction.x * sin(angle) + direction.y * cos(angle));
            float a = k * dot(d, p) - omega * time + offset;
            height += weight * steepness / k * cos(a);
            slope -= weight * steepness * sin(a) * d;
        }
    }
    float gust = 0.55f + 0.45f * WaterGust(position, wind, time);
    slope *= gust;
    return height * gust;
}

// The share of the too fine waves' slopes that goes to the roughness: all of it would be exact, and noisy: this keeps
// what the water reflects, and the waves in it, clear
static const float HIDDEN_SLOPE_SHARE = 0.35f;

// How much of a wave shows where a pixel covers `across` and `along` (metres on the surface, two vectors): all of it
// where it spans several pixels, none where it is finer than one. The renderer's jittered samples, gathered over
// frames, show waves of a pixel or two.
float WaterWaveShown(float wavelength, float2 d, float2 across, float2 along)
{
    float covered = length(float2(dot(d, across), dot(d, along)));
    return saturate(wavelength / (2.5f * max(covered, 1e-5f)) - 0.5f);
}

// N: the surface's normal; position: world; wind: m/s along x and z; strength: 0..2; across, along: what a pixel
// covers of the surface (along x and z, metres). roughness: increased by the waves too fine to show.
float3 WaterRipples(float3 N, float3 position, float2 wind, float strength, float time, float2 across, float2 along, inout float roughness)
{
    float speed = length(wind);
    if (speed < 0.05f || strength <= 0.0f)
        return N;
    float2 direction = wind / speed;
    strength *= WaterGust(position.xz, wind, time);

    const int WAVES = 24;
    const float SHORTEST = 0.015f, LONGEST = 1.0f;
    float2 gradient = float2(0.0f, 0.0f);
    float hiddenSlopeVariance = 0.0f;

    for (int w = 0; w < WAVES; w++)
    {
        float t = (w + 0.5f) / WAVES;
        float wavelength = SHORTEST * pow(LONGEST / SHORTEST, t);
        float k = 2.0f * 3.14159265f / wavelength;
        float omega = sqrt(9.81f * k + 7.28e-5f * k * k * k);

        // Fixed per wave: its direction around the wind and its phase
        float hashA = frac(sin(w * 12.9898f + 1.0f) * 43758.5453f);
        float hashB = frac(sin(w * 78.233f + 2.0f) * 12345.6789f);
        float angle = (hashA - 0.5f) * lerp(2.4f, 1.4f, t);
        float2 d = float2(direction.x * cos(angle) - direction.y * sin(angle), direction.x * sin(angle) + direction.y * cos(angle));

        // Steepness (k * amplitude): short waves rise in a light breeze, long ones need a stronger wind
        float steepness = strength * 0.11f * saturate(speed / (0.8f + 5.0f * wavelength)) / sqrt(WAVES / 6.0f);

        // Shown where a wave spans several pixels; the rest goes to the roughness
        float shown = WaterWaveShown(wavelength, d, across, along);
        float phase = k * dot(d, position.xz) - omega * time + hashB * 6.2831853f;
        // Height a cos(phase): its slope is -k a sin(phase) along d
        gradient += -steepness * sin(phase) * d * shown;
        hiddenSlopeVariance += 0.5f * steepness * steepness * (1.0f - shown * shown);
    }

    // Slope variance as GGX roughness (alpha^2 grows by twice the variance)
    float alpha = roughness * roughness;
    roughness = sqrt(sqrt(alpha * alpha + 2.0f * HIDDEN_SLOPE_SHARE * hiddenSlopeVariance));

    // The surface y = h(x, z) leans by its gradient
    return normalize(N + float3(-gradient.x, 0.0f, -gradient.y));
}

// --- A current's ripples (rivers): the boils and standing waves running water makes over its bed, longer than
// the wind's (20 cm to 3 m) so they show from afar, carried downstream. The pattern is moved along the flow (a flow
// map) in two phases half a cycle apart, each fading out before it would stretch too far, so it never smears.
// flow: the current at the hit (m/s, x and z), from the simulation.
float3 WaterFlowRipples(float3 N, float3 position, float2 flow, float strength, float time, float2 across, float2 along, inout float roughness)
{
    float speed = length(flow);
    if (speed < 0.03f || strength <= 0.0f)
        return N;
    float steepness = strength * 0.19f * saturate(speed / 0.8f);

    const int WAVES = 10;
    const float SHORTEST = 0.2f, LONGEST = 4.0f, PERIOD = 1.0f;
    float2 gradient = float2(0.0f, 0.0f);
    float hiddenSlopeVariance = 0.0f;
    for (int phase = 0; phase < 2; phase++)
    {
        float cycle = frac(time / PERIOD + 0.5f * phase);
        float weight = 1.0f - abs(2.0f * cycle - 1.0f); // The two phases' weights add up to one
        float2 p = position.xz - flow * ((cycle - 0.5f) * PERIOD) + float2(17.3f, 5.9f) * phase;
        for (int w = 0; w < WAVES; w++)
        {
            float t = (w + 0.5f) / WAVES;
            float wavelength = SHORTEST * pow(LONGEST / SHORTEST, t);
            float k = 2.0f * 3.14159265f / wavelength;
            float hashA = frac(sin(w * 37.719f + 4.0f) * 43758.5453f);
            float hashB = frac(sin(w * 91.113f + 7.0f) * 12345.6789f);
            // Every way. Not turned with the current: turned about the world's origin, far from it, the pattern would
            // smear wherever the current bends
            float angle = hashA * 6.2831853f;
            float2 d = float2(cos(angle), sin(angle));
            float shown = WaterWaveShown(wavelength, d, across, along);
            float s = steepness / sqrt(WAVES / 4.0f);
            gradient += -s * sin(k * dot(d, p) - 0.6f * sqrt(9.81f * k) * time + hashB * 6.2831853f) * d * shown * weight;
            hiddenSlopeVariance += 0.5f * s * s * (1.0f - shown * shown) * weight;
        }
    }
    float alpha = roughness * roughness;
    roughness = sqrt(sqrt(alpha * alpha + 2.0f * HIDDEN_SLOPE_SHARE * hiddenSlopeVariance));
    return normalize(N + float3(-gradient.x, 0.0f, -gradient.y));
}

// --- Foam: how much of the surface it covers ---
// The simulation gives an amount per vertex (0: none, 1 and more: thick). Foam is not an even film: it gathers in
// streaks and patches of bubbles with open water between, which thin out as it fades. A threshold over two octaves
// of noise drifting with the wind turns the amount into coverage: little foam is a few specks, lots is a sheet.
float WaterFoamCoverage(float amount, float3 position, float2 wind, float time, float footprint)
{
    if (amount <= 0.001f)
    {
        return 0.0f;
    }
    float2 p = position.xz - wind * (0.03f * time);
    float n = 0.65f * WaterFoamNoise(p * 2.3f) + 0.35f * WaterFoamNoise(p * 9.1f + 17.0f);
    // From afar the patches are finer than a pixel: fade to their average instead of flickering
    float detail = saturate(1.0f - footprint * 4.0f);
    n = lerp(0.5f, n, detail);
    float a = saturate(amount);
    float threshold = 1.0f - a;
    float edge = lerp(0.5f, 0.12f, detail);
    return saturate((n - threshold + 0.5f * a) / edge + 0.5f) * saturate(amount * 3.0f);
}

// --- A current's streaks: the thin lines of bubbles running water drags along, long in the flow and narrow across
// it, the more the faster it runs. Carried downstream like the flow ripples (two phases of a flow map). They show
// the current from afar, where its ripples are too fine to. Returns the share of the surface they cover.
float WaterFlowStreaks(float3 position, float2 flow, float time, float footprint)
{
    float speed = length(flow);
    float amount = saturate((speed - 0.3f) / 2.5f) * 0.42f;
    if (amount <= 0.0f)
        return 0.0f;
    // Drawn along the nearest two of 16 fixed directions, blended (turned with the current, they would smear where it
    // bends, see WaterFlowRipples)
    const float SECTOR = 6.2831853f / 16.0f;
    float heading = atan2(flow.y, flow.x) / SECTOR;
    float sector = floor(heading);
    const float PERIOD = 1.2f;
    // Streaks finer than a pixel fade to their average instead of flickering
    float detail = saturate(1.0f - footprint * 2.5f);
    float covered = 0.0f;
    for (int phase = 0; phase < 2; phase++)
    {
        float cycle = frac(time / PERIOD + 0.5f * phase);
        float weight = 1.0f - abs(2.0f * cycle - 1.0f);
        float2 p = position.xz - flow * ((cycle - 0.5f) * PERIOD) + float2(31.7f, 11.3f) * phase;
        float n = 0.0f;
        for (int side = 0; side < 2; side++)
        {
            float angle = (sector + side) * SECTOR;
            float2 along = float2(cos(angle), sin(angle));
            float2 q = float2(dot(p, along) * 0.35f, dot(p, float2(-along.y, along.x)) * 3.2f);
            float share = side == 0 ? 1.0f - (heading - sector) : heading - sector;
            n += share * (0.6f * WaterFoamNoise(q) + 0.4f * WaterFoamNoise(q * float2(2.0f, 2.3f) + 9.0f));
        }
        // Bubbles, not paint: thin lines broken into specks, in some places many and in others none
        float bubbles = 0.5f * WaterFoamNoise(p * 8.0f + 3.0f) + 0.5f * WaterFoamNoise(p * 19.0f + 11.0f);
        float patches = WaterFoamNoise(p * 0.23f + 50.0f);
        float fine = saturate(1.0f - footprint * 8.0f);
        float broken = lerp(0.7f, smoothstep(0.35f, 0.75f, bubbles), fine) * lerp(0.4f, 1.4f, patches);
        n = lerp(0.5f, n, detail);
        // The noise lies mostly between 0.3 and 0.7: a few streaks in a slow current, many in a fast one
        float threshold = lerp(0.74f, 0.48f, amount / 0.42f);
        covered += weight * broken * saturate((n - threshold) / lerp(0.5f, 0.3f, detail) + 0.5f * (1.0f - detail) * amount);
    }
    // From afar they show the current, up close its ripples do: there only a hint of them
    return min(covered * 0.75f, 0.5f) * lerp(0.12f, 1.0f, smoothstep(0.01f, 0.06f, footprint));
}

#endif
