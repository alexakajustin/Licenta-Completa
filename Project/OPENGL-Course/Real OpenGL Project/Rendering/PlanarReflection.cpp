#include "Rendering/PlanarReflection.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "Core/Frustum.h"
#include "Rendering/Renderer.h"
#include "Scene/SceneManager.h"

namespace {
	const float OVERSCAN = 1.08f;			// The mirror's view, wider than the camera's by this
	const int VISIBILITY_GRACE = 12;		// Frames the queries get before water in view counts as hidden
}

PlanarReflection::~PlanarReflection() { /* GL objects go with Shutdown(), while the context lives */ }

void PlanarReflection::Shutdown()
{
	if (loaded) taa.Shutdown();
	loaded = false;
	if (fbo) glDeleteFramebuffers(1, &fbo);
	if (distanceFbo) glDeleteFramebuffers(1, &distanceFbo);
	if (emptyVao) glDeleteVertexArrays(1, &emptyVao);
	if (colour) glDeleteTextures(1, &colour);
	if (depth) glDeleteTextures(1, &depth);
	fbo = colour = depth = distanceFbo = emptyVao = 0;
	targetWidth = targetHeight = 0;
	active = false;
}

bool PlanarReflection::Update(SceneManager& scene, const glm::vec3& cameraPos, const glm::mat4& projection, const glm::mat4& view, float deltaTime)
{
	active = false;
	plane = glm::vec4(0.0f, 1.0f, 0.0f, 1.0e9f);

	const Frustum frustum = Frustum::CreateFrustumFromMatrix(projection * view);
	const bool inView = scene.IsWaterInFrustum(frustum);
	framesSinceInView = inView && waterWasInView ? std::min(framesSinceInView + 1, 1 << 20) : 0;
	waterWasInView = inView;
	if (!inView) return false;
	// Behind a hill or the trees: in the view but not one pixel drawn over the last frames
	if (framesSinceInView > VISIBILITY_GRACE && scene.GetWaterHiddenFrames() > VISIBILITY_GRACE) return false;

	// The mirror lies on the water nearest the camera, the lake's or a river's own height, tilted
	// along a river's slope (level, it lay under the water upstream: the riverbed above it got
	// mirrored, the reflection went dark facing upstream only). Smoothed against vertex-to-vertex
	// steps (the same at any frame rate); a jump to other water snaps
	float height;
	glm::vec2 slope;
	if (!scene.FindReflectionWaterSurface(cameraPos, height, slope)) return false;
	if (std::abs(height - smoothedHeight) > 2.0f) {
		smoothedHeight = height;
		smoothedSlope = slope;
	} else {
		const float k = 1.0f - std::exp(-std::max(deltaTime, 0.0f) * 13.0f);
		smoothedHeight = glm::mix(smoothedHeight, height, k);
		smoothedSlope = glm::mix(smoothedSlope, slope, k);
	}
	plane = Renderer::WaterPlane(smoothedHeight, smoothedSlope, glm::vec2(cameraPos.x, cameraPos.z));
	active = true;
	return true;
}

void PlanarReflection::Allocate(int width, int height)
{
	if (fbo && width == targetWidth && height == targetHeight) return;
	if (colour) glDeleteTextures(1, &colour);
	if (depth) glDeleteTextures(1, &depth);
	if (!fbo) glGenFramebuffers(1, &fbo);
	const int levels = std::min(6, 1 + (int)std::floor(std::log2((float)std::max(width, height))));

	glGenTextures(1, &colour);
	glBindTexture(GL_TEXTURE_2D, colour);
	glTexStorage2D(GL_TEXTURE_2D, levels, GL_RGBA16F, width, height);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, 8.0f);

	glGenTextures(1, &depth);
	glBindTexture(GL_TEXTURE_2D, depth);
	glTexStorage2D(GL_TEXTURE_2D, 1, GL_DEPTH_COMPONENT32F, width, height);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glBindTexture(GL_TEXTURE_2D, 0);

	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colour, 0);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 0);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
		printf("[PlanarReflection] Framebuffer not complete!\n");

	if (!distanceFbo) glGenFramebuffers(1, &distanceFbo);
	glBindFramebuffer(GL_FRAMEBUFFER, distanceFbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colour, 0);
	targetWidth = width;
	targetHeight = height;
}

// How far each texel of the mirror is, into its alpha (before the mips are made)
void PlanarReflection::StoreDistance(const glm::mat4& projection)
{
	if (!emptyVao) glGenVertexArrays(1, &emptyVao);
	glBindFramebuffer(GL_FRAMEBUFFER, distanceFbo);
	glViewport(0, 0, targetWidth, targetHeight);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_BLEND);
	glDisable(GL_CULL_FACE);
	glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
	distanceShader.UseShader();
	const GLuint id = distanceShader.GetShaderID();
	glUniform1i(glGetUniformLocation(id, "mirrorDepth"), 0);
	glUniform2f(glGetUniformLocation(id, "depthToView"), projection[3][2], projection[2][2]);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, depth);
	glBindVertexArray(emptyVao);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glBindVertexArray(0);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glEnable(GL_CULL_FACE);
	glEnable(GL_DEPTH_TEST);
}

void PlanarReflection::Render(SceneManager& scene, const glm::mat4& projection, const glm::mat4& view, int width, int height,
	const std::function<void()>& renderQuad,
	const std::function<void(GLuint fbo, int w, int h, const glm::mat4& projection, const glm::mat4& mirroredView)>& drawSky,
	const std::function<void(const glm::mat4& projection, int w, int h)>& drawScene)
{
	if (!active || width <= 0 || height <= 0) { active = false; return; }
	// The mirror's own FrameBlock (frame.glsl) is bound while it is drawn, then the main view's again
	GLint viewFrameBlock = 0;
	glGetIntegeri_v(GL_UNIFORM_BUFFER_BINDING, FRAME_UBO_BINDING, &viewFrameBlock);
	if (!loaded) {
		distanceShader.CreateFromFiles("Assets/Shaders/fog_apply.vert", "Assets/Shaders/water_mirror_distance.frag");
		taa.Init();
		loaded = true;
	}
	Allocate(width, height);

	glm::mat4 wide = projection;
	wide[0][0] /= OVERSCAN;
	wide[1][1] /= OVERSCAN;
	const glm::mat4 mirroredView = view * Renderer::MirrorMatrix(plane);
	const glm::mat4 jittered = taa.BeginFrame(wide, mirroredView, width, height, true, 0);

	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glViewport(0, 0, width, height);
	glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	drawSky(fbo, width, height, wide, mirroredView);

	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	drawScene(jittered, width, height);
	StoreDistance(jittered);
	if (GLuint resolved = taa.Resolve(colour, depth, width, height, renderQuad, true))
		glCopyImageSubData(resolved, GL_TEXTURE_2D, 0, 0, 0, 0, colour, GL_TEXTURE_2D, 0, 0, 0, 0, width, height, 1);
	if (viewFrameBlock) glBindBufferBase(GL_UNIFORM_BUFFER, FRAME_UBO_BINDING, (GLuint)viewFrameBlock);

	glBindTexture(GL_TEXTURE_2D, colour);
	glGenerateMipmap(GL_TEXTURE_2D);
	glBindTexture(GL_TEXTURE_2D, 0);

	// The water looks its rays up with the camera this was drawn with. The points it looks up are
	// mirrored across the plane, so it is the plain view, not the mirrored one
	scene.SetPlanarReflection(depth, plane, wide * view);
}
