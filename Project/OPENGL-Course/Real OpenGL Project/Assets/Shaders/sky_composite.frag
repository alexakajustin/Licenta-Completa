#version 460

/**
 * @file sky_composite.frag
 * @brief The accumulated sky into its target, and on it, at full resolution and behind the clouds,
 * what is too small for the reduced march: the sun's disc, the moon and the stars.
 *
 *  - Sun: darker toward the rim (the limb, redder too), through the air in front, as big as the
 *    settings say (sunSize) and bigger near the horizon, the way one sees it. Around it the glow of
 *    the haze: the grains bend most of the light by a few degrees only, too close to the sun for the
 *    sky's look-up texture.
 *  - Moon: opposite the sun and higher, lit from the sun's side, with its dark seas.
 *  - Stars: a fixed field on the celestial sphere, few bright and many faint ones, warm and cold,
 *    twinkling near the horizon where the air is thick; the Milky Way behind them.
 * Night's lights come out as the sky darkens: they add to it and drown in the daylight by themselves.
 */

out vec4 FragColor;

in vec2 TexCoord;
in vec3 WorldDir;

#include "atmosphere_common.glsl"

uniform sampler2D skyTexture;  ///< The accumulated sky; a: what gets through the clouds
uniform int celestial;         ///< 0: only the sky (gradient sky, reflections: surfaces add the sun themselves)
uniform vec3 sunDir;           ///< Toward the sun
uniform vec3 cameraWorldPos;
uniform float starTime;        ///< Seconds (twinkling)
uniform float nightAmount;     ///< 0 by day, 1 in full night
uniform float pixelAngle;      ///< Radians across a pixel
uniform float sunSize;         ///< The disc, times the real sun's
uniform float sunGlow;         ///< Strength of the glow around it

float Hash(vec3 p)
{
    p = fract(p * vec3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return fract((p.x + p.y) * p.z);
}

float Noise(vec3 p)
{
    vec3 i = floor(p), f = p - i;
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(mix(Hash(i), Hash(i + vec3(1, 0, 0)), f.x), mix(Hash(i + vec3(0, 1, 0)), Hash(i + vec3(1, 1, 0)), f.x), f.y),
               mix(mix(Hash(i + vec3(0, 0, 1)), Hash(i + vec3(1, 0, 1)), f.x), mix(Hash(i + vec3(0, 1, 1)), Hash(i + vec3(1, 1, 1)), f.x), f.y), f.z);
}

float Fbm(vec3 p)
{
    float s = 0.0, a = 0.5;
    for (int i = 0; i < 4; i++) { s += a * Noise(p); p = p * 2.07 + 11.3; a *= 0.5; }
    return s;
}

// Stars in cells on the faces of a cube around the camera, one or none in each
vec3 Stars(vec3 dir, float cells, float chance, float strength)
{
    vec3 a = abs(dir);
    float m = max(a.x, max(a.y, a.z));
    float face = a.x == m ? (dir.x > 0.0 ? 0.0 : 1.0) : a.y == m ? (dir.y > 0.0 ? 2.0 : 3.0) : (dir.z > 0.0 ? 4.0 : 5.0);
    vec2 uv = (a.x == m ? dir.yz : a.y == m ? dir.xz : dir.xy) / m;
    vec2 g = uv * cells, c = floor(g);
    vec3 id = vec3(c + 311.0, face * 17.0 + cells);
    float h = Hash(id);
    if (h > chance) return vec3(0.0);
    vec2 at = 0.2 + 0.6 * vec2(Hash(id + 3.1), Hash(id + 7.7));
    // Distance in radians; never smaller than a pixel, so a star does not flicker as it moves
    float d = length(g - c - at) / cells * m;
    float r = max(pixelAngle * 0.75, 0.0006);
    float light = exp(-d * d / (r * r)) * min(0.0006 * 0.0006 / (r * r) * 2.5, 1.0);
    float size = pow(Hash(id + 13.3), 7.0) * 6.0 + 0.25;
    float air = 1.0 - clamp(dir.y, 0.0, 1.0);
    float twinkle = 1.0 + 0.6 * air * air * sin(starTime * (6.0 + 9.0 * Hash(id + 1.7)) + 40.0 * h);
    vec3 tint = mix(vec3(1.0, 0.78, 0.58), vec3(0.68, 0.8, 1.0), Hash(id + 5.9));
    return tint * light * size * twinkle * strength;
}

void main()
{
    vec4 sky = texture(skyTexture, TexCoord);
    if (celestial == 0) { FragColor = vec4(sky.rgb, 1.0); return; }

    vec3 dir = normalize(WorldDir);
    float r = AtmoRadius(vec3(0.0, max(cameraWorldPos.y, 1.0), 0.0));
    float horizon = -sqrt(max(1.0 - (ATMO_BOTTOM / r) * (ATMO_BOTTOM / r), 0.0));
    vec3 light = vec3(0.0);
    if (dir.y > horizon) {
        vec3 air = AtmoTransmittance(r, dir.y);

        // The sun. x: 0 at the middle of its disc, 1 at the rim, measured without the cosine's
        // poor precision near 1
        float sunR = sunAngularRadius * sunSize * mix(1.35, 1.0, smoothstep(0.0, 0.4, sunDir.y));
        float x = length(cross(dir, sunDir)) / sin(sunR);
        if (dot(dir, sunDir) > 0.0 && sunDir.y > -0.1) {
            float edge = max(pixelAngle / sunR * 0.7, 0.04);
            float disc = 1.0 - smoothstep(1.0 - edge, 1.0 + edge, x);
            float c = sqrt(max(1.0 - min(x * x, 1.0), 0.0));
            vec3 limb = vec3(1.0) - vec3(0.45, 0.58, 0.75) * (1.0 - c);
            light += sunIlluminance * air * limb * disc * 150.0;
            // The aureole, through the air toward the sun: redder than the sun itself, farther out more so
            float degrees = x * sunR * 57.2958;
            vec3 toward = AtmoTransmittance(r, max(sunDir.y, 0.0));
            light += sunIlluminance * sunGlow * (toward * 0.60 * exp(-degrees / 0.9)
                   + toward * vec3(1.0, 0.78, 0.55) * 0.085 * exp(-degrees / 3.2)
                   + toward * vec3(1.0, 0.62, 0.34) * 0.018 * exp(-degrees / 10.0));
        }

        if (nightAmount > 0.001) {
            vec3 moonDir = AtmoMoonDirection(sunDir);
            float moonR = 0.0085; // Twice its real size: as big as it feels
            float mx = length(cross(dir, moonDir)) / sin(moonR);
            float moon = 0.0;
            if (dot(dir, moonDir) > 0.0) {
                float edge = pixelAngle / moonR * 0.7;
                moon = 1.0 - smoothstep(1.0 - edge, 1.0 + edge, mx);
                if (moon > 0.0) {
                    vec3 side = normalize(cross(vec3(0.0, 1.0, 0.0), moonDir)), up = cross(moonDir, side);
                    vec2 d = vec2(dot(dir, side), dot(dir, up)) / sin(moonR);
                    vec3 n = side * d.x + up * d.y - moonDir * sqrt(max(1.0 - dot(d, d), 0.0));
                    vec3 fromSun = normalize(-moonDir * 0.8 + side * 0.55 + up * 0.2); // Gibbous
                    vec3 local = vec3(d, sqrt(max(1.0 - dot(d, d), 0.0)));
                    float seas = smoothstep(0.42, 0.62, Fbm(local * 2.3 + 4.0));
                    float ground = mix(1.0, 0.55, seas) * (0.85 + 0.3 * Fbm(local * 11.0));
                    light += vec3(1.0, 0.96, 0.88) * air * nightAmount * moon * (max(dot(n, fromSun), 0.0) * ground * 0.55 + 0.001);
                }
                // Its glow in the haze
                light += vec3(0.75, 0.85, 1.0) * nightAmount * air * (0.010 * exp(-mx * 0.42) + 0.0009 * exp(-mx * 0.07));
            }
            vec3 stars = Stars(dir, 19.0, 0.28, 0.020) + Stars(dir, 62.0, 0.16, 0.0035);
            // The Milky Way: a band of faint light with dark lanes of dust along its middle
            vec3 pole = normalize(vec3(0.55, 0.42, -0.72));
            float lat = dot(dir, pole);
            float band = exp(-lat * lat * 26.0);
            if (band > 0.02) {
                float clouds = Fbm(dir * 5.0), dust = smoothstep(0.42, 0.7, Fbm(dir * 8.0 + 20.0)) * exp(-lat * lat * 160.0);
                light += mix(vec3(0.55, 0.65, 1.0), vec3(1.0, 0.85, 0.7), exp(-lat * lat * 90.0)) * band * clouds * (1.0 - 0.8 * dust) * 0.0011 * nightAmount * air;
                stars *= 1.0 + band * 1.2;
            }
            light += stars * air * nightAmount * (1.0 - moon) * 1.25;
        }
    }
    // The sky is display-encoded: added in linear light
    vec3 sum = pow(max(sky.rgb, vec3(0.0)), vec3(2.2)) + light * sky.a;
    FragColor = vec4(AtmoEncode(sum), 1.0);
}
