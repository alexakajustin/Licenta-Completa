#pragma once

#include <GL/glew.h>
#include <cstdint>
#include <vector>

/**
 * @file WaterMirrorLevel.h
 * @brief Which water the planar mirror is made for.
 *
 * A mirror is exact at one height only, and a river comes down in steps: pool under pool, a lake
 * above them. The height used to be that of the water nearest the camera, with a slope fitted to it:
 * beside a lake's outlet it left the lake for the river below at one step, and a level pool got a
 * plane tilted by 8 %. Now the water that is seen decides: every 16th pixel of it votes for its
 * height, the more the more it mirrors (water_surface.glsl), and the mirror stays level.
 */

/// The votes of the visible water's pixels, read back a few frames later without waiting
class WaterVotes
{
public:
	static constexpr int BUCKETS = 1024;            // Of world height, around and around (256 m)
	static constexpr float BUCKET = 0.25f;          // Metres
	static constexpr float FRACTION = 64.0f;        // Steps of the height inside its bucket
	static constexpr GLuint BINDING = 12;           // water_surface.glsl

	void Shutdown();
	/// Around the water's draw calls in the main view. Begin() returns false when all reads are pending
	bool Begin();
	void End();
	/// The latest votes that arrived (BUCKETS weights, then BUCKETS sums of weight x fraction); null: none yet
	const uint32_t* Latest();
	void Forget() { any = false; }

private:
	static constexpr int RING = 3;
	GLuint votes = 0, reads[RING] = {};
	const uint32_t* mapped[RING] = {};
	GLsync fences[RING] = {};
	int next = 0;
	bool any = false;
	std::vector<uint32_t> latest;
};

/// The mirror's height over time: slides with the water it is on, and goes over to another only when
/// that is clearly more of what is seen, for a moment, and the last change is over
class WaterMirrorLevel
{
public:
	bool Valid() const { return valid; }
	float Get() const { return level; }
	void Reset() { valid = false; challenged = 0.0f; }
	void Start(float height) { level = height; valid = true; challenged = 0.0f; }

	/// 'votes' as WaterVotes::Latest(). Returns true when it went over to other water (the mirror
	/// made so far shows another height: fade from it). 'busy': not now, one change at a time;
	/// 'atOnce': the water has only just come into view, nobody saw it mirror anything else
	bool Update(const uint32_t* votes, float eyeHeight, float deltaTime, bool busy, bool atOnce = false);

private:
	float level = 0.0f, challenged = 0.0f;
	bool valid = false;
};
