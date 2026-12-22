#include "Procedural/RiverNode.h"
#include "Procedural/FlowRouting.h"
#include "Procedural/RiverChannel.h"
#include "imgui.h"
#include "Scene/SceneManager.h"
#include "Scene/GameObject.h"
#include "Rendering/Mesh.h"
#include "Rendering/Material.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <numeric>
#include <queue>
#include <thread>
#include <functional>
#include <glm/gtc/matrix_transform.hpp>

RiverNode::RiverNode(NodeGraph& graph) : GraphNode(graph)
{
	AddInput(PinType::Mesh, "Mesh", "mesh");
	AddOutput(PinType::Mesh, "Mesh", "mesh");
	AddOutput(PinType::Points, "Rocks", "rocks");

	springCount = 8;
	maxSteps = 1500;
	baseDepth = 1.0f;
	baseWidth = 8.0f;
	riverWaterOffset = 0.005f;
	lakeWaterOffset = 0.005f;
	smoothPasses = 8;
	lakeDepth = 4.0f;

	AddEnum("network", "Rivers from", &network, { "Springs", "Drainage" })
		.Tip("Drainage: wherever enough water gathers, a river runs - every brook joins the next bigger one, lakes stand in the\n"
			"terrain's own hollows and run out over their lowest rim. Best after Landscape Erosion.\n"
			"Springs: a number of rivers, each from its own spring down the steepest way until it is trapped in a lake.");
	AddFloat("sourceArea", "Source area", &sourceArea, 0.1f, 0.2f, 200.0f, "%.1f ha").Tip("Drainage: the ground that feeds a brook where it begins. Smaller: more and finer brooks");
	AddFloat("minLakeArea", "Smallest lake", &minLakeArea, 0.01f, 0.0f, 50.0f, "%.2f ha").Tip("Drainage: smaller hollows are filled and crossed by the river");
	AddInt("springCount", "Springs", &springCount, 0.2f, 1, 50).Tip("Rivers start at the heads of the highest valleys (where enough water gathers), this many of them");
	AddInt("maxSteps", "Max length", &maxSteps, 10.0f, 10, 4000).Tip("Longest river, in cells of a 512-cell terrain (a finer one: the same length)");
	AddFloat("baseDepth", "Base depth", &baseDepth, 0.1f, 0.0f, 50.0f, "%.2f");
	AddFloat("baseWidth", "Base width", &baseWidth, 0.1f, 0.1f, 100.0f, "%.1f");
	AddFloat("riverWaterOffset", "River offset", &riverWaterOffset, 0.01f, -10.0f, 10.0f).Legacy("waterOffset");
	AddFloat("lakeWaterOffset", "Lake offset", &lakeWaterOffset, 0.01f, -10.0f, 10.0f).Legacy("waterOffset");
	AddInt("smoothPasses", "Smooth passes", &smoothPasses, 0.1f, 0, 30).Tip("Smoothing of the carved ground, in passes on a 512-cell terrain (a finer one: as many as reach as far)");
	AddFloat("rockAmount", "Rocks", &rockAmount, 0.01f, 0.0f, 4.0f, "%.2f").Tip("How many points the Rocks output has: boulders in the rapids, stones along the banks, a few in the pools.\n"
		"Spawn Instances puts rocks on them. A point's scale is the stone's height in metres: use models about 1 m tall");
	AddFloat("lakeDepth", "Lake depth", &lakeDepth, 0.1f, 0.0f, 50.0f, "%.1f m").Section("Lakes")
		.Tip("Depth of each lake away from its shore (the bed is dug out). The lake's extent follows the terrain up to its outlet.");
}

void RiverNode::Execute(NodeContext& ctx)
{
	const NodeValue& input = In("mesh");
	if (input.mesh.Empty()) return;
	Out(1, NodeValue::FromPoints(TransformList()));     // The stones, once there are rivers
	auto progress = [&](float pct, const std::string& msg) { ctx.Progress(pct, msg); };

	// The endless world brings its own rivers (ChunkWorld carves them after erosion): pass through
	if (worldMode) { Out(0, input); return; }

	MeshData data = input.mesh.Data();
	if (data.vertices.empty()) return;

	int totalVerts = (int)data.vertices.size() / 14;
	int gridRes = (int)std::sqrt(totalVerts);

	if (gridRes * gridRes != totalVerts)
	{
		ctx.Warn("Needs a square grid mesh (a subdivided plane): passed through unchanged");
		Out(0, input);
		return;
	}

	// The terrain's size: its scale is baked into the vertices (Scene Object)
	glm::vec3 terrainScale = input.mesh.scale;

	// World size of one grid cell (the terrain's scale is baked into the vertices)
	const float cellMetres = std::max(std::abs(data.vertices[(size_t)(gridRes - 1) * 14] - data.vertices[0]) / (float)std::max(gridRes - 1, 1), 1e-4f);
	auto H = [&](int i) { return data.vertices[i * 14 + 1]; };

	// The node's grid-based constants (reaches in cells, smoothing passes) are tuned on a 512-cell
	// terrain. On a finer one they scale with it: the same rivers and lakes, drawn finer (in cells,
	// a river smoothed over half the metres ran straight down the grid's diagonals, and the pits
	// that trap a river into a lake shrank to half their size). Coarser grids keep them as they are.
	const float gridScale = std::max(1.0f, (float)(gridRes - 1) / 512.0f);
	auto scaledCells = [&](float cells) { return std::max(1, (int)std::lround(cells * gridScale)); };
	auto scaledPasses = [&](int passes) { return (int)std::lround((float)passes * gridScale * gridScale); }; // Smoothing reach ~ sqrt(passes)

	// 1. Drainage: where the water of the whole terrain flows and how much of it gathers in each
	// cell. Flow directions (D8: toward the steepest lower neighbour) over the terrain with its
	// hollows filled (priority flood, Barnes et al. 2014: every cell drains to the map's edge),
	// then the flow accumulation (cells of terrain draining through each cell).
	struct Drainage { std::vector<float> filled; std::vector<int> receiver; std::vector<float> accumulation; };
	auto computeDrainage = [](const std::vector<float>& h, int res) {
		const int count = res * res;
		Drainage d;
		d.filled.assign(count, 0.0f);
		d.receiver.assign(count, -1);
		d.accumulation.assign(count, 1.0f);
		std::vector<float>& filled = d.filled;
		std::vector<int>& receiver = d.receiver;
		std::vector<float>& accumulation = d.accumulation;
		std::vector<char> closed(count, 0);
		using Item = std::pair<float, int>;
		std::priority_queue<Item, std::vector<Item>, std::greater<Item>> open;
		for (int i = 0; i < count; i++) {
			int x = i % res, z = i / res;
			if (x == 0 || z == 0 || x == res - 1 || z == res - 1) { filled[i] = h[i]; closed[i] = 1; open.push({ filled[i], i }); }
		}
		while (!open.empty()) {
			auto [level, c] = open.top(); open.pop();
			int cx = c % res, cz = c / res;
			for (int dz = -1; dz <= 1; dz++) for (int dx = -1; dx <= 1; dx++) {
				if (dx == 0 && dz == 0) continue;
				int nx = cx + dx, nz = cz + dz;
				if (nx < 0 || nx >= res || nz < 0 || nz >= res) continue;
				int n = nz * res + nx;
				if (closed[n]) continue;
				closed[n] = 1;
				filled[n] = std::max(h[n], level + 1e-3f); // A slight slope across filled flats: they drain too
				open.push({ filled[n], n });
			}
		}
		for (int c = 0; c < count; c++) {
			int cx = c % res, cz = c / res;
			// The map's edge is where the water leaves the map: it drains nowhere further (draining
			// along the edge, the water of half a border gathered into a river running down it)
			if (cx == 0 || cz == 0 || cx == res - 1 || cz == res - 1) continue;
			float best = 0.0f;
			for (int dz = -1; dz <= 1; dz++) for (int dx = -1; dx <= 1; dx++) {
				if (dx == 0 && dz == 0) continue;
				int nx = cx + dx, nz = cz + dz;
				if (nx < 0 || nx >= res || nz < 0 || nz >= res) continue;
				int n = nz * res + nx;
				float drop = (filled[c] - filled[n]) / ((dx != 0 && dz != 0) ? 1.41421356f : 1.0f);
				if (drop > best) { best = drop; receiver[c] = n; }
			}
		}
		std::vector<int> order(count);
		std::iota(order.begin(), order.end(), 0);
		std::sort(order.begin(), order.end(), [&](int a, int b) { return filled[a] > filled[b]; });
		for (int c : order) if (receiver[c] >= 0) accumulation[receiver[c]] += accumulation[c];
		return d;
	};
	std::vector<float> heights(totalVerts);
	for (int i = 0; i < totalVerts; i++) heights[i] = H(i);
	const bool natural = network == 1;
	FlowRouting flow;
	Drainage drainage;
	if (natural) {
		flow.Route(heights, gridRes);
		flow.Accumulate(drainage.accumulation);
		drainage.filled = flow.water;
		drainage.receiver = flow.receiver;
	}
	else drainage = computeDrainage(heights, gridRes);
	std::vector<float>& filled = drainage.filled;
	std::vector<int>& receiver = drainage.receiver;
	std::vector<float>& accumulation = drainage.accumulation;

	// 2. Springs: the heads of the channel network - cells gathering at least HEAD cells of terrain
	// while no cell draining into them does - at the top of valleys, not on peaks (a river traced
	// from a peak runs down a ridge, with the ground falling away on both sides of its water).
	// Highest first, spread apart, away from the map's edge (where the water leaves the map) and
	// out of the hollows that hold water (lake basins).
	const float HEAD = std::max(48.0f, (float)totalVerts / 3000.0f);
	struct Spring { int x, z; float height; };
	auto chooseSprings = [&](const std::vector<float>& h, int res, const Drainage& d) {
		const int count = res * res;
		const float head = std::max(48.0f, (float)count / 3000.0f);
		std::vector<Spring> candidates;
		std::vector<char> bigDonor(count, 0);
		for (int c = 0; c < count; c++) if (d.receiver[c] >= 0 && d.accumulation[c] >= head) bigDonor[d.receiver[c]] = 1;
		int margin = std::max(2, res / 12);
		for (int c = 0; c < count; c++) {
			if (d.accumulation[c] < head || bigDonor[c]) continue;
			int x = c % res, z = c / res;
			if (x < margin || z < margin || x >= res - margin || z >= res - margin) continue;
			if (d.filled[c] > h[c] + 0.05f) continue;
			candidates.push_back({ x, z, h[c] });
		}
		if (candidates.empty()) // No valleys at all (a flat or tilted plane): the highest points
			for (int c = 0; c < count; c++) candidates.push_back({ c % res, c / res, h[c] });
		std::sort(candidates.begin(), candidates.end(), [](const Spring& a, const Spring& b) { return a.height > b.height; });

		std::vector<Spring> chosen;
		float minDist = (float)res / 10.0f;
		for (const auto& s : candidates)
		{
			bool farEnough = true;
			for (const auto& existing : chosen)
			{
				float dx = (float)(s.x - existing.x);
				float dz = (float)(s.z - existing.z);
				if (std::sqrt(dx * dx + dz * dz) < minDist) { farEnough = false; break; }
			}
			if (farEnough) {
				chosen.push_back(s);
				if ((int)chosen.size() >= springCount) break;
			}
		}
		return chosen;
	};
	std::vector<Spring> springs;
	if (natural) {} // Rivers begin wherever enough water gathers (below)
	else if (gridScale > 1.0f) {
		// A finer terrain: the springs are chosen on it as seen at 512 cells, then set in its own
		// channel there. (The heads of the channels D8 drainage finds move with the grid: on a
		// finer one, other valleys' heads came out highest - other springs, another river network.)
		const int coarseRes = 513;
		const float step = (float)(gridRes - 1) / 512.0f;
		std::vector<float> coarse((size_t)coarseRes * coarseRes);
		for (int z = 0; z < coarseRes; z++) {
			for (int x = 0; x < coarseRes; x++) {
				float fx = (float)x * step, fz = (float)z * step;
				int x0 = std::min((int)fx, gridRes - 2), z0 = std::min((int)fz, gridRes - 2);
				float tx = fx - (float)x0, tz = fz - (float)z0;
				coarse[(size_t)z * coarseRes + x] = glm::mix(glm::mix(H(z0 * gridRes + x0), H(z0 * gridRes + x0 + 1), tx),
					glm::mix(H((z0 + 1) * gridRes + x0), H((z0 + 1) * gridRes + x0 + 1), tx), tz);
			}
		}
		Drainage coarseDrainage = computeDrainage(coarse, coarseRes);
		const int reach = (int)std::ceil(step);
		for (const Spring& c : chooseSprings(coarse, coarseRes, coarseDrainage)) {
			int fx = std::clamp((int)std::lround((float)c.x * step), 0, gridRes - 1);
			int fz = std::clamp((int)std::lround((float)c.z * step), 0, gridRes - 1);
			int best = fz * gridRes + fx;
			for (int dz = -reach; dz <= reach; dz++) for (int dx = -reach; dx <= reach; dx++) {
				int nx = fx + dx, nz = fz + dz;
				if (nx < 0 || nz < 0 || nx >= gridRes || nz >= gridRes) continue;
				if (accumulation[nz * gridRes + nx] > accumulation[best]) best = nz * gridRes + nx;
			}
			springs.push_back({ best % gridRes, best / gridRes, H(best) });
		}
	}
	else springs = chooseSprings(heights, gridRes, drainage);

	progress(10.0f, "Seeding Springs...");

	// 2. Trace Paths
	std::vector<int> flowVolume(totalVerts, 0);
	std::vector<bool> isSink(totalVerts, false);
	std::vector<int> pathID(totalVerts, -1);
	int currentPathID = 0;

	struct PathStep { int x, z; };
	std::vector<std::vector<PathStep>> riverPaths;
	struct PathEnds { bool joins = true; int fromLake = 0; }; // Ends in another river; how many of its first steps are still in the lake it leaves
	std::vector<PathEnds> riverEnds;

	for (const auto& spring : springs)
	{
		int currX = spring.x;
		int currZ = spring.z;
		std::vector<PathStep> path;

		bool trapped = false;
		bool merged = false;
		bool leftMap = false;

		const int steps = (int)std::lround((float)maxSteps * gridScale); // Max length: in cells of the 512 grid
		for (int step = 0; step < steps; step++)
		{
			int idx = currZ * gridRes + currX;
			flowVolume[idx]++;
			
			if (pathID[idx] == -1 || pathID[idx] == currentPathID) {
				pathID[idx] = currentPathID;
				if (!merged) path.push_back({ currX, currZ });
			} else {
				if (!merged) {
					path.push_back({ currX, currZ }); 
					merged = true;
				}
			}

			// At the map's edge the river flows off the map (running on down the edge, half of its
			// channel lay off the terrain)
			if (currX == 0 || currZ == 0 || currX == gridRes - 1 || currZ == gridRes - 1) { leftMap = true; break; }

			int bestX = currX, bestZ = currZ;
			float lowestH = data.vertices[(currZ * gridRes + currX) * 14 + 1];
			bool foundLower = false;

			for (int dz = -1; dz <= 1; dz++)
			{
				for (int dx = -1; dx <= 1; dx++)
				{
					if (dx == 0 && dz == 0) continue;
					int nx = currX + dx;
					int nz = currZ + dz;
					if (nx >= 0 && nx < gridRes && nz >= 0 && nz < gridRes)
					{
						float nh = data.vertices[(nz * gridRes + nx) * 14 + 1];
						if (nh < lowestH) { lowestH = nh; bestX = nx; bestZ = nz; foundLower = true; }
					}
				}
			}

			if (!foundLower) { 
				int jumpX = -1, jumpZ = -1;
				const int jumpCells = scaledCells(12.0f); // Pits narrower than this don't hold a lake
				for (int r = 2; r <= jumpCells && !foundLower; r++) {
					for (int dz = -r; dz <= r; dz++) {
						for (int dx = -r; dx <= r; dx++) {
							if (std::abs(dx) != r && std::abs(dz) != r) continue;
							int nx = currX + dx;
							int nz = currZ + dz;
							if (nx >= 0 && nx < gridRes && nz >= 0 && nz < gridRes) {
								float nh = data.vertices[(nz * gridRes + nx) * 14 + 1];
								if (nh < lowestH) { 
									lowestH = nh; 
									jumpX = nx; jumpZ = nz; 
									foundLower = true; 
								}
							}
						}
					}
				}
				if (foundLower) {
					if (!merged) {
						int stepCount = std::max(std::abs(jumpX - currX), std::abs(jumpZ - currZ));
						for (int s = 1; s < stepCount; s++) {
							path.push_back({ currX + (jumpX - currX) * s / stepCount, currZ + (jumpZ - currZ) * s / stepCount });
						}
					}
					bestX = jumpX; bestZ = jumpZ;
				}
			}

			if (!foundLower) { 
				isSink[currZ * gridRes + currX] = true; 
				trapped = true; 
				break; 
			}
			currX = bestX;
			currZ = bestZ;
		}
		
		if (!trapped && !leftMap) {
			isSink[currZ * gridRes + currX] = true;
		}
		
		riverPaths.push_back(path);
		currentPathID++;
	}

	struct Sink { int x, z; float volume; };
	std::vector<Sink> sinks;
	for (int i = 0; i < totalVerts; i++) {
		if (isSink[i]) {
			sinks.push_back({ i % gridRes, i / gridRes, (float)flowVolume[i] });
		}
	}

	progress(30.0f, "Calculating Flow...");

	std::vector<float> originalHeights(totalVerts);
	for (int i = 0; i < totalVerts; i++) {
		originalHeights[i] = data.vertices[i * 14 + 1];
	}

	std::vector<float> lakeWaterLevel(totalVerts, -1.0f);
	std::vector<bool> lakeMask(totalVerts, false);
	std::vector<bool> sinkHandled(totalVerts, false);

	auto digLakeBed = [&](const std::vector<int>& lakePixels, float waterLevel)
	{
		// --- 3. Lake bed: shelve down to lakeDepth ---
		// The water level can't rise above the basin's outlet, so on eroded (well drained) terrain
		// the natural lake is often only centimetres deep: a wet film, all shoreline foam. The
		// terrain defines the lake's SHAPE; lakeDepth defines how deep it is: the bed is dug from
		// 0 at the shore down to lakeDepth, over a shelf proportional to the lake's size.
		// (Never raised; a flat fixed-depth carve would leave a vertical step at the shore.)
		std::vector<int> shoreDist(totalVerts, -1);
		std::vector<int> frontier;
		for (int idx : lakePixels) {
			int cx = idx % gridRes, cz = idx / gridRes;
			bool shore = false;
			for (int k = 0; k < 4 && !shore; k++) {
				int nx = cx + (k == 0) - (k == 1), nz = cz + (k == 2) - (k == 3);
				if (nx < 0 || nx >= gridRes || nz < 0 || nz >= gridRes || lakeWaterLevel[nz * gridRes + nx] != waterLevel) shore = true;
			}
			if (shore) { shoreDist[idx] = 1; frontier.push_back(idx); }
		}
		for (size_t f = 0; f < frontier.size(); f++) {
			int idx = frontier[f];
			int cx = idx % gridRes, cz = idx / gridRes;
			for (int k = 0; k < 4; k++) {
				int nx = cx + (k == 0) - (k == 1), nz = cz + (k == 2) - (k == 3);
				if (nx < 0 || nx >= gridRes || nz < 0 || nz >= gridRes) continue;
				int nidx = nz * gridRes + nx;
				if (shoreDist[nidx] != -1 || lakeWaterLevel[nidx] != waterLevel) continue;
				shoreDist[nidx] = shoreDist[idx] + 1;
				frontier.push_back(nidx);
			}
		}
		const float shelfCells = std::clamp(std::sqrt((float)lakePixels.size()) * 0.25f, 2.0f * gridScale, 12.0f * gridScale);
		for (int idx : lakePixels) {
			float t = std::clamp((float)shoreDist[idx] / shelfCells, 0.0f, 1.0f);
			float shelf = t * t * (3.0f - 2.0f * t);
			float bed = waterLevel - std::clamp(lakeDepth, 0.0f, 50.0f) * shelf;
			float& terrainH = data.vertices[idx * 14 + 1];
			if (terrainH > bed) terrainH = bed;
		}
	};

	// The terrain's own network: lakes in its hollows, rivers where enough water gathers
	if (natural)
	{
		const float cellArea = cellMetres * cellMetres;
		const float source = std::max(sourceArea * 1.0e4f / cellArea, 4.0f); // Cells
		std::vector<char> seen(totalVerts, 0);
		for (int start = 0; start < totalVerts; start++) {
			if (seen[start] || filled[start] <= originalHeights[start] + 0.02f) continue;
			// One hollow: the cells under the same water
			const float level = filled[start];
			std::vector<int> cells, stack = { start };
			seen[start] = 1;
			float deepest = 0.0f;
			while (!stack.empty()) {
				const int idx = stack.back(); stack.pop_back();
				cells.push_back(idx);
				deepest = std::max(deepest, level - originalHeights[idx]);
				for (int dz = -1; dz <= 1; dz++) for (int dx = -1; dx <= 1; dx++) {
					const int nx = idx % gridRes + dx, nz = idx / gridRes + dz;
					if (nx < 0 || nx >= gridRes || nz < 0 || nz >= gridRes) continue;
					const int nidx = nz * gridRes + nx;
					if (seen[nidx] || filled[nidx] != level || originalHeights[nidx] >= level - 0.02f) continue;
					seen[nidx] = 1;
					stack.push_back(nidx);
				}
			}
			if ((float)cells.size() * cellArea < minLakeArea * 1.0e4f || cells.size() < 12 || deepest < 0.8f) continue;
			const float waterLevel = level - 0.01f;
			for (int idx : cells) { lakeWaterLevel[idx] = waterLevel; lakeMask[idx] = true; }
			digLakeBed(cells, waterLevel);
		}

		// Rivers, from their mouths up: at every confluence the river goes on up the bigger branch,
		// the others are rivers of their own that end there
		std::vector<int> bigger(totalVerts, -1); // The biggest river or lake draining into each cell
		for (int i = 0; i < totalVerts; i++) {
			const int r = receiver[i];
			if (r >= 0 && accumulation[i] >= source && (bigger[r] < 0 || accumulation[i] > accumulation[bigger[r]])) bigger[r] = i;
		}
		const int inLake = scaledCells(10.0f); // Steps a river's path goes on into a lake (it dives under its surface there)
		for (int mouth : flow.order) {
			if (accumulation[mouth] < source || lakeMask[mouth] || pathID[mouth] != -1) continue;
			std::vector<PathStep> path;
			PathEnds ends;
			int c = mouth;
			while (c >= 0 && !lakeMask[c]) {
				pathID[c] = currentPathID;
				path.push_back({ c % gridRes, c / gridRes });
				c = bigger[c];
			}
			for (int k = 0; k < inLake && c >= 0 && lakeMask[c]; k++, c = bigger[c]) { path.push_back({ c % gridRes, c / gridRes }); ends.fromLake++; }
			std::reverse(path.begin(), path.end());
			c = receiver[mouth];
			ends.joins = c >= 0 && !lakeMask[c];
			if (ends.joins) path.push_back({ c % gridRes, c / gridRes });
			else for (int k = 0; k < inLake && c >= 0 && lakeMask[c]; k++, c = receiver[c]) path.push_back({ c % gridRes, c / gridRes });
			// A stub a few steps long is no river
			if ((int)path.size() - ends.fromLake < scaledCells(12.0f) && ends.joins) continue;
			riverPaths.push_back(path);
			riverEnds.push_back(ends);
			currentPathID++;
		}
	}

	std::sort(sinks.begin(), sinks.end(), [&](const Sink& a, const Sink& b) {
		return data.vertices[(a.z * gridRes + a.x) * 14 + 1] < data.vertices[(b.z * gridRes + b.x) * 14 + 1];
	});

	for (const auto& sink : sinks)
	{
		int sinkIdx = sink.z * gridRes + sink.x;
		if (sinkHandled[sinkIdx] || lakeMask[sinkIdx]) continue;
		sinkHandled[sinkIdx] = true;

		const float sinkHeight = originalHeights[sinkIdx];
		const float targetLevel = sinkHeight + lakeDepth;

		// --- 1. Highest level this sink can hold: the lowest pass toward the map border ---
		// Priority-flood (cells leave the queue lowest first; 'level' is the highest cell crossed
		// so far). Water may pour over small rims into neighbouring closed hollows, like a real lake
		// overflowing into the next basin, but the first map-border cell reached marks the level
		// at which everything would drain off the map: the lake can never rise above it.
		float level = sinkHeight;
		float maxLevel = targetLevel;
		{
			std::priority_queue<std::pair<float, int>, std::vector<std::pair<float, int>>, std::greater<std::pair<float, int>>> pq;
			std::vector<bool> visited(totalVerts, false);
			pq.push({ sinkHeight, sinkIdx });
			visited[sinkIdx] = true;
			while (!pq.empty())
			{
				auto [h, idx] = pq.top();
				pq.pop();
				level = std::max(level, h);
				if (level >= targetLevel) break;          // Requested depth reached first
				int cx = idx % gridRes, cz = idx / gridRes;
				if (cx == 0 || cz == 0 || cx == gridRes - 1 || cz == gridRes - 1) { maxLevel = level; break; }
				for (int dz = -1; dz <= 1; dz++) {
					for (int dx = -1; dx <= 1; dx++) {
						if (dx == 0 && dz == 0) continue;
						int nx = cx + dx, nz = cz + dz;
						if (nx < 0 || nx >= gridRes || nz < 0 || nz >= gridRes) continue;
						int nidx = nz * gridRes + nx;
						if (!visited[nidx]) { visited[nidx] = true; pq.push({ originalHeights[nidx], nidx }); }
					}
				}
			}
		}
		const float waterLevel = std::min(targetLevel, maxLevel) - 0.01f;
		if (waterLevel <= sinkHeight) continue;

		// --- 2. The lake: everything connected to the sink below the water level ---
		std::vector<int> lakePixels;
		{
			std::vector<bool> inLake(totalVerts, false);
			std::vector<int> stack = { sinkIdx };
			inLake[sinkIdx] = true;
			while (!stack.empty())
			{
				int idx = stack.back(); stack.pop_back();
				lakePixels.push_back(idx);
				if (isSink[idx]) sinkHandled[idx] = true; // Other river ends in the same lake
				int cx = idx % gridRes, cz = idx / gridRes;
				for (int dz = -1; dz <= 1; dz++) {
					for (int dx = -1; dx <= 1; dx++) {
						if (dx == 0 && dz == 0) continue;
						int nx = cx + dx, nz = cz + dz;
						if (nx < 0 || nx >= gridRes || nz < 0 || nz >= gridRes) continue;
						int nidx = nz * gridRes + nx;
						if (inLake[nidx] || lakeMask[nidx] || originalHeights[nidx] >= waterLevel) continue;
						inLake[nidx] = true;
						stack.push_back(nidx);
					}
				}
			}
		}

		// Minimum size for a realistic lake (50 cells of the 512 grid)
		if ((float)lakePixels.size() < 50.0f * gridScale * gridScale) continue;

		for (int idx : lakePixels) {
			lakeWaterLevel[idx] = waterLevel;
			lakeMask[idx] = true;
		}

		digLakeBed(lakePixels, waterLevel);
	}

	// 4. The rivers' courses, from their mouths up (a river's level is known before its tributaries
	// need it): each a line down its valley, sized by the water it gathers, its level a staircase of
	// pools and chutes (RiverChannel)
	const float FULL_FLOW = natural ? 1.0e6f / (cellMetres * cellMetres) : HEAD * 60.0f; // Cells draining into a river of base width and depth
	const glm::vec2 origin(data.vertices[0], data.vertices[2]);
	auto clampGrid = [&](int v) { return std::max(0, std::min(v, gridRes - 1)); };
	auto cellAt = [&](glm::vec2 m) {
		const glm::vec2 q = (m - origin) / cellMetres;
		return clampGrid((int)std::lround(q.y)) * gridRes + clampGrid((int)std::lround(q.x));
	};
	auto sampleAt = [&](const std::vector<float>& field, glm::vec2 m) {
		const glm::vec2 q = glm::clamp((m - origin) / cellMetres, glm::vec2(0.0f), glm::vec2((float)(gridRes - 1)));
		const int x = std::min((int)q.x, gridRes - 2), z = std::min((int)q.y, gridRes - 2);
		const float tx = q.x - (float)x, tz = q.y - (float)z;
		return glm::mix(glm::mix(field[z * gridRes + x], field[z * gridRes + x + 1], tx),
			glm::mix(field[(z + 1) * gridRes + x], field[(z + 1) * gridRes + x + 1], tx), tz);
	};
	auto smooth01 = [](float t) { t = glm::clamp(t, 0.0f, 1.0f); return t * t * (3.0f - 2.0f * t); };

	std::vector<RiverCourse> rivers;
	for (size_t pathIndex = 0; pathIndex < riverPaths.size(); pathIndex++) {
		const auto& path = riverPaths[pathIndex];
		if (path.size() < 2) continue;
		const PathEnds ends = pathIndex < riverEnds.size() ? riverEnds[pathIndex] : PathEnds();
		const uint32_t seed = (uint32_t)(path.back().z * gridRes + path.back().x) * 2654435761u + 77u;

		// Its line: the drainage's steps, rounded off
		RiverCourse course(path.size());
		for (size_t i = 0; i < path.size(); i++) course[i].pos = origin + glm::vec2((float)path[i].x, (float)path[i].z) * cellMetres;
		for (int pass = scaledPasses(14); pass > 0; pass--) {
			std::vector<glm::vec2> was(course.size());
			for (size_t i = 0; i < course.size(); i++) was[i] = course[i].pos;
			for (size_t i = 1; i + 1 < course.size(); i++) course[i].pos = (was[i - 1] + was[i] + was[i + 1]) / 3.0f;
		}
		course = RiverChannel::Resample(course, 1.0f);
		const size_t n = course.size();
		if (n < 20) continue;

		// Size, from the water gathered upstream: wider and deeper as the valley's water joins
		// (width ~ Q^0.5, depth ~ Q^0.4: hydraulic geometry, Leopold & Maddock 1953), never
		// narrower downstream
		float grown = 0.0f;
		std::vector<float> width(n), depth(n);
		for (size_t i = 0; i < n; i++) {
			const int c = cellAt(course[i].pos), cx = c % gridRes, cz = c / gridRes;
			float a = 0.0f;
			for (int dz = -1; dz <= 1; dz++) for (int dx = -1; dx <= 1; dx++) a = std::max(a, accumulation[clampGrid(cz + dz) * gridRes + clampGrid(cx + dx)]);
			grown = std::max(grown, a);
			const float q = grown / FULL_FLOW;
			width[i] = baseWidth * glm::clamp(std::sqrt(q), 0.05f, natural ? 2.5f : 1.6f);
			depth[i] = baseDepth * glm::clamp(std::pow(q, 0.4f), 0.12f, natural ? 2.0f : 1.5f);
		}
		// The last of the way it runs over the ground of the river it joins: that one's water, not its own
		if (ends.joins) for (size_t i = n - 1 - std::min(n / 3, (size_t)40), k = i; i < n; i++) { width[i] = std::min(width[i], width[k] * 1.1f); depth[i] = std::min(depth[i], depth[k] * 1.1f); }
		for (int pass = 0; pass < 60; pass++) for (size_t i = 1; i + 1 < n; i++) {
			width[i] = (width[i - 1] + 2.0f * width[i] + width[i + 1]) * 0.25f;
			depth[i] = (depth[i - 1] + 2.0f * depth[i] + depth[i + 1]) * 0.25f;
		}
		// Never narrower than the terrain can hold: a channel under ~1.6 grid cells across has no
		// vertex inside it, so the ground could not dip under the water
		const float narrowest = 0.8f * cellMetres;
		for (size_t i = 0; i < n; i++) { course[i].width = std::max(width[i], narrowest); course[i].depth = std::max(depth[i], 0.3f); }

		// It swings within its valley, but not at its ends nor in a lake
		auto inLake = [&](size_t i) { return (bool)lakeMask[cellAt(course[i].pos)]; };
		std::vector<float> pinned(n, 0.0f);
		for (size_t i = 0; i < n; i++) {
			pinned[i] = 1.0f - smooth01(std::min((float)i, (float)(n - 1 - i)) / 30.0f);
			if (inLake(i)) for (size_t k = i > 25 ? i - 25 : 0; k <= std::min(i + 25, n - 1); k++)
				pinned[k] = std::max(pinned[k], 1.0f - smooth01(std::abs((float)k - (float)i) / 25.0f));
		}
		RiverChannel::Meander(course, [&](glm::vec2 m) { return sampleAt(originalHeights, m); }, pinned, seed);

		// A tributary ends on the river it joins, a little downstream of where its valley meets it
		// (it bends with that river's current)
		const RiverCourse* parent = nullptr;
		size_t joint = 0;
		if (ends.joins && !inLake(n - 1)) {
			float best = 10.0f * gridScale * cellMetres;
			for (const RiverCourse& other : rivers) for (size_t k = 0; k < other.size(); k++) {
				const float d = glm::length(other[k].pos - course[n - 1].pos);
				if (d < best) { best = d; parent = &other; joint = k; }
			}
			if (parent) {
				joint = std::min(joint + (size_t)(1.2f * (*parent)[joint].width), parent->size() - 1);
				const glm::vec2 shift = (*parent)[joint].pos - course[n - 1].pos;
				const float reach = std::max(35.0f, 2.5f * glm::length(shift));
				for (size_t i = 0; i < n; i++) course[i].pos += shift * smooth01(1.0f - (float)(n - 1 - i) / reach);
			}
		}

		// Where it leaves a lake and where it runs into one (or into its river)
		size_t leaves = 0, enters = n - 1;
		if (ends.fromLake > 0 && inLake(0)) {
			// Past the last point on its own lake: its line may brush the shore again, but it never runs back in
			const float own = lakeWaterLevel[cellAt(course[0].pos)];
			for (size_t i = 0; i + 1 < n; i++) if (inLake(i) && std::abs(lakeWaterLevel[cellAt(course[i].pos)] - own) < 0.01f) leaves = i + 1;
		}
		for (size_t i = leaves + 1; i < n; i++) if (inLake(i)) { enters = i; break; }
		const bool intoLake = inLake(enters) && enters > leaves;
		auto nearestOnParent = [&](glm::vec2 p, float& distance) {
			size_t at = joint;
			distance = 1e30f;
			for (size_t k = joint > 120 ? joint - 120 : 0; k < std::min(joint + 60, parent->size()); k++) {
				const float d = glm::length((*parent)[k].pos - p);
				if (d < distance) { distance = d; at = k; }
			}
			return at;
		};
		if (parent) while (enters > leaves + 4) {
			float d;
			const size_t k = nearestOnParent(course[enters - 1].pos, d);
			if (d > (*parent)[k].width) break;
			enters--;
		}

		// The water's level: the ground with its hollows filled (it fills a dip up to its rim, then
		// runs on), a little under its banks, never rising downstream
		std::vector<float> level(n), bed(n);
		for (size_t i = 0; i < n; i++) {
			bed[i] = sampleAt(originalHeights, course[i].pos);
			level[i] = std::min(sampleAt(filled, course[i].pos), bed[i] + 6.0f);   // A deep hollow is not filled to the brim
		}
		// Running down into a lake's hollow it follows the ground (the lake stands lower than the rim
		// the filling assumes)
		for (size_t i = leaves; i < n; ) {
			if (level[i] <= bed[i] + 0.05f) { i++; continue; }
			size_t j = i;
			bool toLake = false;
			while (j < n && level[j] > bed[j] + 0.05f) { toLake |= inLake(j) && j > leaves; j++; }
			if (j >= n || (inLake(j) && j > leaves)) toLake = true;
			if (toLake) for (size_t k = i; k < j; k++) level[k] = bed[k];
			i = j;
		}
		for (size_t i = 0; i < n; i++) {
			// Under the lower of the ground just past its banks, as far as a small cut allows
			const glm::vec2 d = course[std::min(i + 2, n - 1)].pos - course[i > 2 ? i - 2 : 0].pos;
			const glm::vec2 side = glm::length(d) > 1e-5f ? RiverChannel::Side(d / glm::length(d)) : glm::vec2(1.0f, 0.0f);
			const float reach = course[i].width + cellMetres;
			const float low = std::min(sampleAt(originalHeights, course[i].pos + side * reach), sampleAt(originalHeights, course[i].pos - side * reach));
			const float freeboard = 0.15f + 0.1f * course[i].depth;
			level[i] = std::max(std::min(level[i] - freeboard, low - 0.1f), level[i] - freeboard - 0.6f);
		}
		for (size_t i = leaves + 1; i < n; i++) level[i] = std::min(level[i], level[i - 1]);
		for (size_t i = 0; i < leaves; i++) level[i] = level[leaves];
		// Graded over a few channel widths, like a river does: cut at the top of a drop, filled at its foot
		for (int pass = 0; pass < 3; pass++) {
			std::vector<double> sum(n + 1, 0.0);
			for (size_t i = 0; i < n; i++) sum[i + 1] = sum[i] + level[i];
			for (size_t i = 0; i < n; i++) {
				const size_t r = std::min({ (size_t)std::max(6.0f, 1.5f * course[i].width), i, n - 1 - i });
				level[i] = (float)((sum[i + r + 1] - sum[i - r]) / (double)(2 * r + 1));
			}
		}

		// Its ends: level with the lake it leaves; level with the lake or river it runs into some way
		// up from the mouth (backwater), from there no steeper than a cascade
		size_t first = 0, last = n - 1;
		if (ends.fromLake > 0 && leaves > 0) {
			const float surface = lakeWaterLevel[cellAt(course[leaves - 1].pos)] + lakeWaterOffset;
			first = std::min(leaves + (size_t)course[leaves].width, n - 1);
			for (size_t i = 0; i <= first; i++) level[i] = surface;
			for (size_t i = first + 1; i < n; i++) level[i] = std::min(level[i], surface);
		}
		if (intoLake || parent) {
			float d = 0.0f;
			const float surface = intoLake ? lakeWaterLevel[cellAt(course[enters].pos)] + lakeWaterOffset : (*parent)[nearestOnParent(course[enters].pos, d)].water;
			const size_t backwater = (size_t)(1.2f * course[enters].width) + 3;
			last = enters > first + backwater ? enters - backwater : first;
			for (size_t i = last; i < n; i++) level[i] = surface;
			if (!intoLake) for (size_t i = enters; i < n; i++) level[i] = std::min(surface, (*parent)[nearestOnParent(course[i].pos, d)].water);
			for (size_t i = last; i-- > first; ) level[i] = std::min(level[i], surface + (float)(last - i) * 0.35f);
			for (size_t i = last; i-- > 0; ) level[i] = std::max(level[i], level[i + 1]);
			if (first > 0) for (size_t i = 0; i < first; i++) level[i] = std::min(level[i], level[first]);
		}
		for (size_t i = 0; i < n; i++) course[i].water = level[i];
		RiverChannel::StepProfile(course, first, last, 2.0f * cellMetres, seed);

		// In the lake it becomes the lake's water
		const float spread = 4.0f * course[enters].width;
		if (intoLake) for (size_t i = enters; i < n; i++) course[i].lake = smooth01((float)(i - enters) / spread);
		if (ends.fromLake > 0) for (size_t i = 0; i < leaves; i++) course[i].lake = smooth01((float)(leaves - i) / (2.0f * course[leaves].width));
		RiverChannel::FinishCourse(course);

		// Pools are wide and deep, chutes narrow and shallow, and no reach is quite like the next
		for (size_t i = 0; i < n; i++) {
			const float drop = smooth01((course[i > 0 ? i - 1 : 0].water - course[std::min(i + 1, n - 1)].water) / 0.3f);
			const float s = (float)i / std::max(6.0f * width[i], 1.0f) + (float)(seed % 977u);
			const float vary = std::sin(s * 2.1f) * 0.5f + std::sin(s * 4.7f + 1.3f) * 0.3f + std::sin(s * 9.1f + 0.4f) * 0.2f;
			float w = course[i].width * (1.06f - 0.22f * drop + 0.17f * vary);
			w = std::max(w, narrowest);
			// A spring: the brook comes out of the ground at a point and opens over its first metres
			if (ends.fromLake == 0) w *= smooth01(((float)i + 1.0f) / 15.0f);
			course[i].width = w;
			course[i].depth *= glm::mix(1.15f, 0.5f, drop) * (1.0f + 0.15f * vary);
			course[i].water += riverWaterOffset * (1.0f - course[i].lake);
		}
		rivers.push_back(std::move(course));
	}

	// Carving and water surfaces (shared with the endless world, which brings its own network)
	ApplyParams applyParams;
	applyParams.lakeWaterOffset = lakeWaterOffset;
	applyParams.smoothPasses = smoothPasses;
	ApplyResult applied = ApplyNetwork(data, gridRes, applyParams, rivers, lakeWaterLevel, lakeMask, originalHeights, progress);
	if (!applied.info.empty()) ctx.Info(applied.info);
	MeshData& riverMesh = applied.riverMesh;
	MeshData& lakeMesh = applied.lakeMesh;

	// 7. Sync Objects & Materials
	auto syncWaterObject = [&](const std::string& name, MeshData& meshData, const std::string& matPath) {
		// No water this run (no lake formed, no river long enough): the surface of an earlier run
		// (or of the saved scene) must go, not stay floating over the new terrain
		if (meshData.vertices.empty() || meshData.indices.empty()) {
			ctx.scene.RemoveObject(name);
			return;
		}
		// In the terrain's frame: at its position, unrotated and unscaled (the vertices have both)
		GameObject* obj = ctx.Object(name);
		obj->GetTransform().SetPosition(input.mesh.origin);
		obj->GetTransform().SetRotation(glm::vec3(0.0f));
		obj->GetTransform().SetScale(glm::vec3(1.0f));
		if (!obj->GetMaterial()) {
			Material* mat = Material::LoadFromFile(matPath);
			if (mat) obj->SetMaterial(mat);
		}
		obj->SetMesh(meshData.ToMesh());
		obj->SetCPUMeshData(meshData);
	};

	syncWaterObject("River_Water_" + std::to_string(id), riverMesh, "Assets/Materials/River.mat");
	syncWaterObject("Lake_Water_" + std::to_string(id), lakeMesh, "Assets/Materials/Water.mat");
	// Rivers and lakes are one sheet of water: their waves have to be the same where they meet
	if (!riverMesh.vertices.empty() && !lakeMesh.vertices.empty()) {
		Material* river = ctx.Object("River_Water_" + std::to_string(id))->GetMaterial(), * lake = ctx.Object("Lake_Water_" + std::to_string(id))->GetMaterial();
		if (river && lake) for (const char* wave : { "material_waveSpeed", "material_waveStrength", "material_waveScale" }) river->SetFloat(wave, lake->GetFloat(wave));
	}

	// 8. The stones of its bed
	{
		const RiverTerrain terrain{ data, gridRes, cellMetres, origin };
		TransformList points;
		for (const RiverRock& rock : PlaceRiverRocks(terrain, RiverField(rivers), rivers, rockAmount, (uint32_t)id)) {
			TransformData p;
			p.position = input.mesh.origin + rock.pos;
			p.rotation = glm::vec3(0.0f, rock.turn, 0.0f);
			p.scale = glm::vec3(rock.size);
			p.normal = rock.up;
			points.push_back(p);
		}
		Out(1, NodeValue::FromPoints(std::move(points)));
	}

	progress(100.0f, "Done!");
	MeshValue out = input.mesh;
	out.Set(std::move(data));
	Out(0, NodeValue::FromMesh(std::move(out)));
}

RiverNode::ApplyResult RiverNode::ApplyNetwork(MeshData& data, int gridRes, const ApplyParams& p,
	const std::vector<RiverCourse>& rivers, std::vector<float>& lakeWaterLevel, std::vector<bool>& lakeMask,
	const std::vector<float>& originalHeights, const std::function<void(float, const std::string&)>& progress)
{
	ApplyResult result;
	const int totalVerts = gridRes * gridRes;
	if (gridRes < 3 || (int)data.vertices.size() < totalVerts * 14) return result;
	// (The cell from the whole side: two neighbouring vertices give it to a few parts in 100000, centimetres
	// at the far edge, where the next chunk's water begins)
	const float side = std::abs(data.vertices[(size_t)(gridRes - 1) * 14] - data.vertices[0]);
	const RiverTerrain terrain{ data, gridRes, std::max(side / (float)(gridRes - 1), 1e-4f), glm::vec2(data.vertices[0], data.vertices[2]) };
	const RiverField field(rivers);

	// The lakes' surfaces run on into their banks: the shore is where the ground comes through.
	// Only into ground that stood at or above the water: lower ground lies past the basin's rim,
	// and water over it would hang in the air
	std::vector<float> level(totalVerts, -1.0e9f);
	std::vector<char> cover(totalVerts, 0);
	std::vector<int> ring;
	for (int i = 0; i < totalVerts; i++) if (lakeMask[i]) { level[i] = lakeWaterLevel[i] + p.lakeWaterOffset; cover[i] = 1; ring.push_back(i); }
	for (int step = 0; step < 6 && !ring.empty(); step++) {
		std::vector<int> next;
		for (int idx : ring) for (int dz = -1; dz <= 1; dz++) for (int dx = -1; dx <= 1; dx++) {
			const int x = idx % gridRes + dx, z = idx / gridRes + dz;
			if (x < 0 || x >= gridRes || z < 0 || z >= gridRes) continue;
			const int i = z * gridRes + x;
			if (cover[i] || originalHeights[i] < level[idx] - p.lakeWaterOffset - 0.02f) continue;
			cover[i] = 1;
			level[i] = level[idx];
			next.push_back(i);
		}
		ring.swap(next);
	}
	// A river's valley may not cut into those banks: a lake would run out through the gap
	std::vector<float> keep(totalVerts, -1.0e9f);
	for (int i = 0; i < totalVerts; i++) if (cover[i] && !lakeMask[i]) keep[i] = std::min(originalHeights[i], level[i] + 0.3f);

	if (progress) progress(60.0f, "Carving Rivers...");
	SmoothLakeBeds(data, gridRes, lakeMask, p.smoothPasses);
	CarveRivers(terrain, field, originalHeights, lakeMask, keep, glm::clamp((float)p.smoothPasses / 8.0f, 0.1f, 3.0f));

	// How much ground the rivers moved (shown under the node): a brook should barely touch it
	{
		int cut = 0, raised = 0;
		float deepest = 0.0f, highest = 0.0f;
		for (int i = 0; i < totalVerts; i++) {
			if (lakeMask[i]) continue;
			const float d = originalHeights[i] - terrain.Height(i);
			if (d > 1.0f) cut++;
			if (d < -0.3f) raised++;
			deepest = std::max(deepest, d);
			highest = std::max(highest, -d);
		}
		const float area = terrain.cell * terrain.cell;
		char msg[192];
		snprintf(msg, sizeof(msg), "%d rivers: %.0f m2 dug over 1 m (deepest %.1f m), %.0f m2 raised (highest %.1f m)",
			(int)rivers.size(), cut * area, deepest, raised * area, highest);
		result.info = msg;
	}
	if (p.finishGround) p.finishGround(data);
	if (p.recomputeNormals) RecomputeNormals(data, gridRes);

	if (progress) progress(80.0f, "Generating Water Meshes...");
	BuildWaterSurface(terrain, field, LakeCells{ level, cover, lakeMask }, p.openEdges, result.riverMesh, result.lakeMesh);
	return result;
}

// The beds dug for the lakes, without steps (never raised: they keep their depth)
void RiverNode::SmoothLakeBeds(MeshData& data, int gridRes, const std::vector<bool>& lakeMask, int passes)
{
	const float gridScale = std::max(1.0f, (float)(gridRes - 1) / 512.0f);
	std::vector<float> was((size_t)gridRes * gridRes);
	for (int pass = (int)std::lround((float)passes * gridScale * gridScale); pass > 0; pass--) {
		for (size_t i = 0; i < was.size(); i++) was[i] = data.vertices[i * 14 + 1];
		for (int z = 1; z + 1 < gridRes; z++) for (int x = 1; x + 1 < gridRes; x++) {
			const int i = z * gridRes + x;
			if (!lakeMask[i]) continue;
			const float sum = was[i] * 4.0f + (was[i - 1] + was[i + 1] + was[i - gridRes] + was[i + gridRes]) * 2.0f
				+ was[i - gridRes - 1] + was[i - gridRes + 1] + was[i + gridRes - 1] + was[i + gridRes + 1];
			data.vertices[(size_t)i * 14 + 1] = std::min(sum / 16.0f, was[i]);
		}
	}
}

void RiverNode::RecomputeNormals(MeshData& data, int gridRes)
{
	const int stride = 14;
	for (int i = 0; i < gridRes * gridRes; i++) { data.vertices[i * stride + 5] = 0; data.vertices[i * stride + 6] = 0; data.vertices[i * stride + 7] = 0; }
	for (size_t i = 0; i + 2 < data.indices.size(); i += 3)
	{
		int i0 = data.indices[i], i1 = data.indices[i + 1], i2 = data.indices[i + 2];
		glm::vec3 v0(data.vertices[i0 * 14], data.vertices[i0 * 14 + 1], data.vertices[i0 * 14 + 2]);
		glm::vec3 v1(data.vertices[i1 * 14], data.vertices[i1 * 14 + 1], data.vertices[i1 * 14 + 2]);
		glm::vec3 v2(data.vertices[i2 * 14], data.vertices[i2 * 14 + 1], data.vertices[i2 * 14 + 2]);
		glm::vec3 n = glm::cross(v1 - v0, v2 - v0);
		for (int j = 0; j < 3; j++) { data.vertices[i0 * 14 + 5 + j] += n[j]; data.vertices[i1 * 14 + 5 + j] += n[j]; data.vertices[i2 * 14 + 5 + j] += n[j]; }
	}
	for (int i = 0; i < gridRes * gridRes; i++)
	{
		glm::vec3 n(data.vertices[i * 14 + 5], data.vertices[i * 14 + 6], data.vertices[i * 14 + 7]);
		if (glm::length(n) > 0.0001f) n = glm::normalize(n); else n = glm::vec3(0, 1, 0);
		data.vertices[i * 14 + 5] = n.x; data.vertices[i * 14 + 6] = n.y; data.vertices[i * 14 + 7] = n.z;
	}
}
