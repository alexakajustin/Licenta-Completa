#pragma once
#include <glm/glm.hpp>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

/**
 * @file WorldRivers.h
 * @brief The river network of an endless world, decided once for the whole world.
 *
 * A chunk can't find its rivers on its own: water arriving from a neighbour, or a basin it shares
 * with one, is outside what it sees (each chunk's River node made its own springs and drained off
 * its own edge, so rivers stopped at every border). Here rivers are traced on the world's height
 * field (a function of world position: the terrain's noise), so any chunk, in any order, on any
 * thread, gets the same rivers where it meets its neighbours:
 *
 *  - springs: one candidate per cell of a world grid, placed by a hash of the cell;
 *  - a river runs down the steepest way (D8 on a world lattice) until a pit;
 *  - a pit is flooded up to its spill point: a lake (deep and large enough) whose water runs on
 *    from the outlet, or a dip the river fills and crosses; a basin with no outlet in reach is a
 *    lake the river ends in. A river traced to its maximum length ends in the next lake;
 *  - rivers joining share their way down from there (D8): flow (the river length upstream, a
 *    catchment measure) sets width and depth; the water level never rises downstream.
 *
 * Gather() returns the rivers (as chains: a main stem runs on through a confluence, a tributary
 * ends at it) and lakes touching a rectangle. Everything is cached: traces per spring, lakes per pit.
 * Thread-safe.
 */
class WorldRivers
{
public:
	struct Settings
	{
		float step = 16.0f;            // Lattice spacing (m)
		float springSpacing = 700.0f;  // One candidate spring per cell this size
		float springChance = 0.75f;    // Share of the candidates that become springs
		float dryStart = 120.0f;       // A spring's first metres are a dry gully (no water yet)
		float minLength = 700.0f;      // Shorter rivers are dropped
		float maxLength = 6000.0f;     // Traced this far at most, then it ends in the next lake
		float extraAfterMax = 1500.0f; // ...found within this much more (else it ends where it is)
		float lakeRadius = 1200.0f;    // A basin is searched this far for its outlet
		float minLakeDepth = 1.5f;     // Shallower dips are filled and crossed
		float minLakeArea = 12000.0f;  // m2: smaller basins are crossed too
		float maxLakeDepth = 20.0f;    // A basin with no outlet in reach fills this deep
		float baseWidth = 6.0f;        // Half width (m) at full flow
		float baseDepth = 1.0f;        // Depth (m) at full flow
		float fullFlow = 5000.0f;      // Flow (m of river upstream) at base width and depth
		uint32_t seed = 1;
	};
	using HeightFn = std::function<float(float x, float z)>; // World height (thread-safe)

	struct Point { glm::vec2 pos; float water = 0, width = 0, depth = 0, flow = 0; int lake = -1; };
	struct River
	{
		std::vector<Point> points;     // World xz, ~4 m apart
		bool merged = false;           // Ends where it joins a bigger river
		int endLake = -1;              // Ends in this lake (index into the gathered lakes), -1: none
	};
	struct Lake
	{
		uint64_t key = 0;              // Its pit (stable id)
		float level = 0.0f;
		float area = 0.0f;             // m2
		std::vector<glm::ivec2> cells; // Lattice nodes under its water
		std::vector<float> shore;      // Per cell: metres to the shore
		glm::vec2 boundsMin{ 0 }, boundsMax{ 0 };
	};

	void Configure(HeightFn height, const Settings& settings);
	void Reset();
	bool Configured() const { return (bool)m_Height; }
	const Settings& GetSettings() const { return m_Settings; }
	float Height(float x, float z) const { return m_Height(x, z); }

	// What the last Gather saw (diagnostics)
	struct Stats { int candidates = 0, springs = 0, traces = 0, runs = 0, endInLake = 0; float longest = 0.0f, meanLength = 0.0f; int endLoop = 0, endLake = 0, endMax = 0, endDip = 0; };
	Stats LastStats() { std::lock_guard<std::mutex> lock(m_Mutex); return m_LastStats; }

	// The rivers and lakes touching [rmin, rmax] (world xz)
	void Gather(glm::vec2 rmin, glm::vec2 rmax, std::vector<River>& rivers, std::vector<Lake>& lakes);

private:
	using Key = int64_t;
	static Key K(int i, int j) { return ((Key)i << 32) ^ (Key)(uint32_t)j; }
	static int KI(Key k) { return (int)(k >> 32); }
	static int KJ(Key k) { return (int)(int32_t)(uint32_t)(k & 0xFFFFFFFF); }

	struct LakeInfo
	{
		bool isLake = false;           // Else a dip the river fills and crosses
		bool hasOutlet = false;
		float level = 0.0f;
		Key outlet = 0;
		std::vector<Key> cells;        // Under the water level
		std::vector<float> shore;      // Metres to the shore, per cell
		float area = 0.0f;
	};
	struct Step { Key node; float ground; };          // ground: the height water stands on (dips filled)
	struct Run
	{
		std::vector<Step> steps;
		Key endLake = 0;               // The pit of the lake it ends in (0: none)
		bool endsInLake = false;
	};
	struct Trace { std::vector<Run> runs; float length = 0.0f; int end = 0; }; // end: 1 loop, 2 lake without outlet, 3 past max length, 4 dip without outlet

	float H(Key k) const { return m_Height((float)KI(k) * m_Settings.step, (float)KJ(k) * m_Settings.step); }
	std::shared_ptr<const Trace> GetTrace(int ci, int cj);
	std::shared_ptr<const LakeInfo> GetLake(Key pit, bool forced);
	std::shared_ptr<Trace> TraceSpring(Key start);
	std::shared_ptr<LakeInfo> ResolveLake(Key pit, bool forced) const;

	HeightFn m_Height;
	Settings m_Settings;
	std::mutex m_Mutex;
	std::unordered_map<Key, std::shared_ptr<const Trace>> m_Traces; // By spring cell
	std::unordered_map<Key, std::shared_ptr<const LakeInfo>> m_Lakes; // By pit (forced lakes: separate)
	std::unordered_map<Key, std::shared_ptr<const LakeInfo>> m_ForcedLakes;
	std::unordered_map<Key, std::pair<float, int>> m_RawLength; // Every traced spring's length, kept or not (diagnostics)
	Stats m_LastStats;
};
