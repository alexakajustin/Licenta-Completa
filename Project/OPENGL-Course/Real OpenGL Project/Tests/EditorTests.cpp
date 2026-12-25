#ifdef RUN_UNIT_TESTS
#define IMGUI_DEFINE_MATH_OPERATORS
#include "External Libs/doctest.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "Application.h"
#include "Core/Camera.h"
#include "Core/ScriptApi.h"
#include "Core/ScriptEngine.h"
#include "Editor/EditorLog.h"
#include "Editor/EditorSession.h"
#include "Editor/EditorUndo.h"
#include "GraphicsSettings.h"
#include "Lighting/DirectionalLight.h"
#include "Lighting/LightObject.h"
#include "Lighting/PointLight.h"
#include "Lighting/SpotLight.h"
#include "Rendering/GraphicsPresets.h"
#include "Rendering/Material.h"
#include "Rendering/RenderScale.h"
#include "Rendering/Texture.h"
#include "Scene/GameObject.h"
#include "Scene/Player.h"
#include "Scene/MeshCollider.h"
#include "Scene/SceneManager.h"
#include "Scene/SceneSerializer.h"
#include "Editor/NodeEditorUI.h"
#include "Nodes/NodeGraph.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "External Libs/ImGUI/imgui_impl_glfw.h"

namespace fs = std::filesystem;

namespace
{
	GameObject* Add(SceneManager& scene, const char* name, GameObject* parent = nullptr)
	{
		GameObject* obj = new GameObject(name);
		if (parent) parent->AddChild(obj);
		scene.AddObject(obj);
		return obj;
	}

	int IndexOf(SceneManager& scene, GameObject* obj)
	{
		auto& objects = scene.GetObjects();
		return (int)(std::find(objects.begin(), objects.end(), obj) - objects.begin());
	}

	MeshData Triangle(float size)
	{
		MeshData data;
		data.vertices.assign(3 * 14, 0.0f);	// Position first
		data.vertices[14] = size;
		data.vertices[28 + 1] = size;
		data.indices = { 0, 1, 2 };
		return data;
	}

	std::string Read(const fs::path& path)
	{
		std::ifstream file(path, std::ios::binary);
		std::stringstream text;
		text << file.rdbuf();
		return text.str();
	}

	std::string EnvironmentValue(const char* name)
	{
		char* value = nullptr;
		size_t length = 0;
		std::string text;
		if (_dupenv_s(&value, &length, name) == 0 && value) text = value;
		free(value);
		return text;
	}

	// What the window shows, as a .ppm
	void SavePicture(Application& app, const std::string& path)
	{
		int w, h;
		glfwGetFramebufferSize(app.GetWindow(), &w, &h);
		std::vector<unsigned char> pixels((size_t)w * h * 3);
		glPixelStorei(GL_PACK_ALIGNMENT, 1);
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		glReadBuffer(GL_BACK);
		glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, pixels.data());
		std::ofstream out(path, std::ios::binary);
		out << "P6\n" << w << " " << h << "\n255\n";
		for (int y = h - 1; y >= 0; y--) out.write((const char*)&pixels[(size_t)y * w * 3], w * 3);
	}
}

TEST_CASE("Duplicating takes the whole branch, once, and undoes in one step")
{
	SceneManager scene;
	GameObject* root = Add(scene, "Root");
	GameObject* car = Add(scene, "Car", root);
	GameObject* wheel = Add(scene, "Wheel", car);

	// The wheel is selected with its car: it comes with it, not a second time
	scene.SetSelectedIndex(IndexOf(scene, car));
	scene.SetSelectedIndex(IndexOf(scene, wheel), true);
	scene.DuplicateSelected();

	REQUIRE(scene.GetObjects().size() == 5);
	GameObject* copy = scene.GetObjects()[3];
	CHECK(copy->GetName() == "Car (1)");
	CHECK(copy->GetParent() == root);
	REQUIRE(copy->GetChildren().size() == 1);
	CHECK(copy->GetChildren()[0] == scene.GetObjects()[4]);
	CHECK(root->GetChildren().size() == 2);

	scene.GetUndoManager().Undo();
	CHECK(scene.GetObjects().size() == 3);
	CHECK(root->GetChildren().size() == 1);
	scene.GetUndoManager().Redo();
	CHECK(scene.GetObjects().size() == 5);
	CHECK(root->GetChildren().size() == 2);
	CHECK(copy->GetParent() == root);
}

TEST_CASE("Paste works after the original is gone; names count on")
{
	SceneManager scene;
	GameObject* parent = Add(scene, "Parent");
	GameObject* cube = Add(scene, "Cube", parent);
	Add(scene, "Lid", cube);
	scene.SetSelectedIndex(IndexOf(scene, cube));
	scene.CopySelected();
	scene.Paste();
	scene.Paste();
	CHECK(scene.GetObjects().size() == 7);
	CHECK(scene.GetObjects()[3]->GetName() == "Cube (1)");
	CHECK(scene.GetObjects()[5]->GetName() == "Cube (2)");
	CHECK(scene.UniqueName("Cube (2)") == "Cube (3)");
	CHECK(scene.UniqueName("Tree") == "Tree");
	CHECK(scene.UniqueName("(1)") == "(1)");

	scene.SetSelectedIndex(IndexOf(scene, parent));
	scene.DeleteSelectedObjects();
	scene.Paste();
	CHECK(scene.GetObjects()[scene.GetObjects().size() - 2]->GetParent() == nullptr);
}

TEST_CASE("GameObject > Player makes one that can be played")
{
	SceneManager scene;
	scene.CreateGameObject("Player", glm::vec3(0.0f));
	CHECK(scene.FindPlayer() != nullptr);
	scene.GetUndoManager().Undo();
	CHECK(scene.FindPlayer() == nullptr);
}

TEST_CASE("Moving under another object undoes, and never makes a loop")
{
	SceneManager scene;
	GameObject* a = Add(scene, "A");
	GameObject* b = Add(scene, "B", a);
	GameObject* c = Add(scene, "C");
	scene.Reparent({ a }, b);
	CHECK(a->GetParent() == nullptr);
	scene.Reparent({ c }, b);
	CHECK(c->GetParent() == b);
	scene.GetUndoManager().Undo();
	CHECK(c->GetParent() == nullptr);
}

TEST_CASE("Unsaved changes: undoing back to the saved state is saved again")
{
	struct Edit : UndoAction {
		void Undo() override {}
		void Redo() override {}
		std::string GetDescription() const override { return "edit"; }
	};
	UndoManager undo;
	CHECK_FALSE(undo.IsDirty());
	undo.PushAction(std::make_unique<Edit>());
	CHECK(undo.IsDirty());
	undo.MarkSaved();
	CHECK_FALSE(undo.IsDirty());
	undo.Undo();
	CHECK(undo.IsDirty());
	undo.Redo();
	CHECK_FALSE(undo.IsDirty());

	// The editor's own settings are not in the scene
	undo.PushAction(std::make_unique<SettingsEditAction>([](const GraphicsSettings&) {}, GraphicsSettings(), GraphicsSettings(), "settings"));
	CHECK_FALSE(undo.IsDirty());

	// More edits than the history keeps
	for (int i = 0; i < 1000; i++) undo.PushAction(std::make_unique<Edit>());
	CHECK(undo.IsDirty());
	undo.MarkSaved();
	undo.MarkDirty();
	CHECK(undo.IsDirty());
}

TEST_CASE("Saving: two objects of one name keep their own geometry, the old file stays beside")
{
	const fs::path folder = "Cache/test_save";
	fs::remove_all(folder);
	fs::create_directories(folder);
	const std::string path = (folder / "scene.json").string();

	Texture plain;
	Material material(0.1f, 32.0f);
	DirectionalLight sun(64, 64, 1.0f, 1.0f, 1.0f, 0.4f, 0.6f, 0.0f, -1.0f, 0.0f);
	std::unique_ptr<PointLight[]> points(new PointLight[MAX_POINT_LIGHTS]);
	std::unique_ptr<SpotLight[]> spots(new SpotLight[MAX_SPOT_LIGHTS]);
	unsigned int pointCount = 0, spotCount = 0;
	{
		SceneManager scene;
		scene.SetLightArrays(points.get(), &pointCount, spots.get(), &spotCount);
		int n = 0;
		for (const char* name : { "Rock", "rock" }) {
			const float size = (float)++n;
			Add(scene, name)->SetCPUMeshData(std::make_shared<MeshData>(Triangle(size)), glm::vec3(0.0f), glm::vec3(size, size, 0.0f));
		}
		scene.CreateLight(LightType::Spot, glm::vec3(1.0f));
		REQUIRE(scene.GetLights().size() == 1);
		*scene.GetLights()[0]->GetSpotEdgePtr() = 35.0f;
		REQUIRE(SceneSerializer::SaveScene(path, scene));
		const std::string first = Read(path);
		scene.GetObjects()[0]->SetName("Stone");
		REQUIRE(SceneSerializer::SaveScene(path, scene));
		CHECK(Read(path + ".bak") == first);
		CHECK(Read(path) != first);
	}
	for (const auto& entry : fs::directory_iterator(folder)) CHECK(entry.path().extension() != ".tmp");

	SceneManager loaded;
	pointCount = spotCount = 0;
	loaded.SetLightArrays(points.get(), &pointCount, spots.get(), &spotCount);
	REQUIRE(SceneSerializer::LoadScene(path, loaded, sun, points.get(), pointCount, spots.get(), spotCount, &plain, &material));
	REQUIRE(loaded.GetObjects().size() == 2);
	CHECK(loaded.GetObjects()[0]->GetCPUMeshData().vertices[14] == doctest::Approx(1.0f));
	CHECK(loaded.GetObjects()[1]->GetCPUMeshData().vertices[14] == doctest::Approx(2.0f));
	bool found = false;
	for (LightObject* light : loaded.GetLights())
		if (light->GetSpotEdgePtr()) { found = true; CHECK(*light->GetSpotEdgePtr() == doctest::Approx(35.0f)); }
	CHECK(found);

	// Where nothing can be written the answer is no, and the good file is not touched
	SceneManager empty;
	CHECK_FALSE(SceneSerializer::SaveScene((folder / "missing" / "scene.json").string(), empty));
	loaded.Clear();
	fs::remove_all(folder);
}

TEST_CASE("Dynamic resolution steps down until the frame fits, and does not bounce back")
{
	// A card that needs 30 ms at full size, for 60 fps
	auto cost = [](float scale) { return 30.0f * (0.25f + 0.75f * scale * scale); };
	float scale = 1.0f;
	for (int i = 0; i < 20; i++) scale = RenderScale::NextScale(scale, cost(scale), 1000.0f / 60.0f, 0.5f, 1.0f);
	CHECK(scale < 0.75f);
	CHECK(cost(scale) <= 1000.0f / 60.0f * 1.03f);
	CHECK(RenderScale::NextScale(scale, cost(scale), 1000.0f / 60.0f, 0.5f, 1.0f) == doctest::Approx(scale));
	// Never outside its limits
	CHECK(RenderScale::NextScale(0.6f, 100.0f, 16.0f, 0.6f, 1.0f) == doctest::Approx(0.6f));
	CHECK(RenderScale::NextScale(0.95f, 2.0f, 16.0f, 0.6f, 1.0f) == doctest::Approx(1.0f));
}

TEST_CASE("Scaling up shows the scene's picture, at the right size and without halos")
{
	RenderScale upscale;
	upscale.Init();
	GLuint vao = 0, vbo = 0;
	const float quad[] = { -1, 1, 0, 0, 1, -1, -1, 0, 0, 0, 1, 1, 0, 1, 1, 1, -1, 0, 1, 0 };
	glGenVertexArrays(1, &vao);
	glGenBuffers(1, &vbo);
	glBindVertexArray(vao);
	glBindBuffer(GL_ARRAY_BUFFER, vbo);
	glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
	glEnableVertexAttribArray(0);
	glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 20, (void*)0);
	glEnableVertexAttribArray(1);
	glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 20, (void*)12);

	// Left half dark, right half bright; the lower rows darker still
	std::vector<unsigned char> pixels(32 * 16 * 4, 255);
	for (int y = 0; y < 16; y++) for (int x = 0; x < 32; x++)
		for (int k = 0; k < 3; k++) pixels[(y * 32 + x) * 4 + k] = (unsigned char)((x < 16 ? 50 : 200) - (y < 8 ? 30 : 0));
	GLuint scene = 0;
	glGenTextures(1, &scene);
	glBindTexture(GL_TEXTURE_2D, scene);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 32, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

	auto draw = [&] { glBindVertexArray(vao); glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); };
	// The same size: nothing is copied
	CHECK(upscale.Present(scene, 32, 16, 32, 16, 0.0f, draw) == scene);
	const GLuint shown = upscale.Present(scene, 32, 16, 48, 24, 0.0f, draw);
	CHECK(shown != scene);
	glBindFramebuffer(GL_FRAMEBUFFER, upscale.GetFBO());
	CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
	std::vector<unsigned char> out(48 * 24 * 4);
	glReadPixels(0, 0, 48, 24, GL_RGBA, GL_UNSIGNED_BYTE, out.data());
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	auto at = [&](int x, int y) { return (int)out[(y * 48 + x) * 4]; };
	CHECK(at(5, 20) == 50);
	CHECK(at(42, 20) == 200);
	CHECK(at(5, 3) == 20);
	CHECK(at(42, 3) == 170);
	for (int y = 0; y < 24; y++) for (int x = 0; x < 48; x++) if (at(x, y) < 20 || at(x, y) > 200) FAIL("overshoot");
	upscale.Shutdown();
	glDeleteTextures(1, &scene);
	glDeleteBuffers(1, &vbo);
	glDeleteVertexArrays(1, &vao);
}

TEST_CASE("Quality presets are found again and leave the look alone")
{
	GraphicsSettings settings;
	std::memset((void*)&settings, 0, sizeof(settings));
	settings = GraphicsSettings();
	settings.windSpeed = 7.0f;
	settings.exposureCompensation = 1.0f;
	for (int q = 0; q < GraphicsPresets::COUNT; q++) {
		GraphicsPresets::Apply(settings, q);
		CHECK(GraphicsPresets::Find(settings) == q);
		CHECK(settings.windSpeed == 7.0f);
		CHECK(settings.exposureCompensation == 1.0f);
	}
	settings.shadowResolution = 512;
	CHECK(GraphicsPresets::Find(settings) == -1);
}

TEST_CASE("The camera frames, orbits, pans and approaches a point")
{
	Camera camera(glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f), -90.0f, 0.0f, 1.0f, 0.25f);
	camera.setYaw(-120.0f);
	camera.setPitch(-20.0f);
	camera.update();
	const glm::vec3 target(5.0f, 2.0f, -3.0f);
	camera.Frame(target, 10.0f);
	CHECK(camera.getYaw() == -120.0f);	// The angle stays
	auto offAxis = [&] { return glm::length(glm::cross(target - camera.getCameraPosition(), camera.getCameraDirection())); };
	CHECK(offAxis() < 1e-3f);
	camera.Orbit(100.0f, -40.0f);
	CHECK(offAxis() < 1e-3f);
	CHECK(glm::length(target - camera.getCameraPosition()) == doctest::Approx(10.0f));
	camera.Dolly(2.0f);
	CHECK(glm::length(target - camera.getCameraPosition()) < 10.0f);
	const glm::vec3 before = camera.getCameraPosition();
	for (int i = 0; i < 100; i++) camera.Dolly(1.0f);
	CHECK(glm::length(camera.getCameraPosition() - before) > 15.0f);	// Not stuck at the pivot
	const glm::vec3 at = camera.getCameraPosition(), facing = camera.getCameraDirection();
	camera.Pan(50.0f, 0.0f, 1000.0f);
	CHECK(std::abs(glm::dot(camera.getCameraPosition() - at, facing)) < 1e-3f);
	CHECK(glm::length(camera.getCameraPosition() - at) > 0.0f);
}

TEST_CASE("Console lines get their level; recent scenes stay unique and few")
{
	CHECK(EditorLog::Classify("[Renderer] ERROR: shader") == EditorLog::Level::Error);
	CHECK(EditorLog::Classify("Texture failed to load") == EditorLog::Level::Error);
	CHECK(EditorLog::Classify("[Scene] WARNING: missing file") == EditorLog::Level::Warning);
	CHECK(EditorLog::Classify("Compiled with 0 errors") == EditorLog::Level::Info);
	CHECK(EditorLog::Classify("Scene saved") == EditorLog::Level::Info);
	EditorLog::Clear();
	for (int i = 0; i < 3; i++) EditorLog::Add(EditorLog::Level::Warning, "same");
	EditorLog::Add(EditorLog::Level::Info, "other");
	REQUIRE(EditorLog::Lines().size() == 2);
	CHECK(EditorLog::Lines()[0].count == 3);
	CHECK(EditorLog::CountWarnings() == 3);
	CHECK(EditorLog::Last().text == "same");
	EditorLog::Clear();

	std::vector<std::string> recent;
	for (int i = 0; i < 14; i++) EditorSession::AddRecent(recent, "scene" + std::to_string(i) + ".json");
	CHECK(recent.size() == 10);
	EditorSession::AddRecent(recent, "SCENE9.json");
	CHECK(recent.size() == 10);
	CHECK(fs::path(recent[0]).filename() == "SCENE9.json");
}

// The function list of docs/Scripting.md comes from the registry the Script Editor uses. Run with
// RAMY_SCRIPT_REFERENCE=<file> to write it again after the API changed
TEST_CASE("Every script function is documented")
{
	ScriptEngine::GetInstance().Init();
	std::stringstream out;
	int undocumented = 0;
	auto list = [&](const ScriptApi::Type& type) {
		out << "\n### " << type.name << "\n\n" << type.doc;
		if (!type.base.empty()) out << " Also has everything of `" << type.base << "`.";
		out << "\n\n";
		for (const auto& m : type.members) {
			if (m.doc.empty() && m.IsCallable()) undocumented++;
			out << "- `" << m.name << (m.IsCallable() ? m.params : "") << (m.type.empty() ? "" : ": " + m.type) << "`" << (m.readOnly && m.kind == ScriptApi::Kind::Property ? " (read only)" : "") << " " << m.doc << "\n";
		}
	};
	const auto& types = ScriptApi::Registry::Get().Types();
	CHECK(types.size() > 20);
	out << "\n## Global tables\n";
	for (const auto& type : types) if (type.isTable) list(type);
	out << "\n## Types\n";
	for (const auto& type : types) if (!type.isTable) list(type);
	CHECK(undocumented == 0);
	char* path = nullptr;
	size_t length = 0;
	if (_dupenv_s(&path, &length, "RAMY_SCRIPT_REFERENCE") == 0 && path) std::ofstream(path) << out.str();
	free(path);
}

// The whole editor in a hidden window, driven through ImGui's own input queue. Writes settings
// into the folder it runs in, so it runs only when asked: RAMY_EDITOR_SHOTS=<folder> (pictures as
// .ppm), RAMY_EDITOR_SCENE=<scene to open>
TEST_CASE("The editor starts, draws its panels, plays, stops and closes")
{
	char* folder = nullptr;
	size_t length = 0;
	if (_dupenv_s(&folder, &length, "RAMY_EDITOR_SHOTS") != 0 || !folder) return;
	const std::string shots = folder;
	free(folder);
	std::string sceneToOpen;
	if (_dupenv_s(&folder, &length, "RAMY_EDITOR_SCENE") == 0 && folder) sceneToOpen = folder;
	free(folder);

	EditorLog::Capture("ramy.log");
	auto app = std::make_unique<Application>();
	REQUIRE(app->Init());
	ImGui_ImplGlfw_CursorEnterCallback(app->GetWindow(), GLFW_TRUE);	// Or it reads where the real mouse is
	auto shot = [&](const char* name) { SavePicture(*app, shots + "/" + name + ".ppm"); };
	auto key = [](ImGuiKey k, bool ctrl = false) {
		ImGuiIO& io = ImGui::GetIO();
		if (ctrl) io.AddKeyEvent(ImGuiMod_Ctrl, true);
		io.AddKeyEvent(k, true);
		io.AddKeyEvent(k, false);
		if (ctrl) io.AddKeyEvent(ImGuiMod_Ctrl, false);
	};
	size_t objects = 0;
	int step = 0, wait = 0;
	app->onFrame = [&](int, Application& a) {
		if (wait-- > 0) return;
		SceneManager& scene = a.GetScene();
		EditorUI& ui = a.GetEditor();
		wait = 6;
		switch (step++) {
		case 0: wait = 30; break;
		case 1: shot("1_welcome"); key(ImGuiKey_F1); break;
		case 2: shot("2_shortcuts"); key(ImGuiKey_F1); break;
		case 3: ui.GetWindowState().isGraphicsSettingsOpen = true; if (!sceneToOpen.empty()) { ui.RequestSceneLoad(sceneToOpen); wait = 60; } break;
		case 4:
			objects = scene.GetObjects().size();
			CHECK_FALSE(scene.GetUndoManager().IsDirty());
			scene.SetSelectedIndex((int)objects - 1);
			ImGui::SetWindowFocus("Hierarchy");
			wait = 20;
			break;
		case 5: shot("3_selected"); key(ImGuiKey_D, true); break;
		case 6: CHECK(scene.GetObjects().size() > objects); CHECK(scene.GetUndoManager().IsDirty()); key(ImGuiKey_Z, true); break;
		case 7: CHECK(scene.GetObjects().size() == objects); CHECK_FALSE(scene.GetUndoManager().IsDirty()); key(ImGuiKey_F); break;
		case 8: ImGui::SetWindowFocus("Graphics Settings"); wait = 20; break;
		case 9: shot("4_graphics"); a.GetGraphicsSettings().renderScale = 0.6f; ImGui::SetWindowFocus("Console"); wait = 30; break;
		case 10: shot("5_scaled_console"); a.GetGraphicsSettings().renderScale = 1.0f; key(ImGuiKey_F5); wait = 30; break;
		case 11: shot("6_playing"); key(ImGuiKey_F5); wait = 10; break;
		case 12: CHECK(scene.GetObjects().size() == objects); key(ImGuiKey_F11); break;
		case 13: shot("7_viewport_only"); key(ImGuiKey_F11); wait = 10; break;
		case 14: ImGui::SetWindowFocus("Node Editor"); wait = 10; break;
		case 15: shot("8_back"); ImGui::SetWindowFocus("Hierarchy"); break;
		case 16: scene.SetSelectedIndex(0); key(ImGuiKey_D, true); break;
		case 17: glfwSetWindowShouldClose(a.GetWindow(), GLFW_TRUE); break;
		case 18: shot("9_unsaved"); scene.GetUndoManager().MarkSaved(); key(ImGuiKey_Escape); break;
		default: glfwSetWindowShouldClose(a.GetWindow(), GLFW_TRUE); break;
		}
		REQUIRE(step < 40);
	};
	app->Run();
	CHECK(step >= 19);
	app->Shutdown();
}

// Does what the tutorial in README.md says, with ImGui's mouse and keyboard, and takes its
// pictures: RAMY_TUTORIAL_SHOTS=<folder>
TEST_CASE("The tutorial works as written")
{
	const std::string shots = EnvironmentValue("RAMY_TUTORIAL_SHOTS");
	if (shots.empty()) return;
	EditorLog::Capture("ramy.log");
	auto app = std::make_unique<Application>();
	REQUIRE(app->Init());
	ImGui_ImplGlfw_CursorEnterCallback(app->GetWindow(), GLFW_TRUE);	// Or it reads where the real mouse is
	SceneManager& scene = app->GetScene();
	auto shot = [&](const char* name) { SavePicture(*app, shots + "/" + name + ".ppm"); };

	// One entry a frame; "rest" lets the picture settle
	std::vector<std::function<void()>> steps;
	auto then = [&](std::function<void()> f) { steps.push_back(std::move(f)); };
	auto rest = [&](int frames) { for (int i = 0; i < frames; i++) steps.push_back([] {}); };
	auto key = [&](ImGuiKey k) {
		then([k] { ImGui::GetIO().AddKeyEvent(k, true); });
		then([k] { ImGui::GetIO().AddKeyEvent(k, false); });
		rest(3);
	};
	auto moveTo = [](ImVec2 at) { ImGui::GetIO().AddMousePosEvent(at.x, at.y); };
	auto button = [](int b, bool down) { ImGui::GetIO().AddMouseButtonEvent(b, down); };
	// Presses at one place and lets go at another
	auto drag = [&](std::function<ImVec2()> from, std::function<ImVec2()> to) {
		then([=] { moveTo(from()); });
		rest(2);
		then([=] { button(0, true); });
		rest(1);
		for (int i = 1; i <= 8; i++) then([=] { moveTo(ImLerp(from(), to(), i / 8.0f)); });
		rest(2);
		then([=] { button(0, false); });
		rest(3);
	};
	auto click = [&](std::function<ImVec2()> at) {
		then([=] { moveTo(at()); });
		rest(2);
		then([=] { button(0, true); });
		then([=] { button(0, false); });
		rest(3);
	};
	// A point of a panel: in font sizes from its corner, or as a part of its size
	auto inPanel = [](const char* panel, float x, float y) {
		return std::function<ImVec2()>([=] {
			ImGuiWindow* w = ImGui::FindWindowByName(panel);
			REQUIRE(w);
			return w->Pos + ImVec2(x, y) * ImGui::GetFontSize();
		});
	};
	auto partOf = [](const char* panel, float x, float y) {
		return std::function<ImVec2()>([=] {
			ImGuiWindow* w = ImGui::FindWindowByName(panel);
			REQUIRE(w);
			return w->Pos + w->Size * ImVec2(x, y);
		});
	};
	auto node = [&](const char* type) -> GraphNode* {
		GraphNode* found = nullptr;
		for (GraphNode* n : scene.GetNodeGraph().GetNodes()) if (n->type == type) found = n; // The newest
		REQUIRE(found);
		return found;
	};
	auto pin = [&](const char* type, const char* name) {
		return std::function<ImVec2()>([=, &app] {
			Pin* p = node(type)->Output(name);
			if (!p) p = node(type)->Input(name);
			REQUIRE(p);
			ImVec2 at;
			REQUIRE(app->GetNodeEditor().GetPinScreenPos(p->id, at));
			return at;
		});
	};
	auto typeAndEnter = [&](const char* text) {
		then([=] { ImGui::GetIO().AddInputCharactersUTF8(text); });
		rest(3);
		key(ImGuiKey_Enter);
		rest(5);
	};
	auto linked = [&](const char* type, const char* input) { return scene.GetNodeGraph().IsPinLinked(node(type)->Input(input)->id); };
	auto look = [&](glm::vec3 target, float distance, float yaw, float pitch) {
		Camera& camera = app->GetCamera();
		camera.setYaw(yaw);
		camera.setPitch(pitch);
		camera.update();
		camera.Frame(target, distance);
	};
	auto row = [&](int index) { return inPanel("Hierarchy", 5.0f, 4.8f + 1.69f * index); };	// Of the Hierarchy
	const std::function<ImVec2()> execute = inPanel("Node Editor", 4.0f, 6.2f);

	rest(30);
	click(partOf("Welcome to RAMY", 0.9f, 0.95f));	// Empty scene
	// 1. An object, its handles, and moving it
	then([&] { REQUIRE(scene.FindObject("Cube")); scene.SetSelectedIndex(IndexOf(scene, scene.FindObject("Cube"))); ImGui::SetWindowFocus("Hierarchy"); });
	rest(40);
	then([&] { shot("1_window"); });
	// Every way to hide it and show it again: the eye in its row, the box in the Inspector, H
	auto visible = [&](bool expected, const char* how) {
		then([=, &scene] { INFO(std::string(how)); CHECK(scene.FindObject("Cube")->GetVisible() == expected); });
	};
	const std::function<ImVec2()> eye = [=] { return ImVec2(partOf("Hierarchy", 0.925f, 0.0f)().x, row(1)().y); };
	const std::function<ImVec2()> box = inPanel("Inspector", 1.35f, 2.9f);
	click(eye); visible(false, "eye"); click(eye); visible(true, "eye again");
	click(box); visible(false, "Inspector"); click(box); visible(true, "Inspector again");
	key(ImGuiKey_H); visible(false, "H, Inspector in front"); key(ImGuiKey_H); visible(true, "H again");
	click(row(1)); key(ImGuiKey_H); visible(false, "H, Hierarchy in front"); key(ImGuiKey_H); visible(true, "H again");

	// 2. Plane -> Perlin Noise -> Mesh Output
	then([&] {
		ImGui::SetWindowFocus("Node Editor");
		ImGuiDockNode* below = ImGui::FindWindowByName("Node Editor")->DockNode;
		ImGui::DockBuilderSetNodeSize(below->ID, ImVec2(below->Size.x, below->Size.y * 1.9f));
	});
	rest(20);
	drag(row(0), partOf("Node Editor", 0.04f, 0.27f));
	then([&] { shot("2_first_node"); CHECK(node("scene_object")); });
	rest(5);
	drag(pin("scene_object", "mesh"), partOf("Node Editor", 0.36f, 0.27f));
	rest(5);
	then([&] { shot("3_add_menu"); });
	typeAndEnter("perlin");
	then([&] {
		CHECK(linked("perlin_noise", "mesh"));
		GraphNode* n = node("perlin_noise");
		n->SetParamValue("amplitude", 14.0);
		n->SetParamValue("frequency", 2.5);
		n->SetParamValue("octaves", 6);
		n->SetParamValue("persistence", 0.4);
		n->SetParamValue("seed", 7);
	});
	rest(5);
	drag(pin("perlin_noise", "mesh"), partOf("Node Editor", 0.7f, 0.27f));
	typeAndEnter("mesh output");
	then([&] { CHECK(linked("mesh_output", "mesh")); shot("4_terrain_graph"); });
	click(execute);
	then([&] {
		glm::vec3 low, high;
		scene.FindObject("Plane")->GetWorldBounds(low, high);
		CHECK(high.y - low.y > 5.0f);
		scene.FindObject("Cube")->SetVisible(false);
		DirectionalLight* sun = scene.GetLights()[0]->GetDirectionalLight();
		*sun->GetPitchPtr() = 40.0f;
		*sun->GetYawPtr() = -110.0f;
		sun->UpdateDirectionFromEuler();
		look(glm::vec3(0.0f, 0.0f, 0.0f), 62.0f, -140.0f, -20.0f);
		scene.SetSelectedIndex(IndexOf(scene, scene.FindObject("Plane")));
	});
	rest(40);
	then([&] { shot("5_terrain"); });

	// 3. Two texture layers
	auto addLayer = [](GameObject* object, const char* file) -> TextureLayer& {
		TextureLayer layer;
		layer.texturePath = std::string("Assets/Textures/") + file;
		layer.texture = new Texture(layer.texturePath.c_str());
		REQUIRE(layer.texture->LoadTextureA());
		object->AddTextureLayer(layer);
		return object->GetTextureLayers().back();
	};
	then([&, addLayer] {
		GameObject* plane = scene.FindObject("Plane");
		addLayer(plane, "roads/grass_park.jpg").tiling = 20.0f;
		TextureLayer& rock = addLayer(plane, "terrain/rock/albedo.jpg");
		rock.tiling = 10.0f;
		rock.blendMode = LayerBlendMode::Slope;
		rock.slopeMin = 0.05f;
		rock.slopeMax = 0.15f;
	});
	rest(60);
	then([&] { shot("6_layers"); });

	// 4. Trees on it
	then([&] { scene.InstantiateModel("Assets/Models/Tree.obj", glm::vec3(0.0f, 6.0f, 0.0f)); });
	rest(100);
	then([&, addLayer] {
		GameObject* tree = scene.GetObjects()[scene.GetSelectedIndex()];
		REQUIRE(tree->GetChildren().size() == 2);
		tree->GetTransform().SetScale(glm::vec3(2.0f));
		// The parts come with a white layer: the textures go there
		for (GameObject* part : tree->GetChildren()) while (!part->GetTextureLayers().empty()) part->RemoveTextureLayer(0);
		addLayer(tree->GetChildren()[0], "Tree/bark_0021.jpg");
		addLayer(tree->GetChildren()[1], "Tree/DB2X2_L01.png");
		scene.SetSelectedIndex(IndexOf(scene, tree->GetChildren()[1]));
		look(glm::vec3(0.0f, 9.0f, 0.0f), 14.0f, -140.0f, -14.0f);
		ImGui::SetWindowFocus("Hierarchy");
	});
	rest(40);
	then([&] {
		shot("7_tree");
		GameObject* tree = scene.GetObjects()[scene.GetSelectedIndex()]->GetParent();
		tree->SetVisible(false);
		scene.SetSelectedIndex(IndexOf(scene, tree));
		ImGui::SetWindowFocus("Node Editor");
	});
	for (int i = 0; i < 2; i++) click(inPanel("Node Editor", 23.8f, 6.2f));	// Zoom out
	drag(pin("perlin_noise", "mesh"), partOf("Node Editor", 0.62f, 0.6f));
	typeAndEnter("scatter");
	then([&] { CHECK(linked("scatter", "surface")); node("scatter")->SetParamValue("count", 150); node("scatter")->SetParamValue("seed", 3); });
	drag(pin("scatter", "points"), partOf("Node Editor", 0.82f, 0.6f));
	typeAndEnter("spawn");
	then([&] { CHECK(linked("spawn_instances", "points")); });
	drag(row(2), partOf("Node Editor", 0.1f, 0.75f));
	rest(5);
	drag(pin("scene_object", "object"), pin("spawn_instances", "objects"));
	then([&] { CHECK(linked("spawn_instances", "objects")); });
	click(inPanel("Node Editor", 20.0f, 6.2f));	// Arrange
	rest(5);
	click(partOf("Node Editor", 0.03f, 0.93f));	// Nothing selected
	click(inPanel("Node Editor", 16.0f, 6.2f));	// Frame
	rest(5);
	then([&] { shot("8_forest_graph"); });
	click(execute);
	then([&] { CHECK(!scene.GetInstancedGroups().empty()); look(glm::vec3(0.0f, 2.0f, 0.0f), 60.0f, -125.0f, -19.0f); scene.SetSelectedIndex(-1); });
	key(ImGuiKey_F11);
	rest(60);
	then([&] { shot("9_forest"); });
	key(ImGuiKey_F11);
	rest(5);

	// 5. Walking through it
	then([&] {
		scene.FindObject("Plane")->AddComponent<MeshCollider>();	// What the player walks on
		scene.CreateGameObject("Player", glm::vec3(5.0f, 1.06f, 20.0f));
		ImGui::SetWindowFocus("Hierarchy");
	});
	key(ImGuiKey_F5);
	key(ImGuiKey_F11);
	then([&] { app->GetEditor().GetWindowState().pendingTabSwitch = 1; });
	rest(400);
	then([&] {
		const glm::vec3 at = scene.FindObject("Player")->GetTransform().GetPosition();
		MESSAGE("player " << at.x << " " << at.y << " " << at.z);
		CHECK(at.y > -4.0f);	// On the land, not through it
		shot("10_play");
	});
	key(ImGuiKey_F5);
	rest(5);
	then([&] { glfwSetWindowShouldClose(app->GetWindow(), GLFW_TRUE); scene.GetUndoManager().MarkSaved(); });

	size_t next = 0;
	app->onFrame = [&](int, Application&) { if (next < steps.size()) steps[next++](); };
	app->Run();
	CHECK(next == steps.size());
	app->Shutdown();
}
#endif
