#version 460

layout (location = 0) in vec3 aPos;
layout (location = 1) in vec2 aTexCoord;

out vec2 TexCoord;
out vec3 WorldDir;

uniform mat4 invProjection;
uniform mat4 invView;
uniform mat4 projection;
uniform mat4 view;
uniform vec3 sunDir;
uniform float sunRays;
uniform float sunSize;
uniform sampler2D depthMap;
uniform sampler2D cloudMask;
uniform int useCloudMask;

flat out float seen;

// How much of the sun's disc shows between what stands before it (the same for every pixel)
float SunSeen()
{
    vec3 toSun = mat3(view) * sunDir;
    if (sunRays <= 0.0 || toSun.z >= 0.0) return 0.0;
    vec4 clip = projection * vec4(toSun, 1.0);
    vec2 sunUV = clip.xy / clip.w * 0.5 + 0.5;
    vec2 aspect = vec2(textureSize(depthMap, 0));
    aspect /= aspect.y;
    float disc = 0.0047 * sunSize * abs(projection[1][1]) * 0.5;
    float sum = 0.0;
    for (int k = 0; k < 16; k++) {
        float a = float(k) * 2.39996, d = sqrt((float(k) + 0.5) / 16.0) * disc;
        vec2 uv = sunUV + vec2(cos(a), sin(a)) * d / aspect;
        if (any(lessThanEqual(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0))) || textureLod(depthMap, uv, 0.0).r < 1.0) continue;
        sum += (useCloudMask == 1 ? textureLod(cloudMask, uv, 0.0).a : 1.0) / 16.0;
    }
    return sum;
}

void main()
{
    seen = SunSeen();
    gl_Position = vec4(aPos, 1.0);
    TexCoord = aTexCoord;

    // Reconstruct world direction for skybox check
    vec4 clipPos = vec4(aPos.xy, 1.0, 1.0);
    vec4 viewPos = invProjection * clipPos;
    viewPos /= viewPos.w;
    // Remove translation from invView for world direction
    WorldDir = mat3(invView) * normalize(viewPos.xyz);
}
