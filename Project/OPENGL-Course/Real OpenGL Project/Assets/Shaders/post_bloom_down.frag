#version 460

/**
 * @file post_bloom_down.frag
 * @brief One step down of the bloom's pyramid (Rendering/PostProcess.h): half the size, filtered with
 * 13 taps (Jimenez, "Next Generation Post Processing in Call of Duty: Advanced Warfare", 2014).
 *
 * Its overlapping boxes let a small bright thing, like a glint on the water, move through the pyramid
 * without pulsing. The first step also turns the scene's display values into linear light, where light
 * adds up, and weighs its boxes by their brightness (Karis): a lone bright pixel does not flash.
 */

out vec4 FragColor;
in vec2 TexCoord;

uniform sampler2D source;
uniform vec2 texel;    ///< 1 / the source's size
uniform int first;     ///< 1: from the scene (display-encoded)

vec3 Tap(float x, float y)
{
    vec3 c = max(textureLod(source, TexCoord + vec2(x, y) * texel, 0.0).rgb, vec3(0.0));
    return first == 1 ? min(pow(c, vec3(2.2)), vec3(2000.0)) : c;
}

void main()
{
    vec3 a = Tap(-2.0, 2.0), b = Tap(0.0, 2.0), c = Tap(2.0, 2.0);
    vec3 d = Tap(-2.0, 0.0), e = Tap(0.0, 0.0), f = Tap(2.0, 0.0);
    vec3 g = Tap(-2.0, -2.0), h = Tap(0.0, -2.0), i = Tap(2.0, -2.0);
    vec3 j = Tap(-1.0, 1.0), k = Tap(1.0, 1.0), l = Tap(-1.0, -1.0), m = Tap(1.0, -1.0);

    vec3 box[5] = vec3[5]((j + k + l + m) * 0.25, (a + b + d + e) * 0.25, (b + c + e + f) * 0.25,
                          (d + e + g + h) * 0.25, (e + f + h + i) * 0.25);
    vec3 sum = vec3(0.0);
    float weights = 0.0;
    for (int n = 0; n < 5; n++) {
        float w = n == 0 ? 0.5 : 0.125;
        if (first == 1) w /= 1.0 + 0.05 * max(box[n].r, max(box[n].g, box[n].b));
        sum += box[n] * w;
        weights += w;
    }
    FragColor = vec4(sum / weights, 1.0);
}
