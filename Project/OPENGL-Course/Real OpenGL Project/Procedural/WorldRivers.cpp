#include "Procedural/WorldRivers.h"
#include "Nodes/NodeRandom.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <queue>
#include <unordered_set>

namespace
{
	const int DI[8] = { 1, -1, 0, 0, 1, 1, -1, -1 };
	const int DJ[8] = { 0, 0, 1, -1, 1, -1, 1, -1 };
	const float DL[8] = { 1, 1, 1, 1, 1.41421356f, 1.41421356f, 1.41421356f, 1.41421356f };

	glm::vec2 CatmullRom(glm::vec2 p0, glm::vec2 p1, glm::vec2 p2, glm::vec2 p3, float t)
	{
		float t2 = t * t, t3 = t2 * t;
		return 0.5f * ((2.0f * p1) + (-p0 + p2) * t + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2 + (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t3);
	}
}

void WorldRivers::Configure(HeightFn height, const Settings& settings)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_Height = std::move(height);
	m_Settings = settings;
	m_Traces.clear();
	m_Lakes.clear();
	m_ForcedLakes.clear();
}

void WorldRivers::Reset()
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	m_Height = nullptr;
	m_Traces.clear();
	m_Lakes.clear();
	m_ForcedLakes.clear();
}

// =========================================================================
// Lakes: a pit flooded up to where it spills
// =========================================================================

std::shared_ptr<WorldRivers::LakeInfo> WorldRivers::ResolveLake(Key pit, bool forced) const
{
	const Settings& s = m_Settings;
	auto info = std::make_shared<LakeInfo>();
	const int R = std::max(4, (int)std::ceil(s.lakeRadius / s.step));
	const int W = 2 * R + 1;
	const int pi = KI(pit), pj = KJ(pit);
	std::vector<char> visited((size_t)W * W, 0);
	std::vector<float> height((size_t)W * W, 0.0f);
	auto local = [&](int i, int j) { return (j - pj + R) * W + (i - pi + R); };
	auto keyOf = [&](int c) { return K(c % W - R + pi, c / W - R + pj); };

	using Item = std::pair<float, int>;
	std::priority_queue<Item, std::vector<Item>, std::greater<Item>> open;
	const float h0 = H(pit);
	int c0 = local(pi, pj);
	visited[c0] = 1; height[c0] = h0;
	open.push({ h0, c0 });
	float level = h0;
	bool spill = false, capped = false;
	int outlet = -1;
	std::vector<int> popped;
	std::vector<char> inBasin((size_t)W * W, 0);
	std::vector<char> known((size_t)W * W, 0);
	known[c0] = 1;
	auto heightAt = [&](int c) { if (!known[c]) { known[c] = 1; height[c] = H(keyOf(c)); } return height[c]; };
	// Lower than the water, but is it past the rim? Only if the water there runs away (down to
	// ground the flood never took in); a hollow inside the basin runs back into it
	auto drainsOut = [&](int c) {
		int cur = c;
		for (int k = 0; k < 4 * W; k++)
		{
			if (inBasin[cur]) return false;
			int x = cur % W, y = cur / W;
			if (x == 0 || y == 0 || x == W - 1 || y == W - 1) return true; // Leaves the search window
			float hc = heightAt(cur), bestDrop = 0.0f;
			int next = -1;
			for (int d = 0; d < 8; d++)
			{
				int n = (y + DJ[d]) * W + (x + DI[d]);
				float drop = (hc - heightAt(n)) / DL[d];
				if (drop > bestDrop) { bestDrop = drop; next = n; }
			}
			// A pit: another basin if lower than this one's (the water goes there); a higher
			// hollow fills before this lake spills (it is part of it)
			if (next < 0) return heightAt(cur) < h0 - 1e-3f;
			cur = next;
		}
		return true;
	};
	while (!open.empty())
	{
		auto [hc, c] = open.top();
		open.pop();
		if (hc < level - 1e-4f && drainsOut(c)) { spill = true; outlet = c; break; } // Over the rim: the water runs away from here
		inBasin[c] = 1;
		level = std::max(level, hc);
		if (level - h0 > s.maxLakeDepth) { capped = true; level = h0 + s.maxLakeDepth; break; }
		popped.push_back(c);
		int x = c % W, y = c / W;
		if (x == 0 || y == 0 || x == W - 1 || y == W - 1) { capped = true; break; } // No outlet within reach
		for (int d = 0; d < 8; d++)
		{
			int nx = x + DI[d], ny = y + DJ[d];
			int n = ny * W + nx;
			if (visited[n]) continue;
			visited[n] = 1;
			open.push({ heightAt(n), n });
		}
	}
	(void)capped;
	info->level = level - 1e-3f;
	info->hasOutlet = spill;
	if (spill) info->outlet = keyOf(outlet);
	std::vector<int> under;
	for (int c : popped) if (height[c] < info->level) under.push_back(c);
	info->area = (float)under.size() * s.step * s.step;
	const float depth = info->level - h0;
	info->isLake = forced || !spill || (depth >= s.minLakeDepth && info->area >= s.minLakeArea);
	if (!info->isLake) return info;

	// Cells and their distance to the shore (layers inward from the cells next to dry ground)
	std::vector<int> layer((size_t)W * W, -1);
	std::vector<char> wet((size_t)W * W, 0);
	for (int c : under) wet[c] = 1;
	std::vector<int> frontier;
	for (int c : under)
	{
		int x = c % W, y = c / W;
		bool shore = false;
		for (int d = 0; d < 4 && !shore; d++)
		{
			int nx = x + DI[d], ny = y + DJ[d];
			if (nx < 0 || ny < 0 || nx >= W || ny >= W || !wet[ny * W + nx]) shore = true;
		}
		if (shore) { layer[c] = 0; frontier.push_back(c); }
	}
	for (size_t f = 0; f < frontier.size(); f++)
	{
		int c = frontier[f], x = c % W, y = c / W;
		for (int d = 0; d < 4; d++)
		{
			int nx = x + DI[d], ny = y + DJ[d];
			if (nx < 0 || ny < 0 || nx >= W || ny >= W) continue;
			int n = ny * W + nx;
			if (!wet[n] || layer[n] >= 0) continue;
			layer[n] = layer[c] + 1;
			frontier.push_back(n);
		}
	}
	info->cells.reserve(under.size());
	info->shore.reserve(under.size());
	for (int c : under)
	{
		info->cells.push_back(keyOf(c));
		info->shore.push_back(((float)std::max(layer[c], 0) + 0.5f) * s.step);
	}
	return info;
}

std::shared_ptr<const WorldRivers::LakeInfo> WorldRivers::GetLake(Key pit, bool forced)
{
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		auto& map = forced ? m_ForcedLakes : m_Lakes;
		auto it = map.find(pit);
		if (it != map.end()) return it->second;
	}
	std::shared_ptr<const LakeInfo> info = ResolveLake(pit, forced); // Outside the lock: deterministic, a race only repeats it
	std::lock_guard<std::mutex> lock(m_Mutex);
	auto& map = forced ? m_ForcedLakes : m_Lakes;
	return map.emplace(pit, info).first->second;
}

// =========================================================================
// Traces: a spring's way down, lake to lake
// =========================================================================

std::shared_ptr<WorldRivers::Trace> WorldRivers::TraceSpring(Key start)
{
	const Settings& s = m_Settings;
	auto trace = std::make_shared<Trace>();
	std::unordered_map<Key, float> cache;
	auto Hc = [&](Key k) {
		auto it = cache.find(k);
		if (it != cache.end()) return it->second;
		float h = H(k);
		cache.emplace(k, h);
		return h;
	};
	std::unordered_set<Key> visited;
	Run run;
	Key cur = start;
	float length = 0.0f;
	bool pastMax = false;
	for (int guard = 0; guard < 40000; guard++)
	{
		const float hc = Hc(cur);
		run.steps.push_back({ cur, hc });
		if (!visited.insert(cur).second) { trace->end = 1; break; } // A loop (flat ground): ends here
		const int ci = KI(cur), cj = KJ(cur);
		Key best = 0;
		float bestDrop = 0.0f;
		int bestDir = -1;
		for (int d = 0; d < 8; d++)
		{
			Key n = K(ci + DI[d], cj + DJ[d]);
			float drop = (hc - Hc(n)) / DL[d];
			if (drop > bestDrop) { bestDrop = drop; best = n; bestDir = d; }
		}
		if (bestDir >= 0)
		{
			length += DL[bestDir] * s.step;
			if (length > s.maxLength) pastMax = true;
			if (length > s.maxLength + s.extraAfterMax) { trace->end = 3; break; } // No lake came: it ends here
			cur = best;
			continue;
		}

		// A pit
		std::shared_ptr<const LakeInfo> lake = GetLake(cur, pastMax);
		if (lake->isLake)
		{
			// The river ends at the shore: its first step under the water
			size_t keep = run.steps.size();
			for (size_t k = 0; k < run.steps.size(); k++)
				if (Hc(run.steps[k].node) < lake->level) { keep = k + 1; break; }
			run.steps.resize(keep);
			run.endsInLake = true;
			run.endLake = cur;
			if (run.steps.size() >= 1) trace->runs.push_back(std::move(run));
			run = Run();
			if (!lake->hasOutlet || pastMax) { trace->end = pastMax ? 3 : 2; break; }
			// The water runs on from the outlet; the way across the lake counts in the river's length
			// (every point of a river stays within its length of the spring: Gather's reach)
			length += std::sqrt((float)((KI(lake->outlet) - ci) * (KI(lake->outlet) - ci) + (KJ(lake->outlet) - cj) * (KJ(lake->outlet) - cj))) * s.step;
			if (length > s.maxLength) pastMax = true;
			cur = lake->outlet;
			continue;
		}
		// A dip: filled up to its rim, crossed straight to the outlet (the water stands on the fill)
		if (!lake->hasOutlet) { trace->end = 4; break; }
		const int oi = KI(lake->outlet), oj = KJ(lake->outlet);
		const int n = std::max(std::abs(oi - ci), std::abs(oj - cj));
		for (int k = 1; k < n; k++)
		{
			Key m = K(ci + (int)std::lround((float)(oi - ci) * k / n), cj + (int)std::lround((float)(oj - cj) * k / n));
			run.steps.push_back({ m, std::max(Hc(m), lake->level) });
			visited.insert(m);
		}
		length += std::sqrt((float)((oi - ci) * (oi - ci) + (oj - cj) * (oj - cj))) * s.step;
		if (length > s.maxLength) pastMax = true;
		cur = lake->outlet;
	}
	if (run.steps.size() >= 2) trace->runs.push_back(std::move(run));
	trace->length = length;
	return trace;
}

std::shared_ptr<const WorldRivers::Trace> WorldRivers::GetTrace(int ci, int cj)
{
	const Key cell = K(ci, cj);
	{
		std::lock_guard<std::mutex> lock(m_Mutex);
		auto it = m_Traces.find(cell);
		if (it != m_Traces.end()) return it->second;
	}
	const Settings& s = m_Settings;
	std::shared_ptr<const Trace> result;
	const uint64_t ukey = (uint64_t)cell;
	float chance = NodeRandom::Float01(s.seed, ukey, 3);
	if (chance < s.springChance)
	{
		float x = ((float)ci + NodeRandom::Float01(s.seed, ukey, 1)) * s.springSpacing;
		float z = ((float)cj + NodeRandom::Float01(s.seed, ukey, 2)) * s.springSpacing;
		std::shared_ptr<Trace> t = TraceSpring(K((int)std::lround(x / s.step), (int)std::lround(z / s.step)));
		if (t->length >= s.minLength && !t->runs.empty()) result = t;
		std::lock_guard<std::mutex> lock(m_Mutex);
		m_RawLength[cell] = { t->length, t->end };
	}
	std::lock_guard<std::mutex> lock(m_Mutex);
	return m_Traces.emplace(cell, result).first->second;
}

// =========================================================================
// Gather: the network around a rectangle
// =========================================================================

void WorldRivers::Gather(glm::vec2 rmin, glm::vec2 rmax, std::vector<River>& rivers, std::vector<Lake>& lakes)
{
	rivers.clear();
	lakes.clear();
	if (!m_Height) return;
	const Settings& s = m_Settings;

	// Every spring whose river could reach the rectangle
	// A river never gets farther from its spring than its length; its lakes, than their search radius
	const float reach = s.maxLength + s.extraAfterMax + s.lakeRadius + s.springSpacing + 100.0f;
	const int ci0 = (int)std::floor((rmin.x - reach) / s.springSpacing), ci1 = (int)std::floor((rmax.x + reach) / s.springSpacing);
	const int cj0 = (int)std::floor((rmin.y - reach) / s.springSpacing), cj1 = (int)std::floor((rmax.y + reach) / s.springSpacing);
	std::vector<std::shared_ptr<const Trace>> traces;
	Stats st;
	double rawSum = 0.0;
	for (int cj = cj0; cj <= cj1; cj++)
		for (int ci = ci0; ci <= ci1; ci++)
		{
			st.candidates++;
			if (auto t = GetTrace(ci, cj)) traces.push_back(t);
			std::lock_guard<std::mutex> lock(m_Mutex);
			auto it = m_RawLength.find(K(ci, cj));
			if (it != m_RawLength.end())
			{
				st.springs++; rawSum += it->second.first; st.longest = std::max(st.longest, it->second.first);
				int e = it->second.second;
				st.endLoop += e == 1; st.endLake += e == 2; st.endMax += e == 3; st.endDip += e == 4;
			}
		}
	st.traces = (int)traces.size();
	st.meanLength = st.springs ? (float)(rawSum / st.springs) : 0.0f;
	for (const auto& t : traces) { st.runs += (int)t->runs.size(); for (const auto& r : t->runs) st.endInLake += r.endsInLake ? 1 : 0; }
	{ std::lock_guard<std::mutex> lock(m_Mutex); m_LastStats = st; }

	// Nodes: flow (river length upstream, summed over the rivers through it), water level (the
	// lowest any of them brings: the level never rises downstream), the way down and up
	struct Node { float flow = 0.0f, water = 1e30f; Key down = 0; bool hasDown = false; std::vector<Key> ups; Key lake = 0; bool inLake = false; };
	std::unordered_map<Key, Node> nodes;
	std::map<Key, std::shared_ptr<const LakeInfo>> lakeInfos;
	auto lakeOf = [&](Key pit, bool pastMaxGuess) {
		auto it = lakeInfos.find(pit);
		if (it != lakeInfos.end()) return it->second;
		std::shared_ptr<const LakeInfo> info;
		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			auto a = m_Lakes.find(pit);
			if (a != m_Lakes.end() && a->second->isLake) info = a->second;
			if (!info) { auto b = m_ForcedLakes.find(pit); if (b != m_ForcedLakes.end()) info = b->second; }
		}
		if (!info) info = GetLake(pit, pastMaxGuess);
		lakeInfos[pit] = info;
		return info;
	};
	auto dist = [&](Key a, Key b) {
		float di = (float)(KI(a) - KI(b)), dj = (float)(KJ(a) - KJ(b));
		return std::sqrt(di * di + dj * dj) * s.step;
	};
	for (const auto& t : traces)
	{
		float along = 0.0f;
		Key prevNode = 0;
		bool havePrev = false;
		for (size_t r = 0; r < t->runs.size(); r++)
		{
			const Run& run = t->runs[r];
			std::shared_ptr<const LakeInfo> endLake = run.endsInLake ? lakeOf(run.endLake, false) : nullptr;
			float water = 1e30f;
			Key prevInRun = 0;
			bool havePrevInRun = false;
			for (size_t k = 0; k < run.steps.size(); k++)
			{
				const Step& st = run.steps[k];
				if (havePrev) along += dist(prevNode, st.node);
				prevNode = st.node; havePrev = true;
				if (r == 0 && along < s.dryStart) continue; // The spring's dry gully
				water = std::min(water, st.ground - 0.3f);
				const bool last = k + 1 == run.steps.size();
				if (endLake) water = std::max(water, endLake->level);
				Node& n = nodes[st.node];
				n.flow += along;
				if (endLake && last) { n.inLake = true; n.lake = run.endLake; water = endLake->level; }
				n.water = std::min(n.water, water);
				if (havePrevInRun)
				{
					Node& p = nodes[prevInRun];
					if (!p.hasDown) { p.down = st.node; p.hasDown = true; }
					if (std::find(n.ups.begin(), n.ups.end(), prevInRun) == n.ups.end()) n.ups.push_back(prevInRun);
				}
				prevInRun = st.node; havePrevInRun = true;
			}
		}
	}
	// The water level never rises downstream (rivers sharing their way down agree on it)
	for (int pass = 0; pass < 2; pass++)
		for (const auto& t : traces)
			for (const Run& run : t->runs)
			{
				float w = 1e30f;
				for (const Step& st : run.steps)
				{
					auto it = nodes.find(st.node);
					if (it == nodes.end()) continue;
					w = std::min(w, it->second.water);
					it->second.water = w;
				}
			}

	// Lakes the rivers end in, in a stable order
	std::map<Key, int> lakeIndex;
	for (auto& [pit, info] : lakeInfos)
	{
		if (!info || !info->isLake || info->cells.empty()) continue;
		Lake L;
		L.key = (uint64_t)pit;
		L.level = info->level;
		L.area = info->area;
		L.boundsMin = glm::vec2(1e30f);
		L.boundsMax = glm::vec2(-1e30f);
		for (size_t c = 0; c < info->cells.size(); c++)
		{
			glm::ivec2 cell(KI(info->cells[c]), KJ(info->cells[c]));
			glm::vec2 w = glm::vec2(cell) * s.step;
			L.cells.push_back(cell);
			L.boundsMin = glm::min(L.boundsMin, w - s.step);
			L.boundsMax = glm::max(L.boundsMax, w + s.step);
		}
		L.shore = info->shore;
		const float margin = 60.0f;
		if (L.boundsMax.x < rmin.x - margin || L.boundsMin.x > rmax.x + margin || L.boundsMax.y < rmin.y - margin || L.boundsMin.y > rmax.y + margin) continue;
		lakeIndex[pit] = (int)lakes.size();
		lakes.push_back(std::move(L));
	}

	// Chains: from each head (a spring's first wet node, a lake's outlet) down to a lake, the end
	// of the trace, or a confluence where a bigger river carries on (that one continues through it)
	std::vector<Key> heads;
	for (auto& [k, n] : nodes) if (n.ups.empty()) heads.push_back(k);
	std::sort(heads.begin(), heads.end());
	auto mainUp = [&](const Node& n) {
		Key best = n.ups.front();
		for (Key u : n.ups)
		{
			const Node& a = nodes[u];
			const Node& b = nodes[best];
			if (a.flow > b.flow || (a.flow == b.flow && u < best)) best = u;
		}
		return best;
	};
	const glm::vec2 lo = rmin - 80.0f, hi = rmax + 80.0f;
	for (Key head : heads)
	{
		std::vector<Key> chain;
		bool merged = false;
		Key cur = head;
		for (int guard = 0; guard < 40000; guard++)
		{
			chain.push_back(cur);
			const Node& n = nodes[cur];
			if (n.inLake || !n.hasDown) break;
			Key next = n.down;
			const Node& nn = nodes[next];
			if (nn.ups.size() > 1 && mainUp(nn) != cur) { chain.push_back(next); merged = true; break; }
			cur = next;
		}
		if (chain.size() < 2) continue;
		glm::vec2 bmin(1e30f), bmax(-1e30f);
		for (Key k : chain) { glm::vec2 w = glm::vec2((float)KI(k), (float)KJ(k)) * s.step; bmin = glm::min(bmin, w); bmax = glm::max(bmax, w); }
		if (bmax.x < lo.x || bmin.x > hi.x || bmax.y < lo.y || bmin.y > hi.y) continue;

		// Smoothed (its ends stay), then ~4 m apart along a curve through the nodes
		const size_t n = chain.size();
		std::vector<glm::vec2> pos(n);
		std::vector<float> water(n), width(n), depth(n), flow(n);
		for (size_t i = 0; i < n; i++)
		{
			const Node& nd = nodes[chain[i]];
			pos[i] = glm::vec2((float)KI(chain[i]), (float)KJ(chain[i])) * s.step;
			water[i] = nd.water;
			flow[i] = nd.flow;
			float q = nd.flow / std::max(s.fullFlow, 1.0f);
			width[i] = s.baseWidth * glm::clamp(std::sqrt(q), 0.15f, 1.6f);
			depth[i] = s.baseDepth * glm::clamp(std::pow(q, 0.4f), 0.15f, 1.5f);
		}
		for (int pass = 0; pass < 3; pass++)
		{
			std::vector<glm::vec2> p = pos;
			std::vector<float> w = width, d = depth;
			for (size_t i = 1; i + 1 < n; i++)
			{
				pos[i] = (p[i - 1] + 2.0f * p[i] + p[i + 1]) * 0.25f;
				width[i] = (w[i - 1] + 2.0f * w[i] + w[i + 1]) * 0.25f;
				depth[i] = (d[i - 1] + 2.0f * d[i] + d[i + 1]) * 0.25f;
			}
		}
		River river;
		river.merged = merged;
		const Node& lastNode = nodes[chain.back()];
		if (lastNode.inLake)
		{
			auto it = lakeIndex.find(lastNode.lake);
			if (it != lakeIndex.end()) river.endLake = it->second;
		}
		for (size_t i = 0; i + 1 < n; i++)
		{
			glm::vec2 p0 = pos[i > 0 ? i - 1 : 0], p1 = pos[i], p2 = pos[i + 1], p3 = pos[std::min(i + 2, n - 1)];
			const float span = glm::length(p2 - p1);
			int pieces = std::max(1, (int)std::ceil(span / 2.0f));
			// The water goes down in steps, a pool and a chute between two nodes (RiverChannel.h: no
			// river is a ramp); where the chute lies is the node's own, so every chunk has the same
			const float chute = glm::clamp(std::max(8.0f, 2.5f * (water[i] - water[i + 1])) / std::max(span, 1.0f), 0.3f, 1.0f);
			const uint32_t h = (uint32_t)(chain[i] ^ (chain[i] >> 32)) * 2654435761u;
			const float top = (1.0f - chute) * (float)(h >> 16) / 65536.0f;
			for (int k = 0; k < pieces; k++)
			{
				float t = (float)k / (float)pieces;
				Point pt;
				pt.pos = CatmullRom(p0, p1, p2, p3, t);
				const float c = glm::clamp((t - top) / chute, 0.0f, 1.0f);
				pt.water = glm::mix(water[i], water[i + 1], c * c * (3.0f - 2.0f * c));
				pt.width = glm::mix(width[i], width[i + 1], t);
				pt.depth = glm::mix(depth[i], depth[i + 1], t);
				pt.flow = glm::mix(flow[i], flow[i + 1], t);
				river.points.push_back(pt);
			}
		}
		Point end;
		end.pos = pos[n - 1]; end.water = water[n - 1]; end.width = width[n - 1]; end.depth = depth[n - 1]; end.flow = flow[n - 1];
		end.lake = river.endLake;
		river.points.push_back(end);
		for (size_t i = 1; i < river.points.size(); i++) river.points[i].water = std::min(river.points[i].water, river.points[i - 1].water);
		rivers.push_back(std::move(river));
	}
}
