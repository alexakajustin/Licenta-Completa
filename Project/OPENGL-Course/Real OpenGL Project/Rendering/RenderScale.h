#pragma once

#include <GL/glew.h>
#include <functional>

#include "Rendering/Shader.h"

struct GraphicsSettings;

// The scene may be drawn smaller than it is shown (GraphicsSettings::renderScale) and scaled up at
// the end, after the tone mapping: a sharp cubic filter without halos, then sharpening
// (upscale.frag). With a target frame rate the scale follows the graphics card's own frame time
// between minRenderScale and renderScale, in steps, so the targets are not made again all the time.
// The icons are drawn into the full-size picture.
class RenderScale
{
public:
	void Init();
	void Shutdown();

	// Around the GPU work of the scene; End() ends with the picture shown
	void BeginFrame();
	void EndFrame();

	// Share of the shown size the scene is drawn at this frame
	float Update(const GraphicsSettings& settings, float deltaTime);

	// The picture to show, at displayWidth x displayHeight: scaled up into its own target when the
	// scene was drawn smaller, otherwise the scene's texture itself
	GLuint Present(GLuint sceneTexture, int sceneWidth, int sceneHeight,
		int displayWidth, int displayHeight, float sharpness, const std::function<void()>& renderQuad);
	GLuint GetFBO() const { return fbo; } // The picture Present() gave, with an empty depth buffer of its own: for the icons

	float GetGpuMs() const { return gpuMs; }

	// The scale after one that took gpuMs, for a frame of budgetMs: down when it does not fit, up
	// when the bigger one would still leave room. Steps of a tenth
	static float NextScale(float scale, float gpuMs, float budgetMs, float lowest, float highest);

private:
	Shader shader;
	GLuint fbo = 0, texture = 0, depth = 0;
	int width = 0, height = 0;             // Of the texture
	int depthWidth = 0, depthHeight = 0;
	GLuint queries[4][2] = {};
	bool pending[4] = {};
	int frame = 0;
	float gpuMs = 0.0f;       // Smoothed
	float scale = 1.0f;
	float sinceChange = 0.0f; // Seconds
	bool measured = false;
};
