#version 460

/**
 * @file cloud_shadow_map.frag
 * @brief Cloud shadow map (Rendering/CloudShadows.h): for each texel, a point on the plane
 * y = 0 in a square around the camera, how much sun gets through the clouds.
 *
 * Each point takes the opacity of the cloud column where its sun ray crosses the middle of the
 * layer, with the drawn clouds' density (cloud_common.glsl, the fine detail at its average): the
 * shadow is the cloud's footprint, moved along the sun, and drifts with it. (Marching the slanted
 * sun ray itself summed every cloud along kilometres of path at a low sun: one grey sheet.) The
 * opacity then goes through a soft threshold, so a shadow has the cloud's outline (dark core,
 * short penumbra) instead of a blurry fade.
 *
 * Two texels per fragment, 4 bits each, packed into one byte: the map lives in a uniform block
 * (cloud_shadow.glsl), and that is what fits a 180 x 180 map into its guaranteed 16 KB.
 */

out vec4 FragColor;
in vec2 TexCoord;

#include "cloud_common.glsl"

uniform vec3 sunDir;      ///< Towards the sun
uniform vec2 areaOrigin;  ///< World xz of the map's corner
uniform float areaSize;   ///< World size of the map (m)
uniform float mapSize;    ///< Texels along a side (the target is mapSize / 2 x mapSize bytes)
uniform int sunOnly;      ///< 1: a single value, how much of the sun itself is seen through the clouds
uniform vec3 eye;         ///< From here

const int STEPS = 20;

// Sun transmittance at the ground point of map texel `texel`: the opacity of the cloud column
// where its sun ray crosses the middle of the layer (the cloud's footprint, moved along the sun)
float Transmittance(vec2 texel, vec3 toSun)
{
    vec2 xz = areaOrigin + (texel + 0.5) / mapSize * areaSize;
    // The columns are taken where the sun rays cross the lower half of the clouds: their thickest part
    const float MID = CLOUD_BOTTOM + 500.0;
    vec2 column = xz + toSun.xz / toSun.y * MID;
    float footprint = areaSize / mapSize;
    vec3 foot = vec3(column.x, 0.0, column.y);
    vec2 region = CloudRegion(foot);

    // The hull is a column's own: one look at the weather each, then only the billows. Up to where
    // the thickest cloud here ends
    float stepLen = (region.y + 60.0) / float(STEPS);
    float depth = 0.0;
    for (int i = 0; i < STEPS; i++) {
        float altitude = CLOUD_BOTTOM + (float(i) + 0.5) * stepLen;
        vec3 q = CloudSpace(vec3(column.x, altitude, column.y), altitude);
        depth += CloudDensityCoarse(q, CloudHull(q, altitude, region, footprint), footprint) * stepLen;
        if (depth * SIGMA > 3.0) break;
    }
    float opacity = 1.0 - exp(-depth * SIGMA);
    // The cloud's outline: thin wisps cast little, the body a full shadow, a short soft edge between
    return 1.0 - smoothstep(0.12, 0.55, opacity);
}

// The sun as the camera sees it, along the slanted ray: what its glitter on water mirrors
float SunSeen(vec3 toSun)
{
    vec3 from = vec3(eye.x, max(eye.y, 1.0), eye.z);
    float t0 = max(RaySphere(from, toSun, EARTH_RADIUS + CLOUD_BOTTOM).y, 0.0);
    float t1 = min(RaySphere(from, toSun, EARTH_RADIUS + CLOUD_TOP).y, t0 + 45000.0);
    if (t1 <= t0) return 1.0;
    const int N = 96;
    float stepLen = (t1 - t0) / float(N), depth = 0.0, footprint = min(stepLen * 0.3, 60.0);
    for (int i = 0; i < N; i++) {
        vec3 p = from + toSun * (t0 + (float(i) + 0.5) * stepLen);
        float altitude = CloudAltitude(p);
        vec3 q = CloudSpace(p, altitude);
        depth += CloudDensityCoarse(q, CloudHull(q, altitude, CloudRegion(p), footprint), footprint) * stepLen;
        if (depth * SIGMA > 6.0) break;
    }
    return exp(-depth * SIGMA);
}

void main()
{
    CloudSetup();
    vec3 toSun = normalize(sunDir);
    if (sunOnly == 1) { FragColor = vec4(SunSeen(toSun)); return; }
    if (toSun.y < 0.01) { FragColor = vec4(1.0); return; }

    ivec2 byteCoord = ivec2(gl_FragCoord.xy);
    float a = Transmittance(vec2(byteCoord.x * 2, byteCoord.y), toSun);
    float b = Transmittance(vec2(byteCoord.x * 2 + 1, byteCoord.y), toSun);
    float packed = round(clamp(a, 0.0, 1.0) * 15.0) + 16.0 * round(clamp(b, 0.0, 1.0) * 15.0);
    FragColor = vec4(packed / 255.0, 0.0, 0.0, 1.0);
}
