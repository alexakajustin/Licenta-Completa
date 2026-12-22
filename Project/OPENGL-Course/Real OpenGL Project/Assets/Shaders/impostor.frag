#version 430 core

/**
 * @file impostor.frag
 * @brief Lights an octahedral impostor card like the tree's own meshes (shader.frag): the leaves with
 *        the foliage model, the bark with the plain one (the atlas says which is which).
 *
 * The atlas holds albedo, normals and depth instead of a finished image, so the sun, the sunset
 * colour, the cascaded shadows and the crown occlusion are all computed live: the card moves its
 * fragment back onto the tree's surface with the baked depth before the shadow lookup, so the far
 * side of a crown is shadowed by its own leaves.
 *
 * impostor_common.glsl is pasted after the #version line by Impostor.cpp.
 */

out vec4 colour;

struct Light {
    vec3 colour;
    float ambientIntensity;
    float diffuseIntensity;
};

struct DirectionalLight {
    Light base;
    vec3 direction; ///< From the light toward the scene
};

uniform DirectionalLight directionalLight;
#include "foliage_shade.glsl"    // Every tree its own shade, leaves that turn in autumn
#include "gi.glsl"               // Ambient light from the global illumination probes
uniform sampler2DArray directionalShadowMap;
uniform sampler2DArray directionalShadowColorMap;
uniform mat4 directionalLightTransform[4];
uniform float cascadeSplits[4];
uniform int shadowCascadeCount;
uniform float shadowCascadeTexel[4];
uniform float shadowCascadeDepthRange[4];
uniform mat4 viewMatrix;
uniform vec3 eyePosition;

uniform vec3 impostorBoundsMin; ///< The tree's box in mesh space
uniform vec3 impostorBoundsMax;
uniform float foliageRadius; ///< Bounding radius of the leaves mesh: crown occlusion scale
uniform bool debugLODColoring;
uniform vec3 lodDebugColor;

vec2 poissonDisk[16] = vec2[](
   vec2( -0.94201624, -0.39906216 ), vec2( 0.94558609, -0.76890725 ),
   vec2( -0.094184101, -0.92938870 ), vec2( 0.34495938, 0.29387760 ),
   vec2( -0.91588581, 0.45771432 ), vec2( -0.81544232, -0.87912464 ),
   vec2( -0.38277543, 0.27676845 ), vec2( 0.97484398, 0.75648379 ),
   vec2( 0.44323325, -0.97511554 ), vec2( 0.53742981, -0.47373420 ),
   vec2( -0.65476012, -0.051443273 ), vec2( -0.43701662, -0.81599235 ),
   vec2( 0.60288572, 0.44872051 ), vec2( -0.21151840, -0.36960612 ),
   vec2( -0.54245971, 0.48821213 ), vec2( -0.34613928, -0.64444749 )
);

float random(vec3 seed, int i) {
    vec4 seed4 = vec4(seed, i);
    float dot_product = dot(seed4, vec4(12.9898, 78.233, 45.164, 94.673));
    return fract(sin(dot_product) * 43758.5453);
}

/// Cascade lookup of shader.frag (normal offset + slope-scaled bias, rotated Poisson PCF) with half
/// the taps: impostors are always far away, the rotation noise is below a pixel there
float ShadowAtLayer(int layer, vec3 fragPos, vec3 normal, vec3 lightDir)
{
    float texelSizeWS = shadowCascadeTexel[layer];
    vec2 texSize = vec2(textureSize(directionalShadowMap, 0).xy);
    float cosAlpha = clamp(dot(normal, -lightDir), 0.0, 1.0);

    float offsetScale = max(texelSizeWS * 0.8, 0.015);
    vec3 offsetPos = fragPos + normal * (offsetScale * (0.2 + 0.8 * (1.0 - cosAlpha)));
    vec4 lightSpace = directionalLightTransform[layer] * vec4(offsetPos, 1.0);
    vec3 projCoords = lightSpace.xyz / lightSpace.w * 0.5 + 0.5;
    if (projCoords.z > 1.0) return 0.0;

    float tanTheta = sqrt(1.0 - cosAlpha * cosAlpha) / max(cosAlpha, 0.0001);
    // The baked depth is coarse (8 bits over the tree): one texel more of bias than the meshes
    float biasWS = clamp(texelSizeWS * (1.4 + tanTheta * 2.0), 0.01, 4.0);
    float bias = biasWS / shadowCascadeDepthRange[layer];

    float angle = random(fragPos, 0) * 6.283185;
    float s = sin(angle), c = cos(angle);
    mat2 rot = mat2(c, s, -s, c);
    vec2 texelSize = 1.0 / texSize;

    float shadow = 0.0;
    for (int i = 0; i < 16; i += 2) {
        vec3 samplePos = vec3(projCoords.xy + rot * poissonDisk[i] * texelSize * 0.8, layer);
        float pcfDepth = texture(directionalShadowMap, samplePos).r;
        if (projCoords.z - bias > pcfDepth) shadow += texture(directionalShadowColorMap, samplePos).r;
    }
    shadow /= 8.0;

    if (layer == shadowCascadeCount - 1) {
        float edgeFade = min(min(smoothstep(0.0, 0.1, projCoords.x), smoothstep(0.0, 0.1, 1.0 - projCoords.x)),
                             min(smoothstep(0.0, 0.1, projCoords.y), smoothstep(0.0, 0.1, 1.0 - projCoords.y)));
        shadow *= edgeFade;
    }
    return shadow;
}

float DirectionalShadow(vec3 fragPos, vec3 normal)
{
    if (shadowCascadeCount <= 0) return 0.0;
    float depth = abs((viewMatrix * vec4(fragPos, 1.0)).z);
    vec3 lightDir = normalize(directionalLight.direction);

    int layer = shadowCascadeCount - 1;
    for (int i = 0; i < shadowCascadeCount; i++) {
        if (depth < cascadeSplits[i]) { layer = i; break; }
    }
    float shadow = ShadowAtLayer(layer, fragPos, normal, lightDir);

    // Blend into the next cascade over the last 10% of this one (as shader.frag)
    if (layer < shadowCascadeCount - 1) {
        float splitDist = cascadeSplits[layer];
        float prevSplit = layer > 0 ? cascadeSplits[layer - 1] : 0.0;
        float blendStart = splitDist - (splitDist - prevSplit) * 0.1;
        if (depth > blendStart)
            shadow = mix(shadow, ShadowAtLayer(layer + 1, fragPos, normal, lightDir),
                         (depth - blendStart) / max(splitDist - blendStart, 1e-4));
    }
    return shadow;
}

/// Metres of leaves between the point and the sun (shader.frag)
float SunOccluderThickness(vec3 fragPos)
{
    if (shadowCascadeCount <= 0) return 0.0;
    float depth = abs((viewMatrix * vec4(fragPos, 1.0)).z);
    int layer = shadowCascadeCount - 1;
    for (int i = 0; i < shadowCascadeCount; i++) {
        if (depth < cascadeSplits[i]) { layer = i; break; }
    }
    vec4 lightSpace = directionalLightTransform[layer] * vec4(fragPos, 1.0);
    vec3 p = lightSpace.xyz / lightSpace.w * 0.5 + 0.5;
    if (p.z > 1.0 || any(lessThan(p.xy, vec2(0.0))) || any(greaterThan(p.xy, vec2(1.0)))) return 0.0;
    vec2 texel = 1.0 / vec2(textureSize(directionalShadowMap, 0).xy);
    float thickness = 0.0;
    for (int k = 0; k < 4; k++) {
        vec2 o = (vec2(float(k & 1), float(k >> 1)) - 0.5) * texel * 1.5;
        thickness += max(p.z - texture(directionalShadowMap, vec3(p.xy + o, float(layer))).r, 0.0) * shadowCascadeDepthRange[layer];
    }
    return thickness * 0.25;
}

void main()
{
    if (DitherDiscard(vFadeFactor)) discard;

    ImpostorAlbedo albedo = SampleImpostorAlbedo();
    if (CoverageDiscard(albedo.coverage)) discard;
    ImpostorTexel t = SampleImpostorSurface(albedo, true);

    vec3 N = normalize(t.normal);
    vec3 fragPos = t.worldPos;
    vec3 L = normalize(-directionalLight.direction);
    vec3 V = normalize(eyePosition - fragPos);
    vec3 baseColor = t.albedo;

    // The shades and the crown light of the meshes (foliage_shade.glsl), at the leaf's place in the
    // tree, so a tree keeps its colours as its impostor takes over
    mat3 basis = InstanceRotation * InstanceScale;
    vec3 localPos = transpose(InstanceRotation) * (fragPos - InstancePos) / InstanceScale;
    vec3 crownCentre = (impostorBoundsMin + impostorBoundsMax) * 0.5, crownExtent = (impostorBoundsMax - impostorBoundsMin) * 0.5;
    vec3 key = InstanceKey(basis);
    bool leaves = t.foliage > 0.5;
    baseColor = leaves ? ShadeLeaves(baseColor, key, fragPos, CrownOuter(localPos, crownCentre, crownExtent)) : ShadeSolid(baseColor, key);

    float cloud = CloudShadow(fragPos); // cloud_shadow.glsl (ImpostorSystem::Init)
    float shadowFactor = 1.0 - (1.0 - DirectionalShadow(fragPos, N)) * cloud;
    // One probe picked at random while TAA averages the frames (distant crowns overdraw a lot)
    vec3 flatAmbient = directionalLight.base.colour * directionalLight.base.ambientIntensity;
    vec3 ambientColour = frameJitter.w > 0.5
        ? GIAmbientTemporal(fragPos, N, V, flatAmbient, GINoise(gl_FragCoord.xy, frameJitter.z), true)
        : GIAmbient(fragPos, N, V, flatAmbient);
    vec3 sun = directionalLight.base.colour * directionalLight.base.diffuseIntensity;
    vec3 foliageColor = vec3(0.0);
    if (t.foliage > 0.0) {
        Crown crown = Crown(N, 0.0, 1.0);
        if (foliageRadius > 0.0) crown = CrownAt(localPos, crownCentre, crownExtent, basis, N, fragPos);
        foliageColor = CrownLight(baseColor, crown, ambientColour, sun, L, V, shadowFactor, SunOccluderThickness(fragPos), cloud, fragPos);
    }

    // Bark: the plain lighting of shader.frag (no crown occlusion, no translucency)
    vec3 sunLight = sun * max(dot(N, L), 0.0);
    vec3 barkColor = baseColor * (ambientColour + (1.0 - shadowFactor) * sunLight);
    vec3 finalColor = mix(barkColor, foliageColor, t.foliage);

    if (vIsSelected > 0.5) finalColor += vec3(0.35, 0.25, 0.0);
    if (debugLODColoring) finalColor = mix(finalColor, lodDebugColor, 0.4);

    colour = vec4(finalColor, 1.0);
}
