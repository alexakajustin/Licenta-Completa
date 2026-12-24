#include "Rendering/WaterMirrorLevel.h"

#include <algorithm>
#include <cmath>

void WaterVotes::Shutdown()
{
	for (int k = 0; k < RING; k++) {
		if (fences[k]) glDeleteSync(fences[k]);
		if (reads[k]) { glUnmapNamedBuffer(reads[k]); glDeleteBuffers(1, &reads[k]); }
		fences[k] = nullptr; reads[k] = 0; mapped[k] = nullptr;
	}
	if (votes) glDeleteBuffers(1, &votes);
	votes = 0;
	any = false;
}

bool WaterVotes::Begin()
{
	const GLsizeiptr size = BUCKETS * 2 * sizeof(uint32_t);
	if (!votes) {
		glCreateBuffers(1, &votes);
		glNamedBufferStorage(votes, size, nullptr, 0);
		const GLbitfield flags = GL_MAP_READ_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
		for (int k = 0; k < RING; k++) {
			glCreateBuffers(1, &reads[k]);
			glNamedBufferStorage(reads[k], size, nullptr, flags);
			mapped[k] = (const uint32_t*)glMapNamedBufferRange(reads[k], 0, size, flags);
		}
	}
	Latest();
	if (fences[next] || !mapped[next]) return false;
	const uint32_t zero = 0;
	glClearNamedBufferData(votes, GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, &zero);
	glBindBufferBase(GL_SHADER_STORAGE_BUFFER, BINDING, votes);
	return true;
}

void WaterVotes::End()
{
	glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
	glCopyNamedBufferSubData(votes, reads[next], 0, 0, BUCKETS * 2 * sizeof(uint32_t));
	glMemoryBarrier(GL_CLIENT_MAPPED_BUFFER_BARRIER_BIT);
	fences[next] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
	glBindBufferBase(GL_SHADER_STORAGE_BUFFER, BINDING, 0);
	next = (next + 1) % RING;
}

const uint32_t* WaterVotes::Latest()
{
	for (int k = 0; k < RING; k++) {                // Oldest first
		const int r = (next + k) % RING;
		if (!fences[r]) continue;
		const GLenum state = glClientWaitSync(fences[r], 0, 0);
		if (state != GL_ALREADY_SIGNALED && state != GL_CONDITION_SATISFIED) break;
		glDeleteSync(fences[r]);
		fences[r] = nullptr;
		latest.assign(mapped[r], mapped[r] + BUCKETS * 2);
		any = true;
	}
	return any ? latest.data() : nullptr;
}

bool WaterMirrorLevel::Update(const uint32_t* votes, float eyeHeight, float deltaTime, bool busy, bool atOnce)
{
	if (!votes) return false;
	const int B = WaterVotes::BUCKETS, NEAR = 2;     // One water: 5 buckets, 1.25 m (its waves, a pool's slight fall)
	const int eye = (int)std::floor(eyeHeight / WaterVotes::BUCKET);
	auto wrap = [&](int k) { return ((k % B) + B) % B; };
	auto weight = [&](int k) { return (double)votes[wrap(k)]; };
	auto around = [&](int k) { double s = 0.0; for (int j = -NEAR; j <= NEAR; j++) s += weight(k + j); return s; };
	auto mean = [&](int k) {                         // The height of the water around bucket k
		double s = 0.0, h = 0.0;
		for (int j = -NEAR; j <= NEAR; j++) {
			const double w = weight(k + j);
			s += w;
			h += w * (k + j) + (double)votes[B + wrap(k + j)] / WaterVotes::FRACTION;
		}
		return s > 0.0 ? (float)(h / s * WaterVotes::BUCKET) : 0.0f;
	};

	// The height most of the seen reflections are at: no water shows its surface to an eye below it
	int best = 0;
	double most = 0.0;
	for (int k = eye - B + 8; k <= eye; k++) {
		const double s = around(k);
		if (s > most) { most = s; best = k; }
	}
	if (most < 64.0) { challenged = 0.0f; return false; }    // A few pixels: nothing worth changing for
	const float height = mean(best);
	if (!valid) { Start(height); return true; }

	const int here = (int)std::floor(level / WaterVotes::BUCKET);
	const double mine = around(here);
	if (mine > 0.0) {                                // Along with its own water
		const float to = mean(here);
		level += (to - level) * (1.0f - std::exp(-std::max(deltaTime, 0.0f) * 6.0f));
	}
	if (std::abs(height - level) < 0.75f || most < 1.4 * mine) { challenged = 0.0f; return false; }
	challenged += std::max(deltaTime, 0.0f);
	if (!atOnce && (busy || challenged < 0.12f)) return false;
	Start(height);
	return true;
}
