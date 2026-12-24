#version 430 core

// Scales the finished picture up to the size it is shown at (Rendering/RenderScale.h): Catmull-Rom,
// kept within the range of the four texels around so edges get no halo, then a little sharpening

in vec2 TexCoord;
out vec4 FragColor;

uniform sampler2D scene;
uniform vec2 sceneSize;
uniform float sharpness;    // 0-1

vec3 Texel(vec2 p) { return textureLod(scene, p / sceneSize, 0.0).rgb; }

void main()
{
    vec2 position = TexCoord * sceneSize;
    vec2 centre = floor(position - 0.5) + 0.5;
    vec2 f = position - centre;

    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    vec2 w3 = f * f * (-0.5 + 0.5 * f);
    vec2 w12 = w1 + w2;
    vec2 p0 = centre - 1.0, p3 = centre + 2.0, p12 = centre + w2 / w12;

    // Five bilinear reads in a cross (the corners weigh next to nothing)
    float a = w12.x * w0.y, b = w0.x * w12.y, c = w12.x * w12.y, d = w3.x * w12.y, e = w12.x * w3.y;
    vec3 cubic = Texel(vec2(p12.x, p0.y)) * a + Texel(vec2(p0.x, p12.y)) * b + Texel(p12) * c
               + Texel(vec2(p3.x, p12.y)) * d + Texel(vec2(p12.x, p3.y)) * e;
    cubic /= a + b + c + d + e;

    vec3 s00 = Texel(centre), s10 = Texel(centre + vec2(1.0, 0.0)), s01 = Texel(centre + vec2(0.0, 1.0)), s11 = Texel(centre + 1.0);
    vec3 lo = min(min(s00, s10), min(s01, s11)), hi = max(max(s00, s10), max(s01, s11));
    vec3 colour = clamp(cubic, lo, hi);

    // Away from the average around it, less where the contrast is already high
    vec3 around = (s00 + s10 + s01 + s11) * 0.25;
    vec3 contrast = hi - lo;
    float amount = sharpness * 0.6 * (1.0 - clamp(max(contrast.r, max(contrast.g, contrast.b)) * 1.5, 0.0, 1.0));
    FragColor = vec4(clamp(colour + (colour - around) * amount, 0.0, 1.0), 1.0);
}
