/**
 * @file water_tess_control.glsl
 * @brief How finely a water surface is split: enough near the camera for the shape
 * water_tess_eval.glsl gives it, finest in white water; nothing outside the view.
 */

layout(vertices = 3) out;

in vec3 FragPos[];
in vec3 NormalWorld[];
in vec4 WaterInfo[];
in vec2 WaterFlow[];

out vec3 FragPos_TC[];
out vec3 NormalWorld_TC[];
out vec4 WaterInfo_TC[];
out vec2 WaterFlow_TC[];

uniform vec3 eyePosition;
uniform mat4 projection;
uniform mat4 view;

bool OutsideView(vec3 centre, float radius)
{
    mat4 vp = projection * view;
    for (int i = 0; i < 6; i++) {
        int row = i / 2;
        float s = (i % 2 == 0) ? 1.0 : -1.0;
        vec4 plane = vec4(vp[0][3] + s * vp[0][row], vp[1][3] + s * vp[1][row], vp[2][3] + s * vp[2][row], vp[3][3] + s * vp[3][row]);
        if (dot(plane, vec4(centre, 1.0)) < -radius * length(plane.xyz)) return true;
    }
    return false;
}

// Segments of an edge, from its two ends only: the triangles on both sides of it agree
float EdgeLevel(int i, int j)
{
    if (WaterInfo[i].x > 0.4 && WaterInfo[j].x > 0.4) return 1.0;   // Under a bank
    vec3 a = FragPos[i], ab = FragPos[j] - a;
    float t = clamp(dot(eyePosition - a, ab) / max(dot(ab, ab), 1e-6), 0.0, 1.0);
    float dist = length(a + ab * t - eyePosition);
    if (dist > 130.0) return 1.0;                                    // Nothing is displaced out there
    float rough = clamp(max(WaterInfo[i].y, WaterInfo[j].y) * 2.0, 0.0, 1.0);
    float spacing = clamp(dist * mix(0.05, 0.02, rough), mix(0.6, 0.18, rough), 16.0);
    return clamp(length(ab) / spacing, 1.0, 64.0);
}

void main()
{
    FragPos_TC[gl_InvocationID] = FragPos[gl_InvocationID];
    NormalWorld_TC[gl_InvocationID] = NormalWorld[gl_InvocationID];
    WaterInfo_TC[gl_InvocationID] = WaterInfo[gl_InvocationID];
    WaterFlow_TC[gl_InvocationID] = WaterFlow[gl_InvocationID];
    if (gl_InvocationID != 0) return;

    vec3 centre = (FragPos[0] + FragPos[1] + FragPos[2]) / 3.0;
    float radius = max(max(length(FragPos[0] - centre), length(FragPos[1] - centre)), length(FragPos[2] - centre)) + 1.0;
    if (OutsideView(centre, radius)) {
        gl_TessLevelOuter[0] = gl_TessLevelOuter[1] = gl_TessLevelOuter[2] = gl_TessLevelInner[0] = 0.0;
        return;
    }
    gl_TessLevelOuter[0] = EdgeLevel(1, 2);     // Level i: the edge opposite vertex i
    gl_TessLevelOuter[1] = EdgeLevel(2, 0);
    gl_TessLevelOuter[2] = EdgeLevel(0, 1);
    gl_TessLevelInner[0] = max(max(gl_TessLevelOuter[0], gl_TessLevelOuter[1]), gl_TessLevelOuter[2]);
}
