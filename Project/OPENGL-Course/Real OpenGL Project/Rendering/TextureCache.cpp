#include "Rendering/TextureCache.h"
#include "Rendering/Texture.h"

#include <filesystem>
#include <map>
#include <mutex>

namespace
{
	struct Entry
	{
		Texture* texture = nullptr;
		int64_t writeTime = 0;
		uint64_t fileSize = 0;
	};

	// Never destroyed on purpose: deleting textures at static destruction would call OpenGL after
	// the context is gone
	std::map<std::pair<std::string, TextureCache::Kind>, Entry>& Entries()
	{
		static auto* entries = new std::map<std::pair<std::string, TextureCache::Kind>, Entry>();
		return *entries;
	}
	std::map<std::pair<std::string, TextureCache::Kind>, std::shared_ptr<TextureCache::Loading>> g_Loading;
	std::mutex g_Mutex;	// Of both
}

struct TextureCache::Loading
{
	int64_t writeTime = 0;	// Of the file being read
	uint64_t fileSize = 0;

	std::mutex mutex;
	Texture* texture = nullptr;
	bool loaded = false, finished = false;
};

size_t TextureCache::Request::Load(StagingBuffer* staging)
{
	int64_t writeTime = 0;
	uint64_t fileSize = 0;
	std::error_code error;
	const std::filesystem::directory_entry file(path, error);
	if (!error) fileSize = file.file_size(error);
	if (!error) writeTime = file.last_write_time(error).time_since_epoch().count();

	{
		std::lock_guard<std::mutex> lock(g_Mutex);
		auto it = Entries().find({ path, kind });
		if (it != Entries().end() && !error && it->second.writeTime == writeTime && it->second.fileSize == fileSize) {
			texture = it->second.texture;
			return 0;
		}
		std::shared_ptr<Loading>& current = g_Loading[{ path, kind }];
		if (!current || current->writeTime != writeTime || current->fileSize != fileSize) {
			current = std::make_shared<Loading>();
			current->writeTime = writeTime;
			current->fileSize = fileSize;
		}
		loading = current;
	}

	// Whoever comes first decodes it, the others wait for that
	std::lock_guard<std::mutex> lock(loading->mutex);
	if (loading->loaded) return 0;
	loading->loaded = true;
	Texture* decoded = new Texture(path.c_str());
	if (!(kind == Kind::Grayscale ? decoded->LoadTextureGrayscaleCPU() : decoded->LoadTextureCPU())) { delete decoded; return 0; }
	if (staging && kind == Kind::Colour) decoded->Stage(*staging);
	loading->texture = decoded;
	return decoded->GetCPUBytes();
}

Texture* TextureCache::Request::Finish()
{
	if (!loading) return texture;
	std::lock_guard<std::mutex> loadingLock(loading->mutex);
	if (!loading->finished)
	{
		loading->finished = true;
		Texture*& result = loading->texture;
		if (result && !(kind == Kind::Grayscale ? result->LoadTextureGrayscaleGPU() : result->LoadTextureGPU())) { delete result; result = nullptr; }

		std::lock_guard<std::mutex> lock(g_Mutex);
		// A changed file replaces the entry; the old texture stays alive, something may still draw it
		if (result) Entries()[{ path, kind }] = { result, loading->writeTime, loading->fileSize };
		auto it = g_Loading.find({ path, kind });
		if (it != g_Loading.end() && it->second == loading) g_Loading.erase(it);
	}
	return texture = loading->texture;
}

Texture* TextureCache::Get(const std::string& path, Kind kind)
{
	Request request;
	request.path = path;
	request.kind = kind;
	request.Load();
	return request.Finish();
}
