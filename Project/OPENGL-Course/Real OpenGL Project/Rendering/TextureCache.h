#pragma once

#include <cstdint>
#include <memory>
#include <string>

class Texture;
class StagingBuffer;

/**
 * @brief The textures of the scenes' and models' files, each in memory once.
 *
 * Objects do not own their textures, so a scene opened again used to load all of them again next
 * to the old ones. They are kept here instead and shared: opening a scene again takes them as
 * they are, unless their file has changed since. Nobody deletes a texture it got from here.
 */
namespace TextureCache
{
	struct Loading;	// A texture on its way, shared by all who asked for it meanwhile
	enum class Kind { Colour, Grayscale };	// Grayscale: displacement and height maps, one channel

	// One texture to load, in two halves
	struct Request
	{
		std::string path;
		Kind kind = Kind::Colour;

		// Any thread: finds it in the cache or decodes its file (into the staging buffer, if there is
		// one). Returns the bytes it holds besides
		size_t Load(StagingBuffer* staging = nullptr);
		// Thread that owns GL: uploads it. nullptr if the file cannot be read
		Texture* Finish();

	private:
		Texture* texture = nullptr;
		std::shared_ptr<Loading> loading;	// Empty: it was in the cache
	};

	// Both halves at once
	Texture* Get(const std::string& path, Kind kind = Kind::Colour);
}
