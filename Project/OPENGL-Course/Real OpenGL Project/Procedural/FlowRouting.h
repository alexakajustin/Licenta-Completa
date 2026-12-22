#pragma once
#include <cstdint>
#include <vector>

/**
 * @brief Where the water of a terrain goes: the cell each one drains to, in an order a river can be
 * walked in, and the lakes standing in its hollows.
 *
 * Shared by the terrain's evolution (LandscapeEvolution: rivers cut where water gathers) and the
 * River node (rivers and lakes are drawn where water gathers), so the rivers run in the valleys
 * they carved.
 *
 *  - Every cell drains to one of its 8 neighbours that lies lower: the steepest, or one drawn at
 *    random with a chance that grows with its slope (randomness > 0: the evolution redraws them
 *    every step, so the paths do not lock onto the grid's 8 directions).
 *  - Water gathered in a hollow rises to its lowest rim and runs on from there. Found on the graph
 *    of hollows (one node each, joined by the lowest pass between two), not cell by cell: after
 *    Cordonnier, Bovy and Braun 2019, "A versatile, linear complexity algorithm for flow routing
 *    in topographies with depressions".
 */
class FlowRouting
{
public:
	int res = 0;
	std::vector<int> receiver;   ///< The cell this one drains to; -1: the water leaves the map here
	std::vector<int> order;      ///< All the cells, each one after the cell it drains to
	std::vector<float> water;    ///< Where water stands: the ground itself, or the surface of its hollow's lake

	/**
	 * @param height   res * res, row-major (index = z * res + x)
	 * @param outlet   Cells the water leaves the map through (null: the map's whole edge)
	 * @param randomness 0: the steepest way down; else paths are drawn with chances ~ slope^(1 / randomness)
	 * @param steady   Cells that take the steepest way all the same (a river keeps its bed)
	 * @param posX, posZ Where each cell really is, in cells (null: on the regular grid)
	 */
	void Route(const std::vector<float>& height, int res, const std::vector<uint8_t>* outlet = nullptr,
		float randomness = 0.0f, uint32_t seed = 0, const std::vector<uint8_t>* steady = nullptr,
		const std::vector<float>* posX = nullptr, const std::vector<float>* posZ = nullptr);

	/** @brief Everything that drains through each cell, its own share included (own: per cell, null = 1). */
	void Accumulate(std::vector<float>& total, const std::vector<float>* own = nullptr) const;

	bool Submerged(const std::vector<float>& height, int cell) const { return water[cell] > height[cell]; }

private:
	void SortDownstreamFirst();
	std::vector<int> m_First, m_Donors, m_Cursor; // Cells draining into each cell: m_Donors[m_First[c] .. m_First[c + 1]]
	std::vector<int> m_Basin;            // Which hollow (or outlet) a cell drains into
};
