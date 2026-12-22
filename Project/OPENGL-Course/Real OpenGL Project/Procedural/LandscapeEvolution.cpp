#include "Procedural/LandscapeEvolution.h"
#include "Procedural/FlowRouting.h"
#include "Procedural/ParallelRows.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <queue>

namespace
{
	constexpr float PI = 3.14159265f;
	constexpr float AREA_POWER = 0.45f;     // m of the stream power law (slope to the 1: m/n ~ 0.45 in nature)

	float Hash2(int x, int z, uint32_t seed)
	{
		uint32_t h = (uint32_t)x * 0x8DA6B343u ^ (uint32_t)z * 0xD8163841u ^ seed * 0xCB1AB31Fu;
		h ^= h >> 16; h *= 0x7FEB352Du; h ^= h >> 15; h *= 0x846CA68Bu; h ^= h >> 16;
		return (float)(h >> 8) / 16777216.0f;
	}
	// Smooth noise, -1..1
	float Noise(float x, float z, uint32_t seed)
	{
		const float fx = std::floor(x), fz = std::floor(z);
		float u = x - fx, v = z - fz;
		u = u * u * u * (u * (u * 6.0f - 15.0f) + 10.0f);
		v = v * v * v * (v * (v * 6.0f - 15.0f) + 10.0f);
		const int i = (int)fx, j = (int)fz;
		const float a = Hash2(i, j, seed), b = Hash2(i + 1, j, seed), c = Hash2(i, j + 1, seed), d = Hash2(i + 1, j + 1, seed);
		return (a + (b - a) * u + (c - a) * v + (a - b - c + d) * u * v) * 2.0f - 1.0f;
	}
	float Fractal(float x, float z, uint32_t seed, int octaves)
	{
		float sum = 0.0f, amp = 0.5f;
		for (int o = 0; o < octaves; o++) {
			sum += amp * Noise(x, z, seed + (uint32_t)o * 101u);
			const float rx = 0.8f * x - 0.6f * z, rz = 0.6f * x + 0.8f * z; // Turned each octave: no grid shows
			x = rx * 2.03f + 13.7f; z = rz * 2.03f + 7.1f;
			amp *= 0.5f;
		}
		return sum;
	}
	float Smoothstep(float a, float b, float x)
	{
		const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
		return t * t * (3.0f - 2.0f * t);
	}

	struct Grid
	{
		int res = 0;
		float cell = 1.0f;
		std::vector<float> h;
		float At(int x, int z) const { return h[(size_t)std::clamp(z, 0, res - 1) * res + std::clamp(x, 0, res - 1)]; }
		float Bilinear(float x, float z) const
		{
			x = std::clamp(x, 0.0f, (float)(res - 1)); z = std::clamp(z, 0.0f, (float)(res - 1));
			const int i = std::min((int)x, res - 2), j = std::min((int)z, res - 2);
			const float u = x - i, v = z - j;
			return (At(i, j) * (1 - u) + At(i + 1, j) * u) * (1 - v) + (At(i, j + 1) * (1 - u) + At(i + 1, j + 1) * u) * v;
		}
	};

	// Gaussian-like blur (three box passes each way), radius in cells
	void Blur(std::vector<float>& f, int res, int radius)
	{
		if (radius < 1) return;
		std::vector<float> tmp(f.size());
		auto Pass = [&](const std::vector<float>& src, std::vector<float>& dst, int step, int line) {
			ParallelRows(res, [&](int a, int b) {
				for (int l = a; l < b; l++) {
					const size_t base = (size_t)l * line;
					auto S = [&](int i) { return src[base + (size_t)std::clamp(i, 0, res - 1) * step]; };
					double sum = 0.0;
					for (int i = -radius; i <= radius; i++) sum += S(i);
					for (int i = 0; i < res; i++) {
						dst[base + (size_t)i * step] = (float)(sum / (2 * radius + 1));
						sum += S(i + radius + 1) - S(i - radius);
					}
				}
			});
		};
		for (int p = 0; p < 3; p++) { Pass(f, tmp, 1, res); Pass(tmp, f, res, 1); }
	}

	// The simulation's grid, bent: water flows along a grid's 8 directions, and on a straight grid
	// that shows as valleys kilometres long running exactly north or at 45 degrees. On a grid that
	// itself curves (differently at every size), the same straight runs are curves of the land.
	struct Bend
	{
		float cell = 1.0f; uint32_t seed = 0; bool on = false;
		void Offset(float x, float z, float& ox, float& oz) const // Position on the straight grid (metres) -> shift (metres)
		{
			if (!on) { ox = oz = 0.0f; return; }
			const float a = 1.0f / (cell * 11.0f), b = 1.0f / (cell * 37.0f);
			ox = cell * (2.6f * Noise(x * a, z * a, seed) + 6.0f * Noise(x * b, z * b, seed + 1u));
			oz = cell * (2.6f * Noise(x * a + 31.7f, z * a + 5.1f, seed + 2u) + 6.0f * Noise(x * b + 9.3f, z * b + 71.9f, seed + 3u));
		}
		// The straight grid's position that is shifted to (wx, wz)
		void Inverse(float wx, float wz, float& x, float& z) const
		{
			x = wx; z = wz;
			if (!on) return;
			for (int k = 0; k < 8; k++) { float ox, oz; Offset(x, z, ox, oz); x = wx - ox; z = wz - oz; }
		}
	};

	class Evolution
	{
	public:
		Evolution(const LandscapeParams& p) : p(p) {}

		LandscapeParams p;
		int res = 0;
		float cell = 1.0f;
		float extent = 1.0f;                 // Metres across the simulated square
		float targetRelief = 100.0f;
		float headArea = 1500.0f;            // Square metres of ground that feed a brook where it starts
		float K = 1.0f;                      // Erodibility: found so that the relief comes out as asked
		std::vector<float> h, uplift, rain, sediment, discharge, foldOffset;
		std::vector<float> posX, posZ;       // Where each cell is, in cells
		std::vector<uint8_t> outlet, steady;
		FlowRouting flow;
		uint32_t step = 0;

		// Hardness of the rock at a point of the ground: beds stacked on each other, folded and tilted
		float Hardness(int i, float height) const
		{
			if (p.strata <= 0.0f) return 0.0f;
			const float s = (height + foldOffset[i]) / std::max(p.strataThickness, 1.0f);
			const float bed = std::floor(s), t = s - bed;
			const float a = Hash2((int)bed, 77, p.seed) * 2.0f - 1.0f, b = Hash2((int)bed + 1, 77, p.seed) * 2.0f - 1.0f;
			return (a + (b - a) * Smoothstep(0.82f, 1.0f, t)) * p.strata; // -strata (soft) .. +strata (hard)
		}

		void PrepareRock()
		{
			foldOffset.resize(h.size());
			const float dir = Hash2(3, 5, p.seed) * 2.0f * PI;
			const float dx = std::cos(dir) * p.strataTilt, dz = std::sin(dir) * p.strataTilt;
			const float fold = 0.0022f;
			ParallelRows(res, [&](int z0, int z1) {
				for (int z = z0; z < z1; z++) for (int x = 0; x < res; x++) {
					const float wx = posX[(size_t)z * res + x] * cell, wz = posZ[(size_t)z * res + x] * cell;
					foldOffset[(size_t)z * res + x] = wx * dx + wz * dz
						+ p.strataThickness * 1.6f * Fractal(wx * fold, wz * fold, p.seed + 900u, 3);
				}
			});
		}

		// Rain: more where the ground rises against the wind
		void Rain()
		{
			const float area = cell * cell;
			rain.assign(h.size(), area);
			if (p.windward <= 0.0f) return;
			std::vector<float> smooth = h;
			Blur(smooth, res, std::max(1, (int)(extent * 0.02f / cell)));
			const float a = p.windAngle * PI / 180.0f, wx = -std::cos(a), wz = -std::sin(a); // The way it blows
			ParallelRows(res, [&](int z0, int z1) {
				for (int z = z0; z < z1; z++) for (int x = 0; x < res; x++) {
					auto S = [&](int i, int j) { return smooth[(size_t)std::clamp(j, 0, res - 1) * res + std::clamp(i, 0, res - 1)]; };
					const float up = ((S(x + 1, z) - S(x - 1, z)) * wx + (S(x, z + 1) - S(x, z - 1)) * wz) / (2.0f * cell);
					rain[(size_t)z * res + x] = area * std::exp(p.windward * std::clamp(up * 2.5f, -1.2f, 1.2f));
				}
			});
		}

		// One step of dt (in units where a step of 1 raises the fastest ground by the whole relief)
		void Step(float dt, float randomness)
		{
			const int n = res * res;
			// A brook keeps its bed from one step to the next; the slopes' water finds its way anew
			steady.assign(n, 0);
			if ((int)discharge.size() == n) for (int i = 0; i < n; i++) steady[i] = discharge[i] > 0.4f * headArea;
			flow.Route(h, res, &outlet, randomness, p.seed * 7919u + step, &steady, &posX, &posZ);
			flow.Accumulate(discharge, &rain);
			step++;

			const float baseTan = std::tan(std::clamp(p.talusAngle, 5.0f, 75.0f) * PI / 180.0f);
			power.resize(n); talus.resize(n);
			ParallelRows(res, [&](int z0, int z1) {
				for (int i = z0 * res; i < z1 * res; i++) {
					const float hard = Hardness(i, h[i]);
					// Loose material goes three times as easily as average rock
					const float loose = Smoothstep(0.0f, 2.0f, sediment[i]);
					const float resist = std::exp2(-2.6f * hard) * (1.0f - loose) + 2.0f * loose;
					// A brook starts where enough water gathers: above it the slopes only slide and creep
					const float channel = Smoothstep(0.4f * headArea, 1.8f * headArea, discharge[i]);
					power[i] = channel > 0.0f ? K * resist * dt * channel * std::pow(discharge[i], AREA_POWER) : 0.0f;
					talus[i] = baseTan * (std::exp2(1.5f * hard) * (1.0f - loose) + 0.85f * loose);
				}
			});

			// From the outlets up: each cell against the one it drains to, already solved. What the
			// river lays down here (the last step's load) is part of the balance: laid down after the
			// cut instead, it dammed the river behind every fan.
			if ((int)laid.size() != n) laid.assign(n, 0.0f);
			std::vector<float>& load = scratch;                        // Metres over one cell: cut here (> 0) or laid down (< 0)
			load.assign(n, 0.0f); own.assign(n, 0.0f);
			for (int k = 0; k < n; k++) {
				const int i = flow.order[k], r = flow.receiver[i];
				if (r < 0) continue;
				const float dist = Distance(i, r);
				const float raised = h[i] + uplift[i] * dt;
				const float base = h[r];
				const float f = power[i] / dist;
				float now = (raised + laid[i] + f * base) / (1.0f + f);
				now = std::min(now, base + talus[i] * dist);           // Slides
				now = std::max(now, base + 0.0005f * dist);            // Lower than its way out (a hollow, a fan across the valley): filled up to it
				load[i] = own[i] = raised - now;
				h[i] = now;
			}

			// Down again with the load, for what it will lay down on the way
			for (int k = n - 1; k >= 0; k--) {
				const int i = flow.order[k], r = flow.receiver[i];
				if (r < 0) continue;
				float& carried = load[i];                              // Its own, and all that came from above
				sediment[i] = std::max(sediment[i] - own[i], 0.0f);
				laid[i] = p.deposition * std::max(carried, 0.0f) * cell * cell / std::max(discharge[i], cell * cell);
				load[r] += carried;
			}
		}

		// Slopes the flow's own direction did not catch, and the rounding of crests by creep
		void Settle(int passes, float creep)
		{
			std::vector<float>& next = scratch;
			next.resize(h.size());
			const float baseTan = std::tan(std::clamp(p.talusAngle, 5.0f, 75.0f) * PI / 180.0f);
			for (int pass = 0; pass < passes; pass++) {
				ParallelRows(res, [&](int z0, int z1) {
					for (int z = z0; z < z1; z++) for (int x = 0; x < res; x++) {
						const int i = z * res + x;
						if (outlet[i] || x == 0 || z == 0 || x == res - 1 || z == res - 1) { next[i] = h[i]; continue; }
						const float hard = Hardness(i, h[i]);
						const float limit = baseTan * std::exp2(1.5f * hard) * 1.15f;
						float move = 0.0f, lap = 0.0f;
						for (int dz = -1; dz <= 1; dz++) for (int dx = -1; dx <= 1; dx++) {
							if (!dx && !dz) continue;
							const float d = cell * ((dx && dz) ? 1.41421356f : 1.0f);
							const float diff = h[i + dz * res + dx] - h[i];
							lap += diff * ((dx && dz) ? 0.5f : 1.0f);
							const float over = std::abs(diff) - limit * d;
							if (over > 0.0f) move += (diff > 0.0f ? over : -over) * 0.1f;
						}
						// What slides into a brook is carried off by it: a channel is never filled from its sides
						const float dry = 1.0f - Smoothstep(0.3f * headArea, headArea, discharge[i]);
						const float change = move + creep * lap / 6.0f;
						next[i] = h[i] + (change > 0.0f ? change * dry : change);
					}
				});
				h.swap(next);
			}
		}

		// Rivers wear their valleys wider as well as deeper: a floor either side of the channel, its
		// width growing with the river (narrow where it saws through hard rock, wide in soft), and
		// the slope above it cut back to what the rock holds
		void Widen(float width)
		{
			if (width <= 0.0f) return;
			const float baseTan = std::tan(std::clamp(p.talusAngle, 5.0f, 75.0f) * PI / 180.0f);
			std::vector<float>& limit = scratch;
			limit.assign(h.size(), 1e30f);
			const float least = 25.0f * headArea;
			for (int z = 0; z < res; z++) for (int x = 0; x < res; x++) {
				const int i = z * res + x;
				if (discharge[i] < least) continue;
				const float hard = Hardness(i, h[i]);
				const float half = width * std::pow(discharge[i] / 1.0e6f, 0.4f) * std::exp2(-2.0f * hard)
					* (1.0f + 0.7f * Noise(posX[i] * cell / 170.0f, posZ[i] * cell / 170.0f, p.seed + 71u));
				if (half < cell) continue;
				const float slope = baseTan * std::exp2(1.5f * hard);
				const int reach = (int)std::ceil((half + 40.0f) / cell) + 1;
				for (int dz = -reach; dz <= reach; dz++) for (int dx = -reach; dx <= reach; dx++) {
					const int nx = x + dx, nz = z + dz;
					if (nx < 0 || nz < 0 || nx >= res || nz >= res) continue;
					const int j = nz * res + nx;
					const float ax = posX[j] - posX[i], az = posZ[j] - posZ[i];
					const float d = cell * std::sqrt(ax * ax + az * az);
					const float t = std::min(d / half, 1.0f);
					const float top = h[i] + half * 0.05f * t * t + std::max(d - half, 0.0f) * slope;
					limit[j] = std::min(limit[j], top);
				}
			}
			for (size_t i = 0; i < h.size(); i++) if (!outlet[i]) h[i] = std::min(h[i], limit[i]);
		}

		struct Lake { int gate = -1; float level = 0.0f; std::vector<int> cells; float dam = 0.0f; };

		// Lakes: where a glacier's end moraine (or a landslide) closed a valley at a narrow place and
		// the valley behind it filled. Every river is tried along its whole length: the best place
		// holds much water behind a short dam. The water's edge is the valley's own contour line.
		// lo, hi: the cells (each way) the lakes must lie in
		std::vector<Lake> DamValleys(int count, float depth, int lo, int hi)
		{
			std::vector<Lake> chosen;
			if (count <= 0 || depth <= 0.0f) return chosen;
			const int n = res * res;
			flow.Route(h, res, &outlet, 0.0f, 0, nullptr, &posX, &posZ);
			flow.Accumulate(discharge, &rain);
			// Who drains into each cell
			std::vector<int> first(n, -1), next(n, -1);
			for (int i = 0; i < n; i++) if (flow.receiver[i] >= 0) { next[i] = first[flow.receiver[i]]; first[flow.receiver[i]] = i; }
			auto Inside = [&](int i) { const int x = i % res, z = i / res; return x >= lo && z >= lo && x <= hi && z <= hi; };
			const float side = (hi - lo) * cell, whole = side * side;
			struct Site { float score; Lake lake; };
			std::vector<Site> sites;
			std::vector<int> stack;
			const int every = std::max(1, (int)(24.0f / cell));
			for (int i = 0; i < n; i++) {
				const int x = i % res, z = i / res;
				if (discharge[i] < 40.0f * headArea || !Inside(i) || (int)(Hash2(x, z, p.seed + 5u) * every) != 0) continue;
				const int r = flow.receiver[i];
				if (r < 0) continue;
				Lake lake;
				lake.gate = i;
				lake.level = h[i] + depth * (0.65f + 0.35f * Hash2(x, z, p.seed + 6u));
				// The dam, from one side of the valley to the other, across the river's way (over ~40 m)
				float dx = 0.0f, dz = 0.0f;
				Heading(i, dx, dz);
				float width = 0.0f; bool closed = true;
				for (int side2 = -1; side2 <= 1; side2 += 2) {
					bool bank = false;
					for (float d = cell; d < 220.0f; d += cell) {
						const int bx = (int)std::lround(x - dz * side2 * d / cell), bz = (int)std::lround(z + dx * side2 * d / cell);
						if (bx < 1 || bz < 1 || bx >= res - 1 || bz >= res - 1) break;
						if (h[(size_t)bz * res + bx] >= lake.level + 1.0f) { bank = true; width += d; break; }
					}
					closed &= bank;
				}
				if (!closed) continue;
				lake.dam = width;
				bool good = true;
				stack.assign(1, i);
				while (!stack.empty() && good) {
					const int c = stack.back(); stack.pop_back();
					lake.cells.push_back(c);
					if (!Inside(c)) good = false;
					for (int d = first[c]; d >= 0; d = next[d]) if (h[d] < lake.level) stack.push_back(d);
				}
				const float area = lake.cells.size() * cell * cell;
				if (!good || area < 0.0035f * whole || area > 0.05f * whole) continue;
				sites.push_back({ area / (width + 30.0f) / std::sqrt(std::max(area, 1.0f)), std::move(lake) });
			}
			std::sort(sites.begin(), sites.end(), [](const Site& a, const Site& b) { return a.score != b.score ? a.score > b.score : a.lake.gate < b.lake.gate; });
			std::vector<char> taken(n, 0);
			for (auto& s : sites) {
				if ((int)chosen.size() >= count) break;
				bool clear = true;
				for (int c : s.lake.cells) if (taken[c]) { clear = false; break; }
				const int gx = s.lake.gate % res, gz = s.lake.gate / res;
				for (const Lake& o : chosen) if (std::hypot((float)(o.gate % res - gx), (float)(o.gate / res - gz)) * cell < 0.22f * side) clear = false;
				if (!clear) continue;
				for (int c : s.lake.cells) taken[c] = 1;
				chosen.push_back(std::move(s.lake));
			}
			for (const Lake& lake : chosen) {
				// The moraine: a crest across the valley, uneven, its sides as loose stones lie; where
				// the river leaves, a saddle just at the water's level
				const int gx = lake.gate % res, gz = lake.gate / res;
				float dx = 0.0f, dz = 0.0f;
				Heading(lake.gate, dx, dz);
				const int reach = (int)((lake.dam * 0.7f + depth * 5.0f + 60.0f) / cell);
				const float notch = (Hash2(gx, gz, p.seed + 8u) - 0.5f) * 0.25f * lake.dam;
				for (int oz = -reach; oz <= reach; oz++) for (int ox = -reach; ox <= reach; ox++) {
					const int nx = gx + ox, nz = gz + oz;
					if (nx < 1 || nz < 1 || nx >= res - 1 || nz >= res - 1) continue;
					const float mx = ox * cell, mz = oz * cell;
					const float across = -mx * dz + mz * dx;
					if (std::abs(across) > lake.dam * 0.7f + 25.0f) continue;
					// Bowed downstream, like the ice front that left it
					const float along = mx * dx + mz * dz - 0.12f * lake.dam * (1.0f - (across * across) / (0.25f * lake.dam * lake.dam + 1.0f))
						+ 6.0f * Noise(across / 34.0f, 3.7f, p.seed + 9u);
					const float lumps = 1.6f + 1.8f * Fractal((nx * cell) / 28.0f, (nz * cell) / 28.0f, p.seed + 10u, 3)
						+ 5.0f * Smoothstep(5.0f, 45.0f, std::abs(across - notch)); // Lowest at the notch, down the whole face: the river's bed
					const float gate = Smoothstep(3.0f, 14.0f, std::abs(across - notch));
					const float crest = lake.level + std::max(lumps, 0.5f) * gate;
					const float down = std::max(along - 7.0f, 0.0f) * 0.27f, up = std::max(-along - 7.0f, 0.0f) * 0.45f;
					const float top = crest - down - up;
					float& ground = h[(size_t)nz * res + nx];
					if (top > ground) { sediment[(size_t)nz * res + nx] += top - ground; ground = top; }
				}
			}
			return chosen;
		}

		float Relief() const
		{
			// The height the highest hundredth stands at, over the base: one spike does not set the scale
			std::vector<float> s; s.reserve(h.size() / 7 + 1);
			for (size_t i = 0; i < h.size(); i += 7) s.push_back(h[i]);
			const size_t k = (size_t)(s.size() * 0.995);
			std::nth_element(s.begin(), s.begin() + k, s.end());
			return s[k];
		}

	private:
		// The way the river runs around a cell (unit vector on the grid), over its next ~40 metres
		void Heading(int i, float& dx, float& dz) const
		{
			int c = i;
			for (float d = 0.0f; d < 40.0f && flow.receiver[c] >= 0; d += cell) c = flow.receiver[c];
			dx = (float)(c % res - i % res); dz = (float)(c / res - i / res);
			const float len = std::sqrt(dx * dx + dz * dz);
			if (len > 0.0f) { dx /= len; dz /= len; } else dx = 1.0f;
		}
		float Distance(int i, int r) const { const float dx = posX[i] - posX[r], dz = posZ[i] - posZ[r]; return cell * std::sqrt(dx * dx + dz * dz); }
		std::vector<float> power, talus, scratch, laid, own;
	};
}

LandscapeResult EvolveLandscape(const std::vector<float>& input, int res, const LandscapeParams& params,
	const std::function<void(float)>& progress)
{
	LandscapeResult out;
	if (res < 17 || (int)input.size() != res * res || params.cellSize <= 0.0f) { out.height = input; return out; }
	const auto mm = std::minmax_element(input.begin(), input.end());
	const float base = *mm.first, range = *mm.second - *mm.first;
	if (range <= 1e-4f) { out.height = input; return out; }

	Grid in; in.res = res; in.cell = params.cellSize; in.h = input;
	const float size = (res - 1) * params.cellSize;

	Evolution e(params);
	e.targetRelief = range * std::max(params.reliefScale, 0.01f);
	e.headArea = 1500.0f * std::pow(size / 2000.0f, 1.0f) / std::max(params.valleyDensity * params.valleyDensity, 0.01f);

	// The simulated square is larger than the terrain: its rivers run on to a coast around it, and
	// the terrain is the part cut out of the middle (at its own edge, valleys and ridges run on)
	const float margin = std::ceil(0.14f * (res - 1)) * params.cellSize;
	e.extent = size + 2.0f * margin;

	// Grids: the finest at the terrain's own spacing, each coarser one twice as wide, to ~100 cells
	int finest = 0;
	while (e.extent / (params.cellSize * (float)(1 << (finest + 1))) > 90.0f) finest++;
	const int levels = finest + 1;

	// How fast the ground rises: the input's broad shape
	auto UpliftAt = [&](const Grid& broad, float lo, float hi, float wx, float wz) {
		const float n = std::clamp((broad.Bilinear(wx / broad.cell, wz / broad.cell) - lo) / std::max(hi - lo, 1e-4f), 0.0f, 1.0f);
		return 1.0f + ((0.12f + 0.88f * n * std::sqrt(n)) - 1.0f) * params.follow;
	};
	Grid broad = in;
	Blur(broad.h, res, std::max(1, (int)(0.022f * (float)res)));
	const auto bm = std::minmax_element(broad.h.begin(), broad.h.end());
	const float lo = *bm.first, hi = *bm.second;

	// Where the rivers leave: a few gates in the lowest parts of the edge around the terrain (water
	// that could leave everywhere would run straight out in short brooks from one hill in the middle)
	std::vector<std::pair<float, float>> gates;
	{
		const int samples = 256;
		auto EdgePoint = [&](int s) {
			const float t = 4.0f * (float)s / samples, f = t - std::floor(t), a = -margin, b = size + margin, m = a + (b - a) * f;
			switch ((int)t) { case 0: return std::make_pair(m, a); case 1: return std::make_pair(b, m); case 2: return std::make_pair(a + b - m, b); default: return std::make_pair(a, a + b - m); }
		};
		std::vector<std::pair<float, int>> low;
		for (int s = 0; s < samples; s++) {
			const auto q = EdgePoint(s);
			low.push_back({ UpliftAt(broad, lo, hi, q.first, q.second) + 0.25f * Hash2(s / 16, 11, params.seed), s });
		}
		std::sort(low.begin(), low.end());
		std::vector<int> taken;
		for (const auto& c : low) {
			bool apart = true;
			for (int t : taken) { const int d = std::abs(t - c.second); if (std::min(d, samples - d) < samples / 5) apart = false; }
			if (apart) { taken.push_back(c.second); gates.push_back(EdgePoint(c.second)); }
			if ((int)gates.size() >= 3) break;
		}
	}

	float done = 0.0f, total = 0.0f;
	std::vector<int> steps(levels);
	for (int l = 0; l < levels; l++) {
		steps[l] = l == 0 ? 160 : std::max(14, 70 >> (l - 1));
		total += steps[l] * std::pow(4.0f, (float)l);
	}

	Bend bend;
	for (int l = 0; l < levels; l++)
	{
		const float cell = params.cellSize * (float)(1 << (finest - l));
		const int r = (int)std::ceil(e.extent / cell) + 1;
		const Grid previous{ e.res, e.cell, e.h };
		const Grid previousSediment{ e.res, e.cell, e.sediment };
		const Bend previousBend = bend;
		bend.cell = cell; bend.seed = params.seed * 13u + 500u * (uint32_t)l; bend.on = l + 1 < levels;
		e.res = r; e.cell = cell;
		const int n = r * r;
		e.h.assign(n, 0.0f); e.uplift.assign(n, 0.0f); e.sediment.assign(n, 0.0f); e.outlet.assign(n, 0);
		e.posX.resize(n); e.posZ.resize(n);
		ParallelRows(r, [&](int z0, int z1) {
			for (int z = z0; z < z1; z++) for (int x = 0; x < r; x++) {
				const int i = z * r + x;
				float ox, oz;
				bend.Offset(x * cell, z * cell, ox, oz);
				e.posX[i] = x + ox / cell; e.posZ[i] = z + oz / cell;
				const float wx = x * cell + ox - margin, wz = z * cell + oz - margin; // From the terrain's corner
				const float d = std::min(std::min((float)x, (float)(r - 1 - x)), std::min((float)z, (float)(r - 1 - z))) * cell;
				if (d <= 0.0f) for (const auto& g : gates)
					if (std::max(std::abs(x * cell - margin - g.first), std::abs(z * cell - margin - g.second)) < 0.02f * e.extent) e.outlet[i] = 1;
				e.uplift[i] = e.targetRelief * UpliftAt(broad, lo, hi, wx, wz);
				const float rough = Fractal(wx / (cell * 5.0f), wz / (cell * 5.0f), params.seed + 31u * (uint32_t)l, 3);
				if (l == 0) {
					const float own = (in.Bilinear(wx / in.cell, wz / in.cell) - base) * params.reliefScale;
					e.h[i] = e.outlet[i] ? 0.0f : own * 0.6f + (rough + 1.0f) * 0.02f * e.targetRelief;
				} else {
					// The coarser grid's land, with the small unevenness new brooks start from
					float px, pz;
					previousBend.Inverse(wx + margin, wz + margin, px, pz);
					px /= previous.cell; pz /= previous.cell;
					e.h[i] = e.outlet[i] ? 0.0f : previous.Bilinear(px, pz) + rough * cell * 0.22f;
					e.sediment[i] = previousSediment.Bilinear(px, pz);
				}
			}
		});
		e.PrepareRock();

		if (l == 0) {
			// The erodibility that gives the asked relief: slope ~ uplift / K; a first guess, then
			// corrected as the land forms
			e.K = 12.0f * std::pow(1.0f, AREA_POWER);
		}
		const float dt = l == 0 ? 0.05f : 0.02f / (float)l;
		for (int s = 0; s < steps[l]; s++) {
			if (s % 10 == 0) e.Rain();
			e.Step(dt, 0.55f);
			if (s % 4 == 3) e.Settle(1, 0.12f);
			if (s % (l + 1 < levels ? 6 : 8) == 5) e.Widen(params.valleyWidth);
			if (l == 0 && s >= 10) {
				const float ratio = e.Relief() / e.targetRelief;
				e.K *= std::clamp(std::pow(ratio, 0.35f), 0.8f, 1.25f);
			}
			done += std::pow(4.0f, (float)l);
			if (progress) progress(done / total);
		}
		e.Settle(3, 0.1f);
	}

	// The terrain's own part of the square (the finest grid is straight, at the terrain's spacing)
	const int off = (int)std::lround(margin / params.cellSize);
	const auto lakes = e.DamValleys(params.lakes, params.lakeDepth, off + res / 24, off + res - 1 - res / 24);
	out.height.resize(input.size()); out.discharge.resize(input.size()); out.deposit.resize(input.size());
	for (int z = 0; z < res; z++) for (int x = 0; x < res; x++) {
		const int i = z * res + x, j = std::min(z + off, e.res - 1) * e.res + std::min(x + off, e.res - 1);
		out.height[i] = base + e.h[j];
		out.discharge[i] = e.discharge[j];
		out.deposit[i] = e.sediment[j];
	}
	char msg[128];
	snprintf(msg, sizeof(msg), "%d grids, relief %.0f m, %d of %d lakes", levels, e.Relief(), (int)lakes.size(), params.lakes);
	out.info = msg;
	return out;
}
