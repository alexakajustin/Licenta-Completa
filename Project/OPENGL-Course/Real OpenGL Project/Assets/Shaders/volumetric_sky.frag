#version 460

/**
 * @file volumetric_sky.frag
 * @brief Sky, high ice clouds and the ray-marched volumetric clouds.
 *
 * The volumetric clouds live in a shell 1.2-4 km above a spherical ground (so the layer bends down
 * to the horizon); cloud_common.glsl says how dense they are. Per pixel the view ray is marched:
 *  - through empty sky by leaps: the clouds' smooth hull knows how far away it is,
 *  - inside, by steps much shorter than the distance light needs to fade, so a cloud's surface is
 *    resolved instead of sliced into the step positions; they grow with the distance,
 *  - every lookup picks its mip from the pixel's footprint there, stretched along grazing rays
 *    (textureLod: implicit derivatives are undefined inside the march's divergent loop).
 * Light, as radiance per unit sun illuminance:
 *  - the sun once scattered: a march toward the sun (Beer) and a two-lobed phase, the bright rim of
 *    a cloud in front of the sun,
 *  - the sun scattered many times: octaves, each reaching deeper and flatter (Wrenninge 2013; as in
 *    Hillaire's "Physically Based Sky, Atmosphere and Cloud Rendering in Frostbite", 2016). It
 *    makes a sunlit side white; the skin, too thin to scatter back much, stays darker ("powder"),
 *  - the sky from above and the sunlit ground from below, each kept out by the cloud's own depth
 *    (Schneider, "Nubis, Evolved", 2022): grey bases, dark creases between billows,
 *  - energy-conserving integration (Hillaire 2016),
 *  - the air between the camera and the clouds.
 * With the physical atmosphere (atmosphere_common.glsl, Rendering/Atmosphere.h) the sky's colour
 * comes from its sky-view LUT, the sun lights each cloud sample through the air above that very
 * point (still lit, pink, while the ground is already in the planet's shadow), the clouds' sky
 * light is the sky's own, and the air between the camera and the clouds is marched for real.
 * The march is jittered per pixel and per frame; sky_temporal.frag accumulates the frames.
 * Output alpha = what gets through the clouds (masks the god rays, the sun's disc and the stars,
 * which sky_composite.frag draws at full resolution).
 */

layout(location = 0) out vec4 FragColor;
layout(location = 1) out float CloudDistance; ///< For sky_temporal.frag: where this pixel's cloud is, 0 = clear sky

in vec2 TexCoord;
in vec3 WorldDir; ///< Ray direction mapping into 3D space.

uniform int cloudsEnabled;     ///< Set to 1 if clouds are drawn.
uniform float footprintScale;  ///< Below 1: many frames, each through other points, make one finer image (SkyPass)
uniform int jitterFrame;       ///< Frame counter for the temporal jitter (constant = static pattern).
#include "cloud_common.glsl"   // Density of the clouds (shared with the cloud shadow map)
#include "atmosphere_common.glsl"
uniform int physicalAtmosphere; ///< 1: the sky and the light on the clouds from the atmosphere LUTs
uniform vec3 cameraWorldPos;    ///< The real camera (invView may be a cubemap face at the origin)

uniform vec3 sunDir;   ///< Direction vector pointing towards the sun.
uniform vec3 sunColor; ///< RGB intensity color of the sun light source.
uniform mat4 invView;  ///< Camera-to-world (translation = camera position).

uniform vec3 zenithDay;
uniform vec3 horizonDay;
uniform vec3 zenithSunset;
uniform vec3 horizonSunset;
uniform vec3 zenithNight;
uniform vec3 horizonNight;

const float PI = 3.14159265;
const float MAX_MARCH = 45000.0;    // Along the ray through the shell (grazing rays cross far more)
const int   MAX_ITERATIONS = 150;
const int   LIGHT_STEPS = 6;
const float DETAIL_FADE = 26000.0;  // Beyond this the fine detail is sub-pixel: skipped
const float CIRRUS_ALTITUDE = 8500.0;

vec3 gCamPos;
float gPixelAngle; // Radians covered by one pixel (sets the mip of every lookup)

// How much cloud one pixel covers at distance `dist` of point p: grazing rays near the horizon
// cross the layer at a shallow angle, so a pixel spans far more along the ray than across it.
// Sampled finer than that, the noise aliases into bright horizontal streaks.
float Footprint(vec3 p, vec3 dir, float dist)
{
    float grazing = abs(dot(dir, normalize(p - vec3(0.0, -EARTH_RADIUS, 0.0))));
    return dist * gPixelAngle * min(1.0 / max(grazing, 1e-3), 1.6);
}

// Density of a view sample: the billows, then the fine detail where it can matter (near the skin)
float CloudDensity(vec3 q, CloudHullSample h, float dist, float footprint, out float inside)
{
    vec4 noise;
    inside = CloudBillows(q, h, footprint, noise);
    float reach = CloudDetailDepth();
    if (inside <= 0.0) return 0.0;
    if (inside < reach + CLOUD_SKIN) {
        float weight = 1.0 - smoothstep(DETAIL_FADE * 0.5, DETAIL_FADE, dist);
        float carve = 0.45;
        if (weight > 0.0) carve = mix(carve, CloudDetail(q, noise, h.above, footprint), weight);
        inside -= reach * carve;
    }
    // Close by the skin is as crisp as the small lumps it covers
    return CloudSkin(inside, h.above, mix(16.0, CLOUD_SKIN, smoothstep(800.0, 9000.0, dist)));
}

float HenyeyGreenstein(float cosTheta, float g)
{
    float g2 = g * g;
    return (1.0 - g2) / (4.0 * PI * pow(1.0 + g2 - 2.0 * g * cosTheta, 1.5));
}

// Sun light after crossing the atmosphere: low sun -> long air path -> red/orange
vec3 SunTransmittance(vec3 toSun)
{
    float airMass = 1.0 / max(toSun.y + 0.06, 0.035);
    return exp(-vec3(0.05, 0.14, 0.24) * airMass);
}

vec3 SkyGradient(vec3 dir, vec3 toSun, float sunsetFactor, float nightFactor)
{
    float h = max(dir.y, 0.0);
    vec3 zenithColor = mix(mix(zenithDay, zenithSunset, sunsetFactor), zenithNight, nightFactor);
    vec3 horizonColor = mix(mix(horizonDay, horizonSunset, sunsetFactor), horizonNight, nightFactor);
    vec3 sky = mix(horizonColor, zenithColor, pow(h, 0.45));
    // Warm glow around the sun (strong at sunset), and below the horizon fade to haze
    float mu = max(dot(dir, toSun), 0.0);
    sky += SunTransmittance(toSun) * sunColor * (pow(mu, 6.0) * 0.35 + pow(mu, 64.0) * 0.6) * (1.0 - nightFactor);
    sky = mix(sky, horizonColor * 0.85, smoothstep(0.0, 0.25, -dir.y));
    return sky;
}

// Interleaved gradient noise (Jimenez 2014) over the image; from frame to frame each pixel goes on
// by the golden ratio, so any few frames in a row cover its range evenly and their mean is smooth
float Jitter(float salt)
{
    vec2 jp = gl_FragCoord.xy + vec2(47.0, 17.0) * salt;
    return fract(52.9829189 * fract(dot(jp, vec2(0.06711056, 0.00583715))) + 0.61803399 * float(jitterFrame % 1024));
}

// Optical depth toward the sun, in growing steps: the first billows count, then the bulk
float SunDepth(vec3 q, float altitude, vec2 region, float dist, float footprint, vec3 toSun, float jitter, int steps)
{
    float depth = 0.0, len = 24.0, t = 0.0;
    for (int j = 0; j < steps; j++) {
        float s = t + len * (0.25 + 0.6 * jitter);
        float a = altitude + toSun.y * s;
        if (a > CLOUD_BOTTOM + region.y + 60.0 || a < CLOUD_BOTTOM) break;
        vec3 lq = q + toSun * s;
        lq.xz += vec2(1.0, 0.35) * toSun.y * s * 0.16; // CloudSpace's lean, higher up
        CloudHullSample h = CloudHull(lq, a, region, footprint);
        // The nearest steps see the fine billows too: they shade one another
        float inside;
        if (j < 2 && dist < 14000.0) depth += CloudDensity(lq, h, dist, footprint + len * 0.25, inside) * len;
        else depth += CloudDensityCoarse(lq, h, footprint + len * 0.5) * len;
        t += len;
        len *= 2.0;
    }
    return depth * SIGMA;
}

// High ice clouds: a thin sheet of combed fibres (one look, no march)
vec4 Cirrus(vec3 dir, float mu, vec3 sunThere, vec3 skyAbove, vec3 skyBehind)
{
    if (cloudsHigh <= 0.001 || dir.y < 0.015) return vec4(0.0);
    float t = RaySphere(gCamPos, dir, EARTH_RADIUS + CIRRUS_ALTITUDE).y;
    vec3 p = gCamPos + dir * t;
    vec2 xz = p.xz + gWind.xz * 1.6;
    xz = mat2(0.86, -0.5, 0.5, 0.86) * xz; // Combed across the lower clouds' wind
    float lod = max(log2(t * gPixelAngle / max(dir.y, 0.05) / WEATHER_TEXEL), 0.0);
    float patches = textureLod(cloudWeather, xz / 95000.0, lod - 1.7).b;
    vec2 fibre = textureLod(cloudWeather, xz / 38000.0 + vec2(patches * 0.05), lod - 0.3).ab;
    float fine = textureLod(cloudWeather, xz * vec2(1.0, 1.3) / 9000.0 + 0.37, lod + 1.7).a;
    float cover = smoothstep(1.0 - cloudsHigh * 1.05, 1.35 - cloudsHigh * 0.55, patches);
    float d = cover * pow(clamp(fibre.x * 0.75 + fine * 0.35, 0.0, 1.0), 1.6) * mix(0.5, 1.0, fibre.y);
    // The sheet is seen at a slant: more ice along the ray, up to a point
    float opacity = 1.0 - exp(-d * 0.55 / max(dir.y, 0.22));
    // Ice scatters strongly forward: veils glow around the sun
    float phase = mix(HenyeyGreenstein(mu, 0.82), HenyeyGreenstein(mu, 0.1), 0.55) + 0.05;
    vec3 light = sunThere * phase + skyAbove * 0.7;
    // Into the horizon's haze with the distance
    float haze = 1.0 - exp(-t / 90000.0);
    return vec4(mix(light, skyBehind, haze) * opacity, opacity);
}

void main()
{
    vec3 dir = normalize(WorldDir);
    // Before any branch: derivatives are only defined in uniform control flow
    gPixelAngle = max(length(fwidth(dir)) * 0.7 * (footprintScale > 0.0 ? footprintScale : 1.0), 1e-5);
    vec3 toSun = normalize(sunDir);
    gCamPos = vec3(invView[3]);
    gCamPos.y = max(gCamPos.y, 0.0);

    // smoothstep is undefined for edge0 >= edge1, so the descending ramps are written as 1 - smoothstep
    float sunsetFactor = 1.0 - smoothstep(-0.1, 0.5, toSun.y);
    float nightFactor = 1.0 - smoothstep(-0.5, -0.1, toSun.y);

    bool physical = physicalAtmosphere == 1;
    vec3 atmoCam = vec3(cameraWorldPos.x, max(cameraWorldPos.y, 1.0), cameraWorldPos.z);
    vec3 night = vec3(0.0); // The night keeps a floor: the gradient's night colours (moonlight, airglow)
    vec3 sky;
    float mu = dot(dir, toSun);
    if (physical) {
        night = pow(mix(horizonNight, zenithNight, pow(max(dir.y, 0.0), 0.45)), vec3(2.2)) * nightFactor;
        night *= mix(0.35, 1.0, smoothstep(-0.05, 0.0, dir.y)); // The land under it is darker still
        sky = AtmoSkyRadiance(dir, atmoCam, toSun);
        // Close around the sun the haze's glow is steeper than the look-up table is fine (rings):
        // marched here
        float glow = smoothstep(0.93, 0.975, mu);
        if (glow > 0.0 && toSun.y > -0.12) sky = mix(sky, AtmoSkyMarch(dir, atmoCam, toSun, 20), glow);
        sky = sky * sunIlluminance + night;
    } else {
        sky = SkyGradient(dir, toSun, sunsetFactor, nightFactor);
    }

    vec3 color = sky;
    float cloudTransmittance = 1.0;
    CloudDistance = 0.0;

    if (cloudsEnabled == 1)
    {
        CloudSetup();

        // What the clouds see of the sky above them, and of the ground below
        vec3 sunLight, skyAbove, groundBelow;
        if (physical) {
            vec3 side = normalize(vec3(-toSun.x, 0.35, -toSun.z));
            vec3 toward = normalize(vec3(toSun.x, 0.5, toSun.z));
            skyAbove = (AtmoSkyRadiance(vec3(0.0, 1.0, 0.0), atmoCam, toSun) * 0.4
                      + AtmoSkyRadiance(side, atmoCam, toSun) * 0.35
                      + AtmoSkyRadiance(toward, atmoCam, toSun) * 0.25) * sunIlluminance
                      + pow(zenithNight, vec3(2.2)) * nightFactor * 2.0;
            sunLight = sunIlluminance * AtmoSunlight(AtmoRadius(atmoCam), toSun.y);
            groundBelow = groundSeen * (sunLight * max(toSun.y, 0.0) / PI + skyAbove);
        } else {
            skyAbove = SkyGradient(vec3(0.0, 1.0, 0.0), toSun, sunsetFactor, nightFactor) * 0.7
                     + SkyGradient(normalize(vec3(-toSun.x, 0.3, -toSun.z)), toSun, sunsetFactor, nightFactor) * 0.3;
            sunLight = sunColor * SunTransmittance(toSun) * (1.0 - nightFactor) * 6.0;
            groundBelow = skyAbove * 0.4;
        }

        // What lights the clouds: the sun as long as it reaches the highest of them, then the moon
        // (which stands higher the deeper the sun is: sky_composite.frag draws it there)
        vec3 toLight = toSun, illuminance = sunIlluminance;
        if (physical && toSun.y < -0.14) {
            toLight = AtmoMoonDirection(toSun);
            illuminance = vec3(0.48, 0.68, 1.0) * 0.009 * smoothstep(0.14, 0.26, -toSun.y);
        }
        float muLight = dot(dir, toLight);

        vec3 sunHigh = physical ? illuminance * AtmoSunlight(ATMO_BOTTOM + CIRRUS_ALTITUDE, toLight.y) : sunLight;
        vec4 ice = Cirrus(dir, muLight, sunHigh, skyAbove, sky);
        color = color * (1.0 - ice.a) + ice.rgb;
        cloudTransmittance = 1.0 - ice.a;
        // The veils drift 1.6 times as fast as the clouds below: seen from here, like clouds this near
        if (ice.a > 0.02) CloudDistance = CIRRUS_ALTITUDE / max(dir.y, 0.015) / 1.6;

        // March segment through the cloud shell
        vec2 inner = RaySphere(gCamPos, dir, EARTH_RADIUS + CLOUD_BOTTOM);
        vec2 outer = RaySphere(gCamPos, dir, EARTH_RADIUS + CLOUD_TOP);
        float altitude0 = gCamPos.y;
        float tStart = altitude0 < CLOUD_BOTTOM ? max(inner.y, 0.0) : (altitude0 > CLOUD_TOP ? max(outer.x, 0.0) : 0.0);
        float tEnd = altitude0 > CLOUD_TOP && outer.x < 0.0 ? -1.0 : outer.y;
        if (altitude0 > CLOUD_BOTTOM && inner.x > 0.0) tEnd = min(tEnd, inner.x);
        // Below the ground horizon the ray hits the planet before the clouds
        vec2 ground = RaySphere(gCamPos, dir, EARTH_RADIUS);
        if (ground.x > 0.0 && altitude0 < CLOUD_BOTTOM) tEnd = -1.0;
        tEnd = min(tEnd, tStart + MAX_MARCH);

        if (tEnd > tStart && tStart < 150000.0)
        {
            // The phase does not change along the ray: once per pixel. A sharp peak for the rim
            // around the sun, a broad forward lobe, a little back toward it
            float once = HenyeyGreenstein(muLight, 0.88) * 0.22 + HenyeyGreenstein(muLight, 0.55) * 0.48 + HenyeyGreenstein(muLight, -0.3) * 0.3;
            float flatter = mix(HenyeyGreenstein(muLight, 0.35), 1.0 / (4.0 * PI), 0.4);
            // Seen with the sun behind the camera, thin skins look dark; looking into the sun they glow
            float powderAmount = (1.0 - smoothstep(-0.3, 0.6, muLight)) * 0.55 + 0.25;

            float jitter = Jitter(0.0);
            float lightJitter = Jitter(1.0);

            vec3 scattered = vec3(0.0);
            float transmittance = 1.0;
            float depthSum = 0.0, depthWeight = 0.0; // Where the cloud is (for the haze)

            float t = tStart;
            float fineStep = clamp(13.0 + t * 0.0056, 13.0, 260.0);
            t += fineStep * jitter;
            vec2 region = vec2(0.0);
            vec3 sunHere = sunLight;
            bool sunKnown = false;
            float emptyAt = tStart; // The last point known to lie outside the clouds
            bool wasEmpty = true;

            for (int i = 0; i < MAX_ITERATIONS; i++)
            {
                if (t > tEnd || transmittance < 0.015) break;
                fineStep = clamp(13.0 + t * 0.0056, 13.0, 260.0);
                vec3 p = gCamPos + dir * t;
                float altitude = CloudAltitude(p);
                float footprint = Footprint(p, dir, t);
                region = CloudRegion(p);
                vec3 q = CloudSpace(p, altitude);
                CloudHullSample h = CloudHull(q, altitude, region, footprint);

                float outside = -(h.depth + CloudMargin(h));
                if (outside >= 0.0) {
                    // Leap to where the hull may begin (a little short of it: its depth is a guess)
                    emptyAt = t;
                    wasEmpty = true;
                    t += clamp(outside * 0.5, fineStep, 1000.0);
                    continue;
                }

                float inside;
                float density = CloudDensity(q, h, t, footprint, inside);
                if (density <= 0.002) {
                    emptyAt = t;
                    wasEmpty = true;
                    t += fineStep * 1.35;
                    continue;
                }
                if (wasEmpty) {
                    // Entered since the last step: find the surface and go on from there. (Taking the
                    // cloud from wherever the step fell, the same on every pixel of a row, drew
                    // shelves across distant clouds)
                    wasEmpty = false;
                    float outT = emptyAt, inT = t;
                    for (int k = 0; k < 4; k++) {
                        float m = 0.5 * (outT + inT);
                        vec3 mp = gCamPos + dir * m;
                        float ma = CloudAltitude(mp), inM;
                        vec3 mq = CloudSpace(mp, ma);
                        CloudHullSample mh = CloudHull(mq, ma, region, footprint);
                        if (mh.depth + CloudMargin(mh) > 0.0 && CloudDensity(mq, mh, m, footprint, inM) > 0.002) inT = m;
                        else outT = m;
                    }
                    t = outT + fineStep * 0.5 * jitter;
                    p = gCamPos + dir * t;
                    altitude = CloudAltitude(p);
                    q = CloudSpace(p, altitude);
                    h = CloudHull(q, altitude, region, footprint);
                    density = CloudDensity(q, h, t, footprint, inside);
                }
                // Steps in thick cloud may be longer once little of it is still seen
                float stepLen = fineStep * mix(1.8, 1.0, transmittance);

                float sunDepth = SunDepth(q, altitude, region, t, footprint, toLight, lightJitter, transmittance > 0.25 ? LIGHT_STEPS : LIGHT_STEPS - 2);
                // The sun at this very cloud: through the air above it (at 2 km it still shines
                // after sunset on the ground)
                if (physical && !sunKnown) {
                    vec3 wp = p + vec3(0.0, atmoCam.y - gCamPos.y, 0.0);
                    sunHere = illuminance * AtmoSunlight(AtmoRadius(wp), dot(AtmoUp(wp), toLight));
                    sunKnown = true;
                }

                float powder = 1.0 - powderAmount * exp(-(max(inside, 0.0) / 60.0 + sunDepth * 0.6));
                float many = exp(-sunDepth * 0.33) * 1.3 * flatter
                           + (exp(-sunDepth * 0.11) * 1.15 + exp(-sunDepth * 0.03) * 0.42) / (4.0 * PI);
                vec3 S = sunHere * (once * exp(-sunDepth) + many * powder);

                // The open sky reaches the outside of a cloud and its top; the ground its base
                float up = clamp(h.above / h.thickness, 0.0, 1.0);
                float open = exp(-max(h.depth, 0.0) / 260.0);
                S += skyAbove * mix(0.35, 1.0, up) * mix(0.30, 1.0, open)
                   + groundBelow * (1.0 - up) * mix(0.4, 0.9, open);

                float stepT = exp(-density * SIGMA * stepLen);
                // Energy-conserving integration of in-scattering over the step
                float absorbed = transmittance * (1.0 - stepT);
                scattered += absorbed * S;
                depthSum += absorbed * t;
                depthWeight += absorbed;
                transmittance *= stepT;
                t += stepLen;
            }

            // Nothing is left behind a cloud this thick
            transmittance = clamp((transmittance - 0.015) / 0.985, 0.0, 1.0);

            if (depthWeight > 1e-4) {
                // Aerial perspective: distant clouds fade into the horizon haze, by where they are
                float cloudDist = depthSum / depthWeight;
                if (physical) {
                    // The air between the camera and the cloud: the cloud's light dims and takes the
                    // air's colour on the way
                    vec3 airL, airT;
                    AtmoIntegrate(atmoCam, dir, cloudDist, toSun, 8, Jitter(2.0), airL, airT);
                    scattered = scattered * airT + (airL * sunIlluminance + night * (1.0 - airT)) * (1.0 - transmittance);
                } else {
                    float haze = 1.0 - exp(-cloudDist * 0.000022);
                    vec3 horizonColor = mix(mix(horizonDay, horizonSunset, sunsetFactor), horizonNight, nightFactor);
                    scattered = mix(scattered, horizonColor * (1.0 - transmittance), haze * 0.85);
                }
                // The farthest clouds melt into the sky behind them instead of ending on a line
                float gone = smoothstep(tStart + MAX_MARCH * 0.55, tStart + MAX_MARCH, cloudDist);
                transmittance = mix(transmittance, 1.0, gone);
                scattered *= 1.0 - gone;
                color = color * transmittance + scattered;
                cloudTransmittance *= transmittance;
                if (transmittance < 0.95) CloudDistance = cloudDist;
            }
        }
    }

    // Gentle tone curve keeps bright cloud tops from clipping to flat white
    if (physical) color = AtmoEncode(color); // Linear light into the scene's encoding
    else color = color / (1.0 + max(max(color.r, color.g), color.b) * 0.15);
    FragColor = vec4(color, cloudTransmittance);
}
