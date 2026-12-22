#version 460

/**
 * @file post_bloom_up.frag
 * @brief One step up of the bloom's pyramid (Rendering/PostProcess.h): the wider glow, smoothed with a
 * 3x3 tent, mixed with this level's own (post_bloom_down.frag). Drawn over that level with a constant
 * blend: every level ends up with a share of all the wider ones, the long soft tail of real glare.
 */

out vec4 FragColor;
in vec2 TexCoord;

uniform sampler2D source;  ///< The next smaller level
uniform vec2 texel;        ///< 1 / its size
uniform float share;       ///< Of the wider levels in this one

void main()
{
    vec3 sum = textureLod(source, TexCoord, 0.0).rgb * 4.0;
    for (int k = 0; k < 4; k++) {
        vec2 axis = k < 2 ? vec2(k == 0 ? 1.0 : -1.0, 0.0) : vec2(0.0, k == 2 ? 1.0 : -1.0);
        vec2 corner = vec2(k < 2 ? 1.0 : -1.0, (k & 1) == 0 ? 1.0 : -1.0);
        sum += textureLod(source, TexCoord + axis * texel, 0.0).rgb * 2.0;
        sum += textureLod(source, TexCoord + corner * texel, 0.0).rgb;
    }
    FragColor = vec4(sum / 16.0, share);
}
