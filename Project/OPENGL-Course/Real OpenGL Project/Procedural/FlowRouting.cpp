#include "Procedural/FlowRouting.h"
#include "Procedural/ParallelRows.h"

#include <algorithm>
#include <cmath>
#include <queue>

namespace
{
	const int DX[8] = { 1, -1, 0, 0, 1, 1, -1, -1 };
	const int DZ[8] = { 0, 0, 1, -1, 1, -1, 1, -1 };
	const float INV_DIST[8] = { 1.0f, 1.0f, 1.0f, 1.0f, 0.70710678f, 0.70710678f, 0.70710678f, 0.70710678f };

	inline uint32_t Mix(uint32_t h)
	{
		h ^= h >> 16; h *= 0x7FEB352Du; h ^= h >> 15; h *= 0x846CA68Bu; h ^= h >> 16;
		return h;
	}
}

void FlowRouting::SortDownstreamFirst()
{
	const int n = res * res;
	// Donors of each cell, next to each other; then each river from its mouth up, one branch to its
	// end before the next (neighbours in the order are neighbours on the ground: the passes that
	// follow it stay in the processor's cache)
	m_First.assign((size_t)n + 1, 0);
	m_Donors.resize(n);
	order.resize(n);
	for (int i = 0; i < n; i++) if (receiver[i] >= 0) m_First[receiver[i] + 1]++;
	for (int i = 0; i < n; i++) m_First[i + 1] += m_First[i];
	m_Cursor.assign(m_First.begin(), m_First.end() - 1);
	for (int i = 0; i < n; i++) if (receiver[i] >= 0) m_Donors[m_Cursor[receiver[i]]++] = i;
	int count = 0;
	std::vector<int>& stack = m_Cursor;
	for (int i = 0; i < n; i++) {
		if (receiver[i] >= 0) continue;
		int top = 0;
		stack[top++] = i;
		while (top > 0) {
			const int cell = stack[--top];
			order[count++] = cell;
			for (int d = m_First[cell]; d < m_First[cell + 1]; d++) stack[top++] = m_Donors[d];
		}
	}
}

void FlowRouting::Route(const std::vector<float>& height, int resolution, const std::vector<uint8_t>* outlet,
	float randomness, uint32_t seed, const std::vector<uint8_t>* steady,
	const std::vector<float>* posX, const std::vector<float>* posZ)
{
	res = resolution;
	const int n = res * res;
	receiver.resize(n);
	const float power = randomness > 0.0f ? 1.0f / randomness : 0.0f;

	// The way down from every cell; none lower: the bottom of a hollow (its own receiver for now)
	ParallelRows(res, [&](int z0, int z1) {
		for (int z = z0; z < z1; z++)
			for (int x = 0; x < res; x++) {
				const int i = z * res + x;
				const bool edge = x == 0 || z == 0 || x == res - 1 || z == res - 1;
				if (outlet ? (*outlet)[i] != 0 : edge) { receiver[i] = -1; continue; }
				const float h = height[i];
				float best = 0.0f;
				int to = i;
				const bool wander = randomness > 0.0f && !(steady && (*steady)[i]);
				uint32_t draw = wander ? Mix((uint32_t)i * 0x9E3779B9u ^ seed) : 0u;
				for (int k = 0; k < 8; k++) {
					const int nx = x + DX[k], nz = z + DZ[k];
					if (edge && (nx < 0 || nz < 0 || nx >= res || nz >= res)) continue;
					const int j = nz * res + nx;
					float slope = h - height[j];
					if (slope <= 0.0f) continue;
					if (posX) {
						const float ax = (*posX)[j] - (*posX)[i], az = (*posZ)[j] - (*posZ)[i];
						slope /= std::sqrt(ax * ax + az * az);
					} else slope *= INV_DIST[k];
					float score = slope;
					if (wander) {
						// Drawn with chances proportional to slope^power (the largest of u^(1/w), as logs)
						draw = draw * 1664525u + 1013904223u;
						const float u = ((float)(Mix(draw) >> 8) + 0.5f) / 16777216.0f;
						score = std::pow(slope, power) / -std::log(u);
					}
					if (score > best) { best = score; to = j; }
				}
				receiver[i] = to;
			}
	});

	std::vector<int> pits;
	for (int i = 0; i < n; i++) if (receiver[i] == i) { pits.push_back(i); receiver[i] = -1; }
	SortDownstreamFirst();
	water = height;
	if (pits.empty()) return;

	// Hollows: 1.. per pit, 0 = drains off the map
	m_Basin.assign(n, 0);
	for (size_t p = 0; p < pits.size(); p++) m_Basin[pits[p]] = (int)p + 1;
	for (int c : order) if (receiver[c] >= 0) m_Basin[c] = m_Basin[receiver[c]];

	// The passes between two hollows: every pair of neighbouring cells that drain apart
	struct Pass { float height; int from, to; };
	std::vector<Pass> passes;
	std::vector<int> start(pits.size() + 2, 0);
	for (int z = 0; z < res; z++)
		for (int x = 0; x < res; x++) {
			const int i = z * res + x;
			for (int k = 0; k < 8; k++) {
				if (k == 1 || k == 3 || k == 6 || k == 7) continue; // Each pair once: +x, +z, +x+z, +x-z
				const int nx = x + DX[k], nz = z + DZ[k];
				if (nx < 0 || nz < 0 || nx >= res || nz >= res) continue;
				const int j = nz * res + nx;
				if (m_Basin[i] == m_Basin[j]) continue;
				const float h = std::max(height[i], height[j]);
				passes.push_back({ h, i, j });
				passes.push_back({ h, j, i });
			}
		}
	for (const Pass& p : passes) start[m_Basin[p.from] + 1]++;
	for (size_t b = 1; b < start.size(); b++) start[b] += start[b - 1];
	std::vector<int> sorted(passes.size()), cursor(start.begin(), start.end() - 1);
	for (int p = 0; p < (int)passes.size(); p++) sorted[cursor[m_Basin[passes[p].from]]++] = p;

	// Upward from the map's outlets, always over the lowest pass still open: the first pass that
	// reaches a hollow is its rim, the height its water rises to
	std::vector<float> level(pits.size() + 1, 0.0f);
	std::vector<char> reached(pits.size() + 1, 0);
	using Item = std::pair<float, int>;
	std::priority_queue<Item, std::vector<Item>, std::greater<Item>> open;
	auto Spread = [&](int basin) {
		for (int s = start[basin]; s < start[basin + 1]; s++) {
			const Pass& p = passes[sorted[s]];
			if (!reached[m_Basin[p.to]]) open.push({ std::max(p.height, basin ? level[basin] : -1e30f), sorted[s] });
		}
	};
	reached[0] = 1;
	Spread(0);
	while (!open.empty()) {
		const Item item = open.top(); open.pop();
		const Pass& p = passes[item.second];
		const int basin = m_Basin[p.to];
		if (reached[basin]) continue;
		reached[basin] = 1;
		level[basin] = item.first;
		// The lake runs out over that pass: the way from it down to the pit now runs the other way
		int c = p.to, to = p.from;
		while (c >= 0) { const int next = receiver[c]; receiver[c] = to; to = c; c = next; }
		Spread(basin);
	}
	for (int i = 0; i < n; i++) if (m_Basin[i] > 0) water[i] = std::max(height[i], level[m_Basin[i]]);
	SortDownstreamFirst();
}

void FlowRouting::Accumulate(std::vector<float>& total, const std::vector<float>* own) const
{
	const int n = res * res;
	if (own) total = *own; else total.assign(n, 1.0f);
	for (int k = n - 1; k >= 0; k--) {
		const int c = order[k];
		if (receiver[c] >= 0) total[receiver[c]] += total[c];
	}
}
