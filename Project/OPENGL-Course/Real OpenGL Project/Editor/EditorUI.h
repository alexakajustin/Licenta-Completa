#pragma once

#include <functional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include <glm/glm.hpp>
#include <GL/glew.h>

#include "imgui.h"
#include "Rendering/Shader.h"
#include "Rendering/Mesh.h"
#include "Rendering/Texture.h"
#include "GraphicsSettings.h"

struct TransformSnapshot;
struct GraphicsSettings;

class SceneManager;
class Camera;
class GameObject;
class LightObject;
class NodeGraph;
class InputHandler;
class EditorSession;
enum class LightType;

class EditorUI
{
public:
	EditorUI();
	~EditorUI();

	// Draw all editor panels (hierarchy + inspector)
	void Render(SceneManager& scene, const glm::mat4& projection, const glm::mat4& view, const glm::vec3& cameraPos, GLuint sceneTextureID, Camera* camera = nullptr, const InputHandler* inputHandler = nullptr, GLuint gameTextureID = 0, bool isPlaying = false);

	// Scene file actions (signaled from menu bar, handled by Application)
	enum class SceneAction { None, New, Open, Save, SaveAs, Load }; // Open: asks which
	SceneAction GetPendingSceneAction() const { return pendingSceneAction; }
	const std::string& GetPendingScenePath() const { return pendingScenePath; }
	void ClearPendingSceneAction() { pendingSceneAction = SceneAction::None; pendingScenePath.clear(); }
	void RequestSceneLoad(const std::string& path) { pendingSceneAction = SceneAction::Load; pendingScenePath = path; }

	// Play/Stop actions (signaled from toolbar, handled by Application)
	enum class PlayAction { None, Play, Stop };
	PlayAction GetPendingPlayAction() const { return pendingPlayAction; }
	void ClearPendingPlayAction() { pendingPlayAction = PlayAction::None; }

	void RenderMainMenuBar(SceneManager& scene, NodeGraph& nodeGraph, Camera* camera = nullptr, bool isPlaying = false);

private:
	void RenderHierarchy(SceneManager& scene, Camera* camera = nullptr);
	void HierarchyRow(SceneManager& scene, int index, Camera* camera, const std::unordered_map<GameObject*, int>& indices, GameObject* reveal);
	void RenderInspector(SceneManager& scene);
	void Shortcuts(SceneManager& scene, Camera* camera, bool isPlaying);
	void DeleteSelection(SceneManager& scene);
	void ToggleVisible(SceneManager& scene, const std::vector<int>& indices);
	void FocusSelection(SceneManager& scene, Camera* camera);
	glm::vec3 SpawnPoint(Camera* camera);
	void CreateLight(SceneManager& scene, LightType type, const glm::vec3& at);
	void CreateMenu(SceneManager& scene, Camera* camera);
	static void OpenDocument(const char* name);
	void PerformanceSection(GraphicsSettings& g);
	void RenderViewport(SceneManager& scene, const glm::mat4& projection, const glm::mat4& view, const glm::vec3& cameraPos, GLuint textureID, Camera* camera = nullptr, const InputHandler* inputHandler = nullptr, GLuint gameTextureID = 0, bool isPlaying = false);

	// Helper: Unity-style Vector3 input 
	static bool DrawVec3Control(const std::string& label, glm::vec3& values, float resetValue = 0.0f, float speed = 0.1f);
	static void DrawVec2Control(const std::string& label, float& v1, float& v2, const std::string& label1 = "X", const std::string& label2 = "Y", float resetValue = 0.0f, float speed = 0.1f);

	// Helper: handle ASSET_PATH drag-drop (DRY — used by hierarchy, inspector, and viewport)
	static void HandleAssetDrop(SceneManager& scene, glm::vec3 spawnPos = glm::vec3(0.0f));

public:
	struct WindowState {
		bool isHierarchyOpen = true;
		bool isInspectorOpen = true;
		bool isAssetBrowserOpen = true;
		bool isNodeEditorOpen = true;
		bool isDebugOverlayOpen = false; // Profiler
		bool isConsoleOpen = true;
		bool isNodeBuilderOpen = false;
		bool isGraphicsSettingsOpen = false;
		bool isScriptEditorOpen = false;
		bool isScriptEditorFocused = false; // It has its own undo and save
		bool viewportOnly = false; // F11
		bool focusNodeEditor = false; // Once: its tab comes to the front
		int activeViewportTab = 0; // 0 = Scene, 1 = Game
		int pendingTabSwitch = -1; // -1 = no switch; 0/1 = one-shot switch to Scene/Game
		bool forceLayout = false; // The default arrangement again

		// What is remembered between runs (EditorSession)
		std::vector<std::pair<std::string, bool*>> Panels()
		{
			return { { "hierarchy", &isHierarchyOpen }, { "inspector", &isInspectorOpen }, { "project", &isAssetBrowserOpen },
				{ "nodeEditor", &isNodeEditorOpen }, { "profiler", &isDebugOverlayOpen }, { "console", &isConsoleOpen },
				{ "nodeBuilder", &isNodeBuilderOpen }, { "graphics", &isGraphicsSettingsOpen }, { "scripts", &isScriptEditorOpen } };
		}
	} windowState;

	WindowState& GetWindowState() { return windowState; }



	// Viewport Info for InputHandler
	glm::vec2 GetViewportPos() const { return viewportPos; }
	glm::vec2 GetViewportSize() const { return viewportSize; }
	bool IsViewportHovered() const { return viewportHovered; }

	void SetSession(EditorSession* s) { session = s; }
	// World position of what is drawn at a point of the viewport (false: the sky)
	void SetSurfaceAt(std::function<bool(const glm::vec2&, glm::vec3&)> f) { surfaceAt = std::move(f); }

	// Graphics settings link
	void SetGraphicsSettings(GraphicsSettings* s) { graphicsSettingsPtr = s; }
	void RenderGraphicsSettings(class SceneManager* sceneManager = nullptr);

private:
	glm::vec2 viewportPos = glm::vec2(0.0f);
	glm::vec2 viewportSize = glm::vec2(1.0f, 1.0f);
	bool viewportHovered = false;
	bool sceneKeys = false;		// Delete, copy, F... mean the scene: one of its panels has the focus
	EditorSession* session = nullptr;
	std::function<bool(const glm::vec2&, glm::vec3&)> surfaceAt;
	char hierarchyFilter[64] = "";
	int renaming = -1;			// Object whose name is being typed in the hierarchy
	bool renameFocus = false;
	char renameText[128] = "";
	GameObject* lastRevealed = nullptr;
	bool pendingDelete = false, pendingDuplicate = false;	// From a row's menu
	GraphicsSettings* graphicsSettingsPtr = nullptr;
	// Undo for the graphics settings: compared with this when an interaction ends
	GraphicsSettings settingsBaseline;
	bool settingsBaselineValid = false;
	void TrackSettingsHistory(class SceneManager& scene);
	
	// Speed Overlay logic
	float speedOverlayTimer = 0.0f;
	float lastCameraSpeed = 0.0f;

	// Scene file action state
	SceneAction pendingSceneAction = SceneAction::None;
	std::string pendingScenePath;
	PlayAction pendingPlayAction = PlayAction::None;

	// Inspector undo tracking (continuous drag widgets)
	bool inspectorIsEditing = false;
	std::string inspectorBeforeSnapshot;
	GameObject* inspectorSnapshotObj = nullptr;
	LightObject* inspectorSnapshotLight = nullptr;
	unsigned int inspectorLastActiveID = 0;
	void* inspectorLastMatPtr = nullptr;
	void* inspectorLastModelPtr = nullptr;

	// Explicit undo for discrete operations (buttons, drag-drops, combos)
	// Call SnapshotBeforeChange() BEFORE the modification, then CommitChange() AFTER.
	std::string discreteBeforeSnapshot;
	GameObject* discreteSnapshotObj = nullptr;
	LightObject* discreteSnapshotLight = nullptr;
	void SnapshotBeforeChange(SceneManager& scene);
	void CommitChange(SceneManager& scene, const std::string& desc);

private:

	// Material preview sphere
	void InitMaterialPreview();
	void RenderMaterialPreview(float specular, float shininess, glm::vec3 color, Texture* diffuse, Texture* normal, glm::vec2 tiling = glm::vec2(1,1), glm::vec2 offset = glm::vec2(0,0));
	GLuint previewFBO = 0;
	GLuint previewTexture = 0;
	GLuint previewDepth = 0;
	Shader previewShader;
	Mesh* previewSphere = nullptr;
	bool previewInitialized = false;
	static const int PREVIEW_SIZE = 128;
};
