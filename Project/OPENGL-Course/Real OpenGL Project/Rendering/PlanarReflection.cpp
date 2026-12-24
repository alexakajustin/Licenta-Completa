#include "Rendering/PlanarReflection.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "Core/Frustum.h"
#include "Rendering/Renderer.h"
#include "Scene/SceneManager.h"

namespace {
	const float OVERSCAN = 1.08f;			// The mirror's view, wider than the camera's by this
	const int VISIBILITY_GRACE = 90;		// Frames without a visible pixel of water before it is left out
	const float FADE_OVER = 0.5f;			// Seconds from one water's mirror to the next one's
	const float FADE_IN = 0.3f;
	const int ARRIVING = 10;				// Frames after water turns into view in which its votes count at once
	const int SETTLE = 3;					// Frames of a new mirror's history before it starts to show
}

PlanarReflection::~PlanarReflection() { /* GL objects go with Shutdown(), while the context lives */ }

void PlanarReflection::Release(Image& image)
{
	if (image.fbo) glDeleteFramebuffers(1, &image.fbo);
	if (image.distanceFbo) glDeleteFramebuffers(1, &image.distanceFbo);
	if (image.colour) glDeleteTextures(1, &image.colour);
	if (image.depth) glDeleteTextures(1, &image.depth);
	image = Image();
}

void PlanarReflection::Shutdown()
{
	if (loaded) taa.Shutdown();
	loaded = false;
	for (Image& image : images) Release(image);
	if (emptyVao) glDeleteVertexArrays(1, &emptyVao);
	emptyVao = 0;
	active = false;
}

void PlanarReflection::InvalidateHistory()
{
	taa.Invalidate();
	level.Reset();
	waterWasInView = false;
	images[0].frames = images[1].frames = 0;
	blend = presence = 1.0f;
}

bool PlanarReflection::Update(SceneManager& scene, const glm::vec3& cameraPos, const glm::mat4& projection, const glm::mat4& view, float deltaTime)
{
	active = false;
	plane = glm::vec4(0.0f, 1.0f, 0.0f, 1.0e9f);
	const float dt = std::max(deltaTime, 0.0f);

	const Frustum frustum = Frustum::CreateFrustumFromMatrix(projection * view);
	const bool inView = scene.IsWaterInFrustum(frustum);
	framesSinceInView = inView && waterWasInView ? std::min(framesSinceInView + 1, 1 << 20) : 0;
	waterWasInView = inView;
	// Behind a hill or the trees: in the view but not one pixel drawn over the last frames
	const bool hidden = framesSinceInView > VISIBILITY_GRACE && scene.GetWaterHiddenFrames() > VISIBILITY_GRACE;
	if (!inView || hidden) {
		if (images[0].frames + images[1].frames > 0) taa.Invalidate();
		images[0].frames = images[1].frames = 0;
		blend = 1.0f;
		// Water that turns into view is mirrored from its first frame; behind a tree some of it may
		// already show by the time the queries tell: that mirror fades in
		presence = inView ? 0.0f : 1.0f;
		return false;
	}

	// Until the water's own pixels have voted: the water nearest the camera
	if (!level.Valid()) {
		float height;
		if (!scene.FindNearestWater(cameraPos, height)) return false;
		level.Start(height);
	}
	const bool arriving = framesSinceInView < ARRIVING;
	if (level.Update(scene.GetWaterVotes(), cameraPos.y, dt, blend < 1.0f, arriving)) {
		taa.Invalidate();
		if (!arriving && images[now].frames >= SETTLE && presence > 0.0f) {	// Something to fade from
			now ^= 1;
			blend = 0.0f;
		}
		images[now].frames = 0;
	}
	if (blend < 1.0f && images[now].frames >= SETTLE) blend = std::min(blend + dt / FADE_OVER, 1.0f);
	presence = std::min(presence + dt / FADE_IN, 1.0f);
	plane = Renderer::WaterPlane(level.Get(), glm::vec2(0.0f), glm::vec2(cameraPos.x, cameraPos.z));
	active = true;
	return true;
}

void PlanarReflection::Allocate(Image& image, int width, int height)
{
	if (image.fbo && width == image.width && height == image.height) return;
	Release(image);
	const int levels = std::min(6, 1 + (int)std::floor(std::log2((float)std::max(width, height))));

	glGenTextures(1, &image.colour);
	glBindTexture(GL_TEXTURE_2D, image.colour);
	glTexStorage2D(GL_TEXTURE_2D, levels, GL_RGBA16F, width, height);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, 8.0f);

	glGenTextures(1, &image.depth);
	glBindTexture(GL_TEXTURE_2D, image.depth);
	glTexStorage2D(GL_TEXTURE_2D, 1, GL_DEPTH_COMPONENT32F, width, height);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glBindTexture(GL_TEXTURE_2D, 0);

	glGenFramebuffers(1, &image.fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, image.fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, image.colour, 0);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, image.depth, 0);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
		printf("[PlanarReflection] Framebuffer not complete!\n");

	glGenFramebuffers(1, &image.distanceFbo);
	glBindFramebuffer(GL_FRAMEBUFFER, image.distanceFbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, image.colour, 0);
	image.width = width;
	image.height = height;
}

// How far each texel of the mirror is, into its alpha (before the mips are made)
void PlanarReflection::StoreDistance(const Image& image, const glm::mat4& projection)
{
	if (!emptyVao) glGenVertexArrays(1, &emptyVao);
	glBindFramebuffer(GL_FRAMEBUFFER, image.distanceFbo);
	glViewport(0, 0, image.width, image.height);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_BLEND);
	glDisable(GL_CULL_FACE);
	glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
	distanceShader.UseShader();
	const GLuint id = distanceShader.GetShaderID();
	glUniform1i(glGetUniformLocation(id, "mirrorDepth"), 0);
	glUniform2f(glGetUniformLocation(id, "depthToView"), projection[3][2], projection[2][2]);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, image.depth);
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
	Image& image = images[now];
	if (image.width != width || image.height != height) image.frames = 0;
	Allocate(image, width, height);

	glm::mat4 wide = projection;
	wide[0][0] /= OVERSCAN;
	wide[1][1] /= OVERSCAN;
	const glm::mat4 mirroredView = view * Renderer::MirrorMatrix(plane);
	const glm::mat4 jittered = taa.BeginFrame(wide, mirroredView, width, height, true, 0);

	glBindFramebuffer(GL_FRAMEBUFFER, image.fbo);
	glViewport(0, 0, width, height);
	glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	drawSky(image.fbo, width, height, wide, mirroredView);

	glBindFramebuffer(GL_FRAMEBUFFER, image.fbo);
	drawScene(jittered, width, height);
	StoreDistance(image, jittered);
	if (GLuint resolved = taa.Resolve(image.colour, image.depth, width, height, renderQuad, true))
		glCopyImageSubData(resolved, GL_TEXTURE_2D, 0, 0, 0, 0, image.colour, GL_TEXTURE_2D, 0, 0, 0, 0, width, height, 1);
	if (viewFrameBlock) glBindBufferBase(GL_UNIFORM_BUFFER, FRAME_UBO_BINDING, (GLuint)viewFrameBlock);

	glBindTexture(GL_TEXTURE_2D, image.colour);
	glGenerateMipmap(GL_TEXTURE_2D);
	glBindTexture(GL_TEXTURE_2D, 0);

	// The water looks its rays up with the camera this was drawn with. The points it looks up are
	// mirrored across the plane, so it is the plain view, not the mirrored one
	image.plane = plane;
	image.viewProj = wide * view;
	image.frames = std::min(image.frames + 1, 1 << 20);
	const Image& before = images[now ^ 1];
	scene.SetPlanarReflection({ image.colour, image.plane, image.viewProj }, { before.colour, before.plane, before.viewProj },
		before.colour ? blend : 1.0f, presence);
}
