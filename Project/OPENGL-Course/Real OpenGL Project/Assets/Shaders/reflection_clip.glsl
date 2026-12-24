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
uniform vec3 waterReflectionEye;            // The mirrored camera

// How far below the plane what stands at p is kept. The mirrored camera looks up from under the
// plane: beside a lake's outlet the rocks and grass of the lower bank stood right in front of it and
// covered the lake. So: none where the way from it through p comes out in water at the plane's own
// height (or above it), 13 m where that is lower water, which mirrors its banks down there
float ReflectionClipAllowance(vec3 p, vec4 plane)
{
    float eye = dot(vec4(waterReflectionEye, 1.0), plane), here = dot(vec4(p, 1.0), plane);
    if (here >= 0.0) return 13.0;
    if (here <= eye + 0.01) return 0.0;     // Seen above the horizon: no water there
    vec3 at = waterReflectionEye + (p - waterReflectionEye) * (eye / (eye - here));
    vec2 uv = (at.xz - waterReflectionClipBounds.xy) * waterReflectionClipBounds.zw;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0)))) return 13.0;
    float waterY = textureLod(waterReflectionClipMap, uv, 0.0).r;
    if (waterY < -1.0e29) return 13.0;
    return 13.0 * (1.0 - smoothstep(-3.5, -1.5, dot(vec4(at.x, waterY, at.z, 1.0), plane)));
}

float ReflectionClipDistance(vec3 p, vec4 plane)
{
    float d = dot(vec4(p, 1.0), plane);
    if (waterReflectionClipEnabled == 0) return d;
    d += ReflectionClipAllowance(p, plane);
    vec2 uv = (p.xz - waterReflectionClipBounds.xy) * waterReflectionClipBounds.zw;
    if (all(greaterThanEqual(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0)))) {
        float waterY = textureLod(waterReflectionClipMap, uv, 0.0).r;
        if (waterY > -1.0e29) d = min(d, p.y - waterY + 0.01);
    }
    return d;
}
