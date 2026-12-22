#version 450 core

/**
 * @file river.frag
 * @brief Flowing river water.
 *
 * Same surface model as water.frag (water_common.glsl): where a
 * river runs into a lake both are shaded alike (the same ripples from the same current, the same
 * mirror) and cross-fade without a seam. River-specific parts (the current, the surface's shape
 * and the foam come from the water simulation around the camera, water_sim.glsl, where it reaches):
 *  - the current's own field beyond the simulation: fastest mid-stream, slow at the banks, faster
 *    down steep stretches, turned aside around rocks and logs (gradient of the foam map's obstacle
 *    proximity), sheltered behind them, with divergence-free eddies strongest in the wakes,
 *  - the surface's shape from river.tes (standing waves, boils, the simulated waves): it tilts the
 *    ripples and breaks white on steep crests; white water down rapids,
 *  - the planar reflection rendered for the lake where the river runs at the lake's height (the
 *    same mirror as the lake on both sides of the mouth), screen-space reflection elsewhere.
 */

in vec4 vertex_color;
in vec2 TexCoord;
in vec3 Normal;
in vec3 FragPos;
in vec3 TangentWorld;
in vec3 BitangentWorld;   // River flow direction (RiverNode stores it as the bitangent)
in vec3 NormalWorld;
in vec3 LocalPos;
in float vIsSelected;
in float vFadeFactor;
in vec4 clipSpaceCoords;
in float vObjectScale;
in vec2 WaveSlope;       // Slope of the surface's shape (river.tes: standing waves, boils, piling at rocks)
in vec2 RiverCoord;      // Raw mesh UV: x = across the river (0 = left bank, 1 = right bank),
                         // y = -1 - opacity at a lake mouth (RiverNode; y >= 0 on other meshes)

out vec4 colour;

#include "water_common.glsl"

// Proximity field around obstacles crossing the surface (WaterFoamMap, 1 at their outline):
// xy = gradient (towards the nearest obstacle), z = proximity
vec3 ObstacleField(vec3 p)
{
    if (waterFoamSize <= 0.0) return vec3(0.0);
    vec2 uv = (p.xz - waterFoamOrigin) / waterFoamSize;
    if (any(lessThan(uv, vec2(0.01))) || any(greaterThan(uv, vec2(0.99)))) return vec3(0.0);
    vec2 e = vec2(1.5 / float(textureSize(waterFoamProximity, 0).x), 0.0);
    float dx = texture(waterFoamProximity, uv + e.xy).r - texture(waterFoamProximity, uv - e.xy).r;
    float dz = texture(waterFoamProximity, uv + e.yx).r - texture(waterFoamProximity, uv - e.yx).r;
    return vec3(dx, dz, texture(waterFoamProximity, uv).r);
}

// Surface velocity (m/s): along the channel, fastest mid-stream (no slip at the banks) and on
// steep stretches. Around an obstacle the part of the current running into it turns aside and
// the flanks speed up; behind it the current is sheltered and full of eddies: divergence-free
// swirls (the curl of a drifting noise potential) that also wander through the open current.
vec2 RiverVelocity(vec2 dir, float across, float steepness, vec3 obstacle, float wake, float baseSpeed)
{
    float profile = 1.0 - pow(min(abs(across * 2.0 - 1.0), 1.0), 3.0); // (past 0..1: under a bank)
    float speed = baseSpeed * mix(0.2, 1.0, profile) * (1.0 + steepness * 8.0);
    vec2 v = dir * speed;
    float g = length(obstacle.xy);
    if (obstacle.z > 0.001 && g > 1e-5) {
        vec2 n = obstacle.xy / g;
        float into = dot(v, n);
        vec2 side = vec2(-n.y, n.x);
        side *= sign(dot(side, v) + 1e-5);
        if (into > 0.0) v += (side * 0.8 - n) * into * obstacle.z; // Turned aside, around the obstacle
        else v *= 1.0 - 0.5 * obstacle.z;                          // Sheltered behind it
    }
    vec3 potential = NoiseD(surfacePos.xz * 0.16 + vec2(time * 0.07, -time * 0.05));
    v += vec2(potential.y, -potential.x) * speed * (0.18 + 0.6 * wake);
    return v;
}

void main()
{
    BeginWater();
    if (vFadeFactor > 0.001) {
        float bayer[16] = float[16](0.0, 0.5, 0.125, 0.625, 0.75, 0.25, 0.875, 0.375, 0.1875, 0.6875, 0.0625, 0.5625, 0.9375, 0.4375, 0.8125, 0.3125);
        if (vFadeFactor > DitherThreshold(bayer[int(mod(gl_FragCoord.y, 4.0)) * 4 + int(mod(gl_FragCoord.x, 4.0))])) discard;
    }

    float dist = length(eyePosition - surfacePos);
    float speedScale = material_waveSpeed > 0.0 ? material_waveSpeed : 1.0;
    float scale = material_waveScale > 0.0 ? material_waveScale : 1.0;
    float strength = (material_normalStrength > 0.0 ? material_normalStrength : 0.45) / 0.45;

    // --- Flow field ---
    // Slope of the water surface (RiverNode stores the real surface normal per vertex)
    float steepness = clamp(1.0 - normalize(NormalWorld).y, 0.0, 1.0);
    vec2 dir = BitangentWorld.xz;
    dir = dot(dir, dir) > 1e-6 ? normalize(dir) : vec2(0.0, 1.0);
    vec3 obstacle = ObstacleField(surfacePos);
    float wake = SampleFoamMap(surfacePos); // The foam map's wakes trail behind obstacles
    vec2 velocity = RiverVelocity(dir, RiverCoord.x, steepness, obstacle, wake, 1.4 * speedScale);
    // Within the simulation's window the simulated current (it parts around rocks, eddies behind
    // them, spreads into a lake at the mouth), blended to the analytic one toward its edge
    velocity = CurrentAt(surfacePos.xz, velocity);
    float speed = length(velocity);
    // Lake mouth: the river fades out over the lake reaching up its channel (RiverNode); both are
    // shaded alike (the same ripples from the same current, the same mirror), so they blend
    float mouthFade = RiverCoord.y <= -0.5 ? clamp(-RiverCoord.y - 1.0, 0.0, 1.0) : 1.0;

    // --- Ripples carried by that current (steeper where it runs faster, down rapids, in wind) ---
    Ripples r = FlowingRipples(surfacePos.xz, velocity, dir, scale, RippleGain(surfacePos.xz, speed, strength * (1.0 + steepness * 2.0)));
    vec3 viewDir = normalize(eyePosition - surfacePos);
    float graze = FlattenAtGrazing(r, viewDir);
    // The ripples ride on the surface's shape (river.tes): tilted by its slope
    vec3 N = normalize(r.normal + vec3(-WaveSlope.x, 0.0, -WaveSlope.y) * graze);

    vec3 reflection = WaterReflection(N, viewDir, r.roughness, dist);

    // Churned water froths: rapids, and standing waves breaking white on their steep crests.
    // Rivers get only weak shoreline wave fronts (no breakers), the lake's at the mouth
    float rapids = smoothstep(0.08, 0.3, steepness) * 0.8; // Real rapids, not every gentle slope
    float crest = smoothstep(0.35, 0.7, length(WaveSlope)) * smoothstep(1.5, 3.0, speed);
    WaterSample ws = ShadeWater(N, r.roughness, reflection, max(rapids, crest * 0.65), velocity + WindDrift(velocity), mix(1.0, 0.35, mouthFade));

    vec3 finalColor = ws.color;
    float selected = max(selectionTint, vIsSelected > 0.5 ? 1.0 : 0.0);
    finalColor += vec3(0.5, 0.4, 0.0) * selected;
    // Over open lake water no bank hides the strip's sides: there they fade out too, or the edge of
    // the faint river would draw a line across the lake
    float sides = smoothstep(0.0, 0.4, min(RiverCoord.x, 1.0 - RiverCoord.x));
    float opacity = smoothstep(0.0, 1.0, mouthFade) * mix(sides, 1.0, smoothstep(0.75, 1.0, mouthFade));
    colour = vec4(finalColor, ws.alpha * opacity);
}
