#version 460

/**
 * @file taa_resolve.frag
 * @brief Temporal anti-aliasing resolve (Rendering/TemporalAA.h).
 *
 * The frame was drawn with a sub-pixel jitter. Each pixel finds where its surface was last frame:
 * from its motion vector when a plant moving in the wind wrote one (and that plant is still the
 * visible surface: the vector carries the view depth it was written at), otherwise from the
 * depth buffer and the camera's motion. Both use the nearest depth of the 3x3 neighbourhood, so
 * edges move with the object in front. The history is read there with a 5-tap Catmull-Rom filter
 * (no blur from re-sampling), bounded by the current neighbourhood's colour distribution
 * (variance clipping in YCoCg, Salvi 2016: anything that changed is pulled back, no ghosting)
 * and ~10% of the new frame is blended in, luminance-weighted (Karis 2014) so bright specks do not
 * flicker. Off-screen history or a cut: the current frame alone. Everything stays in HDR.
 */

out vec4 FragColor;
in vec2 TexCoord;

uniform sampler2D currentColor; ///< This frame (jittered, HDR)
uniform sampler2D currentDepth; ///< Its depth
uniform sampler2D historyColor; ///< Accumulated result of the previous frames
uniform sampler2D velocityTex;  ///< xy: motion (uv) of wind-blown plants, z: view depth (< 0: none)
uniform int useVelocity;
uniform mat4 invViewProj;       ///< This frame, without the jitter
uniform mat4 reproject;         ///< This frame's clip space into the history's frame's, both without the jitter
uniform int historyValid;
uniform int accumulateAlpha;    ///< 1: the alpha goes with the colour (the water's mirror: its distance)

vec3 RGBToYCoCg(vec3 c)
{
    return vec3(dot(c, vec3(0.25, 0.5, 0.25)), dot(c, vec3(0.5, 0.0, -0.5)), dot(c, vec3(-0.25, 0.5, -0.25)));
}

vec3 YCoCgToRGB(vec3 c)
{
    return vec3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

// Catmull-Rom through 5 bilinear taps (the corners' weights are negligible)
vec3 SampleHistory(vec2 uv)
{
    vec2 size = vec2(textureSize(historyColor, 0));
    vec2 samplePos = uv * size;
    vec2 tc1 = floor(samplePos - 0.5) + 0.5;
    vec2 f = samplePos - tc1;
    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    vec2 w3 = f * f * (-0.5 + 0.5 * f);
    vec2 w12 = w1 + w2;
    vec2 tc0 = (tc1 - 1.0) / size;
    vec2 tc3 = (tc1 + 2.0) / size;
    vec2 tc12 = (tc1 + w2 / w12) / size;
    vec3 result = texture(historyColor, vec2(tc12.x, tc0.y)).rgb * (w12.x * w0.y)
                + texture(historyColor, vec2(tc0.x, tc12.y)).rgb * (w0.x * w12.y)
                + texture(historyColor, tc12).rgb * (w12.x * w12.y)
                + texture(historyColor, vec2(tc3.x, tc12.y)).rgb * (w3.x * w12.y)
                + texture(historyColor, vec2(tc12.x, tc3.y)).rgb * (w12.x * w3.y);
    float weight = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
    return max(result / weight, vec3(0.0));
}

// Pulls a colour toward the box centre until it is inside the box (keeps its hue, unlike a clamp)
vec3 ClipToBox(vec3 color, vec3 center, vec3 extents)
{
    vec3 d = color - center;
    vec3 unit = abs(d / max(extents, vec3(1e-4)));
    float m = max(unit.x, max(unit.y, unit.z));
    return m > 1.0 ? center + d / m : color;
}

// The first or only sample of a pixel
vec4 Alone(vec3 color, float alpha)
{
    return vec4(YCoCgToRGB(color), accumulateAlpha == 1 ? alpha : 1.0);
}

void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    ivec2 maxP = textureSize(currentColor, 0) - 1;
    vec2 size = vec2(maxP + 1);

    // Current neighbourhood: colour moments and range, and the nearest depth
    vec3 m1 = vec3(0.0), m2 = vec3(0.0), lo = vec3(1e9), hi = vec3(-1e9);
    vec3 center = vec3(0.0);
    float centerA = 0.0, loA = 1e9, hiA = -1e9;
    float closest = 1.0, farthest = 0.0;
    ivec2 closestP = p;
    for (int y = -1; y <= 1; y++)
    for (int x = -1; x <= 1; x++) {
        ivec2 q = clamp(p + ivec2(x, y), ivec2(0), maxP);
        vec4 s = texelFetch(currentColor, q, 0);
        vec3 c = RGBToYCoCg(max(s.rgb, vec3(0.0)));
        if (x == 0 && y == 0) { center = c; centerA = s.a; }
        loA = min(loA, s.a);
        hiA = max(hiA, s.a);
        m1 += c;
        m2 += c * c;
        lo = min(lo, c);
        hi = max(hi, c);
        float d = texelFetch(currentDepth, q, 0).r;
        if (d < closest) { closest = d; closestP = q; }
        farthest = max(farthest, d);
    }

    if (historyValid == 0) {
        FragColor = Alone(center, centerA);
        return;
    }

    // Where this surface was in the history's frame
    vec2 uv = (vec2(p) + 0.5) / size;
    vec4 clip = vec4(uv * 2.0 - 1.0, closest * 2.0 - 1.0, 1.0);
    vec2 prevUV;
    bool onScreen = true;
    vec4 motion = useVelocity == 1 ? texelFetch(velocityTex, closestP, 0) : vec4(0.0, 0.0, -1.0, 0.0);
    float viewDepth = 1.0 / (invViewProj * clip).w;
    if (motion.z > 0.0 && abs(motion.z - viewDepth) < 0.01 * viewDepth + 0.05) {
        prevUV = uv - motion.xy; // A plant moving in the wind, still in front
    } else {
        // In one step: by way of the world's coordinates, a far point's rounding error moved the sky a
        // little every frame, and the history grew a grid along every cloud's edge
        vec4 prevClip = reproject * clip;
        onScreen = prevClip.w > 0.0;
        prevUV = prevClip.xy / max(prevClip.w, 1e-6) * 0.5 + 0.5;
    }
    if (!onScreen || any(lessThan(prevUV, vec2(0.0))) || any(greaterThan(prevUV, vec2(1.0)))) {
        FragColor = Alone(center, centerA);
        return;
    }

    vec3 history = RGBToYCoCg(SampleHistory(prevUV));

    // Variance clipping, tightened to the neighbourhood's actual range
    vec3 mean = m1 / 9.0;
    vec3 sigma = sqrt(max(m2 / 9.0 - mean * mean, vec3(0.0)));
    vec3 boxLo = max(mean - 1.25 * sigma, lo);
    vec3 boxHi = min(mean + 1.25 * sigma, hi);
    history = ClipToBox(history, (boxLo + boxHi) * 0.5, (boxHi - boxLo) * 0.5);

    // ~10% of the new frame; a little more while things move fast (less smearing)
    float moved = length((uv - prevUV) * size);
    float alpha = mix(0.1, 0.25, clamp(moved / 24.0, 0.0, 1.0));
    // A silhouette: the jitter puts either the leaf or the sky behind it into the pixel, and at 10%
    // a frame the edge trembled in the jitter's 8-frame rhythm. Standing still it takes in less
    float edge = smoothstep(0.02, 0.1, 1.0 - viewDepth * (invViewProj * vec4(clip.xy, farthest * 2.0 - 1.0, 1.0)).w);
    alpha = mix(alpha, min(alpha, 0.035), edge * (1.0 - smoothstep(0.25, 2.0, moved)));
    // The sky has its own history (sky_temporal.frag), which follows the clouds: little to add
    if (closest >= 1.0) alpha = 0.35;

    // Luminance weights: a bright outlier sample counts less (no fireflies)
    float wCurrent = alpha / (1.0 + center.x);
    float wHistory = (1.0 - alpha) / (1.0 + history.x);
    vec3 result = (center * wCurrent + history * wHistory) / (wCurrent + wHistory);
    float resultA = 1.0;
    if (accumulateAlpha == 1) {
        float historyA = clamp(texture(historyColor, prevUV).a, loA, hiA);
        resultA = (centerA * wCurrent + historyA * wHistory) / (wCurrent + wHistory);
    }
    FragColor = vec4(max(YCoCgToRGB(result), vec3(0.0)), resultA);
}
