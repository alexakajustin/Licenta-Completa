#version 460

/**
 * @file water_mirror_distance.frag
 * @brief How far what the water's mirror shows is, into the mirror's alpha (Rendering/PlanarReflection.h).
 *
 * exp(-distance / 100 m), 0 for the sky: unlike a depth it can be averaged, so its mips are the
 * distance of what is around a point of the mirror, without the gaps between leaves. The water
 * bends its reflections by it (water_common.glsl).
 */

out vec4 FragColor;

uniform sampler2D mirrorDepth;
uniform vec2 depthToView; ///< projection[3][2], projection[2][2]

void main()
{
    float depth = texelFetch(mirrorDepth, ivec2(gl_FragCoord.xy), 0).r;
    float view = depthToView.x / (depth * 2.0 - 1.0 + depthToView.y);
    FragColor = vec4(0.0, 0.0, 0.0, depth >= 1.0 ? 0.0 : exp(-view / 100.0));
}
