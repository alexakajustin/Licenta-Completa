#pragma once

#include "Nodes/NodeGraph.h"
#include "Procedural/LandscapeEvolution.h"

/**
 * @class LandscapeErosionNode
 * @brief A whole landscape from a rough shape: valleys that branch and join, sharp ridges, flat
 * valley floors, beds of harder rock standing out as cliffs, lakes behind moraines (LandscapeEvolution).
 *
 * The input says where the high ground is. Followed by a River node set to "Drainage", the rivers
 * run in the valleys they carved and fill the lakes.
 *
 * In an endless world each tile must meet its neighbours, which a valley crossing the border would
 * not: there it runs the droplet erosion (HydraulicErosionNode's) instead.
 */
class LandscapeErosionNode : public GraphNode
{
public:
	explicit LandscapeErosionNode(NodeGraph& graph);
	void Execute(NodeContext& ctx) override;

	bool worldMode = false; ///< Set by ChunkWorld: this terrain is one tile of many

private:
	LandscapeParams params;
	int seed;
	int simulationCells = 1024; ///< A finer terrain is shaped at this many cells a side, the change interpolated. 0: its own
};
