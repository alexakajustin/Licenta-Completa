#pragma once

#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "Editor/EditorUI.h"

class SceneManager;

// The document side of the editor: which file the scene is, whether it is saved, the scenes opened
// lately, the question before unsaved work would be lost, automatic copies, and what the editor
// remembers between runs (editor_state.json). Also the windows around it: welcome, shortcuts,
// status bar, dock space.
class EditorSession
{
public:
	void Load(EditorUI::WindowState& state);	// editor_state.json
	void Save(const EditorUI::WindowState& state);

	const std::string& ScenePath() const { return scenePath; }
	std::string SceneName() const;
	const std::vector<std::string>& Recent() const { return recent; }
	void SceneOpened(const std::string& path);	// Or saved under that name; empty: a new one

	// Runs then() now if the scene is saved, otherwise after the answer to "Save changes?"
	void AfterSaving(SceneManager& scene, std::function<void()> then);

	// Dock space, status bar, dialogs. save(path): writes the scene, true when it worked
	void BeginFrame(EditorUI::WindowState& state, SceneManager& scene, bool playing, float fps, float gpuMs, float renderScale);
	void RenderDialogs(EditorUI::WindowState& state, SceneManager& scene, const std::function<bool()>& save, const std::function<void(const std::string&)>& open);

	// Every few minutes, only when something changed: Autosave/<scene>.json
	bool AutosaveDue(SceneManager& scene, bool playing);
	std::string AutosavePath() const;

	float uiScale = 1.0f;
	bool showWelcome = true;		// At the start
	bool welcomeOpen = false, shortcutsOpen = false;
	int autosaveMinutes = 5;

	static void AddRecent(std::vector<std::string>& list, const std::string& path);

private:
	std::string scenePath;
	std::vector<std::string> recent;
	std::function<void()> afterSaving;
	bool askOpen = false;
	double lastAutosave = 0.0;
	uint64_t autosaved = 0;
	std::unordered_map<unsigned, unsigned> frontTabs;	// Dock node -> its tab in front
	int lastFrame = 0, restoreTabs = 0;
	int focusDefaults = 0;	// Frames until the first tab of each part comes to the front
};
