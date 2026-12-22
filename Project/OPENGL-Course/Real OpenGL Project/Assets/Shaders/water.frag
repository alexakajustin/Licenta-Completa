#version 450 core

/**
 * @file water.frag
 * @brief Lake / still water.
 *
 * Shares its shading model with river.frag (water_common.glsl), so a river flowing into a lake has
 * the same colour, reflection and foam on both sides of the junction:
 *  - water thickness along the view ray from the scene depth, Beer-Lambert absorption per channel
 *    (red is absorbed first, so shallow water is clear, deep water turns teal/blue),
 *  - refraction of the opaque scene with depth-aware distortion,
 *  - ripples (FlowingRipples): driven by the wind (drift, chop, gusts) and by the simulated
 *    current where a river's plume spreads into the lake, over the simulated waves (rings around
 *    rocks, the swash) and the Gerstner swell of water.vert,
 *  - planar reflection (Rendering/PlanarReflection.h), the opaque scene by screen-space reflection
 *    where it has nothing, the sky cubemap beyond: blurred by the ripple roughness the further away
 *    what it mirrors is, hazed by the (shadowed) fog in between, Schlick Fresnel,
 *  - caustics on the bed of clear, shallow water,
 *  - GGX sun glint; sub-pixel ripple detail turns into roughness (no sparkle at distance),
 *  - foam: shoreline wave fronts and contact line (from the water depth), froth around objects
 *    standing in the water (WaterFoamMap), all eroding one lacy bubble pattern,
 *  - a soft shoreline (alpha from water depth).
 */

in vec4 vertex_color;
in vec2 TexCoord;
in vec3 Normal;
in vec3 FragPos;
in vec3 TangentWorld;
in vec3 BitangentWorld;
in vec3 NormalWorld;
in vec3 LocalPos;
in float vIsSelected;
in float vFadeFactor;
in vec4 clipSpaceCoords;
in float vObjectScale;
in float LakeMouthFade;   // RiverNode lakes fade out up the river channels they reach into

out vec4 colour;

#include "water_common.glsl"

void main()
{
    BeginWater();
    if (vFadeFactor > 0.001) {
        float bayer[16] = float[16](0.0, 0.5, 0.125, 0.625, 0.75, 0.25, 0.875, 0.375, 0.1875, 0.6875, 0.0625, 0.5625, 0.9375, 0.4375, 0.8125, 0.3125);
        if (vFadeFactor > DitherThreshold(bayer[int(mod(gl_FragCoord.y, 4.0)) * 4 + int(mod(gl_FragCoord.x, 4.0))])) discard;
    }

    float dist = length(eyePosition - surfacePos);
    float scale = material_waveScale > 0.0 ? material_waveScale : 1.0;
    float strength = (material_normalStrength > 0.0 ? material_normalStrength : 0.35) / 0.35;

    // The current: a river's plume spreading into the lake and slowing, eddies around rocks (the
    // simulation, around the camera); still water elsewhere. The wind drifts the ripples downwind
    // and sets their chop (glassy in a calm, cat's paws in the gusts)
    vec2 current = CurrentAt(surfacePos.xz, vec2(0.0));
    float currentSpeed = length(current);
    vec2 windDir = WindActive() ? windDirSpeed.xy : normalize(vec2(0.32, 0.19));
    Ripples r = FlowingRipples(surfacePos.xz, current, windDir, scale, RippleGain(surfacePos.xz, currentSpeed, strength));
    vec3 viewDir = normalize(eyePosition - surfacePos);
    float graze = FlattenAtGrazing(r, viewDir);
    // Under the ripples: the simulated waves (rings around rocks, the plume's chop, the swash)
    // and the swell of water.vert
    vec2 simSlope = SimulatedSlope(surfacePos.xz);
    vec3 swell = normalize(NormalWorld) - vec3(0.0, 1.0, 0.0);
    vec3 N = normalize(r.normal + (vec3(-simSlope.x, 0.0, -simSlope.y) + swell) * graze);

    vec3 reflection = WaterReflection(N, viewDir, r.roughness, dist);

    // Foam carried by the current and the wind's drift
    WaterSample ws = ShadeWater(N, r.roughness, reflection, 0.0, current + WindDrift(current), 1.0);

    vec3 finalColor = ws.color;
    float selected = max(selectionTint, vIsSelected > 0.5 ? 1.0 : 0.0);
    finalColor += vec3(0.4, 0.3, 0.0) * selected;
    // Where the lake runs up a river channel it fades out over the river: no line where they meet
    colour = vec4(finalColor, ws.alpha * smoothstep(0.0, 1.0, LakeMouthFade));
}
