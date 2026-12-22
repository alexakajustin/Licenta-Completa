/**
 * @file water_surface.glsl
 * @brief Fragment stage of every water surface: rivers, lakes, planes.
 *
 * What the water is like at a point comes with the mesh (water_vertex.glsl): its current, how
 * turbulent it is, whether it is a lake. Around the camera the simulation (water_sim.glsl) knows the
 * current better: it parts around rocks and spins behind them.
 *  - quiet water: ripples carried by the current and the wind over a mirror,
 *  - white water: broken by standing waves, full of air, foam drawn out along the current that
 *    comes apart in the pool below,
 *  - everything it shares with nothing else is in water_common.glsl (light, reflections, depth).
 */

in vec3 FragPos;
in vec3 NormalWorld;
in vec4 WaterInfo;      // Metres to the river's edge (< 0 in it), turbulence, lake 0..1, channel depth
in vec2 WaterFlow;      // The current (m/s, xz)
in vec2 WaveSlope;      // Slope of the displaced shape (water_tess_eval.glsl)

out vec4 colour;

#include "water_common.glsl"

void main()
{
    BeginWater();
    // What the mesh says, at that same point: half a pixel along a wave is another slope, and the
    // mirror makes ten pixels of it (it shimmered while standing still)
    #define AT_CENTRE(v) ((v) - (dFdx(v) * frameJitter.x + dFdy(v) * frameJitter.y) * frameJitter.w)
    vec4 info = AT_CENTRE(WaterInfo);
    vec2 meshFlow = AT_CENTRE(WaterFlow), meshSlope = AT_CENTRE(WaveSlope);
    vec3 meshNormal = AT_CENTRE(NormalWorld);
    float dist = length(eyePosition - surfacePos);
    vec3 viewDir = normalize(eyePosition - surfacePos);
    float scale = material_waveScale > 0.0 ? material_waveScale : 1.0;
    float strength = (material_normalStrength > 0.0 ? material_normalStrength : 0.35) / 0.35;
    float turbulence = clamp(info.y, 0.0, 1.0), lake = clamp(info.z, 0.0, 1.0);

    // The current: slower toward the banks, wandering in slow eddies; the simulated one near the camera
    vec2 flow = meshFlow * mix(0.25, 1.0, smoothstep(0.0, 1.6, -info.x));
    vec3 eddies = NoiseD(surfacePos.xz * 0.19 + vec2(time * 0.05, -time * 0.04));
    flow += vec2(eddies.y, -eddies.x) * length(flow) * 0.25;
    flow = CurrentAt(surfacePos.xz, flow);
    float speed = length(flow);
    vec2 downwind = WindActive() ? windDirSpeed.xy : normalize(vec2(0.32, 0.19));

    // --- The surface: ripples on the waves on the water's own slope (a chute, the swell) ---
    // (A river's pools lie sheltered between their banks and mirror them; it is the chutes that are rough)
    float gain = RippleGain(surfacePos.xz, speed, strength) * mix(0.6, 1.0, lake) + 0.34 * turbulence * turbulence;
    Ripples r = FlowingRipples(surfacePos.xz, flow, downwind, scale, gain);
    r.roughness = min(r.roughness + 0.22 * turbulence, 0.55);
    float graze = FlattenAtGrazing(r, viewDir);
    vec3 up = normalize(meshNormal);
    vec2 waves = meshSlope * graze;
    vec3 N = normalize(r.normal + vec3(-waves.x, 0.0, -waves.y) + (up - vec3(0.0, 1.0, 0.0)));

    vec3 reflection = WaterReflection(N, viewDir, r.roughness, dist);

    // --- White water ---
    // Where the turbulence is high enough to beat air into it, most on the crests of its waves
    float crest = smoothstep(0.15, 0.7, length(meshSlope));
    float white = clamp(turbulence * (0.85 + 0.5 * crest) + 0.25 * crest * smoothstep(1.2, 2.5, speed), 0.0, 1.0);
    WaterSample ws = ShadeWater(N, r.roughness, reflection, white, flow, mix(0.35, 1.0, lake));

    ws.color += vec3(0.4, 0.3, 0.0) * selectionTint;
    colour = vec4(ws.color, ws.alpha);
}
