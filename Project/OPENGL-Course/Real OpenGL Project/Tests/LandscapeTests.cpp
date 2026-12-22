#ifdef RUN_UNIT_TESTS
// Where water goes (FlowRouting), the landscape it carves (LandscapeEvolution) and what follows it
#include "External Libs/doctest.h"
#include "Procedural/FlowRouting.h"
#include "Procedural/LandscapeEvolution.h"
#include "Procedural/RiverNode.h"
#include "Procedural/TerrainLayerMaskNode.h"
#include "Procedural/PerlinNoiseGenerator.h"
#include <algorithm>
#include <cmath>
#include <numeric>

namespace
{
	// The mountains of the terrain template, 2 km across
	std::vector<float> Mountains(int res)
	{
		PerlinNoiseGenerator gen;
		gen.SetAmplitude(400.0f);
		gen.SetFrequency(0.5f);
		gen.SetOctaves(8);
		gen.SetPersistence(0.45f);
		gen.SetRidged(true);
		gen.SetSeed(109387);
		std::vector<float> h((size_t)res * res);
		for (int z = 0; z < res; z++) for (int x = 0; x < res; x++)
			h[(size_t)z * res + x] = gen.HeightAt(x / (float)(res - 1), z / (float)(res - 1));
		return h;
	}

	LandscapeParams Params(int res)
	{
		LandscapeParams p;
		p.cellSize = 2000.0f / (float)(res - 1);
		p.seed = 7;
		return p;
	}

	float Range(const std::vector<float>& h)
	{
		const auto [lo, hi] = std::minmax_element(h.begin(), h.end());
		return *hi - *lo;
	}
}

TEST_CASE("Flow routing: all the water leaves the map, each cell after the one it drains to")
{
	const int res = 129;
	const auto h = Mountains(res);
	for (float randomness : { 0.0f, 0.5f }) {
		CAPTURE(randomness);
		FlowRouting flow;
		flow.Route(h, res, nullptr, randomness, 3u);
		REQUIRE(flow.order.size() == h.size());
		std::vector<int> rank(h.size(), -1);
		for (int i = 0; i < (int)flow.order.size(); i++) rank[flow.order[i]] = i;
		bool sorted = true, downhill = true;
		for (int i = 0; i < (int)h.size(); i++) {
			sorted = sorted && rank[i] >= 0;
			const int r = flow.receiver[i];
			if (r < 0) continue;
			sorted = sorted && rank[r] < rank[i];
			downhill = downhill && flow.water[r] <= flow.water[i] + 1e-3f && flow.water[i] >= h[i];
		}
		CHECK(sorted);
		CHECK(downhill);
		std::vector<float> total;
		flow.Accumulate(total);
		double out = 0.0;
		for (int i = 0; i < (int)h.size(); i++) if (flow.receiver[i] < 0) out += total[i];
		CHECK(out == doctest::Approx((double)h.size()).epsilon(1e-4));

		FlowRouting again;
		again.Route(h, res, nullptr, randomness, 3u);
		CHECK(again.receiver == flow.receiver);
	}
}

TEST_CASE("Flow routing: a hollow fills to the lowest point of its rim")
{
	const int res = 65;
	std::vector<float> h((size_t)res * res);
	for (int z = 0; z < res; z++) for (int x = 0; x < res; x++) {
		const float r = std::hypot(x - 32.0f, z - 32.0f);
		h[(size_t)z * res + x] = r < 20.0f ? r * 0.5f : 20.0f - r * 0.5f; // A crater: its rim 10 m over its floor
	}
	for (int x = 44; x <= 60; x++) h[32 * res + x] = 6.0f; // A notch right through the rim
	FlowRouting flow;
	flow.Route(h, res);
	CHECK(flow.water[32 * res + 32] == doctest::Approx(6.0f).epsilon(0.02));
	CHECK(flow.Submerged(h, 32 * res + 32));
	CHECK_FALSE(flow.Submerged(h, 32 * res + 60));
	std::vector<float> total;
	flow.Accumulate(total);
	CHECK(total[32 * res + 52] > 1000.0f); // The whole crater leaves by the notch
}

TEST_CASE("Landscape evolution: the same terrain every time, its relief kept, water runs off it but for its lakes")
{
	const int res = 257;
	const auto input = Mountains(res);
	const auto p = Params(res);
	const auto a = EvolveLandscape(input, res, p);
	const auto b = EvolveLandscape(input, res, p);
	REQUIRE(a.height.size() == input.size());
	CHECK(a.height == b.height);
	CHECK(std::all_of(a.height.begin(), a.height.end(), [](float v) { return std::isfinite(v); }));
	CHECK(Range(a.height) > 0.6f * Range(input));
	CHECK(Range(a.height) < 1.4f * Range(input));

	auto lakeCells = [&](const std::vector<float>& h) {
		FlowRouting flow;
		flow.Route(h, res);
		int n = 0;
		for (int i = 0; i < (int)h.size(); i++) n += flow.water[i] > h[i] + 1.5f;
		return n;
	};
	LandscapeParams dry = p;
	dry.lakes = 0;
	CHECK(lakeCells(EvolveLandscape(input, res, dry).height) < res * res / 1000);
	CHECK(lakeCells(a.height) > 50);

	// Water gathers: some river drains a good part of the map
	CHECK(*std::max_element(a.discharge.begin(), a.discharge.end()) > 0.1f * 2000.0f * 2000.0f);
}

TEST_CASE("Landscape evolution: a flat or tiny input is left alone, not broken")
{
	const std::vector<float> flat(65 * 65, 12.0f);
	const auto out = EvolveLandscape(flat, 65, Params(65));
	REQUIRE(out.height.size() == flat.size());
	CHECK(std::all_of(out.height.begin(), out.height.end(), [](float v) { return std::isfinite(v); }));
	const std::vector<float> tiny(9, 1.0f);
	CHECK(EvolveLandscape(tiny, 3, Params(3)).height.size() == 9);
}

TEST_CASE("River node: scenes saved before the drainage network keep their springs")
{
	NodeGraph graph;
	RiverNode fresh(graph), old(graph), saved(graph);
	CHECK(*(int*)fresh.FindParam("network")->target == 1);
	old.LoadState(json::object());
	CHECK(*(int*)old.FindParam("network")->target == 0);
	saved.LoadState(json{ { "network", 1 } }); // LoadParams has read it
	CHECK(*(int*)saved.FindParam("network")->target == 1);
}

TEST_CASE("Layer mask: valley floors, water and crags take different ground")
{
	const int res = 257;
	const float cell = 2000.0f / (res - 1);
	const auto h = EvolveLandscape(Mountains(res), res, Params(res)).height;
	auto slopeUnder = [&](const std::vector<float>& mask) {
		double sum = 0.0, weight = 1e-9;
		for (int z = 1; z < res - 1; z++) for (int x = 1; x < res - 1; x++) {
			const int i = z * res + x;
			sum += mask[i] * std::hypot(h[i + 1] - h[i - 1], h[i + res] - h[i - res]) / (2.0f * cell);
			weight += mask[i];
		}
		return sum / weight;
	};
	auto share = [&](const std::vector<float>& m) { return std::accumulate(m.begin(), m.end(), 0.0) / m.size(); };
	const auto floors = TerrainLayerMaskNode::GroundMask(h, res, cell, 2, 0.5f, 1.0f, 0.2f, 8.0f);
	const auto water = TerrainLayerMaskNode::GroundMask(h, res, cell, 3, 0.5f, 1.0f, 0.2f, 8.0f);
	const auto crags = TerrainLayerMaskNode::GroundMask(h, res, cell, 4, 0.5f, 1.0f, 0.2f, 8.0f);
	MESSAGE("floors " << share(floors) << " water " << share(water) << " crags " << share(crags) << ", slopes " << slopeUnder(floors) << " " << slopeUnder(water) << " " << slopeUnder(crags));
	for (const auto* m : { &floors, &water, &crags }) {
		CHECK(share(*m) > 0.02);
		CHECK(share(*m) < 0.6);
	}
	CHECK(slopeUnder(floors) < 0.6 * slopeUnder(crags));
	CHECK(share(TerrainLayerMaskNode::GroundMask(h, res, cell, 4, 0.8f, 1.0f, 0.2f, 8.0f)) > share(crags));
}
#endif
