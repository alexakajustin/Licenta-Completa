/**
 * @file shadow_filter.glsl
 * @brief Soft edges of the sun's shadow maps, for everything it lights (shader, grass, impostor).
 *
 * The share of a square around the point that lies in shadow, computed exactly: every texel counts by
 * how much of it the square covers. No noise, unlike a few scattered samples, and with gathers a
 * quarter of the reads. The depth and the opacity of the occluder (leaves, glass) are always read
 * together: a read that waits for the result of another one costs far more than it saves.
 *
 * Included after directionalShadowMap and directionalShadowColorMap are declared.
 */

/// Shadow in the 2x2 texels around 'corner' (in texels), each with its weight (gather order)
float ShadowQuad(vec2 corner, float layer, float depth, vec2 texel, vec4 weights)
{
	vec3 at = vec3(corner * texel, layer);
	vec4 depths = textureGather(directionalShadowMap, at);
	vec4 opacity = textureGather(directionalShadowColorMap, at);
	return dot(weights * opacity, vec4(lessThan(depths, vec4(depth))));
}

/// A square of 1.36 texels, 8 reads
float SunShadowSoft(vec2 uv, int layer, float depth, vec2 size)
{
	const float halfWidth = 0.68;
	vec2 lo = uv * size - halfWidth, first = floor(lo), hi = lo + 2.0 * halfWidth - first;
	vec2 a = first + 1.0 - lo, b = clamp(hi - 1.0, 0.0, 1.0), c = max(hi - 2.0, 0.0);	// Covered of the three texels
	vec2 texel = 1.0 / size;
	first += 1.0;
	float shadow = ShadowQuad(first, layer, depth, texel, vec4(a.x * b.y, b.x * b.y, b.x * a.y, a.x * a.y))
	             + ShadowQuad(first + vec2(2.0, 0.0), layer, depth, texel, vec4(c.x * b.y, 0.0, 0.0, c.x * a.y))
	             + ShadowQuad(first + vec2(0.0, 2.0), layer, depth, texel, vec4(0.0, 0.0, b.x * c.y, a.x * c.y))
	             + ShadowQuad(first + 2.0, layer, depth, texel, vec4(0.0, 0.0, 0.0, c.x * c.y));
	return shadow / (4.0 * halfWidth * halfWidth);
}

/// A square of one texel, 2 reads: for grass and what is far away
float SunShadowFast(vec2 uv, int layer, float depth, vec2 size)
{
	vec2 p = uv * size - 0.5, first = floor(p), f = p - first;
	return ShadowQuad(first + 1.0, layer, depth, 1.0 / size,
	                  vec4((1.0 - f.x) * f.y, f.x * f.y, f.x * (1.0 - f.y), (1.0 - f.x) * (1.0 - f.y)));
}
