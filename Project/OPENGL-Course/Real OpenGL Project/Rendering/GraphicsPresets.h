#pragma once

struct GraphicsSettings;

// Low / Medium / High / Ultra for what costs frame time: shadows, reflections, global illumination,
// fog, foliage and resolution. Nothing that is a matter of taste (sky, colours, wind, exposure).
namespace GraphicsPresets
{
	constexpr int COUNT = 4;
	const char* Name(int quality);
	void Apply(GraphicsSettings& settings, int quality);
	int Find(const GraphicsSettings& settings);	// -1: set by hand
}
