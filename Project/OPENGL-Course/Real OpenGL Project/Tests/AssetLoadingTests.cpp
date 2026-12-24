#ifdef RUN_UNIT_TESTS
// Loading scenes and models: parallel files, uploads through the staging buffer, shared textures
#include "External Libs/doctest.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <stdexcept>
#include <thread>
#include <vector>

#include "Core/ParallelLoad.h"
#include "Rendering/MeshData.h"
#include "Rendering/MeshUpload.h"
#include "Rendering/Model.h"
#include "Rendering/StagingBuffer.h"
#include "Rendering/Texture.h"
#include "Rendering/TextureCache.h"

namespace {
	/// A folder of its own for the files of one test
	struct TempFolder {
		std::filesystem::path path;
		explicit TempFolder(const char* name) : path(std::filesystem::temp_directory_path() / (std::string("engine_loading_") + name))
		{
			std::filesystem::remove_all(path);
			std::filesystem::create_directories(path);
		}
		~TempFolder() { std::error_code error; std::filesystem::remove_all(path, error); }
		std::string File(const char* name) const { return (path / name).string(); }
	};

	/// A 32 bit picture (TGA). 'cutout': holes in the alpha, like leaves
	void WritePicture(const std::string& path, int size, unsigned char seed, bool cutout)
	{
		std::vector<unsigned char> bytes(18, 0);
		bytes[2] = 2;
		bytes[12] = (unsigned char)(size & 255); bytes[13] = (unsigned char)(size >> 8);
		bytes[14] = bytes[12]; bytes[15] = bytes[13];
		bytes[16] = 32; bytes[17] = 0x28;
		for (int y = 0; y < size; y++) for (int x = 0; x < size; x++) {
			bytes.push_back((unsigned char)(x * 7 + seed));
			bytes.push_back((unsigned char)(y * 5 + seed));
			bytes.push_back((unsigned char)(x * y + seed));
			bytes.push_back(cutout && (x / 3 + y / 3) % 2 ? 0 : 255);
		}
		std::ofstream(path, std::ios::binary).write((const char*)bytes.data(), (std::streamsize)bytes.size());
	}

	/// Every level of a texture, as the GPU has it
	std::vector<unsigned char> ReadBack(GLuint texture)
	{
		std::vector<unsigned char> all;
		int levels = 0;
		glGetTextureParameteriv(texture, GL_TEXTURE_IMMUTABLE_LEVELS, &levels);
		for (int level = 0; level < levels; level++) {
			int w = 0, h = 0;
			glGetTextureLevelParameteriv(texture, level, GL_TEXTURE_WIDTH, &w);
			glGetTextureLevelParameteriv(texture, level, GL_TEXTURE_HEIGHT, &h);
			const size_t start = all.size();
			all.resize(start + (size_t)w * h * 4);
			glGetTextureImage(texture, level, GL_RGBA, GL_UNSIGNED_BYTE, (GLsizei)(all.size() - start), all.data() + start);
		}
		return all;
	}

	MeshData Triangles(int count)
	{
		MeshData data;
		for (int i = 0; i < count * 3; i++) data.AddVertex((float)i, i * 0.5f, -(float)i, 0, 0, 0, 1, 0, 1, 0, 0, 0, 0, 1);
		for (int i = 0; i < count; i++) data.AddTriangle(i * 3, i * 3 + 1, i * 3 + 2);
		return data;
	}
}

TEST_CASE("Parallel loading: every asset is loaded once and finished once, on the calling thread")
{
	const size_t COUNT = 500;
	std::vector<std::atomic<int>> loads(COUNT);
	std::vector<int> finishes(COUNT, 0);
	const std::thread::id caller = std::this_thread::get_id();
	bool finishedElsewhere = false, finishedBeforeLoad = false;
	size_t last = 0;

	ParallelLoad::Work work;
	work.load = [&](size_t i) { loads[i]++; return size_t(1000); };
	work.finish = [&](size_t i) {
		finishedElsewhere |= std::this_thread::get_id() != caller;
		finishedBeforeLoad |= loads[i] == 0;
		finishes[i]++;
	};
	work.meanwhile = [&](size_t done) { CHECK(done >= last); last = done; };
	work.maxWaitingBytes = 3000;	// Three at a time: workers must pause and go on
	ParallelLoad::Run(COUNT, work);

	CHECK(last == COUNT);
	CHECK_FALSE(finishedElsewhere);
	CHECK_FALSE(finishedBeforeLoad);
	for (size_t i = 0; i < COUNT; i++) { REQUIRE(loads[i] == 1); REQUIRE(finishes[i] == 1); }
	ParallelLoad::Run(0, work);	// Nothing to do
}

TEST_CASE("Parallel loading: a file that fails does not stop the others")
{
	int finished = 0;
	ParallelLoad::Work work;
	work.load = [](size_t i) -> size_t { if (i % 7 == 3) throw std::runtime_error("damaged"); return 0; };
	work.finish = [&](size_t) { finished++; };
	ParallelLoad::Run(50, work);
	CHECK(finished == 50);

	// An error of the caller's own half reaches the caller, and the workers still work after it
	work.finish = [](size_t i) { if (i == 5) throw std::runtime_error("no room"); };
	CHECK_THROWS_AS(ParallelLoad::Run(50, work), std::runtime_error);
	work.finish = [&](size_t) { finished++; };
	ParallelLoad::Run(50, work);
	CHECK(finished == 100);
}

TEST_CASE("Parallel loading: an asset may load others in turn")
{
	std::atomic<int> inner{ 0 };
	ParallelLoad::Work work;
	work.load = [&](size_t) -> size_t {
		ParallelLoad::Work nested;
		nested.load = [&](size_t) { inner++; return size_t(0); };
		ParallelLoad::Run(10, nested);
		return 0;
	};
	ParallelLoad::Run(40, work);	// More than there are threads: none may wait for another
	CHECK(inner == 400);
}

TEST_CASE("Mesh files: read back as written, damaged ones refused")
{
	TempFolder folder("mesh");
	const MeshData data = Triangles(20);
	const std::string path = folder.File("a.mesh");
	REQUIRE(data.SaveToBinary(path));
	MeshData read;
	REQUIRE(read.LoadFromBinary(path));
	CHECK(read.vertices == data.vertices);
	CHECK(read.indices == data.indices);

	std::filesystem::resize_file(path, std::filesystem::file_size(path) - 40);
	CHECK_FALSE(read.LoadFromBinary(path));
	CHECK(read.vertices.empty());

	const size_t huge = ~size_t(0) / 8;	// A length that cannot be true
	std::ofstream(path, std::ios::binary).write((const char*)&huge, sizeof(huge));
	CHECK_FALSE(read.LoadFromBinary(path));
	CHECK_FALSE(read.LoadFromBinary(folder.File("none.mesh")));
}

TEST_CASE("Staging buffer: room is given back and joined again")
{
	StagingBuffer staging(1 << 20);
	const StagingBuffer::Block all = staging.Reserve(1 << 20);
	REQUIRE(all);
	CHECK_FALSE(staging.Reserve((1 << 20) + 1));	// Never fits: refused at once
	CHECK_FALSE(staging.Reserve(0));
	staging.Release(all);
	staging.Recycle();

	for (int round = 0; round < 3; round++)
	{
		std::vector<StagingBuffer::Block> blocks;
		std::set<size_t> offsets;
		for (int i = 0; i < 4; i++) {
			blocks.push_back(staging.Reserve(1 << 18));
			REQUIRE(blocks.back());
			offsets.insert(blocks.back().offset);
		}
		CHECK(offsets.size() == 4);
		for (int i : { 2, 0, 3, 1 }) staging.Release(blocks[i]);
		staging.Recycle();
	}
	const StagingBuffer::Block again = staging.Reserve(1 << 20);	// One piece again
	CHECK(again);
	staging.Release(again);
}

TEST_CASE("Staging buffer: a mesh arrives on the GPU as it was")
{
	StagingBuffer staging(1 << 20);
	const MeshData data = Triangles(50);
	glm::vec3 min, max;
	data.GetBounds(min, max);

	MeshUpload upload;
	std::thread([&] { CHECK(upload.Stage(data, staging) == 0); }).join();
	Mesh* mesh = upload.Finish(data, min, max);
	REQUIRE(mesh != nullptr);
	std::vector<GLfloat> vertices(data.vertices.size());
	std::vector<unsigned int> indices(data.indices.size());
	glGetNamedBufferSubData(mesh->GetVBO(), 0, (GLsizeiptr)(vertices.size() * sizeof(GLfloat)), vertices.data());
	glGetNamedBufferSubData(mesh->GetIBO(), 0, (GLsizeiptr)(indices.size() * sizeof(unsigned int)), indices.data());
	CHECK(vertices == data.vertices);
	CHECK(indices == data.indices);
	CHECK(mesh->GetIndexCount() == (GLsizei)data.indices.size());
	glm::vec3 meshMin, meshMax;
	mesh->GetBounds(meshMin, meshMax);
	CHECK(meshMin == min);
	CHECK(meshMax == max);
	delete mesh;

	// No room: the usual way. Nothing in it: no mesh
	StagingBuffer tiny(256);
	MeshUpload direct, nothing;
	CHECK(direct.Stage(data, tiny) > 0);
	Mesh* other = direct.Finish(data, min, max);
	REQUIRE(other != nullptr);
	CHECK(other->GetIndexCount() == (GLsizei)data.indices.size());
	delete other;
	CHECK(nothing.Stage(MeshData(), staging) == 0);
	CHECK(nothing.Finish(MeshData(), min, max) == nullptr);
}

TEST_CASE("Staging buffer: meshes through little room, none gets another one's data")
{
	struct Kind { size_t count, vertices, room; };
	// Many small ones; and big ones that each need the room of the one before
	for (const Kind kind : { Kind{ 200, 30000, 16 << 20 }, Kind{ 5, 1000000, 64 << 20 } })
	{
		CAPTURE(kind.count);
		StagingBuffer staging(kind.room);
		std::vector<Mesh*> meshes(kind.count, nullptr);
		std::vector<MeshData> data(kind.count);
		std::vector<MeshUpload> uploads(kind.count);
		auto verticesOf = [&](size_t i) { return kind.vertices - (i * 7919) % (kind.vertices / 5); };
		ParallelLoad::Work work;
		work.load = [&](size_t i) -> size_t {
			data[i].vertices.assign(verticesOf(i) * 14, (float)(i + 1));
			data[i].indices.assign(30, (unsigned int)i);
			return uploads[i].Stage(data[i], staging);
		};
		work.finish = [&](size_t i) {
			meshes[i] = uploads[i].Finish(data[i], glm::vec3(0), glm::vec3(1));
			data[i] = MeshData();
		};
		work.meanwhile = [&](size_t) { staging.Recycle(); };
		ParallelLoad::Run(kind.count, work);

		int wrong = 0;
		std::vector<GLfloat> vertices;
		for (size_t i = 0; i < kind.count; i++)
		{
			REQUIRE(meshes[i] != nullptr);
			vertices.assign(verticesOf(i) * 14, 0.0f);
			glGetNamedBufferSubData(meshes[i]->GetVBO(), 0, (GLsizeiptr)(vertices.size() * sizeof(GLfloat)), vertices.data());
			wrong += std::any_of(vertices.begin(), vertices.end(), [&](float v) { return v != (float)(i + 1); });
			delete meshes[i];
		}
		CHECK(wrong == 0);
	}
}

TEST_CASE("Staging buffer: room is not given back before the GPU has read it")
{
	// Every copy needs the whole buffer, and the next one is written the moment it is free. (With
	// fences AMD's driver failed here now and then: see StagingBuffer::Recycle)
	const size_t BYTES = 64 << 20;
	const int COPIES = 24;
	StagingBuffer staging(BYTES);
	std::vector<GLuint> copies(COPIES);
	glCreateBuffers(COPIES, copies.data());
	for (int i = 0; i < COPIES; i++)
	{
		glNamedBufferStorage(copies[i], (GLsizeiptr)BYTES, nullptr, 0);
		StagingBuffer::Block block;
		std::atomic<bool> written{ false };
		std::thread writer([&] {
			block = staging.Reserve(BYTES);
			if (block) std::memset(block.memory, i + 1, BYTES);
			written = true;
		});
		while (!written) staging.Recycle();
		writer.join();
		REQUIRE(block);
		glCopyNamedBufferSubData(staging.GetBuffer(), copies[i], (GLintptr)block.offset, 0, (GLsizeiptr)BYTES);
		staging.Release(block);
	}
	int wrong = 0;
	std::vector<unsigned char> bytes(BYTES);
	for (int i = 0; i < COPIES; i++)
	{
		glGetNamedBufferSubData(copies[i], 0, (GLsizeiptr)BYTES, bytes.data());
		wrong += std::any_of(bytes.begin(), bytes.end(), [&](unsigned char v) { return v != (unsigned char)(i + 1); });
	}
	glDeleteBuffers(COPIES, copies.data());
	CHECK(wrong == 0);
}

TEST_CASE("Textures: the same picture with and without the staging buffer, all levels")
{
	TempFolder folder("texture");
	for (bool cutout : { false, true })
	{
		CAPTURE(cutout);
		const std::string path = folder.File(cutout ? "leaf.tga" : "wall.tga");
		WritePicture(path, 100, 3, cutout);

		Texture direct(path.c_str());
		REQUIRE(direct.LoadTexture());
		StagingBuffer staging(1 << 20);
		Texture staged(path.c_str());
		std::thread([&] { CHECK(staged.LoadTextureCPU()); staged.Stage(staging); }).join();
		CHECK(staged.GetCPUBytes() == 0);
		REQUIRE(staged.LoadTextureGPU());

		const std::vector<unsigned char> a = ReadBack(direct.GetTextureID()), b = ReadBack(staged.GetTextureID());
		CHECK(a.size() > 100 * 100 * 4);
		CHECK(a == b);
	}
}

TEST_CASE("Texture cache: one texture per file, a new one when the file changed")
{
	TempFolder folder("cache");
	const std::string path = folder.File("a.tga");
	WritePicture(path, 32, 1, false);
	Texture* first = TextureCache::Get(path);
	REQUIRE(first != nullptr);
	CHECK(TextureCache::Get(path) == first);
	CHECK(TextureCache::Get(path, TextureCache::Kind::Grayscale) != first);

	WritePicture(path, 48, 9, false);
	Texture* changed = TextureCache::Get(path);
	REQUIRE(changed != nullptr);
	CHECK(changed != first);
	CHECK(first->GetTextureID() != 0);	// Whoever has the old one keeps it
	CHECK(TextureCache::Get(folder.File("none.tga")) == nullptr);

	// Many at once want the same new file: read once, the same texture for all
	const std::string shared = folder.File("b.tga");
	WritePicture(shared, 64, 5, true);
	std::vector<TextureCache::Request> requests(24);
	std::vector<Texture*> results(requests.size(), nullptr);
	for (TextureCache::Request& r : requests) r.path = shared;
	std::atomic<int> decoded{ 0 };
	ParallelLoad::Work work;
	work.load = [&](size_t i) { const size_t bytes = requests[i].Load(); if (bytes) decoded++; return bytes; };
	work.finish = [&](size_t i) { results[i] = requests[i].Finish(); };
	ParallelLoad::Run(requests.size(), work);
	CHECK(decoded == 1);
	REQUIRE(results[0] != nullptr);
	for (Texture* t : results) CHECK(t == results[0]);
}

TEST_CASE("Model files: the mesh count is known without loading")
{
	TempFolder folder("model");
	const std::string path = folder.File("two.obj");
	std::ofstream(path) << "o A\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\no B\nv 0 0 1\nv 1 0 1\nv 0 1 1\nf 4 5 6\n";
	CHECK(Model::PeekMeshCount(path) == 0);	// Not loaded yet: not known

	Model model, again;
	model.LoadModelCPU(path);
	model.LoadModelGPU();
	CHECK(model.GetMeshCount() == 2);
	CHECK(Model::PeekMeshCount(path) == 2);
	again.LoadModelCPU(path);	// From the binary cache
	again.LoadModelGPU();
	REQUIRE(again.GetMeshCount() == 2);
	REQUIRE(again.GetMeshDataList().size() == 2);
	CHECK(again.GetMeshDataList()[1].vertices == model.GetMeshDataList()[1].vertices);
	CHECK(again.GetMeshNames().size() == 2);

	std::ofstream(path + ".assbin", std::ios::binary) << "not a model";
	CHECK(Model::PeekMeshCount(path) == 0);
}
#endif
