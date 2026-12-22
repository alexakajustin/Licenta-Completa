#version 460

/**
 * @file water_foam_surface.frag
 * @brief A texel of the foam map's surface: r = height, gb = direction of the current (xz),
 * a = 1 + its speed (m/s; water present: a >= 1). The depth test keeps the highest surface.
 */

in vec3 WorldPos;
in vec2 Flow;
in float Edge;

out vec4 FragColor;

void main()
{
    float speed = length(Flow);
    FragColor = vec4(WorldPos.y, speed > 1e-4 ? Flow / speed : vec2(0.0), 1.0 + speed * mix(0.25, 1.0, smoothstep(0.0, 1.6, -Edge)));
}
