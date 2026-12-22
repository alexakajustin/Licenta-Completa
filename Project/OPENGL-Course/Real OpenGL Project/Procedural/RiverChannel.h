#pragma once

#include <glm/glm.hpp>
#include <cstdint>
#include <functional>
#include <vector>

#include "Rendering/MeshData.h"

/**
 * @file RiverChannel.h
 * @brief A river network as one body of water.
 *
 * RiverNode and ChunkWorld decide where water runs; everything about how it looks as a river is
 * here, in four steps:
 *
 *  1. The course (RiverCourse): a line of points down the valley. Meander() lets it swing within
 *     the flat of its valley, StepProfile() gives it a natural long profile. A mountain stream is
 *     no ramp: it is a staircase of quiet pools with short chutes of white water between them, a
 *     few channel widths apart (Montgomery & Buffington 1997: 1-4 widths on steep ground, 5-7 on
 *     gentle). Quiet water is level, so it mirrors as one; steep water is broken and white.
 *  2. The field (RiverField): the whole network at any point - the water's level, how far its edge
 *     is, its current and turbulence - blended from the course points around it. Rivers that meet
 *     are one smooth surface there: they never overlap, step or fold.
 *  3. The valley (CarveRivers): every terrain vertex set once, from the field.
 *  4. The water (BuildWaterSurface): one sheet of quads over rivers and lakes, split into the
 *     river's and the lake's mesh along shared vertices.
 */

/// A point of a river's course, in the terrain's frame (metres)
struct RiverPoint
{
	glm::vec2 pos = glm::vec2(0.0f);
	float width = 0.0f;        ///< Half the channel's width
	float depth = 0.0f;        ///< Under the water, mid-channel
	float water = 0.0f;        ///< The water's level
	float lake = 0.0f;         ///< 0 the river .. 1 the lake it has run into (or not left yet)
	float ragged = 1.0f;       ///< How unevenly its chutes break (0: straight across)

	// Worked out by FinishCourse()
	glm::vec2 dir = glm::vec2(1.0f, 0.0f);
	float along = 0.0f;        ///< Metres from its start
	float speed = 0.0f;        ///< m/s, mid-channel
	float turbulence = 0.0f;   ///< 0 smooth .. 1 white water (carried on into the pool below a chute)
	float bend = 0.0f;         ///< Signed curvature (1/m): > 0 it turns toward Side(dir)
};
using RiverCourse = std::vector<RiverPoint>;

namespace RiverChannel
{
	/// The side of a course that RiverPoint::bend and RiverField's 'side' count as positive
	inline glm::vec2 Side(const glm::vec2& dir) { return glm::vec2(-dir.y, dir.x); }

	/// Evenly spaced points (metres)
	RiverCourse Resample(const RiverCourse& course, float spacing);

	/**
	 * @brief Lets the river swing from side to side as far as the flat of its valley goes.
	 * @param ground  Ground height at a point of the terrain's frame
	 * @param pinned  Per point: 1 stays where it is (ends, lakes), 0 is free
	 */
	void Meander(RiverCourse& course, const std::function<float(glm::vec2)>& ground, const std::vector<float>& pinned, uint32_t seed);

	/**
	 * @brief Turns the graded water level between two points of the course into pools and chutes.
	 * @param minChute The shortest chute (m): what the terrain's grid can hold
	 */
	void StepProfile(RiverCourse& course, size_t first, size_t last, float minChute, uint32_t seed);

	/// Direction, speed, turbulence and bends of a finished course
	void FinishCourse(RiverCourse& course);
}

/**
 * @class RiverField
 * @brief The river network at any point: the weighted mean of the course points around it.
 *
 * Points weigh by their power distance (distance^2 - width^2), so a wide river outweighs a brook
 * that ends in it, and the mean changes smoothly through bends and confluences.
 */
class RiverField
{
public:
	struct Sample
	{
		float distance = 1e9f;                    ///< Metres to the water's edge (< 0: in the water)
		float width = 0.0f, depth = 0.0f, water = 0.0f, turbulence = 0.0f, lake = 0.0f, bend = 0.0f, along = 0.0f;
		float side = 0.0f;                        ///< Across: -1 .. 1 between the edges, > 0 on RiverChannel::Side
		glm::vec2 velocity = glm::vec2(0.0f);     ///< m/s, mid-channel
	};

	RiverField(const std::vector<RiverCourse>& courses);
	bool Empty() const { return m_Points.empty(); }
	/// Farthest a river's influence is looked for (metres past its widest channel)
	bool At(const glm::vec2& p, float reach, Sample& out) const;
	float MaxWidth() const { return m_MaxWidth; }
	const std::vector<RiverPoint>& Points() const { return m_Points; }

private:
	std::vector<RiverPoint> m_Points;             // Sorted by cell
	std::vector<int> m_CellStart;
	glm::vec2 m_Min = glm::vec2(0.0f);
	int m_CellsX = 0, m_CellsZ = 0;
	float m_MaxWidth = 0.0f;
	static constexpr float CELL = 6.0f;
};

/// The terrain a network runs over: a square grid of vertices (14 floats each, metres, centred)
struct RiverTerrain
{
	MeshData& data;
	int gridRes;
	float cell;                                   ///< Metres between vertices
	glm::vec2 origin;                             ///< Of vertex 0
	float& Height(int i) const { return data.vertices[(size_t)i * 14 + 1]; }
	glm::vec2 VertexPos(int i) const { return origin + glm::vec2((float)(i % gridRes), (float)(i / gridRes)) * cell; }
	float HeightAt(const glm::vec2& p) const;     ///< Between its vertices
};

struct LakeCells
{
	const std::vector<float>& level;                ///< Per vertex: the lake's level (< -1e8: none)
	const std::vector<char>& cover;                 ///< Per vertex: under the lake's surface or in the banks it runs into
	const std::vector<bool>& mask;                  ///< Per vertex: the lake itself
};

/**
 * @brief Digs the channels and their valleys, builds up banks where the ground is lower than the water.
 * @param ground The terrain before the rivers
 * @param keep   Per vertex: no valley is dug deeper than this (a lake's banks)
 */
void CarveRivers(const RiverTerrain& terrain, const RiverField& field, const std::vector<float>& ground,
	const std::vector<bool>& lakeMask, const std::vector<float>& keep, float shoulder);

/// A stone of a river's bed
struct RiverRock
{
	glm::vec3 pos;             ///< Its foot, sunk a little into the ground
	float size;                ///< Height (m)
	float turn;                ///< Around the vertical (degrees)
	glm::vec3 up;              ///< Its tilt
};

/**
 * @brief The stones a river lies among: the boulders wedged into its chutes (they are what holds a
 * step up in the first place), cobbles along its edges, a few alone in its pools.
 * @param courses The courses the field was made of
 * @param amount  1: as many as a mountain stream has
 */
std::vector<RiverRock> PlaceRiverRocks(const RiverTerrain& terrain, const RiverField& field, const std::vector<RiverCourse>& courses, float amount, uint32_t seed);

/**
 * @brief One water surface over the network.
 *
 * Vertex: position; uv = (metres to the river's edge, -1 - turbulence); normal; tangent =
 * (channel depth, lake 0..1, metres along the river); bitangent = the current (m/s).
 * uv.y <= -1 tells these meshes from ordinary ones (water.vert).
 * @param openEdges The water goes on past the grid's edges (a chunk of an endless world)
 */
void BuildWaterSurface(const RiverTerrain& terrain, const RiverField& field, const LakeCells& lakes, bool openEdges,
	MeshData& riverMesh, MeshData& lakeMesh);
