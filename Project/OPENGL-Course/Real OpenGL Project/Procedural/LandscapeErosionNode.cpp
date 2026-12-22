#include "Procedural/LandscapeErosionNode.h"
#include "Nodes/NodeRandom.h"
#include "Procedural/DropletErosion.h"
#include "Procedural/HydraulicErosionNode.h"
#include "Procedural/ParallelRows.h"
#include "Procedural/ThermalErosion.h"

#include <algorithm>
#include <cmath>

LandscapeErosionNode::LandscapeErosionNode(NodeGraph& graph) : GraphNode(graph), seed(NodeRandom::TrueRandomSeed())
{
	AddInput(PinType::Mesh, "Mesh", "mesh");
	AddOutput(PinType::Mesh, "Mesh", "mesh");
	AddFloat("relief", "Relief", &params.reliefScale, 0.01f, 0.05f, 5.0f).Tip("Height of the mountains, times the input's height range");
	AddFloat("follow", "Follow input", &params.follow, 0.01f, 0.0f, 1.0f).Tip("How closely the high ground stays where the input has it. 0: only the seed decides");
	AddFloat("valleyDensity", "Valley density", &params.valleyDensity, 0.01f, 0.3f, 3.0f).Tip("Higher: smaller side valleys cut closer together");
	AddFloat("valleyWidth", "Valley floors", &params.valleyWidth, 0.5f, 0.0f, 300.0f, "%.0f m").Tip("Half width of the flat floor along a river that drains 1 km2; bigger rivers wider, narrow where they cut hard rock");
	AddFloat("deposition", "Deposition", &params.deposition, 0.01f, 0.0f, 2.0f).Tip("How much of its load a river lays down on the way: fans and gentle lower valleys");
	AddFloat("talusAngle", "Slope limit", &params.talusAngle, 0.5f, 15.0f, 65.0f, "%.0f deg").Tip("The steepest average rock stands; hard beds stand steeper, loose ones less");
	AddFloat("strata", "Rock contrast", &params.strata, 0.01f, 0.0f, 1.0f).Section("Rock")
		.Tip("How different the beds of rock are: hard ones stand out as cliffs and steps, soft ones as gentle benches");
	AddFloat("strataThickness", "Bed thickness", &params.strataThickness, 0.5f, 2.0f, 500.0f, "%.0f m");
	AddFloat("strataTilt", "Bed tilt", &params.strataTilt, 0.01f, 0.0f, 1.0f);
	AddFloat("windward", "Rain shadow", &params.windward, 0.01f, 0.0f, 1.5f).Section("Climate")
		.Tip("How much more rain falls on the slopes facing the wind: they are cut deeper than the lee side");
	AddFloat("windAngle", "Wind from", &params.windAngle, 1.0f, 0.0f, 360.0f, "%.0f deg");
	AddInt("lakes", "Lakes", &params.lakes, 0.05f, 0, 12).Section("Lakes")
		.Tip("Valleys closed by a moraine at their best narrow place. A River node set to Drainage fills them with water");
	AddFloat("lakeDepth", "Lake depth", &params.lakeDepth, 0.2f, 1.0f, 200.0f, "%.0f m").Tip("Of the water at the dam; deeper lakes also reach further up their valleys");
	AddSeed("seed", "Seed", &seed).Section("Grid");
	AddInt("simulationCells", "Simulation cells", &simulationCells, 4.0f, 0, 4096)
		.Tip("A finer terrain is shaped on a grid of this many cells a side and the result laid onto it.\n0: at the terrain's own resolution (four times the time for every doubling)");
}

void LandscapeErosionNode::Execute(NodeContext& ctx)
{
	const NodeValue& input = In("mesh");
	if (input.mesh.Empty()) return;
	MeshData data = input.mesh.Data();
	const int count = (int)data.vertices.size() / 14;
	const int res = (int)std::lround(std::sqrt((double)count));
	if (res * res != count || res < 17) {
		ctx.Warn("Needs a square grid mesh (a subdivided plane): passed through unchanged");
		Out(0, input);
		return;
	}
	std::vector<float> height(count);
	for (int i = 0; i < count; i++) height[i] = data.vertices[(size_t)i * 14 + 1];
	const float cell = std::abs(data.vertices[14] - data.vertices[0]);

	if (worldMode)
	{
		DropletErosionParams p;
		p.numDroplets = count * 2;
		p.brushRadius = 5; p.inertia = 0.3f; p.edgeFadeCells = 40.0f;
		for (int round = 0; round < 4; round++) {
			p.seed = (unsigned)(seed + round);
			RunDropletErosion(height, res, p, [&](float t) { ctx.Progress(25.0f * ((float)round + t), "Erosion..."); });
			RunThermalErosion(height, res, cell, params.talusAngle, 20);
		}
	}
	else
	{
		// The grid it runs on: the terrain's, or every 2nd, 4th... of its points
		int stride = 1;
		if (simulationCells > 0) while ((res - 1) / (stride * 2) >= simulationCells && (res - 1) % (stride * 2) == 0) stride *= 2;
		const int simRes = (res - 1) / stride + 1;
		std::vector<float> sim(simRes * simRes);
		for (int z = 0; z < simRes; z++) for (int x = 0; x < simRes; x++) sim[(size_t)z * simRes + x] = height[(size_t)z * stride * res + (size_t)x * stride];
		LandscapeParams p = params;
		p.cellSize = cell * (float)stride;
		p.seed = (uint32_t)seed;
		const LandscapeResult made = EvolveLandscape(sim, simRes, p, [&](float t) { ctx.Progress(100.0f * t, "Shaping the landscape..."); });
		if (stride == 1) height = made.height;
		else {
			ParallelRows(res, [&](int z0, int z1) {
				auto at = [&](int x, int z) { return made.height[(size_t)std::clamp(z, 0, simRes - 1) * simRes + std::clamp(x, 0, simRes - 1)]; };
				auto cubic = [](float a, float b, float c, float d, float t) {
					return b + 0.5f * t * (c - a + t * (2.0f * a - 5.0f * b + 4.0f * c - d + t * (3.0f * (b - c) + d - a)));
				};
				for (int z = z0; z < z1; z++) for (int x = 0; x < res; x++) {
					const int i = x / stride, j = z / stride;
					const float u = (float)(x % stride) / stride, v = (float)(z % stride) / stride;
					float row[4];
					for (int k = 0; k < 4; k++) row[k] = cubic(at(i - 1, j + k - 1), at(i, j + k - 1), at(i + 1, j + k - 1), at(i + 2, j + k - 1), u);
					height[(size_t)z * res + x] = cubic(row[0], row[1], row[2], row[3], v);
				}
			});
		}
		ctx.Info(made.info);
	}

	for (int i = 0; i < count; i++) data.vertices[(size_t)i * 14 + 1] = height[i];
	HydraulicErosionNode::RecomputeNormals(data, res - 1, res - 1);
	MeshValue out = input.mesh;
	out.Set(std::move(data));
	Out(0, NodeValue::FromMesh(std::move(out)));
}
