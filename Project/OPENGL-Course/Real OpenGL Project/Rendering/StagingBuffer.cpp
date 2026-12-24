#include "Rendering/StagingBuffer.h"
#include "Core/GpuDispatch.h"

#include <chrono>
#include <iterator>

namespace
{
	const size_t kAlignment = 256;
	const size_t kSharedBytes = 96ull << 20;	// (48 to 192 MB load San Miguel equally fast)

	std::mutex g_SharedMutex;
	std::weak_ptr<StagingBuffer> g_Shared;
}

std::shared_ptr<StagingBuffer> StagingBuffer::Acquire()
{
	std::lock_guard<std::mutex> lock(g_SharedMutex);
	std::shared_ptr<StagingBuffer> shared = g_Shared.lock();
	if (!shared) g_Shared = shared = std::make_shared<StagingBuffer>(kSharedBytes);
	return shared;
}

std::shared_ptr<StagingBuffer> StagingBuffer::Current()
{
	std::lock_guard<std::mutex> lock(g_SharedMutex);
	return g_Shared.lock();
}

StagingBuffer::StagingBuffer(size_t bytes)
{
	if (!GLEW_VERSION_4_5) return;	// Every Reserve is empty then
	const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
	glCreateBuffers(1, &buffer);
	glNamedBufferStorage(buffer, (GLsizeiptr)bytes, nullptr, flags | GL_CLIENT_STORAGE_BIT);
	memory = (unsigned char*)glMapNamedBufferRange(buffer, 0, (GLsizeiptr)bytes, flags);
	if (!memory) return;
	capacity = bytes;
	gaps[0] = bytes;
}

StagingBuffer::~StagingBuffer()
{
	if (!buffer) return;
	// (a loader thread may be the last one to let go of it)
	GpuDispatch::Run([this] {
		if (!released.empty()) glFinish();	// Copies still running (see Recycle)
		if (memory) glUnmapNamedBuffer(buffer);
		glDeleteBuffers(1, &buffer);
	});
}

StagingBuffer::Block StagingBuffer::Reserve(size_t bytes)
{
	const size_t size = (bytes + kAlignment - 1) / kAlignment * kAlignment;
	if (size == 0 || size > capacity) return {};

	const auto giveUp = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	std::unique_lock<std::mutex> lock(mutex);
	while (true)
	{
		for (auto it = gaps.begin(); it != gaps.end(); ++it)
		{
			if (it->second < size) continue;
			const size_t offset = it->first, rest = it->second - size;
			gaps.erase(it);
			if (rest > 0) gaps[offset + size] = rest;
			return { memory + offset, offset, size };
		}
		// (whatever happens to the GL thread, a loader thread must not wait here forever)
		if (freed.wait_until(lock, giveUp) == std::cv_status::timeout) return {};
	}
}

void StagingBuffer::Release(const Block& block)
{
	if (block) released.push_back(block);
}

void StagingBuffer::Recycle()
{
	if (released.empty()) return;

	// Not a fence, which would not stop this thread: AMD's driver copies many megabytes from buffer
	// to buffer beside its other work, and a fence after such a copy may be signaled before the copy
	// is made. The room was written again too early and a mesh got a part of the next one
	glFinish();

	{
		std::lock_guard<std::mutex> lock(mutex);
		for (const Block& block : released)
		{
			// Joined with the free ranges around it
			auto next = gaps.upper_bound(block.offset);
			size_t offset = block.offset, size = block.size;
			if (next != gaps.end() && offset + size == next->first) { size += next->second; next = gaps.erase(next); }
			if (next != gaps.begin())
			{
				auto previous = std::prev(next);
				if (previous->first + previous->second == offset) { previous->second += size; continue; }
			}
			gaps[offset] = size;
		}
	}
	released.clear();
	freed.notify_all();
}
