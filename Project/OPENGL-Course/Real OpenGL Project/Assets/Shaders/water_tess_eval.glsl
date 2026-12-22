/**
 * @file water_tess_eval.glsl
 * @brief The shape of the water near the camera, on top of its level and the wind's swell:
 *  - what the simulation around the camera made of it (water_sim.glsl: water piling up against
 *    rocks, the waves they shed, the swash on a shore),
 *  - white water: standing waves that stay where the bed throws them up, and lumps torn along by
 *    the current,
 *  - boils: turbulence welling up in quiet running water.
 * Its slope goes to the fragment shader (WaveSlope), which lights it and lets its crests break.
 */

layout(triangles, equal_spacing, ccw) in;

in vec3 FragPos_TC[];
in vec3 NormalWorld_TC[];
in vec4 WaterInfo_TC[];
in vec2 WaterFlow_TC[];

out vec3 FragPos;
out vec3 NormalWorld;
out vec4 WaterInfo;
out vec2 WaterFlow;
out vec2 WaveSlope;

uniform mat4 projection;
uniform mat4 view;
uniform vec4 clipPlane;
uniform vec3 eyePosition;
uniform float time;

uniform sampler2D waterSimWave;          // Simulated surface: height, rate (water_sim.glsl)
uniform vec2  waterFoamOrigin;
uniform float waterFoamSize;

float Hash(vec2 p)
{
    uvec2 q = uvec2(ivec2(p)) * uvec2(1597334677u, 3812015801u);
    uint n = (q.x ^ q.y) * 1597334677u;
    n ^= n >> 15;
    return float(n & 0xffffffu) / 16777215.0;
}

float Noise(vec2 p)     // -1..1
{
    vec2 i = floor(p), f = p - i;
    vec2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    return mix(mix(Hash(i), Hash(i + vec2(1.0, 0.0)), u.x), mix(Hash(i + vec2(0.0, 1.0)), Hash(i + vec2(1.0, 1.0)), u.x), u.y) * 2.0 - 1.0;
}

// Carried along by 'v': two copies over staggered cycles, each starting over while it is not seen
float Carried(vec2 p, vec2 v, float scale, float cycle, float salt)
{
    float a = fract(time / cycle), b = fract(time / cycle + 0.5);
    float na = Noise((p - v * cycle * (a - 0.5)) * scale + salt + 17.0 * floor(time / cycle));
    float nb = Noise((p - v * cycle * (b - 0.5)) * scale + salt + 31.0 * floor(time / cycle + 0.5));
    float w = 1.0 - abs(1.0 - 2.0 * a);
    return mix(nb, na, w) / sqrt(w * w + (1.0 - w) * (1.0 - w));
}

float Shape(vec2 p, vec2 flow, float turbulence, float detail)
{
    float speed = length(flow);
    // Boils: a couple of centimetres
    float h = speed > 0.02 ? Carried(p, flow, 0.45, 5.0, 3.0) * 0.022 * min(speed, 2.0) : 0.0;
    if (turbulence > 0.02) {
        // Waves stand where the current is as fast as they are: their length grows with its square
        float k = 1.0 / clamp(0.35 * speed * speed, 0.7, 2.4);
        float wobble = Noise(p * 0.7 + vec2(time * 0.9, -time * 0.7)) * 0.35;
        float standing = 1.0 - abs(Noise(p * k + wobble)) * 2.0;                     // Sharp crests
        float lumps = Carried(p, flow, 1.3, 1.1, 11.0) + 0.5 * detail * Carried(p, flow, 3.1, 0.7, 23.0);
        h += turbulence * (0.055 * standing + 0.06 * lumps) * (0.5 + 0.35 * speed);
    }
    return h;
}

// The simulated surface: height and slope, fading out at its window's edge
vec3 Simulated(vec2 xz)
{
    if (waterFoamSize <= 0.0) return vec3(0.0);
    vec2 uv = (xz - waterFoamOrigin) / waterFoamSize;
    float edge = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
    if (edge <= 0.0) return vec3(0.0);
    float texel = 1.0 / float(textureSize(waterSimWave, 0).x);
    float h = textureLod(waterSimWave, uv, 0.0).x;
    float hx = textureLod(waterSimWave, uv + vec2(texel, 0.0), 0.0).x - textureLod(waterSimWave, uv - vec2(texel, 0.0), 0.0).x;
    float hz = textureLod(waterSimWave, uv + vec2(0.0, texel), 0.0).x - textureLod(waterSimWave, uv - vec2(0.0, texel), 0.0).x;
    return vec3(h, vec2(hx, hz) / (2.0 * waterFoamSize * texel)) * smoothstep(0.0, 0.08, edge);
}

void main()
{
    vec3 b = gl_TessCoord;
    #define LERP(a) (a[0] * b.x + a[1] * b.y + a[2] * b.z)
    vec3 world = LERP(FragPos_TC);
    WaterInfo = LERP(WaterInfo_TC);
    WaterFlow = LERP(WaterFlow_TC);
    NormalWorld = normalize(LERP(NormalWorld_TC));

    // Far away waves are smaller than a pixel: the fragment shader's normals carry them there
    float dist = length(world - eyePosition);
    float near = 1.0 - smoothstep(45.0, 120.0, dist);
    vec3 shape = vec3(0.0);
    if (near > 0.0) {
        // Nothing at a river's edges: the sheet runs under its banks and has to stay there
        float banks = smoothstep(0.0, 1.2, -WaterInfo.x);
        float detail = 1.0 - smoothstep(12.0, 35.0, dist);
        const float E = 0.12;
        float h = Shape(world.xz, WaterFlow, WaterInfo.y, detail);
        float hx = Shape(world.xz + vec2(E, 0.0), WaterFlow, WaterInfo.y, detail);
        float hz = Shape(world.xz + vec2(0.0, E), WaterFlow, WaterInfo.y, detail);
        shape = (vec3(h, (hx - h) / E, (hz - h) / E) + Simulated(world.xz)) * banks * near;
    }
    WaveSlope = shape.yz;
    world.y += shape.x;
    FragPos = world;
    gl_ClipDistance[0] = dot(vec4(world, 1.0), clipPlane);
    gl_Position = projection * view * vec4(world, 1.0);
}
