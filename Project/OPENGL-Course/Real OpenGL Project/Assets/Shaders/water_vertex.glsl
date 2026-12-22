/**
 * @file water_vertex.glsl
 * @brief Vertex stage of every water surface (water.vert: lakes and planes, river.vert: rivers).
 *
 * The surfaces RiverNode makes (Procedural/RiverChannel.h) carry the water in their vertices:
 * uv = (metres to the river's edge, -1 - turbulence), tangent = (channel depth, lake 0..1, metres
 * along the river), bitangent = the current (m/s). Any other mesh is still, open water.
 * The wind's swell moves open water here; water_tess_eval.glsl adds everything smaller.
 */

layout (location = 0) in vec3 pos;
layout (location = 1) in vec2 tex;
layout (location = 2) in vec3 norm;
layout (location = 3) in vec3 tangent;
layout (location = 4) in vec3 bitangent;
layout (location = 5) in mat4 instanceMatrix;

out vec3 FragPos;
out vec3 NormalWorld;
out vec4 WaterInfo;     // Metres to the river's edge (< 0 in it), turbulence, lake 0..1, channel depth
out vec2 WaterFlow;     // The current (m/s, xz)
out vec2 WaveSlope;     // Slope of the displaced shape (water_tess_eval.glsl)

uniform mat4 model;
uniform mat4 projection;
uniform mat4 view;
uniform int useInstancing;
uniform float time;
uniform vec4 clipPlane;
uniform float material_waveSpeed;
uniform float material_waveStrength;
uniform float material_waveScale;

// A Gerstner wave: its offset, and its share of the surface's slope
vec3 Swell(vec2 direction, float steepness, float wavelength, float rate, vec2 p, inout vec2 slope)
{
    float k = 6.2831853 / wavelength;
    vec2 d = normalize(direction);
    float f = k * dot(d, p) - sqrt(9.8 * k) * time * rate;
    slope += d * steepness * cos(f);
    return vec3(d.x * cos(f), sin(f), d.y * cos(f)) * steepness / k;
}

void main()
{
    mat4 m = useInstancing == 1 ? instanceMatrix : model;
    vec3 world = (m * vec4(pos, 1.0)).xyz;
    bool networked = tex.y < -0.5;
    WaterInfo = networked ? vec4(tex.x, clamp(-1.0 - tex.y, 0.0, 1.0), tangent.y, tangent.x) : vec4(-100.0, 0.0, 1.0, 3.0);
    WaterFlow = networked ? (mat3(m) * bitangent).xz : vec2(0.0);
    vec3 up = networked ? normalize(mat3(m) * norm) : vec3(0.0, 1.0, 0.0);

    float speed = material_waveSpeed == 0.0 ? 0.8 : material_waveSpeed;
    float strength = material_waveStrength == 0.0 ? 2.5 : material_waveStrength;
    float scale = material_waveScale == 0.0 ? 1.0 : material_waveScale;
    // Flat along a plane's rim (it lies on something there), none on a river
    float open = networked ? WaterInfo.z : smoothstep(0.0, 0.05, 1.0 - abs(pos.x)) * smoothstep(0.0, 0.05, 1.0 - abs(pos.z));
    vec2 slope = vec2(0.0);
    vec3 offset = vec3(0.0);
    if (open > 0.0) {
        // Directions at uneven angles, speeds out of step: no pattern
        offset += Swell(vec2( 0.95,  0.31), 0.22 * strength, 50.0 / scale, speed,        world.xz, slope);
        offset += Swell(vec2(-0.42,  0.91), 0.16 * strength, 28.0 / scale, speed * 0.80, world.xz, slope);
        offset += Swell(vec2(-0.87, -0.50), 0.13 * strength, 17.0 / scale, speed * 1.20, world.xz, slope);
        offset += Swell(vec2( 0.34, -0.94), 0.10 * strength,  9.0 / scale, speed * 0.65, world.xz, slope);
        offset += Swell(vec2( 0.71,  0.71), 0.07 * strength,  5.0 / scale, speed * 1.40, world.xz, slope);
        offset += Swell(vec2(-0.26,  0.97), 0.04 * strength,  2.5 / scale, speed * 0.90, world.xz, slope);
    }
    world += vec3(offset.x * 0.5, offset.y, offset.z * 0.5) * open;

    FragPos = world;
    NormalWorld = normalize(up - vec3(slope.x, 0.0, slope.y) * open);
    WaveSlope = vec2(0.0);
    gl_ClipDistance[0] = dot(vec4(world, 1.0), clipPlane);
    gl_Position = projection * view * vec4(world, 1.0);
}
