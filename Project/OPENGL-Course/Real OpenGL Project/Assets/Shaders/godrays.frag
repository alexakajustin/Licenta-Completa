#version 460

out vec4 FragColor;

in vec2 TexCoord;
in vec3 WorldDir;

uniform sampler2D depthMap;
uniform sampler2D cloudMask;  // Accumulated sky, alpha = cloud transmittance
uniform int useCloudMask;     // 0 = no volumetric clouds (open sky everywhere)
uniform vec3 sunDir; // Direction TO the sun
uniform int skyDrawsSun;      // 1 = the sky already has a sun of the right size (sky_composite.frag)
uniform vec3 sunColor;
uniform mat4 projection;
uniform mat4 view;

uniform float exposure;
uniform float decay;
uniform float density;
uniform float weight;
uniform float sunRays;        // Strength of the fine rays around the sun itself
uniform float sunSize;        // Its disc, times the real sun's

const int NUM_SAMPLES = 80;

// How much sun light gets through the sky at uv: blocked by geometry, attenuated by clouds,
// so the radial blur turns the gaps between clouds into crepuscular rays
float SkyLight(vec2 uv)
{
    if (texture(depthMap, uv).r < 1.0) return 0.0;
    return useCloudMask == 1 ? texture(cloudMask, uv).a : 1.0;
}

float Hash1(float n) { return fract(sin(n * 127.1 + 11.7) * 43758.5453); }

// Smooth noise around a circle, 'cells' of it
float Around(float turn, float cells)
{
    float x = turn * cells, i = floor(x), f = x - i;
    f = f * f * (3.0 - 2.0 * f);
    return mix(Hash1(mod(i, cells) + cells), Hash1(mod(i + 1.0, cells) + cells), f);
}

// The rays an eye (its lens' fibres) or an aperture draws around the sun: fine needles of all
// lengths, a few long ones among them. As strong as the part of the disc that can be seen, so they
// flare up when it comes out from behind a tree or a cloud
vec3 SunRays(vec2 sunUV)
{
    vec2 aspect = vec2(textureSize(depthMap, 0));
    aspect /= aspect.y;
    float unit = abs(projection[1][1]) * 0.5;               // Screen heights per radian
    float disc = 0.0047 * sunSize * unit;
    float seen = 0.0;
    for (int k = 0; k < 16; k++) {
        float a = float(k) * 2.39996, d = sqrt((float(k) + 0.5) / 16.0) * disc;
        vec2 uv = sunUV + vec2(cos(a), sin(a)) * d / aspect;
        if (all(greaterThan(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0)))) seen += SkyLight(uv) / 16.0;
    }
    if (seen <= 0.001) return vec3(0.0);
    vec2 v = (TexCoord - sunUV) * aspect;
    float degrees = length(v) / unit * 57.2958, turn = atan(v.y, v.x) / 6.2831853 + 0.5;
    float needles = pow(Around(turn, 61.0) * Around(turn, 149.0), 1.6) * exp(-degrees / 3.0)
                  + pow(Around(turn, 23.0), 7.0) * (0.5 + 0.5 * Around(turn, 211.0)) * exp(-degrees / 7.5) * 0.7;
    float start = smoothstep(disc / unit * 57.2958 * 0.6, disc / unit * 57.2958 * 1.6, degrees);
    vec3 tint = sunColor / max(max(sunColor.r, sunColor.g), max(sunColor.b, 1e-3));
    return mix(vec3(1.0), tint, clamp(0.35 + degrees / 14.0, 0.0, 1.0)) * needles * start * seen * smoothstep(-0.05, 0.02, sunDir.y);
}

void main()
{
    // 1. Calculate sun position in screen space
    // We only use the rotation part of the view matrix (mat3) so the sun stays at infinity
    vec3 sunViewDir = mat3(view) * sunDir;
    vec4 sunClipPos = projection * vec4(sunViewDir, 1.0);
    
    // Fade out as the sun approaches the camera plane instead of popping off at z = 0
    // (the projected position also explodes there, smearing rays across the screen)
    float facingFade = clamp(-sunViewDir.z * 4.0, 0.0, 1.0);
    if (facingFade <= 0.0) {
        FragColor = vec4(0.0);
        return;
    }

    vec2 sunScreenPos = (sunClipPos.xy / sunClipPos.w) * 0.5 + 0.5;

    // 2. Setup ray marching
    vec2 deltaTexCoord = (TexCoord - sunScreenPos);
    deltaTexCoord *= 1.0 / float(NUM_SAMPLES) * density;

    // Per-pixel jitter of the first step (interleaved gradient noise) turns the visible
    // sample banding of the 80-step march into fine noise
    float jitter = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    vec2 texCoord = TexCoord + deltaTexCoord * jitter;
    float illuminationDecay = 1.0;
    float visibility = 0.0;

    // 3. Ray march from current pixel towards sun
    for (int i = 0; i < NUM_SAMPLES; i++)
    {
        texCoord -= deltaTexCoord;
        // Off-screen samples would read clamped edge texels and streak the border
        if (any(lessThan(texCoord, vec2(0.0))) || any(greaterThan(texCoord, vec2(1.0)))) break;
        visibility += SkyLight(texCoord) * illuminationDecay * weight;

        illuminationDecay *= decay;
    }

    // 4. Distance falloff from sun center
    float dist = length(TexCoord - sunScreenPos);
    float falloff = 1.0 - smoothstep(0.0, 1.2, dist); // smoothstep needs edge0 < edge1

    // 5. Sun Disk
    float wdots = dot(normalize(WorldDir), sunDir);
    float sunDisk = 0.0;
    float sunThreshold = 0.9995; 
    if (skyDrawsSun == 0 && wdots > sunThreshold) {
        sunDisk = smoothstep(sunThreshold, 1.0, wdots) * 0.8 * SkyLight(TexCoord);
    }

    // 6. Final color blending
    vec3 godRayColor = sunColor * visibility * exposure * falloff * facingFade;
    vec3 sunDiskColor = sunColor * sunDisk;
    
    vec3 finalColor = godRayColor + sunDiskColor;
    finalColor = clamp(finalColor, 0.0, 1.2); 
    if (sunRays > 0.0) finalColor += SunRays(sunScreenPos) * sunRays * 0.45 * facingFade;
    
    FragColor = vec4(finalColor, 1.0);
}
