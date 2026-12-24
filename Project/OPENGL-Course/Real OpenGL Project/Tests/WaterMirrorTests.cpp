#ifdef RUN_UNIT_TESTS
// The height the water's planar mirror is made for (Rendering/WaterMirrorLevel)
#include "External Libs/doctest.h"

#include <cmath>
#include <vector>

#include "Rendering/WaterMirrorLevel.h"

namespace {
	/// Votes as the water's pixels cast them (water_surface.glsl)
	struct Votes {
		std::vector<uint32_t> v = std::vector<uint32_t>(WaterVotes::BUCKETS * 2, 0u);
		Votes& Water(float height, uint32_t weight)
		{
			const float h = height / WaterVotes::BUCKET;
			const int bucket = (int)std::floor(h) & (WaterVotes::BUCKETS - 1);
			v[bucket] += weight;
			v[WaterVotes::BUCKETS + bucket] += weight * (uint32_t)((h - std::floor(h)) * 63.99f);
			return *this;
		}
		operator const uint32_t*() const { return v.data(); }
	};
	const float DT = 1.0f / 60.0f;
}

TEST_CASE("Water mirror: the level comes from the water that is seen")
{
	WaterMirrorLevel level;
	CHECK_FALSE(level.Update(nullptr, 100.0f, DT, false));
	CHECK_FALSE(level.Valid());
	level.Update(Votes().Water(234.9f, 9000).Water(222.6f, 2000), 240.0f, DT, false);
	REQUIRE(level.Valid());
	CHECK(level.Get() == doctest::Approx(234.9f).epsilon(0.0002));

	// Heights go around every 256 m: below zero and high up alike
	for (float h : { -130.4f, -0.1f, 0.1f, 255.9f, 256.1f, 1700.3f }) {
		WaterMirrorLevel at;
		at.Update(Votes().Water(h, 5000), h + 1.7f, DT, false);
		CHECK(std::abs(at.Get() - h) < 0.02f);
	}
}

TEST_CASE("Water mirror: stays on its water, goes over once when another is clearly more")
{
	WaterMirrorLevel level;
	level.Start(234.9f);
	int changes = 0;
	// Beside the outlet: both about as much, one a little more, then the other
	for (int k = 0; k < 600; k++) {
		const uint32_t river = 5000 + (uint32_t)(1200.0 * std::sin(k * 0.3));
		changes += level.Update(Votes().Water(234.9f, 5000).Water(228.8f, river), 240.0f, DT, false);
	}
	CHECK(changes == 0);
	CHECK(std::abs(level.Get() - 234.9f) < 0.05f);

	// A few frames of the other one (a gap between trunks) are not enough
	for (int k = 0; k < 4; k++) changes += level.Update(Votes().Water(234.9f, 1000).Water(228.8f, 9000), 240.0f, DT, false);
	for (int k = 0; k < 4; k++) changes += level.Update(Votes().Water(234.9f, 5000).Water(228.8f, 5000), 240.0f, DT, false);
	CHECK(changes == 0);
	// Not while the last change still fades
	for (int k = 0; k < 60; k++) changes += level.Update(Votes().Water(234.9f, 1000).Water(228.8f, 9000), 240.0f, DT, true);
	CHECK(changes == 0);
	for (int k = 0; k < 60; k++) changes += level.Update(Votes().Water(234.9f, 1000).Water(228.8f, 9000), 240.0f, DT, false);
	CHECK(changes == 1);
	CHECK(std::abs(level.Get() - 228.8f) < 0.05f);
}

TEST_CASE("Water mirror: slides along a falling river without a step")
{
	WaterMirrorLevel level;
	float worst = 0.0f, last = 0.0f;
	for (int k = 0; k < 900; k++) {		// 15 s along water that falls 4 m, 3 % downhill, seen 30 m around
		const float here = 200.0f - 4.0f * k / 900.0f;
		Votes votes;
		for (int m = -30; m <= 30; m++) votes.Water(here - 0.03f * m, 400 - 10 * std::abs(m));
		level.Update(votes, here + 2.0f, DT, false);
		if (k > 0) worst = std::max(worst, std::abs(level.Get() - last));
		last = level.Get();
		CHECK(std::abs(level.Get() - here) < 0.8f);
	}
	CHECK(worst < 0.05f);
}
#endif
