#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

/**
 * @file LandscapeEvolution.h
 * @brief A landscape made the way the real ones are: the ground rises, water gathers and cuts it,
 * slopes too steep slide, and what was cut away is laid down again in the valleys.
 *
 * Droplet erosion scratches gullies into a given shape; here the shape itself is the result: valleys
 * that branch and join up to the map's edge, sharp divides between them, flat floors where the
 * rivers lay down their load, cliffs where a hard bed of rock crops out, and lakes behind the dams
 * glaciers leave. The input terrain says where the mountains are (its broad shape: how fast the
 * ground rises); its height range is kept.
 *
 *  - Rivers: the stream power law, dh/dt = uplift - K * discharge^m * slope, solved implicitly from
 *    the map's edge up (Braun and Willett 2013), so a step can be tens of thousands of years long.
 *  - Deposits: a river drops a share of its load in proportion to load / discharge (Davy and Lague
 *    2009; Yuan et al. 2019): fans where steep brooks reach a flat, floors that fill side to side.
 *  - Slopes: never steeper than their rock holds (landslides, scree).
 *  - Rock: beds of different hardness, folded and tilted: a hard one resists the rivers and stands
 *    steeper (cliffs, benches, waterfalls).
 *  - Rain: falls on the slopes facing the wind (the lee side stays drier and less cut).
 *  - Coarse to fine: the great valleys form on a coarse grid in hundreds of steps, each finer grid
 *    adds the smaller ones. The result does not depend on the number of threads.
 */
struct LandscapeParams
{
	float cellSize = 4.0f;          ///< Metres between two points of the grid
	uint32_t seed = 1;
	float reliefScale = 1.0f;       ///< Height range, times the input's
	float follow = 0.75f;           ///< How closely the mountains stay where the input has them (0: rises evenly)
	float valleyDensity = 1.0f;     ///< Higher: smaller valleys cut into the slopes
	float valleyWidth = 34.0f;      ///< Half width (metres) of the valley floor of a river draining 1 km2
	float deposition = 0.6f;        ///< Share of its load a river drops: flat valley floors, fans
	float talusAngle = 38.0f;       ///< Steepest slope of average rock (degrees)
	float strata = 0.55f;           ///< Contrast between hard and soft beds of rock
	float strataThickness = 38.0f;  ///< Metres
	float strataTilt = 0.12f;       ///< Slope of the beds
	float windward = 0.4f;          ///< How much more rain the windward slopes get
	float windAngle = 225.0f;       ///< Where the wind comes from (degrees, 0 = +x, 90 = +z)
	int lakes = 2;                  ///< Valleys dammed into lakes
	float lakeDepth = 24.0f;        ///< Their greatest depth (metres)
};

struct LandscapeResult
{
	std::vector<float> height;
	std::vector<float> discharge;   ///< Square metres of rain draining through each cell
	std::vector<float> deposit;     ///< Metres of loose material on the rock
	std::string info;
};

/**
 * @param input res * res heights in metres, row-major (index = z * res + x)
 * @param progress optional, 0..1
 */
LandscapeResult EvolveLandscape(const std::vector<float>& input, int res, const LandscapeParams& params,
	const std::function<void(float)>& progress = nullptr);
