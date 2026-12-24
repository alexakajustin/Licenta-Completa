#pragma once

#include <condition_variable>
#include <cstddef>
#include <map>
#include <memory>
#include <mutex>
#include <vector>
#include <GL/glew.h>

/**
 * @brief Memory shared with the GPU, for uploading many assets quickly.
 *
 * Handing data to OpenGL copies it on the thread that owns GL, one asset after the other. Here the
 * loader threads write into this buffer themselves, all at once, and the GL thread only asks the
 * GPU to copy from it into the texture or mesh. A block is used again once the GPU has read it.
 */
class StagingBuffer
{
public:
	struct Block
	{
		unsigned char* memory = nullptr;	// Write only (reading it back is very slow)
		size_t offset = 0;	// In the GL buffer
		size_t size = 0;
		explicit operator bool() const { return memory != nullptr; }
	};

	// The one that everything loading at the moment shares. It lives while somebody holds it.
	// GL thread: makes it if there is none
	static std::shared_ptr<StagingBuffer> Acquire();
	// Any thread: nullptr if there is none
	static std::shared_ptr<StagingBuffer> Current();

	// GL thread
	explicit StagingBuffer(size_t bytes);
	~StagingBuffer();
	StagingBuffer(const StagingBuffer&) = delete;
	StagingBuffer& operator=(const StagingBuffer&) = delete;
	GLuint GetBuffer() const { return buffer; }

	// Any thread: a block to write into, waiting while the buffer is full. Empty if there is none
	// to be had (bigger than the whole buffer...): upload the usual way then
	Block Reserve(size_t bytes);

	// GL thread, after the commands that read the block
	void Release(const Block& block);
	// GL thread, regularly: waits until the GPU has read the released blocks and makes room of them
	void Recycle();

private:
	GLuint buffer = 0;
	unsigned char* memory = nullptr;
	size_t capacity = 0;
	std::vector<Block> released;	// Since the last Recycle

	std::mutex mutex;
	std::condition_variable freed;
	std::map<size_t, size_t> gaps;	// Free ranges: offset, size
};
