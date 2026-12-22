// Clip distance for the planar water reflection (gl_ClipDistance[0]; positive is kept).
// Outside the reflection pass: the plane as it is (clipPlane, neutral (0,0,0,1) keeps all).
// In it: what lies under the water is clipped by the water's own surface, from a top-down map of
// its heights - a river runs downhill and is shallow, and a flat mirror plane clipped its bed
// (above the plane upstream: mirrored over the banks, dark) or the banks (below it downstream:
// washed out). Away from the water the plane still clips, 13 m lower (what stands around the pools
// downstream is kept: water_common.glsl reads the mirror for them too; the valley far below is not
// mirrored up into view).
uniform sampler2D waterReflectionClipMap;
uniform vec4 waterReflectionClipBounds;     // min x, min z, 1 / size x, 1 / size z
uniform int waterReflectionClipEnabled;

float ReflectionClipDistance(vec3 p, vec4 plane)
{
    float d = dot(vec4(p, 1.0), plane);
    if (waterReflectionClipEnabled == 0) return d;
    d += 13.0;
    vec2 uv = (p.xz - waterReflectionClipBounds.xy) * waterReflectionClipBounds.zw;
    if (all(greaterThanEqual(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0)))) {
        float waterY = textureLod(waterReflectionClipMap, uv, 0.0).r;
        if (waterY > -1.0e29) d = min(d, p.y - waterY + 0.01);
    }
    return d;
}
