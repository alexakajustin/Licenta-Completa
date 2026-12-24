#pragma once
#include <GL/glew.h>

#include <string.h>
#include <vector>

#include "CommonValues.h"
#include "Rendering/StagingBuffer.h"

class Texture
{
public:
	Texture();
	Texture(const char* fileLoc);
	Texture(const Texture& other) = delete;
	Texture& operator=(const Texture& other) = delete;
	Texture(Texture&& other) noexcept;
	Texture& operator=(Texture&& other) noexcept;

	bool LoadTexture();
	bool LoadTextureA(); // texture with alpha
	bool LoadTextureGrayscale(); // single-channel for displacement/height maps (4x less memory)
	bool LoadTextureFromData(unsigned char* texData, int w, int h, int bitD);
	bool LoadFromMemory(const unsigned char* compressedData, int dataSize); // For embedded GLB textures
	
	// The two halves of LoadTexture: decoding (any thread) and the upload
	bool LoadTextureCPU();
	bool LoadTextureGPU();
	// The same for LoadTextureGrayscale
	bool LoadTextureGrayscaleCPU();
	bool LoadTextureGrayscaleGPU();
	// Between the two, any thread: moves the decoded pixels into the staging buffer, from which the
	// GPU copies them itself. Without room there they stay where they are
	void Stage(StagingBuffer& staging);
	// Decoded pixels waiting for the upload
	size_t GetCPUBytes() const { return rawData ? (size_t)width * height * bitDepth + cutoutMips.size() : 0; }
	void UseTexture();
	void UseNormalMap();
	void UseTextureOnUnit(GLenum unit);
	void ClearTexture();

	GLuint GetTextureID() const { return textureID; }
	void SetTextureID(GLuint id) { textureID = id; }
	const char* GetFileLocation() const { return fileLocation; }
	int GetWidth() const { return width; }
	int GetHeight() const { return height; }
	// True if the alpha channel actually cuts pixels out (alpha-tested foliage, fences...):
	// such surfaces are thin cards that must be drawn double-sided.
	bool HasCutoutAlpha() const { return hasCutoutAlpha; }

	~Texture();
private:
	void DetectCutoutAlpha(); // Scans rawData (RGBA8) and sets hasCutoutAlpha
	// Creates the texture. 'pixels' (level 0) and 'mips' (cutout textures: the levels after it) are
	// offsets if a staging buffer is bound
	bool Upload(const unsigned char* pixels, const unsigned char* mips);
	void FreeCPUData();

	GLuint textureID;
	int width, height, bitDepth;
	char* fileLocation;
	unsigned char* rawData = nullptr;
	std::vector<unsigned char> cutoutMips; // Levels 1, 2... of an alpha-tested texture, one after the other
	bool hasCutoutAlpha = false;
	StagingBuffer* staging = nullptr;	// Holds the pixels instead of rawData, in stagingBlock
	StagingBuffer::Block stagingBlock;
};

// Tells shader.frag whether the current draw is alpha-tested foliage (thin, translucent leaf
// cards). Draws set it right before and clear it right after, so the program never keeps a
// stale value for the next object.
inline void SetFoliageUniform(bool foliage)
{
	GLint program = 0;
	glGetIntegerv(GL_CURRENT_PROGRAM, &program);
	if (program == 0) return;
	GLint loc = glGetUniformLocation((GLuint)program, "isFoliage");
	if (loc != -1) glUniform1i(loc, foliage ? 1 : 0);
}
