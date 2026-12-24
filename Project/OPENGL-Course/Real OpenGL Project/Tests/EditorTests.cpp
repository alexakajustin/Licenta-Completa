#ifdef RUN_UNIT_TESTS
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
#include "Scene/SceneManager.h"
#include "Scene/SceneSerializer.h"
#include "imgui.h"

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
	auto shot = [&](const char* name) {
		int w, h;
		glfwGetFramebufferSize(app->GetWindow(), &w, &h);
		std::vector<unsigned char> pixels((size_t)w * h * 3);
		glPixelStorei(GL_PACK_ALIGNMENT, 1);
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		glReadBuffer(GL_BACK);
		glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, pixels.data());
		std::ofstream out(shots + "/" + name + ".ppm", std::ios::binary);
		out << "P6\n" << w << " " << h << "\n255\n";
		for (int y = h - 1; y >= 0; y--) out.write((const char*)&pixels[(size_t)y * w * 3], w * 3);
	};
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
#endif
