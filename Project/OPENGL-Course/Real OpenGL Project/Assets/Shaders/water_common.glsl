/**
 * @file water_common.glsl
 * @brief What water_surface.glsl shades with: ripples, reflections, foam, light in the water.
 *
 * Include it after the stage's inputs (FragPos, NormalWorld, ...).
 */

struct Light { vec3 colour; float ambientIntensity; float diffuseIntensity; };
struct DirectionalLight { Light base; vec3 direction; };
struct PointLight { Light base; vec3 position; float constant; float linear; float exponent; };

uniform DirectionalLight directionalLight;
#include "cloud_shadow.glsl"     // Shadows of the volumetric clouds (Rendering/CloudShadows.h)
#include "gi.glsl"               // Light reaching the foam (Rendering/GlobalIllumination.h)
#include "frame.glsl"            // Per-frame jitter / dither offset (Rendering/TemporalAA.h)

// The point shaded: where the pixel's centre sees the water, whatever TAA's jitter this frame. On
// a rippled mirror half a pixel is another reflection altogether: jittered, the water shimmered
// while standing still. What it mirrors is filtered over the pixel instead (PlanarReflectionColour).
vec3 surfacePos;

void BeginWater()   // First in main()
{
    surfacePos = FragPos - (dFdx(FragPos) * frameJitter.x + dFdy(FragPos) * frameJitter.y) * frameJitter.w;
}
uniform PointLight pointLights[3];
uniform int pointLightCount;

struct Material {
    float specularIntensity;
    float shininess;
    vec4 baseColor;
    vec2 tiling;
    vec2 offset;
    float reflectivity;
};
uniform Material material;

uniform sampler2D material_waterNormalMap;
uniform sampler2D material_causticsMap;
uniform sampler2D material_dudvMap;
uniform vec4  material_waterColorDeep;     // In-scattering colour of deep water
uniform vec4  material_waterColorShallow;  // In-scattering colour of shallow water
uniform float material_waterDepthScale;    // Absorption multiplier (0.3 = clear mountain water)
uniform float material_fresnelPower;
uniform float material_waveSpeed;
uniform float material_waveScale;
uniform vec4  material_foamColor;
uniform float material_foamDistance;       // Shoreline foam width (meters of water depth)
uniform float material_specularIntensityOverride;
uniform float material_shininessOverride;
uniform float material_normalStrength;     // Ripple normal strength (0 = mirror flat)
uniform float waterCaustics;               // Graphics Settings > Water > Caustics (0 = none)

uniform sampler2D refractionMap;  // Opaque scene colour (captured before water)
uniform sampler2D reflectionMap;  // Planar reflection (Rendering/PlanarReflection.h)
uniform sampler2D reflectionMapBefore; // The one it fades from: made for other water
uniform sampler2D sceneDepthMap;  // Opaque scene depth (captured before water)
uniform samplerCube skybox;       // Scene / sky cubemap
uniform samplerCube cameraProbe;    // Sky + scene around the camera (alpha: scene); see Renderer::UpdateCameraProbe
uniform int cameraProbeValid;
uniform mat4 projection;
uniform mat4 view;
uniform mat4 viewProjection;      // projection * view
uniform float time;
uniform vec2 screenSize;
uniform sampler2D waterFoamPattern; // Tileable lacy foam pattern (water_foam_pattern.glsl)
uniform sampler2D waterFoamMap;     // Foam around obstacles + their wakes (WaterFoamMap)
uniform sampler2D waterFoamProximity; // Proximity to obstacles crossing the surface (1 at their outline)
uniform vec2  waterFoamOrigin;      // World xz of the foam map window's corner
uniform float waterFoamSize;        // World size of the window (0 = no foam map)
uniform sampler2D waterSimFoam;     // Foam carried by the simulated current (water_sim.glsl)
uniform vec3 eyePosition;
uniform float selectionTint;
#include "wind.glsl"           // The scene's wind: the lake's ripples drift with it and grow with it

// One surface model for rivers and lakes, so a river's mouth blends into the lake without a seam
// (its first version, since rewritten, started from "Where the River Goes" by Paul Malin,
// shadertoy.com/view/Xl2XRW):
//  - ripples: a tileable ripple spectrum (water_ripple_normal.glsl) cut into cells, each turned to
//    the local current plus the wind's drift and carried along it (directional flow maps, Valve /
//    Catlike Coding), steeper with the wind's chop and the current's turbulence; the current is
//    the simulated one around the camera (water_sim.glsl): a river's plume spreads into a lake,
//    eddies spin behind rocks,
//  - mips filter the ripples far away and the lost slope becomes specular roughness; at grazing
//    angles they flatten into a blurred mirror,
//  - reflections: the planar reflection at the lake's height, the opaque scene by screen-space
//    reflection elsewhere, the sky cubemap where nothing is hit, hazed by the fog in between,
//  - GGX sun glint, Beer-Lambert water colour, refraction, foam (ShadeWater).

float LinearDepth(float depth)
{
    float ndcZ = depth * 2.0 - 1.0;
    return projection[3][2] / (ndcZ + projection[2][2]);
}

// Integer lattice hash: stable at any world coordinate (fract-of-product hashes lose precision
// hundreds of metres from the origin and start to show patterns)
float Hash21(vec2 p)
{
    uvec2 q = uvec2(ivec2(floor(p))) * uvec2(1597334673u, 3812015801u);
    uint n = (q.x ^ q.y) * 1597334673u;
    return float(n) * (1.0 / 4294967295.0);
}

float ValueNoise(vec2 p)
{
    vec2 i = floor(p), f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(Hash21(i), Hash21(i + vec2(1, 0)), f.x), mix(Hash21(i + vec2(0, 1)), Hash21(i + vec2(1, 1)), f.x), f.y);
}

// Value noise with its analytic derivatives: (d/dx, d/dy, value)
vec3 NoiseD(vec2 p)
{
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    vec2 du = 6.0 * f * (1.0 - f);
    float a = Hash21(i), b = Hash21(i + vec2(1.0, 0.0)), c = Hash21(i + vec2(0.0, 1.0)), d = Hash21(i + vec2(1.0, 1.0));
    float k = a - b - c + d;
    return vec3(du.x * (b - a + k * u.y), du.y * (c - a + k * u.x), a + (b - a) * u.x + (c - a) * u.y + k * u.x * u.y);
}

// Graphics Settings > Water > Detail Distance: how far the fine ripples and foam bubbles reach.
// 1 = up to where they would start to shimmer; 2 = twice as far. Every detail fade below reads
// the pixel footprint through this.
uniform float waterDetail;

float DetailFootprint(float footprint)
{
    return footprint / (waterDetail > 0.0 ? waterDetail : 1.0);
}

vec2 CycleOffset(float cycle, float salt)
{
    return vec2(Hash21(vec2(cycle, salt)), Hash21(vec2(cycle, salt + 57.0))) * 97.0;
}

struct Ripples { vec3 normal; float height; float roughness; };

// GGX sun glint: Trowbridge-Reitz distribution, Smith-Schlick visibility, Schlick Fresnel with
// water's F0 = 0.02. Reflected radiance per unit of light radiance.
float Glint(vec3 N, vec3 V, vec3 L, float roughness)
{
    vec3 H = normalize(V + L);
    float NdotL = max(dot(N, L), 0.0);
    float NdotV = max(dot(N, V), 1e-3);
    float NdotH = max(dot(N, H), 0.0);
    float a = max(roughness * roughness, 0.003);
    float a2 = a * a;
    float d = NdotH * NdotH * (a2 - 1.0) + 1.0;
    float D = a2 / (3.14159265 * d * d);
    float k = a * 0.5;
    float vis = 0.25 / ((NdotL * (1.0 - k) + k) * (NdotV * (1.0 - k) + k));
    float F = 0.02 + 0.98 * pow(1.0 - max(dot(V, H), 0.0), 5.0);
    return D * vis * F * NdotL;
}

float SunPastTheBanks(vec3 sunDir); // With the planar mirror, below

// Vertical water depth under this pixel (metres), from the opaque scene depth
float WaterDepthBelow()
{
    vec2 screenUV = gl_FragCoord.xy / max(screenSize, vec2(1.0));
    float surfaceZ = LinearDepth(gl_FragCoord.z);
    float sceneZ = LinearDepth(texture(sceneDepthMap, screenUV).r);
    float dist = length(eyePosition - surfacePos);
    float thickness = max(sceneZ - surfaceZ, 0.0) * dist / max(surfaceZ, 1e-3);
    return thickness * max(normalize(eyePosition - surfacePos).y, 0.05);
}

// Lacy foam pattern at world xz (the caller offsets p to advect it): two layers of the pattern
// texture at different scales and channels, so their repeats never line up. Bubbles smaller
// than the pixel ('footprint', metres per pixel) average out to the pattern's mean.
float FoamPattern(vec2 p, vec2 dpdx, vec2 dpdy, float footprint)
{
    // Three layers at unrelated scales and angles, read through slowly warped coordinates: one
    // layer alone repeats every few metres (a printed look)
    vec2 q = p + vec2(ValueNoise(p * 0.11), ValueNoise(p * 0.11 + 17.3)) * 2.5;
    const mat2 RB = mat2(0.80, 0.60, -0.60, 0.80) * 0.57, RC = mat2(0.38, -0.92, 0.92, 0.38) * 1.31;
    float a = textureGrad(waterFoamPattern, q * 0.23, dpdx * 0.23, dpdy * 0.23).r;
    float b = textureGrad(waterFoamPattern, RB * q + 0.37, RB * dpdx, RB * dpdy).g;
    float c = textureGrad(waterFoamPattern, RC * q + 0.71, RC * dpdx, RC * dpdy).r;
    float pattern = 0.58 + (a * 0.45 + b * 0.35 + c * 0.2 - 0.58) * 1.35; // Three layers average out: contrast back
    return mix(pattern, 0.58, smoothstep(0.03, 0.12, footprint) * 0.7);
}

// Foam generated by obstacles and carried downstream as wakes (top-down foam map around the
// camera, see WaterFoamMap), faded out at the edges of its window.
float SampleFoamMap(vec3 p)
{
    if (waterFoamSize <= 0.0) return 0.0;
    vec2 uv = (p.xz - waterFoamOrigin) / waterFoamSize;
    float edge = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
    if (edge <= 0.0) return 0.0;
    // The simulated foam: born where the water hits objects, in eddies, on breaking crests, and
    // carried off by the current (the foam map's static rings only as a faint base)
    return texture(waterSimFoam, uv).r * smoothstep(0.0, 0.1, edge);
}

// Foam cover for a foam mask in [0, 1] (Waterways-style erosion): the mask lowers the threshold
// the pattern must pass. Where foam is generated it is dense froth with bubble holes; as the
// mask fades it thins into a network of bubble walls, then isolated specks - never a flat blob.
// 'blur' (0..1, bubbles shrinking below the pixel) widens the threshold so the cover tends to
// the share of the surface the froth covers instead of speckling or vanishing.
float FoamCoverage(float mask, float pattern, float blur)
{
    float t = mix(1.0, 0.5, mask); // Even dense froth stays lacy (a solid sheet looks painted on)
    float w = mix(0.16, 0.5, blur); // Soft-edged bubbles, never cut-out blobs
    return smoothstep(t - w, t + w, pattern) * smoothstep(0.0, 0.3, mask);
}

float FoamBlur(float footprint)
{
    return smoothstep(0.03, 0.12, footprint);
}

// The sun's shadow on the water: the cascaded shadow map (SceneManager binds it to every scene
// shader that declares it), four taps on the surface. The shade of trees and banks takes the sunlit scattering,
// the glint and the sunlight on the foam
uniform sampler2DArray directionalShadowMap;
uniform mat4 directionalLightTransform[4];
uniform float cascadeSplits[4];
uniform int shadowCascadeCount;
uniform float shadowCascadeDepthRange[4];
uniform mat4 viewMatrix;

float SunVisibility(vec3 p, int taps)
{
    float viewDepth = -(viewMatrix * vec4(p, 1.0)).z;
    int layer = -1;
    for (int i = 0; i < shadowCascadeCount; i++) {
        if (viewDepth < cascadeSplits[i]) { layer = i; break; }
    }
    if (layer < 0) return 1.0;
    vec4 ls = directionalLightTransform[layer] * vec4(p, 1.0);
    vec3 c = ls.xyz / ls.w * 0.5 + 0.5;
    if (any(lessThan(c, vec3(0.0))) || any(greaterThan(c, vec3(1.0)))) return 1.0;
    float bias = 0.05 / max(shadowCascadeDepthRange[layer], 1.0);
    vec2 texel = 1.5 / vec2(textureSize(directionalShadowMap, 0).xy);
    float lit = 0.0;
    for (int k = 0; k < taps; k++) {
        vec2 o = taps == 1 ? vec2(0.0) : (vec2(float(k & 1), float(k >> 1)) - 0.5) * texel;
        lit += (c.z - bias > texture(directionalShadowMap, vec3(c.xy + o, float(layer))).r) ? 0.0 : 1.0;
    }
    return lit / float(taps);
}

// The foam pattern carried by 'velocity' (m/s): two copies over staggered cycles like the ripples,
// each restarting at a random spot while invisible, so it never shears or visibly repeats
float FlowingFoamPattern(vec2 p, vec2 dpdx, vec2 dpdy, vec2 velocity, float footprint)
{
    const float FOAM_CYCLE = 4.0;
    float c0 = fract(time / FOAM_CYCLE), c1 = fract(time / FOAM_CYCLE + 0.5);
    vec2 travel = velocity * FOAM_CYCLE;
    float a = FoamPattern(p - travel * c0 + CycleOffset(floor(time / FOAM_CYCLE), 5.0), dpdx, dpdy, footprint);
    float b = FoamPattern(p - travel * c1 + CycleOffset(floor(time / FOAM_CYCLE + 0.5), 71.0), dpdx, dpdy, footprint);
    float w = 1.0 - abs(1.0 - 2.0 * c0);
    // Averaging two patterns compresses their contrast mid-cycle (the foam would pulse):
    // renormalize around the pattern's mean
    return 0.58 + (mix(b, a, w) - 0.58) / sqrt(w * w + (1.0 - w) * (1.0 - w));
}

// The foam pattern drawn out over 'reach' metres along the current: the texture's anisotropic filter
// does it, handed a footprint that long (three of them end to end). Taps in a row instead print the
// pattern several times over. 'fx', 'fy': the pixel's own footprint
float DrawnOut(vec2 p, float scale, vec2 along, float reach, vec2 fx, vec2 fy)
{
    vec2 across = vec2(-along.y, along.x);
    float own = length(vec2(dot(fx, along), dot(fy, along))), side = length(vec2(dot(fx, across), dot(fy, across)));
    float third = reach / 3.0;
    vec2 major = along * sqrt(own * own + third * third) * scale, minor = across * max(side, 1e-4) * scale;
    vec2 uv = p * scale, o = along * third * scale;
    return (textureGrad(waterFoamPattern, uv - o, major, minor).r + textureGrad(waterFoamPattern, uv, major, minor).r
          + textureGrad(waterFoamPattern, uv + o, major, minor).r) / 3.0;
}

// White water: foam carried by the current and drawn out by it, at three sizes. Ropes of it half a
// metre apart and metres long, threads between them, and bubbles that keep their shape: one size alone
// came out as a sheet of equal dashes. Where the water slows down nothing draws it out, it lies there
// as lace. One pattern turned to the current would have to turn with every bend and swim; this way
// it needs no axes. 0..1, mean about 0.58
float WhiteWaterPattern(vec2 p, vec2 dpdx, vec2 dpdy, vec2 velocity, float footprint)
{
    const float CYCLE = 1.1;
    float speed = length(velocity), fast = smoothstep(0.4, 2.6, speed);
    vec2 along = speed > 0.02 ? velocity / speed : vec2(1.0, 0.0);
    float a = fract(time / CYCLE), w = 1.0 - abs(1.0 - 2.0 * a), sum = 0.0;
    for (int k = 0; k < 2; k++) {       // Two copies over staggered cycles, as above
        float at = time / CYCLE + float(k) * 0.5;
        vec2 q = p - velocity * CYCLE * (fract(at) - 0.5) + CycleOffset(floor(at), 7.0 + 46.0 * float(k));
        float ropes = DrawnOut(q + ValueNoise(q * 0.7) * 0.6, 0.15, along, 2.4 * fast, dpdx, dpdy);
        float threads = DrawnOut(q, 0.41, along, 0.7 * fast, dpdx, dpdy);
        float bubbles = textureGrad(waterFoamPattern, q * 0.93, dpdx * 0.93, dpdy * 0.93).g;
        // (Drawn out, a pattern averages out: its contrast back)
        float one = (ropes - 0.58) * mix(1.1, 2.0, fast) + (threads - 0.58) * mix(0.55, 1.2, fast) + (bubbles - 0.58) * mix(0.4, 0.25, fast);
        sum += one * (k == 0 ? w : 1.0 - w);
    }
    float pattern = 0.58 + sum / sqrt(w * w + (1.0 - w) * (1.0 - w));
    return clamp(mix(pattern, 0.58, smoothstep(0.05, 0.25, footprint) * 0.6), 0.0, 1.0);
}

struct WaterSample { vec3 color; float alpha; };

// The sun's light focused by the ripples on the bed, 'depth' metres under the surface at 'bed'
// (1 = as lit without them): two copies of the caustics pattern sliding over each other, the
// darker of the two (their bright lines meet and part like the real ones). Sharpest at about a
// metre, blurred out in deep water and where the pattern shrinks below a pixel.
float Caustics(vec3 bed, float depth, vec3 toSun, vec2 drift, float footprint)
{
    float fade = smoothstep(0.05, 0.6, depth) * exp(-depth * 0.35) * (1.0 - smoothstep(0.05, 0.25, footprint)) * smoothstep(0.02, 0.25, toSun.y);
    if (waterCaustics * fade < 0.01) return 1.0;
    // Where the light reaching the bed crossed the surface (the sun refracted: at most 49 degrees)
    vec3 down = refract(-toSun, vec3(0.0, 1.0, 0.0), 1.0 / 1.33);
    vec2 p = bed.xz - down.xz / max(-down.y, 0.3) * depth;
    float lod = log2(max(footprint * 0.45 * float(textureSize(material_causticsMap, 0).x), 1.0)) + depth * 0.25;
    float a = textureLod(material_causticsMap, (p - drift * time) * 0.45 + vec2(time * 0.031, time * 0.017), lod).r;
    float b = textureLod(material_causticsMap, (p - drift * time) * 0.38 - vec2(time * 0.023, -time * 0.029) + 0.41, lod).r;
    float mean = textureLod(material_causticsMap, vec2(0.5), 16.0).r;   // Focused, not added: the average stays
    if (mean < 0.02) return 1.0;                                        // No caustics texture
    return max(1.0 + (min(a, b) / mean - 0.75) * waterCaustics * fade * 0.6, 0.3);
}

// 'foamVelocity': the current as it is here; 'foamDrift': the current around here, without the small
// eddies (what draws white water out: every eddy at a bank wound it into a spiral)
WaterSample ShadeWater(vec3 N, float roughness, vec3 reflectionColor, float whiteWater, vec2 foamVelocity, vec2 foamDrift, float shoreWaves)
{
    WaterSample ws;
    vec3 viewDir = normalize(eyePosition - surfacePos);
    float dist = length(eyePosition - surfacePos);
    vec2 screenUV = gl_FragCoord.xy / max(screenSize, vec2(1.0));

    // --- Water thickness along the view ray, and vertical depth below the surface ---
    float surfaceZ = LinearDepth(gl_FragCoord.z);
    float sceneZ = LinearDepth(texture(sceneDepthMap, screenUV).r);
    float rayScale = dist / max(surfaceZ, 1e-3);                   // view-z -> ray length
    float depthBelow = max(sceneZ - surfaceZ, 0.0) * rayScale * max(viewDir.y, 0.05); // ~ vertical water depth

    // --- Refraction (distortion fades out in very shallow water, no foreground bleeding) ---
    vec2 offset = N.xz * 0.05 * clamp(depthBelow * 0.5, 0.0, 1.0) / max(1.0, dist * 0.02);
    vec2 refrUV = clamp(screenUV + offset, vec2(0.001), vec2(0.999));
    float refrSceneZ = LinearDepth(texture(sceneDepthMap, refrUV).r);
    if (refrSceneZ < surfaceZ) { refrUV = screenUV; refrSceneZ = sceneZ; }
    vec3 refracted = texture(refractionMap, refrUV).rgb;
    // Clamped: over the map edge / open sky there is nothing below and the thickness is "infinite"
    float refrThickness = min(max(refrSceneZ - surfaceZ, 0.0) * rayScale, 40.0);

    // --- Beer-Lambert absorption + in-scattering ---
    float absorbScale = (material_waterDepthScale > 0.0 ? material_waterDepthScale : 0.3) / 0.3;
    // Per metre: water itself takes the red; what a forest's streams carry (peat, leaves) takes the
    // blue. Together a brownish olive: with the green left over the shallows glowed like paint
    vec3 absorption = vec3(0.205, 0.165, 0.245) * absorbScale;
    vec3 transmittance = exp(-absorption * refrThickness);
    vec3 shallowCol = material_waterColorShallow.rgb == vec3(0.0) ? vec3(0.038, 0.048, 0.035) : material_waterColorShallow.rgb;
    vec3 deepCol = material_waterColorDeep.rgb == vec3(0.0) ? vec3(0.010, 0.018, 0.014) : material_waterColorDeep.rgb;
    float deepness = 1.0 - exp(-refrThickness * 0.08 * absorbScale);
    vec3 scatter = mix(shallowCol, deepCol, deepness);
    // In-scattered light is lit by the sun/sky like everything else
    vec3 sunDir = normalize(-directionalLight.direction);
    // In the shade of a cloud, a tree or a bank the water loses its sun glint and sunlit colour
    float shade = SunVisibility(surfacePos, 4);
    float cloudSun = CloudShadow(surfacePos) * shade;
    // (The sky and bounced light that really get here: dim under trees, in a gorge. In the shade the
    // flat ambient made the water glow)
    vec3 ambientLight = GIAmbient(surfacePos, vec3(0.0, 1.0, 0.0), viewDir, directionalLight.base.colour * directionalLight.base.ambientIntensity);
    vec3 insideLight = ambientLight + directionalLight.base.colour * directionalLight.base.diffuseIntensity * max(sunDir.y, 0.0) * cloudSun;
    vec2 fpx = dFdx(surfacePos.xz), fpy = dFdy(surfacePos.xz);
    float footprint = sqrt(max((abs(fpx.x) + abs(fpy.x)) * (abs(fpx.y) + abs(fpy.y)), 1e-12));  // Metres per pixel
    // Sunlight on the bed, focused by the ripples (the sun's share of its light)
    if (cloudSun > 0.0 && refrThickness < 12.0) {
        float bedDepth = refrThickness * max(viewDir.y, 0.05);
        float sunShare = directionalLight.base.diffuseIntensity * cloudSun
                       / max(directionalLight.base.ambientIntensity + directionalLight.base.diffuseIntensity * cloudSun, 1e-3);
        refracted *= mix(1.0, Caustics(surfacePos - viewDir * refrThickness, bedDepth, sunDir, vec2(0.0), footprint), sunShare);
    }
    vec3 underwater = refracted * transmittance + scatter * insideLight * (1.0 - transmittance);

    // --- Fresnel (Schlick, F0 = 0.02); rough water reflects a little less at grazing angles ---
    float fPow = material_fresnelPower > 0.0 ? material_fresnelPower : 5.0;
    float fresnel = 0.02 + 0.98 * pow(1.0 - clamp(dot(N, viewDir), 0.0, 1.0), fPow) * mix(1.0, 0.6, smoothstep(0.1, 0.5, roughness));
    vec3 color = mix(underwater, reflectionColor, fresnel);

    // --- GGX glint (3.0, the materials' value, is physically based) ---
    float sunSeen = SunThroughClouds() * shade;
    if (sunSeen > 0.0) sunSeen *= SunPastTheBanks(sunDir);
    float glint = material_specularIntensityOverride > 0.0 ? material_specularIntensityOverride / 3.0 : 1.0;
    // (Never brighter than the sun it mirrors: calm water at a grazing angle would outshine it)
    color += directionalLight.base.colour * min(directionalLight.base.diffuseIntensity * Glint(N, viewDir, sunDir, roughness) * glint, 5.0) * sunSeen;
    for (int i = 0; i < pointLightCount; i++) {
        vec3 toLight = pointLights[i].position - surfacePos;
        float d = length(toLight);
        float att = pointLights[i].constant + pointLights[i].linear * d + pointLights[i].exponent * d * d;
        color += pointLights[i].base.colour * pointLights[i].base.diffuseIntensity * Glint(N, viewDir, toLight / d, roughness) * glint / max(att, 1e-3);
    }

    // --- Foam ---
    // Foam needs water under it: the meshes run into the banks, where the depth is ~0 (foam
    // drawn there stood out of the water and ended on the meshes' straight edges)
    float foamWidth = material_foamDistance > 0.0 ? material_foamDistance : 0.3;
    float wet = smoothstep(0.005, 0.03, depthBelow);
    // Shore: the swash. Waves reach the shore one after another, every stretch of shore on its
    // own phase (they arrive at an angle, never all at once). Each runs in as a line of white
    // water to the waterline and leaves froth behind that thins into lace while it drains
    // back, over the next waves. s: 0 at the waterline, 1 at the outer edge of the swash zone.
    // shoreWaves scales it (weak on rivers: no breakers there).
    const float SWASH_PERIOD = 5.0, RUN_IN = 0.55;
    float s = depthBelow / max(foamWidth, 0.01);
    float shorePhase = fract(time / SWASH_PERIOD + ValueNoise(surfacePos.xz * 0.07) * 1.6 + ValueNoise(surfacePos.xz * 0.23) * 0.4);
    float front = 1.0 - clamp(shorePhase / RUN_IN, 0.0, 1.0);
    float frontLine = shorePhase < RUN_IN ? exp(-pow((s - front) / 0.1, 2.0)) * (1.0 - 0.5 * shorePhase / RUN_IN) : 0.0;
    float sincePassed = fract(shorePhase - RUN_IN * (1.0 - clamp(s, 0.0, 1.0))) * SWASH_PERIOD; // Seconds
    float trail = exp(-sincePassed / 1.4) * 0.75;
    float shoreMask = max(frontLine, trail) * (1.0 - smoothstep(0.6, 1.0, s)) * shoreWaves;
    // Weak sources (a little turbulence) only cloud the water; froth needs real churning
    float mask = smoothstep(0.06, 1.0, max(shoreMask, SampleFoamMap(surfacePos))) * wet;
    float white = smoothstep(0.08, 0.95, whiteWater) * wet;
    float foam = 0.0;
    if (max(mask, white) > 0.0) {   // Most of the surface has none: its pattern and light are not worked out there
        float pixel = max(abs(fpx.x) + abs(fpy.x), abs(fpx.y) + abs(fpy.y));
        float pattern = 0.58;
        if (mask > 0.0) {
            pattern = FlowingFoamPattern(surfacePos.xz, fpx, fpy, foamVelocity, DetailFootprint(pixel));
            foam = FoamCoverage(mask, pattern, FoamBlur(footprint));
        }
        if (white > 0.0) {
            // Ropes that close up into a sheet where it is whitest, and come apart downstream. Thick
            // in their middle and thin at their edges: cut off at a sharp level they looked painted on
            float streaks = WhiteWaterPattern(surfacePos.xz, fpx, fpy, foamDrift, DetailFootprint(pixel));
            float t = mix(1.02, 0.16, white), soft = mix(0.3, 0.5, FoamBlur(footprint));
            float cover = smoothstep(t - soft, t + soft, streaks) * smoothstep(0.0, 0.3, white);
            foam = max(foam, cover * mix(0.7 + 0.3 * cover, 1.0, white));
            pattern = max(pattern, streaks);
        }
        vec3 foamCol = material_foamColor.rgb == vec3(0.0) ? vec3(1.0) : material_foamColor.rgb;
        // Froth is a rough diffuse layer (albedo ~0.85), lit like everything around it: the sky and
        // bounced light that actually reach it (GI probes: dim under trees, in a gorge) and the sun
        // where it reaches it (its shadows, the clouds). Lit by the flat ambient it glowed in the shade.
        vec3 foamN = normalize(vec3(N.x * 3.0, 1.0, N.z * 3.0));
        vec3 foamSun = directionalLight.base.colour * directionalLight.base.diffuseIntensity
                     * (0.3 + 0.7 * max(dot(foamN, sunDir), 0.0)) * max(sunDir.y, 0.0) * cloudSun;
        // (Fresh froth reflects ~0.85 of it on top; between the bubbles, and through a thin film of
        // them, much less comes back)
        vec3 foamLit = foamCol * 0.72 * (ambientLight + foamSun);
        // Air beaten into the water whitens the water itself: milky, a little green
        float air = max(mask * 0.3, white * 0.5);
        color = mix(color, foamLit * vec3(0.62, 0.78, 0.76), air);
        float thick = foam * mix(0.8, 0.95, white);
        color = mix(color, foamLit * mix(0.55, 1.12, smoothstep(0.25, 0.95, pattern)), thick);
    }

    // --- Soft shoreline: the surface fades into the terrain over the first few cm of depth ---
    // (foam floats on top, so it keeps the surface visible right up to the contact line)
    ws.alpha = max(smoothstep(0.0, 0.12, depthBelow), foam * 0.7);
    ws.color = color;
    return ws;
}

// --- Fog along reflections ---
// The volumetric fog (VolumetricFog) covers the way from the camera to the water surface, but the
// light a reflection shows also crossed the fog from the surface to what is mirrored. This is the
// same medium in closed form: height fog (full density below the base height, exponential falloff
// above) lit by the sun with the Henyey-Greenstein phase and by the sky, without shadows or wisps.
uniform int   fogEnabled;
uniform float fogDensity;
uniform float fogBaseHeight;
uniform float fogHeightFalloff;
uniform float fogRange;
uniform float fogAnisotropy;
uniform vec3  fogAlbedo;
uniform vec3  fogSunRadiance;     // Same values as the volumetric fog (VolumetricFog::LightRadiance)
uniform vec3  fogAmbientRadiance;

// Optical depth of the fog along start + dir * t, t in [0, len]
float FogOpticalDepth(vec3 start, vec3 dir, float len)
{
    float h0 = start.y - fogBaseHeight;
    float k = max(fogHeightFalloff, 1e-5);
    if (abs(dir.y) < 1e-4) return fogDensity * len * (h0 <= 0.0 ? 1.0 : exp(-k * h0));
    float crossing = -h0 / dir.y;                               // Where the ray passes the base height
    float ta = dir.y > 0.0 ? clamp(crossing, 0.0, len) : 0.0;   // Part of the ray above it
    float tb = dir.y > 0.0 ? len : clamp(crossing, 0.0, len);
    float above = tb > ta ? (exp(-k * (h0 + dir.y * ta)) - exp(-k * (h0 + dir.y * tb))) / (k * dir.y) : 0.0;
    return fogDensity * (above + (len - max(tb - ta, 0.0)));
}

// How bright the sky is for this scene's light: the sky shaders draw it at full strength, the
// rest of the scene is lit by the sun's ambient + diffuse. Under a dimmed sun (dusk, a moody
// scene) the mirrored sky dims with everything else instead of glowing; at or above the default
// light (0.4 + 0.6) it stays as drawn.
float SkyReflectionLevel()
{
    return clamp(directionalLight.base.ambientIntensity + directionalLight.base.diffuseIntensity, 0.0, 1.0);
}

// Offset of the fog's taps below: the four pixels of a quad share them out evenly between them, the
// whole quad's are shifted by noise that is new every frame under TAA (interleaved gradient noise)
float QuadNoise()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec2 q = vec2(p >> 1) + 5.588238 * floor(frameJitter.z * 64.0) * frameJitter.w;
    return (float((p.x & 1) + 2 * (p.y & 1)) + fract(52.9829189 * fract(dot(q, vec2(0.06711056, 0.00583715))))) * 0.25;
}

// The mean of v over the four pixels of the quad. In uniform control flow
float QuadMean(float v)
{
    v += dFdxFine(v) * ((int(gl_FragCoord.x) & 1) == 0 ? 0.5 : -0.5);
    return v + dFdyFine(v) * ((int(gl_FragCoord.y) & 1) == 0 ? 0.5 : -0.5);
}

// A reflection after crossing len metres of fog from the water surface along dir. The sun lights
// that fog only where it gets to it (the cascades and the clouds, as in the volumetric fog):
// unshadowed, the air in front of a dark, backlit bank glowed in the mirror and not above it.
// The quad's pixels average their taps: noise in it kept TAA from telling old from new on moving
// water, and the edges of what it mirrors frayed. In uniform control flow (derivatives).
vec3 FogReflection(vec3 reflected, vec3 start, vec3 dir, float len)
{
    if (fogEnabled == 0) return reflected;
    len = max(len, 0.0);
    float transmittance = exp(-FogOpticalDepth(start, dir, len));
    float g = fogAnisotropy;
    float cosTheta = dot(dir, normalize(-directionalLight.direction));
    float phase = (1.0 - g * g) / pow(max(1.0 + g * g - 2.0 * g * cosTheta, 1e-4), 1.5);
    // The cascades end somewhere along the way: from there on the fog counts as lit, exactly (a tap
    // now and then landing behind that line made a pattern of dots, the sun being so much brighter)
    float shadowEnd = shadowCascadeCount > 0 ? cascadeSplits[shadowCascadeCount - 1] : 0.0;
    float depthStart = -(viewMatrix * vec4(start, 1.0)).z, depthRate = -(mat3(viewMatrix) * dir).z;
    float shadowed = depthStart >= shadowEnd ? 0.0 : (depthRate > 1e-4 ? min((shadowEnd - depthStart) / depthRate, len) : len);
    float nearShare = 1.0 - exp(-FogOpticalDepth(start, dir, shadowed)), farShare = max(1.0 - transmittance - nearShare, 0.0);
    int taps = nearShare > 0.08 ? 8 : 4;        // Thick fog: its shafts are what the mirror shows
    if (transmittance > 0.995) taps = 0;        // Next to no fog
    float noise = QuadNoise(), sunlit = 0.0, weights = 0.0;
    for (int i = 0; i < taps; i++) {
        // Evenly spread over the light the fog scatters: closer together near the water
        float x = (float(i) + noise) / float(taps);
        float t = shadowed * x * x;
        float w = x * exp(-FogOpticalDepth(start, dir, t));
        sunlit += w * SunVisibility(start + dir * t, 1);
        weights += w;
    }
    sunlit = QuadMean(sunlit / max(weights, 1e-4));
    sunlit = (sunlit * nearShare + farShare) * CloudShadow(start);
    vec3 light = fogAlbedo * (fogSunRadiance * phase * sunlit + fogAmbientRadiance * (1.0 - transmittance));
    // Same roll-off as fog_apply.frag: the scene is lit straight into LDR
    float peak = max(max(light.r, light.g), light.b);
    if (peak > 0.7) light *= (0.7 + 0.3 * (1.0 - exp(-(peak - 0.7) / 0.3))) / peak;
    return reflected * transmittance + light;
}

// --- The water's surface: current, ripples, reflections (rivers and lakes alike) ---
uniform sampler2D waterSimVelocity;   // Simulated current (m/s, xz) around the camera (water_sim.glsl)
uniform sampler2D waterSimWave;       // Simulated surface: height, rate
uniform sampler2D waterRipples;       // Tileable ripple slopes (water_ripple_normal.glsl)
// The planar mirrors, this one and the one before it: the level plane each was rendered for (n.xyz, d),
// its camera (a little wider than the view) and how much it counts (0: none; together below 1 while
// the mirror fades in)
uniform vec4 waterMirrorPlane[2];
uniform mat4 waterMirrorViewProj[2];
uniform vec2 waterMirrorShare;

// Where xz is in the simulation's window (uv) and how far inside it (0 at its edge, < 0 outside)
float SimWindow(vec2 xz, out vec2 uv)
{
    uv = waterFoamSize > 0.0 ? (xz - waterFoamOrigin) / waterFoamSize : vec2(-1.0);
    return min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
}

// The current at a point: the simulated one inside its window (not on a bank or in a rock: no
// water there), else 'fallback'
vec2 CurrentAt(vec2 xz, vec2 fallback)
{
    vec2 uv;
    float edge = SimWindow(xz, uv);
    if (edge <= 0.0) return fallback;
    vec2 v = textureLod(waterSimVelocity, uv, 0.0).xy;
    if (dot(v, v) < 1e-6) return fallback;
    return mix(fallback, v, smoothstep(0.02, 0.1, edge));
}

// The same without its eddies, over about a metre around
vec2 CurrentAround(vec2 xz, vec2 fallback)
{
    vec2 sum = CurrentAt(xz, fallback) + fallback;
    for (int k = 0; k < 4; k++) {
        vec2 o = vec2(k < 2 ? 0.7 : -0.7, (k & 1) == 0 ? 0.7 : -0.7);
        sum += CurrentAt(xz + o, fallback);
    }
    return sum / 6.0;
}

// Slope of the simulated surface at xz: the waves rocks shed, a river's plume, the swash
vec2 SimulatedSlope(vec2 xz)
{
    vec2 uv;
    float edge = SimWindow(xz, uv);
    if (edge <= 0.0) return vec2(0.0);
    float texel = 1.0 / float(textureSize(waterSimWave, 0).x);
    float hx = textureLod(waterSimWave, uv + vec2(texel, 0.0), 0.0).x - textureLod(waterSimWave, uv - vec2(texel, 0.0), 0.0).x;
    float hz = textureLod(waterSimWave, uv + vec2(0.0, texel), 0.0).x - textureLod(waterSimWave, uv - vec2(0.0, texel), 0.0).x;
    return vec2(hx, hz) / (2.0 * waterFoamSize * texel) * smoothstep(0.0, 0.08, edge);
}

// The wind's drift of the surface (m/s): ripples run downwind; a fast current's own turbulence
// hides it
vec2 WindDrift(vec2 current)
{
    vec2 windDir = WindActive() ? windDirSpeed.xy : normalize(vec2(0.32, 0.19));
    float windMs = WindActive() ? windDirSpeed.z : 4.0;
    return windDir * (0.12 + 0.05 * windMs) * (1.0 - smoothstep(0.2, 0.6, length(current)));
}

// How steep the ripples are: the wind's chop (glassy in a calm, choppy in a gale) and the
// current's turbulence. The wind touches still water in patches tens of metres across, drifting
// downwind ("cat's paws"): rippled there, glassy between them - the mirror a lake is known for
float RippleGain(vec2 xz, float currentSpeed, float strength)
{
    vec2 windDir = WindActive() ? windDirSpeed.xy : normalize(vec2(0.32, 0.19));
    float windMs = WindActive() ? windDirSpeed.z * WindGust(xz) : 4.0;
    vec2 q = (xz - windDir * time * (0.6 + 0.2 * windMs)) / 45.0;
    float paws = ValueNoise(q) * 0.65 + ValueNoise(q * 2.3 + 7.1) * 0.35;
    float patches = mix(0.2, 1.35, smoothstep(0.35, 0.7, paws));
    float wind = (mix(0.05, 0.22, smoothstep(0.0, 8.0, windMs)) + 0.1 * smoothstep(10.0, 20.0, windMs)) * patches;
    return strength * (wind + 0.2 * clamp(currentSpeed / 1.8, 0.0, 1.0));
}

// Ripples on moving water at p: 'current' is the current there (m/s; the cells read the simulated
// one at their centres where it reaches), the wind's drift is added. The ripple spectrum is cut
// into cells, each rotated about its own centre to its velocity (one rotation about a fixed point
// would swirl the pattern around bends) and the four nearest blended ("directional flow", Catlike
// Coding), each with a random offset; each is carried along its velocity over two staggered
// cycles cross-faded (Valve's flow maps). A current draws its ripples out along itself; wind
// waves run downwind with their crests across it: the pattern turns with the wind's share of the
// velocity. 'gain': RippleGain. Must be called in uniform control flow (derivatives).
Ripples FlowingRipples(vec2 p, vec2 current, vec2 fallbackDir, float scale, float gain)
{
    const float CELL = 3.0;                             // Metres per direction cell
    const float CYCLE = 1.6;                            // Seconds per advection cycle
    const float TILE_LARGE = 3.2, TILE_SMALL = 0.9;     // Metres per ripple tile
    const vec2 STRETCH = vec2(1.0, 1.0 / 2.2);          // Streaks along the flow (large scale)
    const vec2 STRETCH_SMALL = vec2(1.0, 1.0 / 1.5);
    float t = time / CYCLE;
    float t0 = fract(t), t1 = fract(t + 0.5);
    float phase = abs(t0 - 0.5) * 2.0;                  // Copy 0 is invisible when it restarts
    vec2 o0 = CycleOffset(floor(t), 3.0), o1 = CycleOffset(floor(t + 0.5), 41.0);
    vec2 dpdx = dFdx(p), dpdy = dFdy(p);
    bool fineRipples = min(dot(dpdx, dpdx), dot(dpdy, dpdy)) * scale * scale < TILE_SMALL * TILE_SMALL;
    vec2 kl = STRETCH * (scale / TILE_LARGE), ks = STRETCH_SMALL * (scale / TILE_SMALL);

    vec2 g = p / CELL - 0.5;
    vec2 i0 = floor(g), f = g - i0;
    f = f * f * (3.0 - 2.0 * f);                        // Mostly the nearest cell: less blur
    vec2 slope = vec2(0.0);
    float weight2 = 0.0;
    for (int k = 0; k < 4; k++) {
        vec2 off = vec2(float(k & 1), float(k >> 1));
        float w = mix(1.0 - f.x, f.x, off.x) * mix(1.0 - f.y, f.y, off.y);
        if (w < 0.004) continue;                        // Near a cell's centre the others do not show
        vec2 cellId = i0 + off;
        vec2 centre = (cellId + 0.5) * CELL;
        vec2 c = CurrentAt(centre, current);
        vec2 drift = WindDrift(c);
        vec2 v = c + drift;
        float speed = length(v);
        vec2 dir = speed > 0.02 ? v / speed : fallbackDir;
        // The pattern's long axis: along a current, across the wind (its crests)
        float windShare = length(drift) / max(length(c) + length(drift), 1e-4);
        float turn = 1.5707963 * smoothstep(0.3, 0.7, windShare);
        vec2 along = cos(turn) * dir + sin(turn) * vec2(-dir.y, dir.x);
        vec2 across = vec2(-along.y, along.x);
        // Metres across / along the pattern's axis, from the cell's centre, plus the cell's offset
        vec2 d = p - centre;
        vec2 q = vec2(dot(d, across), dot(d, along)) + vec2(Hash21(cellId), Hash21(cellId + vec2(531.0, 77.0))) * 37.0;
        vec2 qdx = vec2(dot(dpdx, across), dot(dpdx, along)), qdy = vec2(dot(dpdy, across), dot(dpdy, along));
        vec2 travel = vec2(dot(v, across), dot(v, along)) * CYCLE;
        vec2 qa = q - travel * (t0 - 0.5), qb = q - travel * (t1 - 0.5);
        // Explicit gradients: the neighbouring pixel may sit in another cell (another rotation)
        vec2 sl = mix(textureGrad(waterRipples, qa * kl + o0, qdx * kl, qdy * kl).rg,
                      textureGrad(waterRipples, qb * kl + o1, qdx * kl, qdy * kl).rg, phase) * STRETCH;
        vec2 ss = vec2(0.0);                            // Averaged out by the mips once a tile is a pixel
        if (fineRipples) ss = mix(textureGrad(waterRipples, qa * ks + o0 * 1.7, qdx * ks, qdy * ks).rg,
                      textureGrad(waterRipples, qb * ks + o1 * 1.7, qdx * ks, qdy * ks).rg, phase) * STRETCH_SMALL;
        vec2 s = sl * 0.75 + ss * 0.3;                  // Across, along this cell's velocity
        slope += w * (s.x * across + s.y * along);
        weight2 += w * w;
    }
    slope /= sqrt(max(weight2, 1e-4));                  // Uncorrelated cells blended: one's contrast
    vec2 world = slope * gain;
    Ripples r;
    r.normal = normalize(vec3(-world.x, 1.0, -world.y));
    r.height = 0.5;
    vec2 fp = fwidth(p);
    float footprint = DetailFootprint(sqrt(max(fp.x * fp.y, 1e-12)));
    r.roughness = clamp(0.035 + footprint * 0.06 + gain * 0.05, 0.035, 0.45);
    return r;
}

// At a grazing angle the eye sees only the faces of the ripples turned up toward it, the troughs
// hide behind the crests: the surface reads as a blurred mirror. Their slope fades, its detail
// becomes roughness (else rays dip under the horizon in bands). Returns the factor (the caller
// flattens the larger waves with it too).
float FlattenAtGrazing(inout Ripples r, vec3 viewDir)
{
    float graze = clamp(viewDir.y * 4.0, 0.15, 1.0);
    r.normal = normalize(vec3(r.normal.x * graze, r.normal.y, r.normal.z * graze));
    r.roughness = min(r.roughness + (1.0 - graze) * 0.1, 0.45);
    return graze;
}

// Screen-space reflection: the reflected ray marched through the opaque scene's depth
// (sceneDepthMap) in growing steps, refined by bisection where it passes behind a surface, which
// gives its colour (refractionMap: the opaque scene). a = confidence (0 off screen, behind the
// camera, in the sky, or near the screen's edge: there the sky reflection stays). 'travelled':
// metres to the hit.
vec4 ScreenSpaceReflection(vec3 origin, vec3 dir, float roughness, out float travelled)
{
    // The ray in clip space is a straight line: no matrix per step
    vec4 c0 = viewProjection * vec4(origin, 1.0), cd = viewProjection * vec4(dir, 0.0);
    float t = 0.1, stepLength = 0.25;
    travelled = 0.0;
    for (int i = 0; i < 24; i++) {
        vec4 clip = c0 + cd * t;
        if (clip.w <= 0.05) break;
        vec2 uv = clip.xy / clip.w * 0.5 + 0.5;
        if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) break;
        float sceneDistance = LinearDepth(textureLod(sceneDepthMap, uv, 0.0).r);
        float behind = clip.w - sceneDistance;
        if (behind > 0.0 && behind < max(stepLength * 2.5, 0.5)) {
            float a = t - stepLength, b = t;
            for (int k = 0; k < 5; k++) {
                float m = (a + b) * 0.5;
                vec4 c = c0 + cd * m;
                if (c.w > LinearDepth(textureLod(sceneDepthMap, c.xy / c.w * 0.5 + 0.5, 0.0).r)) b = m; else a = m;
            }
            vec4 hit = c0 + cd * b;
            uv = hit.xy / hit.w * 0.5 + 0.5;
            if (textureLod(sceneDepthMap, uv, 0.0).r >= 1.0) break; // The sky
            travelled = b;
            float edge = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
            float confidence = smoothstep(0.0, 0.06, edge) * (1.0 - smoothstep(0.7, 1.0, float(i) / 24.0));
            // Rough water blurs it: a few taps around the hit
            vec2 r = vec2(roughness * 0.025) * vec2(screenSize.y / max(screenSize.x, 1.0), 1.0);
            vec3 colour = textureLod(refractionMap, uv, 0.0).rgb * 0.4
                        + (textureLod(refractionMap, uv + vec2(r.x, 0.0), 0.0).rgb + textureLod(refractionMap, uv - vec2(r.x, 0.0), 0.0).rgb
                         + textureLod(refractionMap, uv + vec2(0.0, r.y), 0.0).rgb + textureLod(refractionMap, uv - vec2(0.0, r.y), 0.0).rgb) * 0.15;
            return vec4(colour, confidence);
        }
        stepLength *= 1.22;
        t += stepLength;
    }
    return vec4(0.0);
}

// The planar mirror (Rendering/PlanarReflection.h) along the rippled ray. It is the scene mirrored
// about the water's plane: what the ray from this point reaches at distance t shows where the
// mirror image of that point lies on screen. Calm water looks up the same texel whatever t is; the
// more the ripples turn the ray the more t matters. It comes from the distance of what the mirror
// shows around there (alpha: exp(-distance / 100 m)), smoothed over a few texels, in a few steps
// toward the point where the ray is as far as that. Marching the ray to the exact leaf it meets
// is no better to look at and far worse in motion: next to it another ray slips through a gap and
// lands elsewhere, so silhouettes frayed into fringes, others every frame. Smooth, neighbouring
// pixels look at neighbouring texels, and the filter below does the edges.
// 'travelled': metres to what it mirrors. Returns the colour and how much of it the mirror has (less
// where the ray leaves its picture: held at the edge, one row of texels ran down the water in stripes).
float MirroredDistance(float a, float viewDepth, float depthRate)
{
    return clamp((-100.0 * log(max(a, 1e-6)) - viewDepth) / max(depthRate, 0.2), 0.0, 1400.0);
}

vec4 PlanarReflectionColour(sampler2D mirror, vec4 plane, mat4 camera, vec3 reflected, mat2x3 posDelta, mat2x3 dirDelta, vec3 viewDir, float roughness, float dist, float skyDistance, out float travelled)
{
    vec3 pn = plane.xyz;  // The point and the ray, mirrored across the plane
    vec3 ro = surfacePos - 2.0 * (dot(pn, surfacePos) + plane.w) * pn;
    vec3 rd = reflected - 2.0 * dot(reflected, pn) * pn;
    vec4 c0 = camera * vec4(ro, 1.0), cd = camera * vec4(rd, 0.0);
    vec2 texels = vec2(textureSize(mirror, 0));
    float smoothLevel = clamp(log2(texels.y / 45.0), 0.0, 5.0);     // The same share of the view at any size

    vec2 own = clamp(c0.xy / max(c0.w, 1e-3) * 0.5 + 0.5, vec2(0.001), vec2(0.999));
    // A ray turned lower than flat water sends it does not see past what stands there: under a bank's
    // foot the mirror has no ground, but the sky behind it, and it came up in white slivers along the
    // shore. (Looked up a little higher on the bank: clear of that gap)
    float bank = textureLod(mirror, vec2(own.x, max(own.y - 6.0 / texels.y, 0.001)), 2.0).a
               * smoothstep(0.0, 0.015, viewDir.y - reflected.y);
    float a = max(textureLod(mirror, own, smoothLevel).a, bank);
    for (int k = 0; k < 3; k++) {
        vec4 c = c0 + cd * MirroredDistance(a, c0.w, cd.w);
        vec2 at = clamp(c.xy / max(c.w, 1e-3) * 0.5 + 0.5, vec2(0.001), vec2(0.999));
        a = max(mix(a, textureLod(mirror, at, smoothLevel).a, 0.7), bank);  // (All the way could swing to and fro)
    }
    float t = MirroredDistance(a, c0.w, cd.w);
    vec4 hit = c0 + cd * t;
    vec2 ndc = hit.xy / max(hit.w, 1e-3);
    vec2 uv = clamp(ndc * 0.5 + 0.5, vec2(0.001), vec2(0.999));
    // A little past the picture (a ripple's ray, up over the trees at the bank) its edge is still the
    // best guess, the more blurred the farther out; what stands in for the mirror would show the open
    // sky there, in white slivers
    vec2 beyond = max(abs(ndc) - 1.0, 0.0);
    float past = max(beyond.x, beyond.y);
    float has = hit.w > 0.1 ? 1.0 - smoothstep(0.35, 1.1, past) : 0.0;

    // Ripples larger than a pixel swing the ray from one pixel to the next: all the mirror shows
    // between the two belongs to this pixel, one point of it would sparkle. The footprint is the
    // neighbours' rays taken to the same distance (texels)
    mat2 foot;
    for (int k = 0; k < 2; k++) {
        vec3 dp = posDelta[k] + dirDelta[k] * t;
        vec4 dc = camera * vec4(dp - 2.0 * dot(pn, dp) * pn, 0.0);
        foot[k] = (dc.xy - ndc * dc.w) / max(hit.w, 1e-3) * 0.5 * texels;
    }
    // Ripples smaller than a pixel spread the reflected ray: the blur grows with the distance to
    // what it mirrors (sharp where a rock meets the water) and is drawn out vertically at grazing
    // angles (a facet's tilt swings the ray twice as far up or down, but hardly sideways): the
    // streaks of lights over water
    float spread = 2.0 * roughness * roughness * (t / (t + dist));
    vec2 blur;
    blur.y = clamp(spread * abs(projection[1][1]) * 0.5 * texels.y, 1.0, 0.05 * texels.y);
    blur.x = max(blur.y * max(viewDir.y, 0.12), 1.0);
    blur = max(blur, vec2(min(past * 0.35, 0.1) * texels.y));
    // Both as one ellipse, the sum of their covariances: its axes for the anisotropic filter
    float xx = foot[0].x * foot[0].x + foot[1].x * foot[1].x + blur.x * blur.x;
    float yy = foot[0].y * foot[0].y + foot[1].y * foot[1].y + blur.y * blur.y;
    float xy = foot[0].x * foot[0].y + foot[1].x * foot[1].y;
    float middle = 0.5 * (xx + yy), radius = sqrt(max(0.25 * (xx - yy) * (xx - yy) + xy * xy, 0.0));
    float turn = radius > 1e-3 * middle ? 0.5 * atan(2.0 * xy, xx - yy) : 0.0;
    vec2 axis = vec2(cos(turn), sin(turn));
    float longest = 0.12 * texels.y;
    vec2 major = axis * min(sqrt(middle + radius), longest) / texels;
    vec2 minor = vec2(-axis.y, axis.x) * min(sqrt(max(middle - radius, 1.0)), longest) / texels;
    vec3 colour = textureGrad(mirror, uv, major, minor).rgb;

    // The fog on the way there: to what is seen at that point, not around it (a tree in the fog
    // stands out against the sky by its distance), over the ripples' footprint only
    float shown = textureGrad(mirror, uv, foot[0] / texels, foot[1] / texels).a;
    travelled = min(MirroredDistance(shown, c0.w, cd.w), skyDistance);
    return vec4(colour * mix(SkyReflectionLevel(), 1.0, smoothstep(0.0, 0.01, shown)), has);
}

// How much of the sun this point of the water sees past the trees and hills far off, beyond the
// shadow maps: a low sun behind a forest glittered on the lake as if there were none. The mirror has
// them: mirrored across the plane, the ray toward the sun runs through its image, and is blocked
// where the mirror shows something about as far away as the ray is there.
float SunBlocked(sampler2D mirror, vec4 plane, mat4 camera, float share, vec3 sunDir)
{
    vec3 pn = plane.xyz;
    float above = dot(pn, surfacePos) + plane.w;
    share *= 1.0 - smoothstep(2.0, 5.0, abs(above));
    if (share <= 0.0) return 0.0;
    vec3 ro = surfacePos - 2.0 * above * pn;
    vec3 rd = sunDir - 2.0 * dot(sunDir, pn) * pn;
    vec4 c0 = camera * vec4(ro, 1.0), cd = camera * vec4(rd, 0.0);
    const int STEPS = 14;
    const float GROWTH = 1.32;
    float blocked = 0.0, t = 18.0;
    for (int k = 0; k < STEPS; k++) {
        vec4 c = c0 + cd * t;
        if (c.w > 0.5) {
            vec2 uv = c.xy / c.w * 0.5 + 0.5;
            if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) break;
            float a = textureLod(mirror, uv, 1.0).a;
            float shown = -100.0 * log(max(a, 1e-6));   // View depth of what stands there
            float reach = cd.w * t * (GROWTH - 1.0) + 6.0;
            blocked = max(blocked, smoothstep(0.0, 0.02, a) * (1.0 - smoothstep(reach * 0.6, reach * 1.2, abs(shown - c.w))));
        }
        t *= GROWTH;
    }
    return blocked * share;
}

float SunPastTheBanks(vec3 sunDir)
{
    if (sunDir.y > 0.5 || sunDir.y <= 0.0) return 1.0;
    return 1.0 - SunBlocked(reflectionMap, waterMirrorPlane[0], waterMirrorViewProj[0], waterMirrorShare.x, sunDir)
               - SunBlocked(reflectionMapBefore, waterMirrorPlane[1], waterMirrorViewProj[1], waterMirrorShare.y, sunDir);
}

// What the water mirrors for normal N: near the height the planar mirror was rendered for, that
// mirror (the whole scene, off screen too), or two of them while one fades into the other; elsewhere
// the opaque scene by screen-space reflection, over the camera's surroundings and the sky along the
// reflected ray. All of it changes over gradually, in space and in time: nothing the mirror knows and
// the rest does not may be there in one frame, or one pixel, and gone in the next.
// The ray never goes lower than flat water would send it, or than 0.03 above the horizon: a ripple
// turned toward the eye at a grazing angle would send it down into the water, where it would see the
// next wave, as good as what lies just above the horizon. Hazed by the fog between the water and what
// it mirrors (the view's fog stops at fogRange, so does this).
vec3 WaterReflection(vec3 N, vec3 viewDir, float roughness, float dist)
{
    vec3 reflected = reflect(-viewDir, N);
    // Kept just above the water's own surface, not the world's horizontal: a river rises 2-4 %
    // upstream, and a ray kept only 0.03 above level, aimed upstream at a grazing angle, went into
    // the rising water - it met nothing and mirrored bright sky, in bars under the far bank
    // (upstream only).
    vec3 surfaceUp = normalize(NormalWorld);
    if (!(surfaceUp.y > 0.5)) surfaceUp = vec3(0.0, 1.0, 0.0);
    // At a more grazing view than that the flat water's own reflection is the limit: a fixed one
    // aimed over the far bank, which was missing from the water in front of it
    float lowest = clamp(viewDir.y, 0.003, 0.03);
    reflected = normalize(vec3(reflected.x, max(reflected.y, lowest), reflected.z));
    lowest = clamp(dot(viewDir, surfaceUp), 0.003, 0.03);
    reflected = normalize(reflected + surfaceUp * max(lowest - dot(reflected, surfaceUp), 0.0));

    // How the ray differs in the neighbouring pixels (here: derivatives need uniform control flow)
    mat2x3 posDelta = mat2x3(dFdx(surfacePos), dFdy(surfacePos)), dirDelta = mat2x3(dFdx(reflected), dFdy(reflected));

    float skyFog = max(fogRange - dist, 0.0);
    float reflectance = 0.02 + 0.98 * pow(1.0 - max(dot(N, viewDir), 0.0), 5.0);

    // (The ray is followed through the mirror from where this water really is, so it holds for the pools
    // above and below as well, as far as the mirror has what stands around them: reflection_clip.glsl)
    vec4 sum = vec4(0.0);       // Colour and share
    float sumTravelled = 0.0;   // How far the reflected light came (fog along it)
    for (int k = 0; k < 2; k++) {
        float share = waterMirrorShare[k] * (1.0 - smoothstep(4.0, 13.0, abs(dot(waterMirrorPlane[k].xyz, surfacePos) + waterMirrorPlane[k].w)));
        if (share <= 0.0) continue;
        float way;
        vec4 shown = k == 0
            ? PlanarReflectionColour(reflectionMap, waterMirrorPlane[0], waterMirrorViewProj[0], reflected, posDelta, dirDelta, viewDir, roughness, dist, skyFog, way)
            : PlanarReflectionColour(reflectionMapBefore, waterMirrorPlane[1], waterMirrorViewProj[1], reflected, posDelta, dirDelta, viewDir, roughness, dist, skyFog, way);
        share *= shown.a;
        sum += vec4(shown.rgb, 1.0) * share;
        sumTravelled += way * share;
    }

    float left = 1.0 - sum.a;
    if (left > 0.01) {
        // The sky, or the camera's surroundings where they cover it (banks, trees beside or behind
        // the view: what screen-space reflection can't reach, off screen and far away)
        vec3 other = textureLod(skybox, reflected, 1.5 + roughness * 6.0).rgb * SkyReflectionLevel();
        float otherTravelled = skyFog;
        if (cameraProbeValid == 1) {
            vec4 around = textureLod(cameraProbe, reflected, 1.5 + roughness * 6.0);
            other = mix(other, around.rgb, clamp(around.a, 0.0, 1.0));
        }
        // Banks, rocks, trees on screen (skipped where the reflection barely shows: seen from
        // above, Fresnel ~2 %, or far away)
        float shows = smoothstep(0.05, 0.09, reflectance) * (1.0 - smoothstep(100.0, 150.0, dist));
        if (shows > 0.0) {
            float hitDistance;
            vec4 ssr = ScreenSpaceReflection(surfacePos + N * 0.02, reflected, roughness, hitDistance);
            ssr.a *= shows;
            other = mix(other, ssr.rgb, ssr.a);
            otherTravelled = mix(otherTravelled, min(hitDistance, skyFog), ssr.a);
        }
        sum += vec4(other, 1.0) * left;
        sumTravelled += otherTravelled * left;
    }
    return FogReflection(sum.rgb / max(sum.a, 1e-4), surfacePos, reflected, sumTravelled / max(sum.a, 1e-4));
}
