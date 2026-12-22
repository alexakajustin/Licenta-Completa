// =====================================================================
// foliage_shade.glsl - no two plants of a wood the same colour. Included by the meshes
// (shader.frag), the impostors (impostor.frag) and the grass (grass.frag), so a tree keeps its
// colour when its impostor takes over.
//
//  - ShadeLeaves / ShadeSolid: every instance its own shade, stands of drier and lusher plants;
//  - autumn (material): how far the leaves have turned. Trees do not turn together: each has its
//    own pace, neighbours on the same soil a similar one; inside a crown the outer twigs go first.
//    From green over yellow and gold to orange, red and brown; autumnHue moves the whole wood along.
//  - CrownAt / CrownLight: the light in a crown of leaves, the same for a tree and its impostor.
// =====================================================================

uniform float autumn;           ///< 0: summer, 0.5: half the trees have turned, 1: all of them
uniform float autumnHue = 0.3;  ///< 0: yellow, 0.3: gold, 0.6: orange, 0.9: red

float gLeafTurned = 0.0;        ///< Of this leaf: light through it is golden, not green

float ShadeHash(vec3 p) { return fract(sin(dot(p, vec3(12.9898, 78.233, 37.719))) * 43758.5453); }
float ShadeNoise(vec2 p)
{
    vec2 i = floor(p), f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(ShadeHash(vec3(i, 0.0)), ShadeHash(vec3(i + vec2(1, 0), 0.0)), f.x),
               mix(ShadeHash(vec3(i + vec2(0, 1), 0.0)), ShadeHash(vec3(i + vec2(1, 1), 0.0)), f.x), f.y);
}

/// What tells instances apart: their basis (each has its own random rotation and scale: no extra data
/// per instance). Rounded, so the mesh and the impostor get the same out of slightly different sums
vec3 InstanceKey(mat3 basis)
{
    vec3 key = basis[0] * 3.1 + basis[2] * 1.7 + basis[1] * 0.9;
    return floor(key * 64.0 + 0.5) / 64.0;
}

/// Colours of a leaf that has turned, for a leaf of average brightness
vec3 AutumnPalette(float t)
{
    const vec3 yellow = vec3(0.74, 0.62, 0.15), gold = vec3(0.80, 0.54, 0.11), orange = vec3(0.78, 0.37, 0.08),
               red = vec3(0.62, 0.19, 0.07), brown = vec3(0.42, 0.22, 0.11);
    t = clamp(t, 0.0, 1.0) * 4.0;
    vec3 c = mix(yellow, gold, clamp(t, 0.0, 1.0));
    c = mix(c, orange, clamp(t - 1.0, 0.0, 1.0));
    c = mix(c, red, clamp(t - 2.0, 0.0, 1.0));
    return mix(c, brown, clamp(t - 3.0, 0.0, 1.0));
}

/// 'own' and 'pace': the plant's random numbers; 'outer': 0 inside the crown, 1 at its outside
vec3 AutumnLeaves(vec3 colour, vec3 worldPos, float own, float pace, float outer)
{
    if (autumn <= 0.0) return colour;
    float soil = ShadeNoise(worldPos.xz / 60.0 + 31.7) * 0.65 + ShadeNoise(worldPos.xz / 17.0 + 8.1) * 0.35;
    gLeafTurned = smoothstep(0.0, 1.0, autumn * 2.4 - 0.7 + (pace - 0.5) * 1.1 + (soil - 0.5) * 0.9 + (outer - 0.6) * 0.35);
    float light = dot(colour, vec3(0.2126, 0.7152, 0.0722)) / 0.35;
    float hue = autumnHue + (own - 0.5) * 0.5 + (soil - 0.5) * 0.45 + (outer - 0.5) * 0.12;
    return mix(colour, AutumnPalette(hue) * light, gLeafTurned);
}

/// Leaves: brightness and saturation per plant, and patches tens of metres across where the
/// foliage is drier (olive, yellowed) or lusher - the way stands of trees differ in age, soil, water
vec3 ShadeLeaves(vec3 colour, vec3 key, vec3 worldPos, float outer)
{
    float a = ShadeHash(key), b = ShadeHash(key + 17.3), c = ShadeHash(key + 41.9);
    float lum = dot(colour, vec3(0.2126, 0.7152, 0.0722));
    float patches = ShadeNoise(worldPos.xz / 45.0) * 0.7 + ShadeNoise(worldPos.xz / 13.0 + 5.3) * 0.3;
    float dry = clamp(smoothstep(0.45, 0.85, patches) * 0.8 + (a - 0.5) * 0.5, 0.0, 1.0);
    vec3 dried = lum * vec3(1.25, 1.05, 0.55);                 // Olive / yellowed
    colour = mix(colour, dried, dry * 0.55);
    float saturation = 0.8 + 0.4 * b;
    colour = mix(vec3(dot(colour, vec3(0.2126, 0.7152, 0.0722))), colour, saturation);
    colour = AutumnLeaves(colour, worldPos, b, ShadeHash(key + 73.1), outer);
    return colour * (0.82 + 0.36 * c);
}

/// Bark, rocks, logs: brightness and a warmer or cooler cast
vec3 ShadeSolid(vec3 colour, vec3 key)
{
    colour *= 0.86 + 0.28 * ShadeHash(key);
    return colour * mix(vec3(1.04, 1.0, 0.95), vec3(0.96, 1.0, 1.05), ShadeHash(key + 17.3));
}

/// The light a leaf lets through: chlorophyll passes mostly green and yellow, a turned leaf gold
vec3 LeafTransmission(vec3 green)
{
    return mix(green, vec3(1.55, 1.15, 0.45), gLeafTurned);
}

// ---------------------------------------------------------------------
// Leaves: lit as the volume of the crown, light passing through it.
//  - Crown normals: each leaf card's own normal is noise at a distance (every crown a speckle of
//    light and dark cards); the leaves of a crown face out from its centre, so the crown is shaded
//    like the soft volume it reads as (the card normal keeps a share).
//  - Depth in the crown: leaves deep inside see little sky, those on the shell and on top see it
//    all (the crown's box in mesh space).
//  - Translucency: sunlight passes through a few layers of leaves, losing itself with the depth of
//    crown it crosses (the shadow map tells how much stands between leaf and sun), scattered mostly
//    forward: a crown against the sun glows at its rim, dark inside.
// ---------------------------------------------------------------------
struct Crown {
    vec3 normal;
    float depth;     ///< 0 on the crown's shell, 1 at its centre
    float occlusion; ///< Of the sky's light
};

/// How far out in the crown a leaf sits: 0 inside, 1 on its shell
float CrownOuter(vec3 localPos, vec3 centre, vec3 extent)
{
    return smoothstep(0.35, 1.0, length((localPos - centre) / max(extent, vec3(1e-3))));
}

Crown CrownAt(vec3 localPos, vec3 centre, vec3 extent, mat3 basis, vec3 leafNormal, vec3 worldPos)
{
    Crown crown;
    vec3 size = max(extent, vec3(1e-3));
    crown.depth = 1.0 - CrownOuter(localPos, centre, extent);
    vec3 outward = normalize(basis * ((localPos - centre) / (size * size)) + vec3(0.0, 1e-5, 0.0));
    crown.normal = normalize(mix(leafNormal, outward, 0.65));
    // Sky light reaching the leaf: less deep inside, less on the underside
    crown.occlusion = mix(0.3, 1.0, 1.0 - crown.depth) * mix(0.6, 1.0, outward.y * 0.5 + 0.5);
    return crown;
}

/// 'crossed': metres of leaves the sunlight came through; 'cloud': the light the clouds let past
vec3 CrownLight(vec3 colour, Crown crown, vec3 skyLight, vec3 sun, vec3 L, vec3 V, float shadow, float crossed, float cloud, vec3 worldPos)
{
    // Slow brightness variation across the canopy so a crown is not one flat colour
    vec3 q = worldPos * 0.35;
    float occlusion = crown.occlusion * (0.88 + 0.12 * sin(q.x + 1.7 * sin(q.z)) * sin(q.z * 1.3 + q.y * 0.7));
    // Front: wrapped diffuse on the crown normal, in the shadows as the rest of the scene
    float wrapped = max((dot(crown.normal, L) + 0.4) / 1.4, 0.0);
    vec3 front = sun * wrapped * (1.0 - shadow) * mix(0.75, 1.0, 1.0 - crown.depth);
    // Through: Beer-Lambert over the crown crossed (about 1.5 m of leaves halves it), a diffuse
    // share plus a forward lobe toward the sun
    float phase = 0.25 + 1.6 * pow(max(dot(V, -L), 0.0), 6.0);
    vec3 through = colour * LeafTransmission(vec3(0.9, 1.5, 0.55)) * sun * exp(-crossed / 1.5) * phase * cloud * 0.55;
    return colour * (skyLight * vec3(0.9, 1.0, 1.1) * occlusion + front) + through;
}
