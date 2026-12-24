#pragma once

#include <cstring>

#include "Rendering/Mesh.h"
#include "Rendering/MeshData.h"
#include "Rendering/StagingBuffer.h"

/**
 * @brief The upload of a mesh in two halves: a loader thread copies it into the staging buffer,
 * the GL thread has the GPU take it from there.
 */
class MeshUpload
{
public:
	// Any thread. Returns the bytes still waiting in 'data' (no room in the buffer)
	size_t Stage(const MeshData& data, StagingBuffer& buffer)
	{
		const size_t vertexBytes = data.vertices.size() * sizeof(GLfloat), indexBytes = data.indices.size() * sizeof(unsigned int);
		if (vertexBytes == 0 || indexBytes == 0) return 0;
		block = buffer.Reserve(vertexBytes + indexBytes);
		if (!block) return vertexBytes + indexBytes;
		staging = &buffer;
		std::memcpy(block.memory, data.vertices.data(), vertexBytes);
		std::memcpy(block.memory + vertexBytes, data.indices.data(), indexBytes);
		return 0;
	}

	// GL thread, the same data. nullptr if there is nothing in it
	Mesh* Finish(const MeshData& data, const glm::vec3& min, const glm::vec3& max)
	{
		if (!staging) return data.ToMesh(min, max);
		Mesh* mesh = new Mesh();
		mesh->CreateMeshFromBuffer(staging->GetBuffer(), block.offset, block.offset + data.vertices.size() * sizeof(GLfloat),
			(unsigned int)data.vertices.size(), (unsigned int)data.indices.size());
		mesh->SetBounds(min, max);
		staging->Release(block);
		staging = nullptr;
		return mesh;
	}

private:
	StagingBuffer* staging = nullptr;	// Has the data, in 'block'
	StagingBuffer::Block block;
};
