#include "Rendering/GraphicsPresets.h"
#include "GraphicsSettings.h"

#include <cstring>

const char* GraphicsPresets::Name(int quality)
{
	const char* names[COUNT] = { "Low", "Medium", "High", "Ultra" };
	return quality >= 0 && quality < COUNT ? names[quality] : "";
}

void GraphicsPresets::Apply(GraphicsSettings& s, int q)
{
	if (q < 0 || q >= COUNT) return;
	auto pick = [q](auto low, auto medium, auto high, auto ultra) { const decltype(low) v[COUNT] = { low, medium, high, ultra }; return v[q]; };
	s.renderScale = pick(0.67f, 0.8f, 1.0f, 1.0f);

	s.shadowResolution = pick(1024, 2048, 2048, 4096);
	s.shadowCascades = pick(2, 3, 4, 4);
	s.shadowDistance = pick(80.0f, 120.0f, 150.0f, 250.0f);
	s.shadowSpreadUpdates = true;
	s.shadowLodBias = pick(2, 1, 1, 0);
	s.detailShadowDistance = pick(0.0f, 12.0f, 25.0f, 40.0f);

	s.giEnabled = true;
	s.giQuality = pick(0, 0, 1, 2);
	s.ssrEnabled = pick(false, true, true, true);
	s.probeFacesPerFrame = pick(1, 1, 2, 3);
	s.waterReflectionScale = pick(0.25f, 0.35f, 0.5f, 0.75f);
	s.aoEnabled = pick(false, true, true, true);
	s.fogQuality = pick(0, 0, 1, 2);
	s.cloudShadowsEnabled = true;

	s.lodDistance[0] = pick(40.0f, 70.0f, 100.0f, 160.0f);
	s.lodDistance[1] = pick(90.0f, 140.0f, 200.0f, 320.0f);
	s.lodDistance[2] = pick(180.0f, 280.0f, 400.0f, 600.0f);
	s.detailDistance = pick(60.0f, 100.0f, 150.0f, 220.0f);
	s.detailDensity = pick(0.5f, 0.75f, 1.0f, 1.0f);
}

int GraphicsPresets::Find(const GraphicsSettings& settings)
{
	for (int q = 0; q < COUNT; q++) {
		GraphicsSettings with;
		std::memcpy(&with, &settings, sizeof(with));	// Bytes: the padding too
		Apply(with, q);
		if (std::memcmp(&with, &settings, sizeof(with)) == 0) return q;
	}
	return -1;
}
