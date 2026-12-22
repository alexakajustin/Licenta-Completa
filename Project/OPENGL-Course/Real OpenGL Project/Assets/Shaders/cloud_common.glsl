// =====================================================================
// cloud_common.glsl - the volumetric clouds' density, shared by the sky (volumetric_sky.frag)
// and the cloud shadow map (cloud_shadow_map.frag), so the shadows on the ground fall exactly
// under the clouds that are drawn. Textures and settings: Rendering/CloudVolume.h.
//
// A cloud is a body first and noise second (the "dimensional profile" of Schneider's Nubis,
// "Nubis, Evolved", 2022, here in metres). The weather map says where air rises and how much:
//  - the hull: a flat base at the height where the air's moisture condenses, a dome above it, taller
//    the bigger the cloud - from flat little puffs to towers. CloudHull gives the depth inside it in
//    metres (negative: how far outside, which lets a march leap through empty sky),
//  - the billows: Worley noise at two scales carves metres off the hull, most on the sides and top;
//    at the base the detail turns inside out, into wisps.
// Thresholding a 3D noise by the coverage instead (what this file did before) leaves shreds and
// holes at every height: no bases, no domes, no solid cores for the light to die in.
// Call CloudSetup() once before any lookup (it sets the wind offset).
// =====================================================================

uniform float time;            ///< Current animation timer.
uniform float cloudsDensity;   ///< Share of the sky covered (0.1 = few clouds, 0.9 = overcast).
uniform float cloudsSpeed;     ///< Wind speed multiplier.
uniform float cloudsSharpness; ///< Edge detail / erosion strength.
uniform float cloudsLayer;     ///< 0: cumulus, 1: stratocumulus (a thin broad layer)
uniform float cloudsHigh;      ///< High ice clouds (cirrus), 0: none
#include "wind.glsl"           // The clouds drift in the scene's wind direction (Wind.h integrates it)

uniform sampler3D cloudShapeNoise;  ///< 128^3 RGBA: Perlin-Worley + Worley fBm (cloud_noise.glsl)
uniform sampler3D cloudDetailNoise; ///< 64^3 RGB: Worley fBm (edge erosion)
uniform sampler2D cloudWeather;     ///< 512^2: r cells of rising air, g region, ba ice clouds (ranked, 0..1)

const float EARTH_RADIUS = 6360000.0;
const float CLOUD_BOTTOM = 1200.0;
const float CLOUD_TOP = 4000.0;     // The tallest tower
const float SHAPE_TILE = 3400.0;    // World size (m) of one repeat of the shape volume
const float DETAIL_TILE = 640.0;    // World size (m) of one repeat of the detail volume
const float WEATHER_TILE = 30000.0;
const float SHAPE_TEXEL = SHAPE_TILE / 128.0;
const float DETAIL_TEXEL = DETAIL_TILE / 64.0;
const float WEATHER_TEXEL = WEATHER_TILE / 512.0;
const float SIGMA = 0.04;           // Extinction per meter at density 1
const float CLOUD_SKIN = 45.0;      // Metres from the surface to full density
const float CELL_SLOPE = 1300.0;    // Metres on the ground per unit of the ranked cells

vec3 gWind;

void CloudSetup()
{
    gWind = WindActive() ? -vec3(windClouds.x, 0.0, windClouds.y)
                         : vec3(1.0, 0.0, 0.35) * time * max(cloudsSpeed, 0.0) * 100.0;
}

float Remap(float v, float lo, float hi, float newLo, float newHi)
{
    return newLo + (clamp(v, lo, hi) - lo) / max(hi - lo, 1e-5) * (newHi - newLo);
}

float CloudAltitude(vec3 p) { return length(p - vec3(0.0, -EARTH_RADIUS, 0.0)) - EARTH_RADIUS; }

// Distances (near, far) along the ray to a sphere of radius r centred on the planet; -1 = miss
vec2 RaySphere(vec3 ro, vec3 rd, float r)
{
    vec3 oc = ro - vec3(0.0, -EARTH_RADIUS, 0.0);
    float b = dot(oc, rd);
    float c = dot(oc, oc) - r * r;
    float disc = b * b - c;
    if (disc < 0.0) return vec2(-1.0);
    float s = sqrt(disc);
    return vec2(-b - s, -b + s);
}

// The sky's state around a point. It changes slowly (the short way of the light through a cloud
// may use its start's), but must be each view sample's own: held for a stretch of the march it
// shifts the clouds' walls by where the stretch began, row by row
// x: the share of it covered here (clear stretches and crowded ones around the setting's mean),
// y: how thick the clouds may grow (m)
vec2 CloudRegion(vec3 p)
{
    vec2 xz = (p.xz + gWind.xz) / (WEATHER_TILE * 3.7);
    vec2 w = textureLod(cloudWeather, xz + vec2(0.31, 0.74), 0.0).rg;
    float mean = clamp(cloudsDensity, 0.02, 0.98);
    float coverage = clamp(mean + (w.r - 0.5) * 2.2 * mean * (1.0 - mean), 0.0, 0.98);
    float tall = mix(750.0, 2500.0, w.g * w.g) * mix(0.75, 1.0, coverage);
    return vec2(coverage, mix(tall, 420.0, clamp(cloudsLayer, 0.0, 1.0)));
}

struct CloudHullSample
{
    float depth;     ///< Metres inside the smooth hull, negative outside
    float above;     ///< Metres over the cloud's base
    float thickness; ///< Of the cloud here (m)
    float carve;     ///< Metres the billows may take off
};

// The towers lean downwind
vec3 CloudSpace(vec3 p, float altitude)
{
    vec3 q = p + gWind;
    q.xz += vec2(1.0, 0.35) * (altitude - CLOUD_BOTTOM) * 0.16;
    return q;
}

CloudHullSample CloudHull(vec3 q, float altitude, vec2 region, float footprint)
{
    float layer = clamp(cloudsLayer, 0.0, 1.0);
    float cells = textureLod(cloudWeather, q.xz * mix(1.0, 0.75, layer) / WEATHER_TILE, max(log2(max(footprint, 1.0) / WEATHER_TEXEL), 0.0)).r;
    float side = (cells - (1.0 - region.x)) * CELL_SLOPE;
    CloudHullSample h;
    h.above = altitude - CLOUD_BOTTOM;
    // The dome: 60 m thick at the rim, the region's full thickness from DOME metres inside it
    const float DOME = 520.0;
    h.thickness = region.y * sqrt(clamp(side / DOME, 0.0, 1.0)) + 60.0;
    h.carve = min(0.42 * h.thickness + 40.0, 460.0);
    // The nearest way to the surface, inside as well as outside: sideways, to where the dome is as
    // high as this point, or up / down to it. (The height alone is no distance: beside a tower
    // the dome is 60 m high at the rim and 1000 m a hundred metres on; a march leaping by it
    // skipped the towers' flanks, row by row, into stacks of discs)
    float up = max(h.above - 60.0, 0.0) / region.y;
    float across = side - DOME * up * up;
    float over = (h.thickness - h.above) * 0.8;
    float dome = up > 1.0 ? min(over, side) : (across > 0.0 ? min(across, max(over, 0.0) + 1.0) : max(across, min(over, 0.0) - 1.0));
    h.depth = min(dome, h.above * 2.2);
    return h;
}

// The farthest the carved surface may lie outside the hull's (a march may skip beyond that)
float CloudMargin(CloudHullSample h) { return h.carve * 0.34; }

// Metres inside the cloud once the large billows are carved out of the hull
float CloudBillows(vec3 q, CloudHullSample h, float footprint, out vec4 noise)
{
    noise = textureLod(cloudShapeNoise, q / SHAPE_TILE, clamp(log2(max(footprint, 1.0) / SHAPE_TEXEL), 0.0, 6.0));
    float billow = clamp((noise.g * 0.55 + noise.b * 0.29 + noise.a * 0.16 - 0.33) * 2.9, 0.0, 1.0);
    return h.depth + h.carve * (0.34 - 1.05 * (1.0 - billow));
}

float CloudDetailDepth() { return 300.0 * clamp(cloudsSharpness, 0.0, 1.0) + 20.0; }

// How much of that the fine detail takes at a point: cauliflower above, torn wisps along the base.
// Bent by the large noise so the repeat never shows; rising slowly, as clouds boil
float CloudDetail(vec3 q, vec4 noise, float above, float footprint)
{
    vec3 dq = (q + gWind * 0.15) / DETAIL_TILE + (noise.gba - 0.5) * 0.16 - vec3(0.0, time * 0.003, 0.0);
    vec3 dn = textureLod(cloudDetailNoise, dq, clamp(log2(max(footprint, 1.0) / DETAIL_TEXEL), 0.0, 5.0)).rgb;
    float lumps = dn.r * 0.5 + dn.g * 0.32 + dn.b * 0.18;
    // Close by, where a texel of it spans pixels: the same again on a smaller scale
    float fine = 1.0 - smoothstep(2.5, 7.0, footprint);
    if (fine > 0.0) {
        vec3 fn = textureLod(cloudDetailNoise, dq.zxy * 4.3 + 0.21, clamp(log2(max(footprint, 1.0) * 4.3 / DETAIL_TEXEL), 0.0, 5.0)).rgb;
        lumps += (fn.r * 0.5 + fn.g * 0.32 + fn.b * 0.18 - 0.47) * 0.42 * fine;
    }
    lumps = clamp((lumps - 0.33) * 2.9, 0.0, 1.0);
    return mix(lumps, 1.0 - lumps, clamp(above / 350.0, 0.0, 1.0));
}

// Density of a point `depth` metres inside the surface: thin at the skin, a little denser higher up
float CloudSkin(float depth, float above, float skin)
{
    return clamp(depth / skin, 0.0, 1.0) * mix(0.55, 1.0, clamp(above / 700.0, 0.0, 1.0));
}

// Density without looking at the fine detail (its average effect instead): the light's way through
// the clouds, distant clouds, the shadows on the ground
float CloudDensityCoarse(vec3 q, CloudHullSample h, float footprint)
{
    if (h.depth + CloudMargin(h) <= 0.0) return 0.0;
    vec4 noise;
    float depth = CloudBillows(q, h, footprint, noise) - CloudDetailDepth() * 0.45;
    return CloudSkin(depth, h.above, CLOUD_SKIN);
}
