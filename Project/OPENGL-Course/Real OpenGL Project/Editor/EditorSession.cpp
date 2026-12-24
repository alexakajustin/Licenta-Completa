#include "Editor/EditorSession.h"
#include "Editor/EditorLog.h"
#include "Editor/EditorTheme.h"
#include "Scene/SceneManager.h"

#include "imgui.h"
#include "External Libs/ImGUI/imgui_internal.h"
#include "External Libs/nlohmann/json.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace
{
	const char* STATE_FILE = "editor_state.json";

	struct Sample { const char* path; const char* name; const char* text; };
	const Sample samples[] = {
		{ "Assets/Scenes/Ultimate_Scene/Ultimate_Scene.json", "Autumn landscape", "Forest, lake and river at sunset" },
		{ "Assets/Scenes/San_Miguel/San Miguel.json", "San Miguel", "A courtyard with heavy geometry" },
		{ "Assets/Scenes/Mountain/Base_Mountain_Water.json", "Mountain", "Generated terrain, water and trees" },
		{ "Assets/Scenes/City/City_Grid.json", "City", "Streets and buildings from a node graph" },
		{ "Assets/Scenes/Interior/Interior.json", "Interior", "Rooms and furniture from a node graph" },
		{ "Assets/Scenes/Script_Test_Phyisics/Physics_Test.json", "Physics", "Bodies, colliders and a player" },
	};

	void Row(const char* keys, const char* what)
	{
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::TextUnformatted(what);
		ImGui::TableNextColumn();
		ImGui::PushFont(EditorTheme::Mono(), 0.0f);
		ImGui::TextColored(ImVec4(0.77f, 0.71f, 0.99f, 1.0f), "%s", keys);
		ImGui::PopFont();
	}

	bool BeginKeys(const char* title)
	{
		ImGui::SeparatorText(title);
		if (!ImGui::BeginTable(title, 2, ImGuiTableFlags_SizingStretchProp)) return false;
		ImGui::TableSetupColumn("what", 0, 0.5f);
		ImGui::TableSetupColumn("keys", 0, 0.5f);
		return true;
	}

	void CameraKeys()
	{
		if (!BeginKeys("Camera")) return;
		Row("Right mouse + W A S D", "Fly");
		Row("Q / E, Ctrl / Space", "Down / up while flying");
		Row("Shift, mouse wheel", "Faster; flying speed");
		Row("Middle mouse", "Pan");
		Row("Alt + left mouse", "Orbit around the target");
		Row("Mouse wheel", "Closer / further");
		Row("F", "Look at the selection");
		Row("Esc", "Free look on / off");
		ImGui::EndTable();
	}
}

void EditorSession::AddRecent(std::vector<std::string>& list, const std::string& path)
{
	if (path.empty()) return;
	std::error_code error;
	const std::string full = fs::weakly_canonical(path, error).string();
	const std::string wanted = full.empty() ? path : full;
	list.erase(std::remove_if(list.begin(), list.end(), [&](const std::string& p) { return _stricmp(p.c_str(), wanted.c_str()) == 0; }), list.end());
	list.insert(list.begin(), wanted);
	if (list.size() > 10) list.resize(10);
}

void EditorSession::Load(EditorUI::WindowState& s)
{
	try {
		std::ifstream file(STATE_FILE);
		if (file.is_open()) {
			nlohmann::json j;
			file >> j;
			recent = j.value("recent", recent);
			uiScale = std::clamp(j.value("uiScale", 1.0f), 0.7f, 2.0f);
			showWelcome = j.value("welcome", true);
			autosaveMinutes = std::clamp(j.value("autosaveMinutes", 5), 0, 60);
			const nlohmann::json panels = j.value("panels", nlohmann::json::object());
			for (auto& [name, open] : s.Panels()) *open = panels.value(name, *open);
		}
	}
	catch (const std::exception& e) { printf("[Editor] WARNING: %s is damaged and was ignored: %s\n", STATE_FILE, e.what()); }
	recent.erase(std::remove_if(recent.begin(), recent.end(), [](const std::string& p) { std::error_code e; return !fs::exists(p, e); }), recent.end());
	welcomeOpen = showWelcome;
}

void EditorSession::Save(const EditorUI::WindowState& s)
{
	nlohmann::json j;
	j["recent"] = recent;
	j["uiScale"] = uiScale;
	j["welcome"] = showWelcome;
	j["autosaveMinutes"] = autosaveMinutes;
	for (auto& [name, open] : const_cast<EditorUI::WindowState&>(s).Panels()) j["panels"][name] = *open;
	std::ofstream(STATE_FILE) << j.dump(2, ' ', false, nlohmann::json::error_handler_t::replace);
}

std::string EditorSession::SceneName() const { return scenePath.empty() ? "Untitled" : fs::path(scenePath).stem().string(); }

void EditorSession::SceneOpened(const std::string& path)
{
	scenePath = path;
	if (!path.empty()) welcomeOpen = false;
	AddRecent(recent, path);
	lastAutosave = ImGui::GetTime();
}

void EditorSession::AfterSaving(SceneManager& scene, std::function<void()> then)
{
	if (!scene.GetUndoManager().IsDirty()) { then(); return; }
	afterSaving = std::move(then);
	askOpen = true;
}

bool EditorSession::AutosaveDue(SceneManager& scene, bool playing)
{
	const double now = ImGui::GetTime();
	if (autosaveMinutes <= 0 || playing || now - lastAutosave < autosaveMinutes * 60.0) return false;
	if (ImGui::IsAnyItemActive() || ImGui::IsMouseDown(0) || ImGui::IsMouseDown(1)) return false;	// Not in the middle of something
	lastAutosave = now;
	const uint64_t edit = scene.GetUndoManager().Revision();
	if (!scene.GetUndoManager().IsDirty() || edit == autosaved) return false;	// Copied already
	autosaved = edit;
	return true;
}

std::string EditorSession::AutosavePath() const
{
	std::error_code error;
	fs::create_directories("Autosave", error);
	return "Autosave/" + SceneName() + ".json";
}

void EditorSession::BeginFrame(EditorUI::WindowState& state, SceneManager& scene, bool playing, float fps, float gpuMs, float renderScale)
{
	// Status bar: first, so the dock space ends above it
	const ImGuiViewport* vp = ImGui::GetMainViewport();
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 2.0f));
	ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::GetStyleColorVec4(ImGuiCol_MenuBarBg));
	if (ImGui::BeginViewportSideBar("##StatusBar", ImGui::GetMainViewport(), ImGuiDir_Down, ImGui::GetTextLineHeight() + 8.0f,
		ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking)) {
		const EditorLog::Line last = EditorLog::Last();
		if (last.text.empty()) {
			if (playing) ImGui::TextColored(EditorTheme::Success, "%s Playing: what moves goes back when you stop", Icons::Play);
			else ImGui::TextDisabled("%s", scene.GetUndoManager().IsDirty() ? "Unsaved changes" : "Ready");
		}
		else {
			ImGui::PushStyleColor(ImGuiCol_Text, last.level == EditorLog::Level::Error ? EditorTheme::Error : EditorTheme::Warning);
			const std::string text = std::string(last.level == EditorLog::Level::Error ? Icons::Error : Icons::Warning) + "  " + last.text.substr(0, 140);
			if (ImGui::Selectable(text.c_str(), false, 0, ImVec2(ImGui::CalcTextSize(text.c_str()).x, 0))) { state.isConsoleOpen = true; ImGui::SetWindowFocus("Console"); }
			ImGui::PopStyleColor();
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Show in the Console");
		}
		char right[128];
		sprintf_s(right, "%d objects    %.0f%%    %.1f ms GPU    %.0f fps", (int)scene.GetObjects().size(), renderScale * 100.0f, gpuMs, fps);
		ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::CalcTextSize(right).x - 12.0f);
		ImGui::TextDisabled("%s", right);
	}
	ImGui::End();
	ImGui::PopStyleColor();
	ImGui::PopStyleVar();

	const ImGuiID dock = ImHashStr("EditorDock");
	if (state.forceLayout || !ImGui::DockBuilderGetNode(dock)) {
		state.forceLayout = false;
		ImGui::DockBuilderRemoveNode(dock);
		ImGui::DockBuilderAddNode(dock, ImGuiDockNodeFlags_DockSpace);
		ImGui::DockBuilderSetNodeSize(dock, vp->WorkSize);
		ImGuiID middle = dock, left, right, bottom;
		ImGui::DockBuilderSplitNode(middle, ImGuiDir_Left, 0.16f, &left, &middle);
		ImGui::DockBuilderSplitNode(middle, ImGuiDir_Right, 0.26f, &right, &middle);
		ImGui::DockBuilderSplitNode(middle, ImGuiDir_Down, 0.32f, &bottom, &middle);
		ImGui::DockBuilderDockWindow("Hierarchy", left);
		ImGui::DockBuilderDockWindow("Inspector", right);
		ImGui::DockBuilderDockWindow("Graphics Settings", right);
		ImGui::DockBuilderDockWindow("Project", bottom);
		ImGui::DockBuilderDockWindow("Node Editor", bottom);
		ImGui::DockBuilderDockWindow("Console", bottom);
		ImGui::DockBuilderDockWindow("Profiler", bottom);
		ImGui::DockBuilderDockWindow("Viewport", middle);
		ImGui::DockBuilderFinish(dock);
		focusDefaults = 3;
	}
	else if (focusDefaults > 0 && --focusDefaults == 0)
		for (const char* first : { "Project", "Inspector", "Viewport" }) ImGui::SetWindowFocus(first);
	ImGui::DockSpaceOverViewport(dock, vp, ImGuiDockNodeFlags_NoDockingOverCentralNode);

	// While a progress window is up the panels are not drawn, and ImGui would then bring the last tab
	// of each part to the front: the ones that were there come back instead
	const int frame = ImGui::GetFrameCount();
	if (lastFrame && frame > lastFrame + 1) restoreTabs = 3;
	lastFrame = frame;
	ImGuiContext& g = *ImGui::GetCurrentContext();
	for (auto& entry : g.DockContext.Nodes.Data) {
		ImGuiDockNode* node = (ImGuiDockNode*)entry.val_p;
		if (!node || !node->TabBar) continue;
		if (restoreTabs > 0) {
			auto front = frontTabs.find(node->ID);
			if (front == frontTabs.end()) continue;
			node->TabBar->NextSelectedTabId = front->second;
			// The window that appeared last also took the focus, and the focus decides the tab
			if (g.NavWindow && g.NavWindow->RootWindow->DockNode == node)
				for (ImGuiWindow* window : node->Windows)
					if (window->TabId == front->second && window != g.NavWindow->RootWindow) { ImGui::FocusWindow(window); break; }
		}
		else frontTabs[node->ID] = node->TabBar->SelectedTabId;
	}
	if (restoreTabs > 0) restoreTabs--;
}

void EditorSession::RenderDialogs(EditorUI::WindowState& state, SceneManager& scene, const std::function<bool()>& save, const std::function<void(const std::string&)>& open)
{
	const ImVec2 centre = ImGui::GetMainViewport()->GetCenter();
	const float unit = ImGui::GetFontSize();

	// ---- Unsaved work
	if (askOpen) { ImGui::OpenPopup("Save changes?"); askOpen = false; }
	ImGui::SetNextWindowPos(centre, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
	if (ImGui::BeginPopupModal("Save changes?", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
		ImGui::Text("\"%s\" has changes that are not saved.", SceneName().c_str());
		ImGui::Spacing();
		const ImVec2 size(unit * 7.0f, 0);
		std::function<void()> then;
		if (ImGui::Button("Save", size) || ImGui::IsKeyPressed(ImGuiKey_Enter, false)) {
			if (save()) then = std::move(afterSaving);
			ImGui::CloseCurrentPopup();
		}
		ImGui::SetItemDefaultFocus();
		ImGui::SameLine();
		if (ImGui::Button("Don't save", size)) { then = std::move(afterSaving); ImGui::CloseCurrentPopup(); }
		ImGui::SameLine();
		if (ImGui::Button("Cancel", size) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) { afterSaving = nullptr; ImGui::CloseCurrentPopup(); }
		ImGui::EndPopup();
		if (then) then();
	}

	// ---- Shortcuts
	if (shortcutsOpen) {
		ImGui::SetNextWindowPos(centre, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
		ImGui::SetNextWindowSize(ImVec2(unit * 32.0f, unit * 40.0f), ImGuiCond_Appearing);
		if (ImGui::Begin("Keyboard shortcuts", &shortcutsOpen, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse)) {
			CameraKeys();
			if (BeginKeys("Selection and tools")) {
				Row("Left mouse", "Select; drag for a box");
				Row("Ctrl / Shift + click", "Add to the selection");
				Row("W / E / R", "Move / rotate / scale");
				Row("X / Z", "World or local axes / pivot");
				Row("Ctrl while dragging", "Snap");
				Row("Ctrl+D", "Duplicate");
				Row("Ctrl+C / Ctrl+X / Ctrl+V", "Copy / cut / paste");
				Row("Ctrl+A", "Select all");
				Row("F2", "Rename");
				Row("H", "Hide / show");
				Row("Delete", "Delete");
				ImGui::EndTable();
			}
			if (BeginKeys("Scene")) {
				Row("Ctrl+S", "Save");
				Row("Ctrl+Shift+S", "Save as");
				Row("Ctrl+O / Ctrl+N", "Open / new");
				Row("Ctrl+Z / Ctrl+Y", "Undo / redo");
				Row("F5", "Play / stop");
				Row("F11", "Only the viewport");
				ImGui::EndTable();
			}
			if (BeginKeys("Node editor")) {
				Row("Tab or Shift+A", "Add a node");
				Row("F", "Show the selected nodes");
				ImGui::EndTable();
			}
			if (BeginKeys("While playing (Game tab)")) {
				Row("W A S D, mouse", "Walk and look");
				Row("Space / Shift / Ctrl or C", "Jump / run / crouch");
				Row("Esc", "Free the mouse");
				ImGui::EndTable();
			}
		}
		ImGui::End();
	}

	// ---- Welcome
	if (!welcomeOpen) return;
	ImGui::SetNextWindowPos(centre, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
	ImGui::SetNextWindowSize(ImVec2(unit * 52.0f, 0));
	if (ImGui::Begin("Welcome to RAMY", &welcomeOpen, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings)) {
		std::string chosen;
		if (ImGui::BeginTable("columns", 2, ImGuiTableFlags_SizingStretchSame)) {
			ImGui::TableNextColumn();
			ImGui::SeparatorText("Recent scenes");
			if (recent.empty()) ImGui::TextDisabled("The scenes you open are listed here");
			for (size_t i = 0; i < recent.size() && i < 5; i++) {
				ImGui::PushID((int)i);
				if (ImGui::Selectable(fs::path(recent[i]).stem().string().c_str())) chosen = recent[i];
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", recent[i].c_str());
				ImGui::PopID();
			}
			ImGui::Spacing();
			ImGui::SeparatorText("Sample scenes");
			for (const Sample& s : samples) {
				std::error_code error;
				if (!fs::exists(s.path, error)) continue;	// Some are too big for the repository
				if (ImGui::Selectable(s.name)) chosen = s.path;
				ImGui::SameLine(unit * 9.0f);
				ImGui::TextDisabled("%s", s.text);
			}
			ImGui::Spacing();
			ImGui::SeparatorText("Start something new");
			ImGui::TextWrapped("Templates > Alpine Valleys builds a landscape with rivers: press Execute Pipeline in the Node Editor after picking it.");
			ImGui::TableNextColumn();
			CameraKeys();
			ImGui::Spacing();
			if (ImGui::Button("All shortcuts (F1)", ImVec2(-1, 0))) shortcutsOpen = true;
			ImGui::EndTable();
		}
		ImGui::Separator();
		ImGui::Checkbox("Show this at the start", &showWelcome);
		ImGui::SameLine(ImGui::GetWindowWidth() - unit * 9.0f);
		if (ImGui::Button("Empty scene", ImVec2(unit * 8.0f, 0))) welcomeOpen = false;
		if (!chosen.empty()) { welcomeOpen = false; open(chosen); }
	}
	ImGui::End();
	(void)state;
	(void)scene;
}
