#include "Rendering/RenderScale.h"
#include "GraphicsSettings.h"

#include <algorithm>
#include <cmath>

void RenderScale::Init()
{
	shader.CreateFromFiles("Assets/Shaders/fog_apply.vert", "Assets/Shaders/upscale.frag");
	glGenQueries(8, &queries[0][0]);
}

void RenderScale::Shutdown()
{
	if (fbo) glDeleteFramebuffers(1, &fbo);
	if (texture) glDeleteTextures(1, &texture);
	if (depth) glDeleteRenderbuffers(1, &depth);
	if (queries[0][0]) glDeleteQueries(8, &queries[0][0]);
	fbo = texture = depth = queries[0][0] = 0;
}

void RenderScale::BeginFrame()
{
	if (!queries[0][0]) return;
	frame = (frame + 1) % 4;
	// The oldest frame's times: ready by now, and if not they are left out rather than waited for
	if (pending[frame]) {
		GLint ready = 0;
		glGetQueryObjectiv(queries[frame][1], GL_QUERY_RESULT_AVAILABLE, &ready);
		if (ready) {
			GLuint64 from = 0, to = 0;
			glGetQueryObjectui64v(queries[frame][0], GL_QUERY_RESULT, &from);
			glGetQueryObjectui64v(queries[frame][1], GL_QUERY_RESULT, &to);
			const float ms = (float)((double)(to - from) * 1e-6);
			gpuMs = measured ? gpuMs + (ms - gpuMs) * 0.08f : ms;
			measured = true;
		}
	}
	glQueryCounter(queries[frame][0], GL_TIMESTAMP);
	pending[frame] = false;
}

void RenderScale::EndFrame()
{
	if (!queries[0][0]) return;
	glQueryCounter(queries[frame][1], GL_TIMESTAMP);
	pending[frame] = true;
}

float RenderScale::NextScale(float scale, float gpuMs, float budgetMs, float lowest, float highest)
{
	const float step = 0.1f;
	if (gpuMs > budgetMs * 1.03f) return std::clamp(scale - step, lowest, highest);
	// About three quarters of a frame's work grows with the pixels
	const float bigger = std::min(scale + step, highest);
	const float pixels = (bigger * bigger) / (scale * scale);
	if (gpuMs * (0.25f + 0.75f * pixels) < budgetMs * 0.9f) return std::clamp(bigger, lowest, highest);
	return std::clamp(scale, lowest, highest);
}

float RenderScale::Update(const GraphicsSettings& settings, float deltaTime)
{
	const float highest = std::clamp(settings.renderScale, 0.4f, 1.0f);
	const float lowest = std::min(std::clamp(settings.minRenderScale, 0.4f, 1.0f), highest);
	if (!settings.dynamicResolution || settings.targetFps <= 0) {
		scale = highest;
		return scale;
	}
	sinceChange += deltaTime;
	scale = std::clamp(scale, lowest, highest);
	if (sinceChange < 1.0f || !measured) return scale;	// The smoothed time has caught up with the last change
	const float next = NextScale(scale, gpuMs, 1000.0f / (float)settings.targetFps, lowest, highest);
	if (std::fabs(next - scale) > 0.001f) {
		scale = next;
		sinceChange = 0.0f;
		measured = false;
	}
	return scale;
}

GLuint RenderScale::Present(GLuint sceneTexture, int sceneWidth, int sceneHeight,
	int displayWidth, int displayHeight, float sharpness, const std::function<void()>& renderQuad)
{
	if (!fbo) glGenFramebuffers(1, &fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	if (depthWidth != displayWidth || depthHeight != displayHeight) {
		if (!depth) glGenRenderbuffers(1, &depth);
		glBindRenderbuffer(GL_RENDERBUFFER, depth);
		glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, displayWidth, displayHeight);
		glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
		depthWidth = displayWidth;
		depthHeight = displayHeight;
	}
	const bool scaled = (sceneWidth != displayWidth || sceneHeight != displayHeight) && shader.GetShaderID();
	if (!scaled) {
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sceneTexture, 0);
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		return sceneTexture;
	}

	if (!texture || width != displayWidth || height != displayHeight) {
		if (!texture) glGenTextures(1, &texture);
		glBindTexture(GL_TEXTURE_2D, texture);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, displayWidth, displayHeight, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		width = displayWidth;
		height = displayHeight;
	}
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	glViewport(0, 0, width, height);
	const GLboolean depthTest = glIsEnabled(GL_DEPTH_TEST), blend = glIsEnabled(GL_BLEND);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_BLEND);
	shader.UseShader();
	const GLuint id = shader.GetShaderID();
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, sceneTexture);
	glUniform1i(glGetUniformLocation(id, "scene"), 0);
	glUniform2f(glGetUniformLocation(id, "sceneSize"), (float)sceneWidth, (float)sceneHeight);
	glUniform1f(glGetUniformLocation(id, "sharpness"), sharpness);
	renderQuad();
	if (depthTest) glEnable(GL_DEPTH_TEST);
	if (blend) glEnable(GL_BLEND);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	return texture;
}
