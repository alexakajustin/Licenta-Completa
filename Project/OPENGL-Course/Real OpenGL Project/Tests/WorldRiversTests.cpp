#ifdef RUN_UNIT_TESTS
// The endless world's river network (WorldRivers): deterministic, shared across chunk borders
#include "External Libs/doctest.h"
#include "Procedural/WorldRivers.h"
#include "Procedural/PerlinNoiseGenerator.h"
#include <cmath>
#include <cstdio>
#include <memory>

namespace
{
	// Ultimate Scene's terrain noise, over the world (chunks of 2 km, chunk 0, 0 centred on 0)
	WorldRivers::HeightFn SceneHeight()
	{
		auto gen = std::make_shared<PerlinNoiseGenerator>();
		gen->SetAmplitude(400.0f);
		gen->SetFrequency(0.5f);
		gen->SetOctaves(8);
		gen->SetPersistence(0.45f);
		gen->SetRidged(true);
		gen->SetSeed(109387);
		gen->SetOffset(0.0f, 0.0f);
		return [gen](float x, float z) { return gen->HeightAt((x + 1000.0f) / 2000.0f, (z + 1000.0f) / 2000.0f) - 17.85f; };
	}

	WorldRivers::Settings SceneSettings()
	{
		WorldRivers::Settings s;
		s.baseWidth = 5.9f;
		s.baseDepth = 11.3f;
		s.springSpacing = std::sqrt(2000.0f * 2000.0f * s.springChance / 8.0f);
		s.seed = 12345;
		return s;
	}
}

TEST_CASE("World rivers - a real terrain gets a river network, the same on both sides of a border")
{
	WorldRivers world;
	world.Configure(SceneHeight(), SceneSettings());
	std::vector<WorldRivers::River> rivers;
	std::vector<WorldRivers::Lake> lakes;
	world.Gather(glm::vec2(-1000.0f), glm::vec2(1000.0f), rivers, lakes);
	WorldRivers::Stats st = world.LastStats();
	float total = 0.0f;
	for (const auto& r : rivers) for (size_t i = 1; i < r.points.size(); i++) total += glm::length(r.points[i].pos - r.points[i - 1].pos);
	MESSAGE("candidates " << st.candidates << ", springs traced " << st.springs << ", kept " << st.traces << ", mean length " << st.meanLength
		<< " m, longest " << st.longest << " m, runs " << st.runs << " (" << st.endInLake << " into lakes); over chunk 0,0: "
		<< rivers.size() << " rivers, " << total << " m, " << lakes.size() << " lakes; ends: loop " << st.endLoop << ", lake " << st.endLake << ", max " << st.endMax << ", dip " << st.endDip);
	CHECK(st.traces > 0);
	CHECK(!rivers.empty());

	// Neighbours see the same rivers where they meet: every river point near a shared border, in
	// either chunk's gather, has its twin (same place, water level, width) in the other's
	auto gatherChunk = [&](int cx, int cz, std::vector<WorldRivers::River>& out, std::vector<WorldRivers::Lake>& l) {
		world.Gather(glm::vec2(cx * 2000.0f - 1000.0f, cz * 2000.0f - 1000.0f), glm::vec2(cx * 2000.0f + 1000.0f, cz * 2000.0f + 1000.0f), out, l);
	};
	int compared = 0, crossings = 0, lakesCompared = 0, lakesMissing = 0;
	float worst = 0.0f;
	const int pairs[4][4] = { { 0, 0, 1, 0 }, { 0, 0, 0, 1 }, { -1, 0, 0, 0 }, { 0, -1, 0, 0 } };
	for (const auto& pr : pairs)
	{
		std::vector<WorldRivers::River> A, B;
		std::vector<WorldRivers::Lake> LA, LB;
		gatherChunk(pr[0], pr[1], A, LA);
		gatherChunk(pr[2], pr[3], B, LB);
		const bool alongX = pr[2] != pr[0];
		const float border = alongX ? (pr[2] * 2000.0f - 1000.0f) : (pr[3] * 2000.0f - 1000.0f);
		for (const auto& la : LA)
		{
			float lo = alongX ? la.boundsMin.x : la.boundsMin.y, hiB = alongX ? la.boundsMax.x : la.boundsMax.y;
			if (hiB < border - 60.0f || lo > border + 60.0f) continue;
			lakesCompared++;
			bool found = false;
			for (const auto& lb : LB) if (lb.key == la.key && std::abs(lb.level - la.level) < 1e-4f && lb.cells.size() == la.cells.size()) found = true;
			if (!found) lakesMissing++;
		}
		for (const auto& r : A)
			for (size_t i = 0; i < r.points.size(); i++)
			{
				const auto& p = r.points[i];
				float c = alongX ? p.pos.x : p.pos.y;
				if (std::abs(c - border) > 40.0f) continue;
				if (i > 0) { float c0 = alongX ? r.points[i - 1].pos.x : r.points[i - 1].pos.y; if ((c0 - border) * (c - border) <= 0.0f) crossings++; }
				float best = 1e9f, dw = 0.0f;
				for (const auto& q2 : B)
					for (const auto& q : q2.points)
					{
						float dd = glm::length(p.pos - q.pos);
						if (dd < best) { best = dd; dw = std::abs(p.water - q.water) + std::abs(p.width - q.width) + std::abs(p.depth - q.depth); }
					}
				compared++;
				worst = std::max(worst, best + dw);
			}
	}
	MESSAGE("river points near 4 shared borders: " << compared << " (" << crossings << " crossings), worst mismatch with the neighbour's " << worst);
	MESSAGE("lakes at those borders: " << lakesCompared << ", missing or different in the neighbour: " << lakesMissing);
	CHECK(lakesMissing == 0);
	CHECK(compared > 0);
	CHECK(worst < 1e-3f);
}
#endif
