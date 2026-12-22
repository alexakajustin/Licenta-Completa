#include "Rendering/SkyPass.h"
#include "Rendering/Atmosphere.h"

#include <glm/gtc/type_ptr.hpp>
#include <algorithm>
#include <cmath>

void SkyPass::Init()
{
	temporalShader.CreateFromFiles("Assets/Shaders/volumetric_sky.vert", "Assets/Shaders/sky_temporal.frag");
	compositeShader.CreateFromFiles("Assets/Shaders/volumetric_sky.vert", "Assets/Shaders/sky_composite.frag");
}

void SkyPass::Shutdown()
{
	if (marchFBO) glDeleteFramebuffers(1, &marchFBO);
	if (marchTexture) glDeleteTextures(1, &marchTexture);
	if (distanceTexture) glDeleteTextures(1, &distanceTexture);
	if (historyFBO[0]) glDeleteFramebuffers(2, historyFBO);
	if (history[0]) glDeleteTextures(2, history);
	marchFBO = marchTexture = distanceTexture = historyFBO[0] = historyFBO[1] = history[0] = history[1] = 0;
	marchWidth = marchHeight = fullWidth = fullHeight = 0;
	historyValid = false;
}

void SkyPass::Allocate(int width, int height, int marchedWidth, int marchedHeight)
{
	if (marchFBO && width == fullWidth && height == fullHeight && marchedWidth == marchWidth && marchedHeight == marchHeight) return;
	auto Target = [&](GLuint& fbo, GLuint& tex, int w, int h) {
		if (!fbo) { glGenFramebuffers(1, &fbo); glGenTextures(1, &tex); }
		glBindTexture(GL_TEXTURE_2D, tex);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_HALF_FLOAT, nullptr);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glBindFramebuffer(GL_FRAMEBUFFER, fbo);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
	};
	Target(marchFBO, marchTexture, marchedWidth, marchedHeight);
	// Beside the colour: how far the clouds are (sky_temporal.frag finds them again by it)
	if (!distanceTexture) glGenTextures(1, &distanceTexture);
	glBindTexture(GL_TEXTURE_2D, distanceTexture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_R16F, marchedWidth, marchedHeight, 0, GL_RED, GL_FLOAT, nullptr);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, distanceTexture, 0);
	const GLenum both[] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
	glDrawBuffers(2, both);
	Target(historyFBO[0], history[0], width, height);
	Target(historyFBO[1], history[1], width, height);
	glBindTexture(GL_TEXTURE_2D, 0);
	marchWidth = marchedWidth;
	marchHeight = marchedHeight;
	fullWidth = width;
	fullHeight = height;
	historyValid = false;
}

void SkyPass::Render(GLuint targetFBO, int width, int height, const glm::mat4& projection, const glm::mat4& view,
	const BindSky& bindSky, const Celestial& celestial, const glm::vec2& cloudDrift, const std::function<void()>& renderQuad, int resolutionDivisor)
{
	if (width <= 0 || height <= 0) return;
	const int divisor = std::max(resolutionDivisor, 1);
	Allocate(width, height, std::max(width / divisor, 1), std::max(height / divisor, 1));

	const glm::mat4 invProjection = glm::inverse(projection), invView = glm::inverse(view);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_BLEND);

	// This frame's march, through another point of its texels (Halton 2, 3): the image shifted by
	// -offset puts the scene point at centre + offset under each texel's centre
	auto halton = [](unsigned int i, unsigned int base) {
		float f = 1.0f, r = 0.0f;
		for (; i > 0; i /= base) { f /= (float)base; r += f * (float)(i % base); }
		return r;
	};
	const unsigned int phase = frame % 16 + 1;
	const glm::vec2 offset(halton(phase, 2) - 0.5f, halton(phase, 3) - 0.5f);
	glm::mat4 shift(1.0f);
	shift[3][0] = -offset.x * 2.0f / (float)marchWidth;
	shift[3][1] = -offset.y * 2.0f / (float)marchHeight;
	bindSky(glm::inverse(shift * projection), invView, (int)frame++);
	GLint sky = 0;
	glGetIntegerv(GL_CURRENT_PROGRAM, &sky);
	glUniform1f(glGetUniformLocation((GLuint)sky, "footprintScale"), 1.0f / (float)divisor); // What the gathered image resolves
	glBindFramebuffer(GL_FRAMEBUFFER, marchFBO);
	glViewport(0, 0, marchWidth, marchHeight);
	renderQuad();

	// Gathered with the previous ones, found again by view direction
	const int read = historyIndex;
	historyIndex = 1 - historyIndex;
	glBindFramebuffer(GL_FRAMEBUFFER, historyFBO[historyIndex]);
	glViewport(0, 0, width, height);
	temporalShader.UseShader();
	const GLuint tid = temporalShader.GetShaderID();
	glUniformMatrix4fv(glGetUniformLocation(tid, "invProjection"), 1, GL_FALSE, glm::value_ptr(invProjection));
	glUniformMatrix4fv(glGetUniformLocation(tid, "invView"), 1, GL_FALSE, glm::value_ptr(invView));
	glUniformMatrix4fv(glGetUniformLocation(tid, "prevViewProjRot"), 1, GL_FALSE, glm::value_ptr(prevViewProjRot));
	glUniform2f(glGetUniformLocation(tid, "sampleOffset"), offset.x, offset.y);
	// A cloud now at p stood at p - (drift since then); the camera, too, was elsewhere
	const glm::vec3 camera(invView[3]);
	const glm::vec2 drifted = cloudDrift - prevCloudDrift;
	const glm::vec3 cloudShift = historyValid ? camera - prevCamera - glm::vec3(drifted.x, 0.0f, drifted.y) : glm::vec3(0.0f);
	glUniform3fv(glGetUniformLocation(tid, "cloudShift"), 1, glm::value_ptr(cloudShift));
	prevCamera = camera;
	prevCloudDrift = cloudDrift;
	if (!historyValid) gathered = 0;
	glUniform1i(glGetUniformLocation(tid, "gathered"), gathered++);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, marchTexture);
	glUniform1i(glGetUniformLocation(tid, "currentSky"), 0);
	glActiveTexture(GL_TEXTURE1);
	glBindTexture(GL_TEXTURE_2D, history[read]);
	glUniform1i(glGetUniformLocation(tid, "historySky"), 1);
	glActiveTexture(GL_TEXTURE2);
	glBindTexture(GL_TEXTURE_2D, distanceTexture);
	glUniform1i(glGetUniformLocation(tid, "cloudDistance"), 2);
	renderQuad();
	prevViewProjRot = projection * glm::mat4(glm::mat3(view));
	historyValid = true;

	// Into the target, with the sun, the moon and the stars behind the clouds
	glBindFramebuffer(GL_FRAMEBUFFER, targetFBO);
	compositeShader.UseShader();
	const GLuint cid = compositeShader.GetShaderID();
	auto U = [&](const char* n) { return glGetUniformLocation(cid, n); };
	glUniformMatrix4fv(U("invProjection"), 1, GL_FALSE, glm::value_ptr(invProjection));
	glUniformMatrix4fv(U("invView"), 1, GL_FALSE, glm::value_ptr(invView));
	glUniform1i(U("celestial"), celestial.atmosphere ? 1 : 0);
	if (celestial.atmosphere) {
		celestial.atmosphere->Bind(cid);
		glUniform3fv(U("sunDir"), 1, glm::value_ptr(celestial.toSun));
		glUniform3fv(U("cameraWorldPos"), 1, glm::value_ptr(celestial.cameraPos));
		glUniform1f(U("starTime"), celestial.time);
		glUniform1f(U("sunSize"), std::max(celestial.sunSize, 0.1f));
		glUniform1f(U("sunGlow"), std::max(celestial.sunGlow, 0.0f));
		glUniform1f(U("nightAmount"), 1.0f - glm::smoothstep(-0.26f, -0.07f, celestial.toSun.y)); // Sun 4 to 15 degrees under
		glUniform1f(U("pixelAngle"), 2.0f / std::max(std::abs(projection[1][1]), 1e-3f) / (float)height);
	}
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, history[historyIndex]);
	glUniform1i(U("skyTexture"), 0);
	renderQuad();
	glEnable(GL_DEPTH_TEST);
}
