#version 460

/**
 * @file water_foam_surface.vert
 * @brief Top-down pass of the water foam map: the water's level and current in every texel of its
 * window (the simulation, water_sim.glsl, is driven by that current). Also draws the ground.
 */

layout (location = 0) in vec3 pos;
layout (location = 1) in vec2 tex;       // Water of a river network: metres to its edge, -1 - turbulence (water_vertex.glsl)
layout (location = 4) in vec3 bitangent; // ... its current (m/s)

uniform mat4 model;
uniform mat4 foamViewProj; // Top-down orthographic window around the camera
uniform int isWater;

out vec3 WorldPos;
out vec2 Flow;             // m/s
out float Edge;            // Metres to the river's edge (< 0 in it)

void main()
{
    vec4 world = model * vec4(pos, 1.0);
    WorldPos = world.xyz;
    bool river = isWater == 1 && tex.y < -0.5;
    Flow = river ? (mat3(model) * bitangent).xz : vec2(0.0);
    Edge = river ? tex.x : -100.0;
    gl_Position = foamViewProj * world;
}
