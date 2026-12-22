#pragma once

#include "Nodes/NodeGraph.h"
#include "Procedural/RiverChannel.h"
#include <glm/glm.hpp>
#include <vector>
#include <functional>
#include <string>

// Carves automatic, natural river systems into terrain.
// Input: Mesh, Output: Mesh, Rocks (points for the stones of its bed)
/**
 * @class RiverNode
 * @brief Carves automatic, natural river systems into terrain based on height gradients and water flow simulations.
 */
class RiverNode : public GraphNode
{
public:
	explicit RiverNode(NodeGraph& graph);
	// Carves the rivers and lakes into the terrain; their water surfaces become scene objects
	void Execute(NodeContext& ctx) override;
	// Saves from before it could follow the drainage keep their springs
	void LoadState(const json& j) override { if (!j.contains("network")) network = 0; }

	void SetBaseDepth(float d) { baseDepth = d; }
	void SetBaseWidth(float w) { baseWidth = w; }
	void SetSmoothPasses(int p) { smoothPasses = p; }

	struct ApplyParams
	{
		float lakeWaterOffset = 0.005f;
		int smoothPasses = 8;             // How rounded the valleys' shoulders and the lakes' beds are (8: the default)
		bool recomputeNormals = true;
		bool openEdges = false;           // The water goes on past the grid's edges (endless world chunks)
		// The ground once carved, before the water surfaces are fitted to it (the endless world sets
		// its chunk borders here: both sides of a border agree)
		std::function<void(MeshData&)> finishGround;
	};
	struct ApplyResult { MeshData riverMesh, lakeMesh; std::string info; };
	// Carves a river network (RiverChannel.h) into a square grid terrain (vertices in metres) and
	// builds its water surface. Per vertex: the lakes' water level and mask; originalHeights: the
	// ground before the rivers. The node runs it on the network it finds; the endless world on the
	// world's network (ChunkWorld), the same carving on every chunk.
	static ApplyResult ApplyNetwork(MeshData& data, int gridRes, const ApplyParams& params,
		const std::vector<RiverCourse>& rivers, std::vector<float>& lakeWaterLevel, std::vector<bool>& lakeMask,
		const std::vector<float>& originalHeights, const std::function<void(float, const std::string&)>& progress = nullptr);
	static void RecomputeNormals(MeshData& data, int gridRes);
	// The endless world brings the rivers: the node passes the terrain through (ChunkWorld)
	bool worldMode = false;
	float GetBaseWidth() const { return baseWidth; }
	float GetBaseDepth() const { return baseDepth; }
	float GetRiverWaterOffset() const { return riverWaterOffset; }
	float GetLakeWaterOffset() const { return lakeWaterOffset; }
	int GetSmoothPasses() const { return smoothPasses; }
	float GetLakeDepth() const { return lakeDepth; }
	int GetSpringCount() const { return springCount; }

private:
	static void SmoothLakeBeds(MeshData& data, int gridRes, const std::vector<bool>& lakeMask, int passes);

	// Parameters
	int network = 1; ///< Where rivers run: 0 = from a number of springs, down the steepest way; 1 = the terrain's whole drainage.
	float sourceArea = 5.0f; ///< Drainage: hectares of ground that feed a brook where it becomes visible.
	float minLakeArea = 0.25f; ///< Drainage: hollows holding less water surface than this (hectares) are filled and crossed.
	int springCount = 5; ///< Number of random water springs spawned on the terrain.
	int maxSteps = 500; ///< Maximum step distance for a river stream path.
	float baseDepth = 0.08f; ///< Base carving depth of the river.
	float baseWidth = 15.0f; ///< Base carving width of the river.
	float riverWaterOffset = -0.005f; ///< Vertical offset constraint for river water meshes.
	float lakeWaterOffset = -0.005f; ///< Vertical offset constraint for lake water meshes.
	int smoothPasses = 8; ///< Post-carving height smoothing passes.
	float rockAmount = 1.0f; ///< How many points the Rocks output has (1: a mountain stream).
	float lakeDepth = 4.0f; ///< Lake depth in meters away from the shore (bed is dug out; extent follows the terrain).

};
