#ifdef RUN_UNIT_TESTS
// Rivers as one body of water (Procedural/RiverChannel): pools and chutes, confluences without a
// step, water that lies in its channel
#include "External Libs/doctest.h"
#include "Procedural/RiverChannel.h"
#include <algorithm>
#include <cmath>
#include <map>

namespace
{
	const int RES = 129;
	const float CELL = 4.0f;

	/// A tilted plain: 'slope' down along +x, a gentle valley along z = 0
	MeshData Valley(float slope)
	{
		MeshData m;
		for (int z = 0; z < RES; z++) for (int x = 0; x < RES; x++) {
			const float px = (float)(x - RES / 2) * CELL, pz = (float)(z - RES / 2) * CELL;
			m.AddVertex(px, 100.0f - slope * px + 0.04f * std::abs(pz), pz, 0, 0, 0, 1, 0, 1, 0, 0, 0, 0, 1);
		}
		return m;
	}

	RiverCourse Straight(glm::vec2 a, glm::vec2 b, float width, float depth, float levelA, float levelB)
	{
		RiverCourse c(2);
		c[0].pos = a; c[1].pos = b;
		for (RiverPoint& p : c) { p.width = width; p.depth = depth; }
		c[0].water = levelA; c[1].water = levelB;
		return RiverChannel::Resample(c, 1.0f);
	}

	RiverTerrain Terrain(MeshData& m) { return RiverTerrain{ m, RES, CELL, glm::vec2(m.vertices[0], m.vertices[2]) }; }
}

TEST_CASE("River channel - a graded river becomes pools and chutes, never uphill, with the same fall")
{
	for (float slope : { 0.01f, 0.05f, 0.15f }) {
		RiverCourse c = Straight({ -240, 0 }, { 240, 0 }, 4.0f, 1.0f, 100.0f, 100.0f - 480.0f * slope);
		RiverChannel::StepProfile(c, 0, c.size() - 1, 8.0f, 7u);
		RiverChannel::FinishCourse(c);
		CHECK(c.front().water == doctest::Approx(100.0f).epsilon(0.001));
		CHECK(c.back().water == doctest::Approx(100.0f - 480.0f * slope).epsilon(0.001));
		int uphill = 0, flat = 0;
		float steepest = 0.0f;
		for (size_t i = 1; i < c.size(); i++) {
			const float fall = (c[i - 1].water - c[i].water) / glm::length(c[i].pos - c[i - 1].pos);
			if (fall < -1e-4f) uphill++;
			if (fall < 0.35f * slope) flat++;
			steepest = std::max(steepest, fall);
		}
		CHECK(uphill == 0);
		CHECK(flat > (int)c.size() * 3 / 10);     // Pools: a good part of the river is (nearly) level
		CHECK(steepest > 1.5f * slope);           // ... and it falls in the chutes between them
	}
}

TEST_CASE("River channel - white water below a chute, smooth water in the pools")
{
	RiverCourse c = Straight({ 0, 0 }, { 100, 0 }, 3.0f, 1.0f, 10.0f, 10.0f);
	for (size_t i = 0; i < c.size(); i++) c[i].water = 10.0f - 2.0f * glm::smoothstep(40.0f, 50.0f, c[i].pos.x);
	RiverChannel::FinishCourse(c);
	auto at = [&](float x) { return c[(size_t)std::lround(x)]; };
	CHECK(at(20).turbulence < 0.02f);
	CHECK(at(50).turbulence > 0.4f);
	CHECK(at(41).turbulence < at(48).turbulence);  // Clear at the lip
	CHECK(at(95).turbulence < 0.1f);
	CHECK(at(45).speed > 2.0f * at(20).speed);
}

TEST_CASE("River field - where two rivers meet there is one surface, without a step")
{
	std::vector<RiverCourse> rivers = {
		Straight({ -200, 0 }, { 200, 0 }, 6.0f, 1.5f, 20.0f, 20.0f),
		Straight({ -120, -150 }, { 0, 0 }, 3.0f, 0.8f, 24.0f, 20.0f) };
	for (RiverCourse& c : rivers) RiverChannel::FinishCourse(c);
	RiverField field(rivers);
	RiverField::Sample a, b;
	float worst = 0.0f;
	for (float x = -40; x < 20; x += 0.5f) for (float z = -20; z < 8; z += 0.5f) {
		if (!field.At({ x, z }, 0.0f, a) || !field.At({ x + 0.5f, z }, 0.0f, b)) continue;
		worst = std::max(worst, std::abs(a.water - b.water));
	}
	CHECK(worst < 0.15f);
	CHECK(field.At({ 100, 0 }, 0.0f, a));
	CHECK(a.water == doctest::Approx(20.0f));
	CHECK(a.distance == doctest::Approx(-6.0f).epsilon(0.05));
	CHECK(a.velocity.x > 0.2f);
	CHECK_FALSE(field.At({ 100, 60 }, 10.0f, a));
}

TEST_CASE("River water - every spot has one sheet of water over a bed that lies under it")
{
	const float slope = 0.05f;
	MeshData m = Valley(slope);
	const RiverTerrain t = Terrain(m);
	std::vector<RiverCourse> rivers = {
		Straight({ -250, 0 }, { 250, 0 }, 7.0f, 1.6f, 99.5f + 250 * slope, 99.5f - 250 * slope),
		Straight({ -60, -200 }, { 20, 0 }, 4.0f, 0.9f, 107.0f, 98.5f) };
	RiverChannel::StepProfile(rivers[0], 0, rivers[0].size() - 1, 2.0f * CELL, 3u);
	for (RiverPoint& p : rivers[1]) p.water = std::max(p.water, rivers[0][270].water);
	rivers[1].back().water = rivers[0][270].water;
	for (RiverCourse& c : rivers) RiverChannel::FinishCourse(c);
	const RiverField field(rivers);
	std::vector<float> ground((size_t)RES * RES);
	for (int i = 0; i < RES * RES; i++) ground[(size_t)i] = t.Height(i);
	const std::vector<bool> noLake((size_t)RES * RES, false);
	CarveRivers(t, field, ground, noLake, std::vector<float>((size_t)RES * RES, -1e9f), 1.0f);

	std::vector<float> level((size_t)RES * RES, -1e9f);
	std::vector<char> cover((size_t)RES * RES, 0);
	MeshData river, lake;
	BuildWaterSurface(t, field, LakeCells{ level, cover, noLake }, false, river, lake);
	REQUIRE(river.indices.size() > 300);
	CHECK(lake.indices.empty());

	// No two triangles over the same spot, none upside down, no crack: an edge has one or two triangles
	std::map<std::pair<unsigned, unsigned>, int> edges;
	std::map<std::pair<int, int>, int> spots;
	int down = 0, twice = 0;
	for (size_t i = 0; i < river.indices.size(); i += 3) {
		const unsigned* q = &river.indices[i];
		const glm::vec3 a = river.GetPosition(q[0]), b = river.GetPosition(q[1]), c = river.GetPosition(q[2]);
		if (glm::cross(b - a, c - a).y <= 0.0f) down++;
		const glm::vec3 mid = (a + b + c) / 3.0f;
		if (++spots[{ (int)std::lround(mid.x * 50.0f), (int)std::lround(mid.z * 50.0f) }] > 1) twice++;
		for (int k = 0; k < 3; k++) edges[{ std::min(q[k], q[(k + 1) % 3]), std::max(q[k], q[(k + 1) % 3]) }]++;
	}
	int crowded = 0;
	for (auto& e : edges) if (e.second > 2) crowded++;
	CHECK(down == 0);
	CHECK(twice == 0);
	CHECK(crowded == 0);

	// Mid-channel the ground is under the water; the water's outer edge is in the ground
	int bare = 0, inside = 0;
	for (int v = 0; v < river.GetVertexCount(); v++) {
		const float* q = &river.vertices[(size_t)v * 14];
		if (q[3] > -1.5f) continue;
		inside++;
		if (t.HeightAt({ q[0], q[2] }) > q[1] - 0.02f) bare++;
	}
	REQUIRE(inside > 200);
	CHECK(bare <= inside / 50);
	std::map<unsigned, int> open;
	for (auto& e : edges) if (e.second == 1) { open[e.first.first]++; open[e.first.second]++; }
	int hanging = 0;
	const float half = (float)(RES / 2) * CELL;
	for (auto& e : open) {
		const float* q = &river.vertices[(size_t)e.first * 14];
		if (std::max(std::abs(q[0]), std::abs(q[2])) > half - 0.1f) continue;   // Runs off the map
		if (t.HeightAt({ q[0], q[2] }) < q[1] - 0.05f) hanging++;
	}
	CHECK(hanging == 0);
}

TEST_CASE("River rocks - the same every time, along the river, none inside another")
{
	MeshData m = Valley(0.08f);
	const RiverTerrain t = Terrain(m);
	std::vector<RiverCourse> rivers = { Straight({ -250, 0 }, { 250, 0 }, 6.0f, 1.2f, 119.0f, 79.0f) };
	RiverChannel::StepProfile(rivers[0], 0, rivers[0].size() - 1, 2.0f * CELL, 3u);
	RiverChannel::FinishCourse(rivers[0]);
	const RiverField field(rivers);
	const std::vector<RiverRock> a = PlaceRiverRocks(t, field, rivers, 1.0f, 5u), b = PlaceRiverRocks(t, field, rivers, 1.0f, 5u);
	REQUIRE(a.size() > 50);
	REQUIRE(a.size() == b.size());
	int far = 0, inside = 0, moved = 0;
	for (size_t i = 0; i < a.size(); i++) {
		if (a[i].pos != b[i].pos) moved++;
		if (std::abs(a[i].pos.z) > 12.0f) far++;
		for (size_t k = 0; k < i; k++) if (glm::length(glm::vec2(a[i].pos.x - a[k].pos.x, a[i].pos.z - a[k].pos.z)) < 0.5f * (a[i].size + a[k].size)) inside++;
	}
	CHECK(moved == 0);
	CHECK(far == 0);
	CHECK(inside == 0);
	CHECK(PlaceRiverRocks(t, field, rivers, 0.0f, 5u).empty());
}
#endif
