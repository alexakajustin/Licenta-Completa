#include "Editor/EditorUI.h"
#include "Application.h"
#include "Core/InputHandler.h"
#include "External Libs/ImGUI/imgui_internal.h"

#include "Scene/SceneManager.h"
#include "Lighting/LightObject.h"
#include "Scene/WorldStreamerComponent.h"
#include "Scene/LuaScriptComponent.h"
#include "Scene/GameObject.h"
#include "Rendering/PrimitiveGenerator.h"
#include "Rendering/Material.h"
#include "Core/Camera.h"
#include "Nodes/NodeGraph.h"
#include "Nodes/NodeRegistry.h"
#include "Scene/SceneSerializer.h"
#include "Scene/UndoActions.h"
#include "Editor/EditorUndo.h"
#include "Scene/Planet.h"
#include "Scene/Player.h"
#include "External Libs/nlohmann/json.hpp"
#include "Scene/BoxCollider.h"
#include "Scene/MeshCollider.h"
#include "Scene/CapsuleCollider.h"
#include "Scene/RigidBody.h"
#include "Scene/AudioSource.h"
#include <filesystem>
#include <set>
#include <cstring>
#include <algorithm>
#include <cstring>

#include <GL/glew.h>

#include <GLFW/glfw3.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <filesystem>
#include "Editor/ScriptReference.h"

EditorUI::EditorUI()
{
}

EditorUI::~EditorUI()
{
	if (previewFBO) glDeleteFramebuffers(1, &previewFBO);
	if (previewTexture) glDeleteTextures(1, &previewTexture);
	if (previewDepth) glDeleteRenderbuffers(1, &previewDepth);
	if (previewSphere) { previewSphere->ClearMesh(); delete previewSphere; }
}

void EditorUI::InitMaterialPreview()
{
	// Create FBO
	glGenFramebuffers(1, &previewFBO);
	glBindFramebuffer(GL_FRAMEBUFFER, previewFBO);

	glGenTextures(1, &previewTexture);
	glBindTexture(GL_TEXTURE_2D, previewTexture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, PREVIEW_SIZE, PREVIEW_SIZE, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, previewTexture, 0);

	glGenRenderbuffers(1, &previewDepth);
	glBindRenderbuffer(GL_RENDERBUFFER, previewDepth);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT, PREVIEW_SIZE, PREVIEW_SIZE);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, previewDepth);

	glBindFramebuffer(GL_FRAMEBUFFER, 0);

	// Shader
	previewShader.CreateFromFiles("Shaders/materialPreview.vert", "Shaders/materialPreview.frag");

	// Sphere mesh
	previewSphere = PrimitiveGenerator::CreateSphere(32, 32);

	previewInitialized = true;
}

void EditorUI::RenderMaterialPreview(float specular, float shininess, glm::vec3 color, Texture* diffuse, Texture* normal, glm::vec2 tiling, glm::vec2 offset)
{
	if (!previewInitialized) InitMaterialPreview();
	if (!previewSphere || previewShader.GetShaderID() == 0) return;

	// Save GL state
	GLint oldFBO, oldViewport[4], oldProgram;
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &oldFBO);
	glGetIntegerv(GL_VIEWPORT, oldViewport);
	glGetIntegerv(GL_CURRENT_PROGRAM, &oldProgram);
	GLboolean oldCullFace = glIsEnabled(GL_CULL_FACE);
	GLboolean oldDepthTest = glIsEnabled(GL_DEPTH_TEST);

	// Render sphere to FBO
	glBindFramebuffer(GL_FRAMEBUFFER, previewFBO);
	glViewport(0, 0, PREVIEW_SIZE, PREVIEW_SIZE);
	glClearColor(0.12f, 0.12f, 0.12f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	glEnable(GL_DEPTH_TEST);
	glEnable(GL_CULL_FACE);

	previewShader.UseShader();
	GLuint shaderID = previewShader.GetShaderID();

	glm::mat4 proj = glm::perspective(glm::radians(45.0f), 1.0f, 0.1f, 100.0f);
	glm::mat4 view = glm::lookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f), glm::vec3(0, 1, 0));
	glm::mat4 model = glm::mat4(1.0f);

	glUniformMatrix4fv(previewShader.GetProjectionLocation(), 1, GL_FALSE, glm::value_ptr(proj));
	glUniformMatrix4fv(previewShader.GetViewLocation(), 1, GL_FALSE, glm::value_ptr(view));
	glUniformMatrix4fv(previewShader.GetModelLocation(), 1, GL_FALSE, glm::value_ptr(model));

	glUniform1f(glGetUniformLocation(shaderID, "specularIntensity"), specular);
	glUniform1f(glGetUniformLocation(shaderID, "shininess"), shininess);
	glUniform3f(glGetUniformLocation(shaderID, "materialColor"), color.r, color.g, color.b);

	// Bind diffuse texture
	bool hasDiff = (diffuse != nullptr && diffuse->GetTextureID() != 0);
	glUniform1i(glGetUniformLocation(shaderID, "hasDiffuse"), hasDiff ? 1 : 0);
	glUniform1i(glGetUniformLocation(shaderID, "diffuseMap"), 0);
	if (hasDiff) {
		glActiveTexture(GL_TEXTURE0);
		glBindTexture(GL_TEXTURE_2D, diffuse->GetTextureID());
	}

	// Bind normal map
	bool hasNorm = (normal != nullptr && normal->GetTextureID() != 0);
	glUniform1i(glGetUniformLocation(shaderID, "hasNormal"), hasNorm ? 1 : 0);
	glUniform1i(glGetUniformLocation(shaderID, "normalMap"), 1);
	if (hasNorm) {
		glActiveTexture(GL_TEXTURE1);
		glBindTexture(GL_TEXTURE_2D, normal->GetTextureID());
	}
	
	glUniform2f(glGetUniformLocation(shaderID, "tiling"), tiling.x, tiling.y);
	glUniform2f(glGetUniformLocation(shaderID, "offset"), offset.x, offset.y);

	previewSphere->RenderMesh();

	// Restore GL state
	glActiveTexture(GL_TEXTURE0);
	glBindFramebuffer(GL_FRAMEBUFFER, oldFBO);
	glViewport(oldViewport[0], oldViewport[1], oldViewport[2], oldViewport[3]);
	glUseProgram(oldProgram);
	if (oldCullFace) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
	if (oldDepthTest) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
}

void EditorUI::DrawVec2Control(const std::string& label, float& v1, float& v2, const std::string& label1, const std::string& label2, float resetValue, float speed)
{
	ImGui::PushID(label.c_str());

	ImGui::Text(label.c_str());
	ImGui::SameLine(70.0f);

	float totalWidth = ImGui::GetContentRegionAvail().x;
	float inputWidth = (totalWidth - 5.0f) / 2.0f;

	ImGui::PushItemWidth(inputWidth);

	// Val 1
	ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.4f, 0.4f, 1.0f));
	std::string fmt1 = label1 + ":%.4f";
	ImGui::DragFloat("##V1", &v1, speed, 0.0f, 0.0f, fmt1.c_str());
	ImGui::PopStyleColor();
	if (ImGui::IsItemClicked(1)) v1 = resetValue;

	ImGui::SameLine(0, 5);

	// Val 2
	ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.4f, 1.0f, 0.4f, 1.0f));
	std::string fmt2 = label2 + ":%.4f";
	ImGui::DragFloat("##V2", &v2, speed, 0.0f, 0.0f, fmt2.c_str());
	ImGui::PopStyleColor();
	if (ImGui::IsItemClicked(1)) v2 = resetValue;

	ImGui::PopItemWidth();
	ImGui::PopID();
}

bool EditorUI::DrawVec3Control(const std::string& label, glm::vec3& values, float resetValue, float speed)
{
	bool changed = false;
	ImGui::PushID(label.c_str());

	ImGui::Text(label.c_str());
	ImGui::SameLine(70.0f);
	
	// Calculate width AFTER indenting, so elements fit perfectly without overflowing
	float totalWidth = ImGui::GetContentRegionAvail().x;
	float inputWidth = (totalWidth - 10.0f) / 3.0f; // 2 spacing gaps of 5px
	
	ImGui::PushItemWidth(inputWidth);
	
	// X
	ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.4f, 0.4f, 1.0f));
	if (ImGui::DragFloat("##X", &values.x, speed, 0.0f, 0.0f, "X:%.4f")) changed = true;
	ImGui::PopStyleColor();
	if (ImGui::IsItemClicked(1)) { values.x = resetValue; changed = true; }
	
	ImGui::SameLine(0, 5);
	
	// Y
	ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.4f, 1.0f, 0.4f, 1.0f));
	if (ImGui::DragFloat("##Y", &values.y, speed, 0.0f, 0.0f, "Y:%.4f")) changed = true;
	ImGui::PopStyleColor();
	if (ImGui::IsItemClicked(1)) { values.y = resetValue; changed = true; }
	
	ImGui::SameLine(0, 5);
	
	// Z
	ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.4f, 0.4f, 1.0f, 1.0f));
	if (ImGui::DragFloat("##Z", &values.z, speed, 0.0f, 0.0f, "Z:%.4f")) changed = true;
	ImGui::PopStyleColor();
	if (ImGui::IsItemClicked(1)) { values.z = resetValue; changed = true; }

	ImGui::PopItemWidth();
	ImGui::PopID();

	return changed;
}

void EditorUI::HandleAssetDrop(SceneManager& scene, glm::vec3 spawnPos)
{
	const ImGuiPayload* payload = nullptr;
	bool isAsset = false;
	bool isMaterial = false;

	if (payload = ImGui::AcceptDragDropPayload("ASSET_PATH")) isAsset = true;
	else if (payload = ImGui::AcceptDragDropPayload("MATERIAL_PATH")) isMaterial = true;

	if (payload) {
		const char* pathStr = (const char*)payload->Data;
		std::filesystem::path path(pathStr);
		std::string ext = path.extension().string();
		for (auto& c : ext) c = tolower(c);

		if (isAsset && (ext == ".obj" || ext == ".fbx" || ext == ".dae" || ext == ".gltf" || ext == ".glb")) {
			scene.InstantiateModel(path, spawnPos);
		}
		else if (isMaterial || ext == ".mat") {
			Material* loadedMat = Material::LoadFromFile(pathStr);
			if (loadedMat) {
				int sel = scene.GetSelectedIndex();
				if (sel >= 0 && sel < (int)scene.GetObjects().size()) {
					scene.GetObjects()[sel]->SetMaterial(loadedMat);
				}
			}
		}
	}
}

// =====================================================================
// Explicit Undo Helpers for Discrete Operations
// =====================================================================

void EditorUI::SnapshotBeforeChange(SceneManager& scene)
{
	int selObj = scene.GetSelectedIndex();
	int selLight = scene.GetSelectedLightIndex();
	auto& objects = scene.GetObjects();
	auto& lights = scene.GetLights();

	discreteSnapshotObj = nullptr;
	discreteSnapshotLight = nullptr;
	discreteBeforeSnapshot.clear();

	if (selObj >= 0 && selObj < (int)objects.size()) {
		discreteSnapshotObj = objects[selObj];
		discreteBeforeSnapshot = SceneSerializer::SnapshotObject(discreteSnapshotObj);
	}
	else if (selLight >= 0 && selLight < (int)lights.size()) {
		discreteSnapshotLight = lights[selLight];
		discreteBeforeSnapshot = SceneSerializer::SnapshotLight(discreteSnapshotLight);
	}
}

void EditorUI::CommitChange(SceneManager& scene, const std::string& desc)
{
	if (discreteSnapshotObj) {
		std::string afterSnapshot = SceneSerializer::SnapshotObject(discreteSnapshotObj);
		if (afterSnapshot != discreteBeforeSnapshot) {
			scene.GetUndoManager().PushAction(std::make_unique<InspectorObjectAction>(
				&scene, discreteSnapshotObj, discreteBeforeSnapshot, afterSnapshot, desc));
		}
	}
	else if (discreteSnapshotLight) {
		std::string afterSnapshot = SceneSerializer::SnapshotLight(discreteSnapshotLight);
		if (afterSnapshot != discreteBeforeSnapshot) {
			scene.GetUndoManager().PushAction(std::make_unique<InspectorLightAction>(
				&scene, discreteSnapshotLight, discreteBeforeSnapshot, afterSnapshot, desc));
		}
	}
	discreteSnapshotObj = nullptr;
	discreteSnapshotLight = nullptr;
	discreteBeforeSnapshot.clear();
}

void EditorUI::WindowState::CheckMaximize(int windowID)
{
	// Detect double click on title bar
	if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
	{
		ImVec2 mousePos = ImGui::GetIO().MousePos;
		ImVec2 windowPos = ImGui::GetWindowPos();
		float titleBarHeight = ImGui::GetTextLineHeightWithSpacing();

		// Check if click was in the title bar area
		if (mousePos.y >= windowPos.y && mousePos.y <= windowPos.y + titleBarHeight)
		{
			if (maximizedWindowID == windowID)
				maximizedWindowID = -1; // Minimize
			else
				maximizedWindowID = windowID; // Maximize
		}
	}
}


void EditorUI::UpdateLayoutLogic()
{
	if (ImGui::GetIO().DisplaySize.x <= 0) return;
	if (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_NoMouse) return; // Disable layout changes while scene is focused
	if (windowState.maximizedWindowID != -1) return; // Disable splitters while maximized
	if (ImGui::IsDragDropActive()) { // Disable splitters while dragging items
		windowState.activeSplitterID = -1;
		return;
	}

	// Universal Fix: If any ImGui widget is active (slider, scrollbar, etc.), ignore splitters
	if (ImGui::IsAnyItemActive() && windowState.activeSplitterID == -1) return;

	// Layout math is relative to the main window; ImGui mouse is in desktop coordinates (multi-viewport)
	ImVec2 mousePos = ImVec2(ImGui::GetIO().MousePos.x - ImGui::GetMainViewport()->Pos.x, ImGui::GetIO().MousePos.y - ImGui::GetMainViewport()->Pos.y);
	bool mousePressed = ImGui::IsMouseDown(0);
	float winWidth = ImGui::GetIO().DisplaySize.x;
	float winHeight = ImGui::GetIO().DisplaySize.y;
	float menuHeight = ImGui::GetFrameHeight(); // Use accurate frame height
	float contentHeight = winHeight - menuHeight;

	// Occlusion check: Are we hovering over a floating window (not tiled)?
	ImGuiWindow* hovered = GImGui->HoveredWindow;
	bool occluded = false;
	if (hovered != nullptr) {
		const char* name = hovered->Name;
		bool isTiled = (strcmp(name, "Scene") == 0 || strcmp(name, "Scene Hierarchy") == 0 || 
					    strcmp(name, "Inspector") == 0 || strcmp(name, "Project") == 0 || 
					    strcmp(name, "Node Editor") == 0 || strcmp(name, "CPU Debug") == 0 ||
						strcmp(name, "Scene Viewport") == 0); // Include internal names if any
		
		// If hovering something that isn't a tiled panel, it occludes the splitters
		if (!isTiled) occluded = true;
	}



	// Handle Dragging
	if (windowState.activeSplitterID != -1) {
		if (!mousePressed) {
			windowState.activeSplitterID = -1;
		} else {
			if (windowState.activeSplitterID == 0) { // SplitX1
				windowState.leftWidth = mousePos.x;
				float minX = windowState.minPanelWidth;
				float maxX = winWidth - windowState.rightWidth - windowState.minPanelWidth;
				if (windowState.leftWidth < minX) windowState.leftWidth = minX;
				if (windowState.leftWidth > maxX) windowState.leftWidth = maxX;
			}
			else if (windowState.activeSplitterID == 1) { // SplitX2
				float rightX = mousePos.x;
				float minX = windowState.leftWidth + windowState.minPanelWidth;
				float maxX = winWidth - windowState.minPanelWidth;
				if (rightX < minX) rightX = minX;
				if (rightX > maxX) rightX = maxX;
				windowState.rightWidth = winWidth - rightX;
			}
			else if (windowState.activeSplitterID == 2) { // SplitY_L
				windowState.leftHeightRatio = (mousePos.y - menuHeight) / contentHeight;
				float minY = windowState.minPanelHeight / contentHeight;
				float maxY = 1.0f - minY;
				if (windowState.leftHeightRatio < minY) windowState.leftHeightRatio = minY;
				if (windowState.leftHeightRatio > maxY) windowState.leftHeightRatio = maxY;
			}
			else if (windowState.activeSplitterID == 3) { // SplitY_M
				windowState.midHeightRatio = (mousePos.y - menuHeight) / contentHeight;
				float minY = windowState.minPanelHeight / contentHeight;
				float maxY = 1.0f - minY;
				if (windowState.midHeightRatio < minY) windowState.midHeightRatio = minY;
				if (windowState.midHeightRatio > maxY) windowState.midHeightRatio = maxY;
			}
			else if (windowState.activeSplitterID == 4) { // SplitY_R
				windowState.rightHeightRatio = (mousePos.y - menuHeight) / contentHeight;
				float minY = windowState.minPanelHeight / contentHeight;
				float maxY = 1.0f - minY;
				if (windowState.rightHeightRatio < minY) windowState.rightHeightRatio = minY;
				if (windowState.rightHeightRatio > maxY) windowState.rightHeightRatio = maxY;
			}
		}
	}

	// Handle Hit-Testing (only if not already dragging and NOT occluded)
	if (windowState.activeSplitterID == -1 && mousePressed && !occluded) {
		float hitBuffer = 2.0f; // Don't allow hits right at the menu border

		// SplitX1
		if (abs(mousePos.x - windowState.leftWidth) < 5.0f && mousePos.y > menuHeight + hitBuffer) windowState.activeSplitterID = 0;
		// SplitX2
		else if (abs(mousePos.x - (winWidth - windowState.rightWidth)) < 5.0f && mousePos.y > menuHeight + hitBuffer) windowState.activeSplitterID = 1;
		// SplitY_L (Left Column)
		else if (mousePos.x < windowState.leftWidth && abs(mousePos.y - (menuHeight + contentHeight * windowState.leftHeightRatio)) < 5.0f) windowState.activeSplitterID = 2;
		// SplitY_M (Middle Column)
		else if (mousePos.x > windowState.leftWidth && mousePos.x < (winWidth - windowState.rightWidth) && 
				 abs(mousePos.y - (menuHeight + contentHeight * windowState.midHeightRatio)) < 5.0f) windowState.activeSplitterID = 3;
		// SplitY_R (Right Column)
		else if (mousePos.x > (winWidth - windowState.rightWidth) && 
				 abs(mousePos.y - (menuHeight + contentHeight * windowState.rightHeightRatio)) < 5.0f) windowState.activeSplitterID = 4;
	}

}

void EditorUI::UpdateLayoutVisual()
{
	if (windowState.maximizedWindowID != -1) return; // Hide splitters while maximized
	if (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_NoMouse) return; // Hide everything while scene is focused
	if (ImGui::IsDragDropActive()) return; // Hide splitters while dragging items
	if (ImGui::IsAnyItemActive() && windowState.activeSplitterID == -1) return; // Hide while interacting with widgets

	ImVec2 displaySize = ImGui::GetIO().DisplaySize;
	float winWidth = displaySize.x;
	float winHeight = displaySize.y;
	float menuHeight = ImGui::GetFrameHeight();
	float contentHeight = winHeight - menuHeight;
	// Layout math is relative to the main window; ImGui mouse/draw lists are in desktop coordinates (multi-viewport)
	const ImVec2 vpOrigin = ImGui::GetMainViewport()->Pos;
	ImVec2 mousePos = ImVec2(ImGui::GetIO().MousePos.x - vpOrigin.x, ImGui::GetIO().MousePos.y - vpOrigin.y);
	ImDrawList* fgDraw = ImGui::GetForegroundDrawList();
	const int splitterVtxStart = fgDraw->VtxBuffer.Size;

	float hitBuffer = 2.0f; // Visual safe zone

	// Occlusion check for visuals
	ImGuiWindow* hoveredWindow = GImGui->HoveredWindow;
	bool occluded = false;
	if (hoveredWindow != nullptr) {
		const char* name = hoveredWindow->Name;
		bool isTiled = (strcmp(name, "Scene") == 0 || strcmp(name, "Scene Hierarchy") == 0 || 
					    strcmp(name, "Inspector") == 0 || strcmp(name, "Project") == 0 || 
					    strcmp(name, "Node Editor") == 0 || strcmp(name, "CPU Debug") == 0);
		if (!isTiled) occluded = true;
	}

	// Cursor and Highlights
	int hoverID = -1;
	if (windowState.activeSplitterID == -1 && !occluded) {

		if (abs(mousePos.x - windowState.leftWidth) < 5.0f && mousePos.y > menuHeight + hitBuffer) hoverID = 0;
		else if (abs(mousePos.x - (winWidth - windowState.rightWidth)) < 5.0f && mousePos.y > menuHeight + hitBuffer) hoverID = 1;
		else if (mousePos.x < windowState.leftWidth && abs(mousePos.y - (menuHeight + contentHeight * windowState.leftHeightRatio)) < 5.0f) hoverID = 2;
		else if (mousePos.x > windowState.leftWidth && mousePos.x < (winWidth - windowState.rightWidth) && 
				 abs(mousePos.y - (menuHeight + contentHeight * windowState.midHeightRatio)) < 5.0f) hoverID = 3;
		else if (mousePos.x > (winWidth - windowState.rightWidth) && 
				 abs(mousePos.y - (menuHeight + contentHeight * windowState.rightHeightRatio)) < 5.0f) hoverID = 4;
	} else {

		hoverID = windowState.activeSplitterID;
	}

	if (hoverID == 0 || hoverID == 1) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
	else if (hoverID == 2 || hoverID == 3 || hoverID == 4) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);

	// Highlight Active/Hovered

	ImU32 highlightColor = ImGui::GetColorU32(windowState.activeSplitterID != -1 ? ImVec4(0.6f, 0.3f, 0.8f, 1.0f) : ImVec4(0.6f, 0.3f, 0.8f, 0.5f));
	if (hoverID == 0) fgDraw->AddRectFilled(ImVec2(windowState.leftWidth - 2, menuHeight + hitBuffer), ImVec2(windowState.leftWidth + 2, winHeight), highlightColor);
	if (hoverID == 1) fgDraw->AddRectFilled(ImVec2(winWidth - windowState.rightWidth - 2, menuHeight + hitBuffer), ImVec2(winWidth - windowState.rightWidth + 2, winHeight), highlightColor);
	if (hoverID == 2) fgDraw->AddRectFilled(ImVec2(0, menuHeight + contentHeight * windowState.leftHeightRatio - 2), ImVec2(windowState.leftWidth, menuHeight + contentHeight * windowState.leftHeightRatio + 2), highlightColor);
	if (hoverID == 3) fgDraw->AddRectFilled(ImVec2(windowState.leftWidth, menuHeight + contentHeight * windowState.midHeightRatio - 2), ImVec2(winWidth - windowState.rightWidth, menuHeight + contentHeight * windowState.midHeightRatio + 2), highlightColor);
	if (hoverID == 4) fgDraw->AddRectFilled(ImVec2(winWidth - windowState.rightWidth, menuHeight + contentHeight * windowState.rightHeightRatio - 2), ImVec2(winWidth, menuHeight + contentHeight * windowState.rightHeightRatio + 2), highlightColor);

	// Highlights were drawn in main-window space: move them to desktop space
	for (int vi = splitterVtxStart; vi < fgDraw->VtxBuffer.Size; vi++) { fgDraw->VtxBuffer[vi].pos.x += vpOrigin.x; fgDraw->VtxBuffer[vi].pos.y += vpOrigin.y; }

}




void EditorUI::Render(SceneManager& scene, const glm::mat4& projection, const glm::mat4& view, const glm::vec3& cameraPos, GLuint sceneTextureID, Camera* camera, const InputHandler* inputHandler, GLuint gameTextureID, bool isPlaying)
{
	int bufferWidth, bufferHeight;
	glfwGetFramebufferSize(glfwGetCurrentContext(), &bufferWidth, &bufferHeight);

	RenderHierarchy(scene, bufferHeight, camera);
	RenderViewport(scene, projection, view, cameraPos, sceneTextureID, camera, inputHandler, gameTextureID, isPlaying);
	RenderInspector(scene, bufferWidth, bufferHeight);

	TrackSettingsHistory(scene);

	// === Global Undo/Redo (works from ANY window) ===
	if (!ImGui::GetIO().WantTextInput) { // Don't intercept when typing in text fields
		if (ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z)) {
			scene.GetUndoManager().Undo();
		}
		if (ImGui::GetIO().KeyCtrl && ImGui::GetIO().KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z)) {
			scene.GetUndoManager().Redo();
		}
		if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y)) {
			scene.GetUndoManager().Redo();
		}
	}
}



void EditorUI::UpdateViewportMetadata()
{
	ImVec2 displaySize = ImGui::GetIO().DisplaySize;
	float winWidth = displaySize.x;
	float winHeight = displaySize.y;
	float menuHeight = ImGui::GetFrameHeight();

	// Scene Viewport (to update metadata)
	ImVec2 pos(windowState.leftWidth, menuHeight);
	ImVec2 size(winWidth - windowState.leftWidth - windowState.rightWidth, (winHeight - menuHeight) * windowState.midHeightRatio);

	if (windowState.maximizedWindowID == 1) { // Scene Maximized
		pos = ImVec2(0, menuHeight);
		size = ImVec2(winWidth, winHeight - menuHeight);
	} else if (windowState.maximizedWindowID != -1) { // Something ELSE is maximized
		return; // Completely skip the Scene window
	}

	ImGui::SetNextWindowPos(ImVec2(pos.x + ImGui::GetMainViewport()->Pos.x, pos.y + ImGui::GetMainViewport()->Pos.y), ImGuiCond_Always);
	ImGui::SetNextWindowSize(size, ImGuiCond_Always);
	ImGuiWindowFlags windowFlags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoTitleBar;

	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
	bool viewportHostOpen = ImGui::Begin("##ViewportHost", nullptr, windowFlags);
	ImGui::PopStyleVar();

	if (viewportHostOpen)
	{
		windowState.CheckMaximize(1); // Scene ID = 1

		ImVec2 panelSize = ImGui::GetContentRegionAvail();
		// We no longer calculate viewportPos and viewportSize here because they don't account for the TabBar.
		// They are updated properly inside RenderViewport, meaning input will use 1-frame delayed (but accurate) positions.
		viewportHovered = ImGui::IsWindowHovered();
	}
	ImGui::End();
}


void EditorUI::RenderMainMenuBar(SceneManager& scene, NodeGraph& nodeGraph, Camera* camera, bool isPlaying)
{
	glm::vec3 spawnPos = camera ? camera->getCameraPosition() + camera->getCameraDirection() * 10.0f : glm::vec3(0.0f);
	if (ImGui::BeginMainMenuBar())
	{
		if (ImGui::BeginMenu("File"))
		{
			if (ImGui::MenuItem("New Scene"))
			{
				pendingSceneAction = SceneAction::New;
			}
			if (ImGui::MenuItem("Save Scene"))
			{
				std::string path = SceneSerializer::SaveFileDialog();
				if (!path.empty())
				{
					pendingSceneAction = SceneAction::Save;
					pendingScenePath = path;
				}
			}
			if (ImGui::MenuItem("Load Scene"))
			{
				std::string path = SceneSerializer::OpenFileDialog();
				if (!path.empty())
				{
					pendingSceneAction = SceneAction::Load;
					pendingScenePath = path;
				}
			}
			ImGui::Separator();
			if (ImGui::MenuItem("Exit", "Alt+F4")) { glfwSetWindowShouldClose(glfwGetCurrentContext(), true); }
			ImGui::EndMenu();
		}

		if (ImGui::BeginMenu("Edit"))
		{
			std::string undoLabel = scene.GetUndoManager().CanUndo() 
				? "Undo " + scene.GetUndoManager().GetUndoDescription() 
				: "Undo";
			std::string redoLabel = scene.GetUndoManager().CanRedo() 
				? "Redo " + scene.GetUndoManager().GetRedoDescription() 
				: "Redo";

			if (ImGui::MenuItem(undoLabel.c_str(), "Ctrl+Z", false, scene.GetUndoManager().CanUndo()))
			{
				scene.GetUndoManager().Undo();
			}
			if (ImGui::MenuItem(redoLabel.c_str(), "Ctrl+Shift+Z", false, scene.GetUndoManager().CanRedo()))
			{
				scene.GetUndoManager().Redo();
			}
			ImGui::EndMenu();
		}

		if (ImGui::BeginMenu("GameObject"))
		{
			if (ImGui::MenuItem("Create Empty")) { scene.CreateGameObject("Empty Object", spawnPos); }
			ImGui::Separator();
			if (ImGui::MenuItem("3D Object -> Plane")) { scene.CreateGameObject("Plane", spawnPos); }
			if (ImGui::MenuItem("3D Object -> Cube")) { scene.CreateGameObject("Cube", spawnPos); }
			if (ImGui::MenuItem("3D Object -> Sphere")) { scene.CreateGameObject("Sphere", spawnPos); }
			if (ImGui::MenuItem("3D Object -> Planet")) { scene.CreateGameObject("Planet", spawnPos); }
			ImGui::Separator();
			if (ImGui::BeginMenu("Light"))
			{
				if (ImGui::MenuItem("Point Light")) { scene.CreateLight(LightType::Point, spawnPos); }
				if (ImGui::MenuItem("Spot Light")) { scene.CreateLight(LightType::Spot, spawnPos); }
				ImGui::EndMenu();
			}
			ImGui::EndMenu();
		}

		if (ImGui::BeginMenu("Window"))
		{
			ImGui::MenuItem("Scene Hierarchy", nullptr, &windowState.isHierarchyOpen);
			ImGui::MenuItem("Inspector", nullptr, &windowState.isInspectorOpen);
			ImGui::MenuItem("Project (Asset Browser)", nullptr, &windowState.isAssetBrowserOpen);
			ImGui::MenuItem("Node Editor", nullptr, &windowState.isNodeEditorOpen);
			ImGui::MenuItem("Node Builder", nullptr, &windowState.isNodeBuilderOpen);
			ImGui::MenuItem("Script Editor", nullptr, &windowState.isScriptEditorOpen);
			ImGui::Separator();
			ImGui::MenuItem("Debug Overlay", nullptr, &windowState.isDebugOverlayOpen);
			ImGui::Separator();
			ImGui::MenuItem("Graphics Settings", nullptr, &windowState.isGraphicsSettingsOpen);
			
			if (ImGui::BeginMenu("Layout"))
			{
				if (ImGui::MenuItem("Reset Layout"))
				{
					windowState.isHierarchyOpen = true;
					windowState.isInspectorOpen = true;
					windowState.isAssetBrowserOpen = true;
					windowState.isNodeEditorOpen = true;
					windowState.isDebugOverlayOpen = true;

					windowState.leftWidth = 260.0f;
					windowState.rightWidth = 450.0f;
					windowState.leftHeightRatio = 0.4f;
					windowState.midHeightRatio = 0.75f;
					windowState.rightHeightRatio = 0.75f;

					windowState.forceLayout = true;
				}
				ImGui::EndMenu();
			}
			ImGui::EndMenu();
		}

		if (ImGui::BeginMenu("Templates"))
		{
			// Nodes by type id, links by pin key
			auto add = [&](const char* type, float x, float y) -> GraphNode* {
				GraphNode* n = NodeRegistry::Create(type, nodeGraph);
				n->editorPos = glm::vec2(x, y);
				nodeGraph.AddNode(n);
				return n;
			};
			auto link = [&](GraphNode* a, const char* out, GraphNode* b, const char* in) {
				Pin* o = a ? a->Output(out) : nullptr;
				Pin* i = b ? b->Input(in) : nullptr;
				if (o && i) nodeGraph.AddLink(o->id, i->id);
			};
			// The first scene object whose name matches one of these (exact, or followed by a space)
			auto findObject = [&](std::initializer_list<const char*> names) -> std::string {
				for (const char* want : names)
					for (auto* obj : scene.GetObjects()) {
						const std::string& n = obj->GetName();
						if (n == want || n.rfind(std::string(want) + " ", 0) == 0) return n;
					}
				return "";
			};
			auto pick = [&](GraphNode* sceneObject, const std::string& name) {
				if (!name.empty()) sceneObject->SetParamObjects("selectedName", { name });
			};
			auto mountains = [&](const char* erosionType, bool naturalRivers = false) {
				nodeGraph.Clear();
				GraphNode* input = add("scene_object", 0, 150);
				GraphNode* noise = add("perlin_noise", 260, 150);
				GraphNode* erosion = add(erosionType, 560, 150);
				GraphNode* river = add("river", 860, 150);
				GraphNode* output = add("mesh_output", 1140, 150);
				// Cinematic rocky mountains: 400 m peaks on a 1000 m terrain, about two of them across
				noise->SetParamValue("ridged", 1);
				noise->SetParamValue("amplitude", 400.0);
				noise->SetParamValue("frequency", 0.5);
				noise->SetParamValue("octaves", 8);
				noise->SetParamValue("persistence", 0.45);
				river->SetParamValue("baseDepth", 1.0);
				river->SetParamValue("baseWidth", 15.0);
				river->SetParamValue("smoothPasses", 8);
				if (naturalRivers) {
					// The rivers of the valleys the erosion carved, and its lakes
					river->SetParamValue("network", 1);
					river->SetParamValue("baseDepth", 2.2);
					river->SetParamValue("baseWidth", 8.0);
				} else river->SetParamValue("network", 0);
				link(input, "mesh", noise, "mesh");
				link(noise, "mesh", erosion, "mesh");
				link(erosion, "mesh", river, "mesh");
				link(river, "mesh", output, "mesh");
				std::string plane = findObject({ "Plane" });
				pick(input, plane);
				if (GameObject* obj = scene.FindObject(plane)) obj->GetTransform().SetScale(glm::vec3(1000.0f, 1.0f, 1000.0f));
			};
			// Scatter on a ground object, filters, Spawn Instances of the objects
			auto scattering = [&](bool filtered) {
				nodeGraph.Clear();
				GraphNode* ground = add("scene_object", 0, 0);
				GraphNode* objects = add("scene_object", 0, 260);
				GraphNode* scatter = add("scatter", 280, 0);
				GraphNode* spawn = add("spawn_instances", filtered ? 860.0f : 580.0f, 120.0f);
				link(ground, "mesh", scatter, "surface");
				link(objects, "object", spawn, "objects");
				if (filtered) {
					GraphNode* filter = add("filter_points", 560, 0);
					link(scatter, "points", filter, "points");
					link(filter, "passed", spawn, "points");
				} else {
					link(scatter, "points", spawn, "points");
				}
				ground->SetParamValue("forceOriginalPrimitive", 0); // The terrain as generated, not a flat plane
				pick(ground, findObject({ "Plane" }));
				pick(objects, findObject({ "grass", "Sphere", "Cube" }));
			};

			if (ImGui::MenuItem("Procedural Terrain"))
			{
				nodeGraph.Clear();
				GraphNode* input = add("scene_object", 0, 100);
				GraphNode* noise = add("perlin_noise", 260, 100);
				GraphNode* output = add("mesh_output", 560, 100);
				link(input, "mesh", noise, "mesh");
				link(noise, "mesh", output, "mesh");
				pick(input, findObject({ "Plane" }));
			}
			if (ImGui::MenuItem("Distributed Nature")) scattering(false);
			if (ImGui::MenuItem("Filtered Scattering")) scattering(true);
			if (ImGui::MenuItem("Seeded Forest"))
			{
				// One Seed node re-rolls the whole forest; Scene Objects holds the tree variants
				nodeGraph.Clear();
				GraphNode* seed = add("seed", 0, -160);
				GraphNode* ground = add("scene_object", 0, 40);
				GraphNode* trees = add("scene_objects", 0, 260);
				GraphNode* scatter = add("scatter", 300, 0);
				GraphNode* slope = add("filter_points", 580, 0);
				GraphNode* spawn = add("spawn_instances", 880, 120);
				scatter->SetParamValue("count", 5000);
				slope->SetParamValue("useNormalFilter", 1);
				slope->SetParamValue("usePercentage", 1);
				slope->SetParamValue("threshold", 100.0);
				slope->SetParamValue("normalThreshold", 0.8);
				link(seed, "seed", scatter, "seed");
				link(seed, "seed", spawn, "seed");
				link(ground, "mesh", scatter, "surface");
				link(scatter, "points", slope, "points");
				link(slope, "passed", spawn, "points");
				link(trees, "objects", spawn, "objects");
				ground->SetParamValue("forceOriginalPrimitive", 0);
				pick(ground, findObject({ "Plane" }));
			}
			if (ImGui::MenuItem("Cinematic Mountains (1000m)")) mountains("hydraulic_erosion");
			if (ImGui::MenuItem("Cinematic Mountains V2 (1000m)")) mountains("beautiful_erosion");
			if (ImGui::MenuItem("Alpine Valleys, Rivers and Lakes (1000m)")) mountains("landscape_erosion", true);
			if (ImGui::MenuItem("Procedural City"))
			{
				nodeGraph.Clear();
				GraphNode* input = add("scene_object", 0, 150);
				GraphNode* city = add("city_grid", 280, 150);
				GraphNode* output = add("mesh_output", 600, 60);
				GraphNode* buildings = add("building_gen", 600, 300);
				link(input, "mesh", city, "surface");
				link(city, "roads", output, "mesh");
				link(city, "plots", buildings, "plots");
				pick(input, findObject({ "City_Ground" }));
				if (camera) camera->SetPositionAndLookAt(glm::vec3(0.0f, 0.0f, 0.0f), 85.0f);
			}
			if (ImGui::MenuItem("Procedural Interior"))
			{
				// One Furniture list: objects are sorted into categories by name (or picked per category)
				nodeGraph.Clear();
				GraphNode* furniture = add("scene_objects", 0, 150);
				GraphNode* interiors = add("interior_gen", 360, 100);
				link(furniture, "objects", interiors, "furniture");
				if (camera) camera->SetPositionAndLookAt(glm::vec3(0.0f, 5.0f, 0.0f), 30.0f);
			}
			ImGui::EndMenu();
		}
		// ========== Play/Stop Toolbar (centered) ==========
		{
			float barWidth = ImGui::GetWindowWidth();
			float buttonWidth = 80.0f;
			float centerX = barWidth * 0.5f - buttonWidth * 0.5f;
			ImGui::SameLine(centerX);

			if (!isPlaying)
			{
				ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.2f, 0.6f, 0.2f, 1.0f));
				ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.3f, 0.75f, 0.3f, 1.0f));
				ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.15f, 0.5f, 0.15f, 1.0f));
				if (ImGui::Button("Play", ImVec2(buttonWidth, 0)))
				{
					pendingPlayAction = PlayAction::Play;
				}
				ImGui::PopStyleColor(3);
			}
			else
			{
				ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.7f, 0.15f, 0.15f, 1.0f));
				ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.85f, 0.2f, 0.2f, 1.0f));
				ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.5f, 0.1f, 0.1f, 1.0f));
				if (ImGui::Button("Stop", ImVec2(buttonWidth, 0)))
				{
					pendingPlayAction = PlayAction::Stop;
				}
				ImGui::PopStyleColor(3);
			}
		}


		ImGui::EndMainMenuBar();
	}
}

namespace {
	// Move / Rotate / Scale, Global / Local, Center / Pivot and snapping, top-left of the viewport.
	// A child window: clicks on it never reach the viewport (picking, box select).
	void GizmoToolbar(TransformGizmo& g, ImVec2 viewportPos)
	{
		using Mode = TransformGizmo::Mode;
		ImGui::SetCursorScreenPos(ImVec2(viewportPos.x + 8.0f, viewportPos.y + 8.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4.0f, 4.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2.0f, 2.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 5.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.0f);
		ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(18, 18, 22, 205));
		if (ImGui::BeginChild("##GizmoToolbar", ImVec2(0, 0),
			ImGuiChildFlags_AutoResizeX | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding,
			ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings))
		{
			auto Toggle = [](const char* label, bool on, const char* tip) {
				if (on) {
					ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(120, 60, 180, 255));
					ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(140, 80, 200, 255));
				}
				bool clicked = ImGui::Button(label);
				if (on) ImGui::PopStyleColor(2);
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
				return clicked;
			};
			if (Toggle("Move", g.mode == Mode::Translate, "Move (W)\nDrag an arrow, a plane square or the center")) g.mode = Mode::Translate;
			ImGui::SameLine();
			if (Toggle("Rotate", g.mode == Mode::Rotate, "Rotate (E)\nDrag a ring; the outer ring turns around the view")) g.mode = Mode::Rotate;
			ImGui::SameLine();
			if (Toggle("Scale", g.mode == Mode::Scale, "Scale (R)\nDrag an axis, or the center for uniform scale")) g.mode = Mode::Scale;

			ImGui::SameLine(0.0f, 10.0f);
			bool local = g.space == TransformGizmo::Space::Local;
			if (Toggle(local ? "Local" : "Global", local, "Handle orientation (X)\nGlobal: world axes. Local: the active object's axes.\nScale always uses local axes."))
				g.space = local ? TransformGizmo::Space::World : TransformGizmo::Space::Local;
			ImGui::SameLine();
			bool origin = g.pivot == TransformGizmo::Pivot::Origin;
			if (Toggle(origin ? "Pivot" : "Center", origin, "Gizmo position (Z)\nCenter: middle of the selection's bounds.\nPivot: the active object's origin."))
				g.pivot = origin ? TransformGizmo::Pivot::Center : TransformGizmo::Pivot::Origin;

			ImGui::SameLine(0.0f, 10.0f);
			if (Toggle("Snap", g.snap, "Snapping\nHold Ctrl while dragging to invert it")) g.snap = !g.snap;
			ImGui::SameLine();
			if (ImGui::ArrowButton("##GizmoSnapSettings", ImGuiDir_Down)) ImGui::OpenPopup("##GizmoSettings");
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Snap steps and gizmo size");
			if (ImGui::BeginPopup("##GizmoSettings")) {
				ImGui::SetNextItemWidth(110.0f);
				ImGui::DragFloat("Move step", &g.snapMove, 0.05f, 0.01f, 100.0f, "%.2f");
				ImGui::SetNextItemWidth(110.0f);
				ImGui::DragFloat("Rotate step", &g.snapAngle, 0.5f, 1.0f, 180.0f, "%.1f deg");
				ImGui::SetNextItemWidth(110.0f);
				ImGui::DragFloat("Scale step", &g.snapScale, 0.01f, 0.01f, 10.0f, "%.2f");
				ImGui::Separator();
				ImGui::SetNextItemWidth(110.0f);
				ImGui::SliderFloat("Gizmo size", &g.size, 60.0f, 220.0f, "%.0f px");
				ImGui::EndPopup();
			}
		}
		ImGui::EndChild();
		ImGui::PopStyleColor();
		ImGui::PopStyleVar(4);
	}
}

void EditorUI::RenderViewport(SceneManager& scene, const glm::mat4& projection, const glm::mat4& view, const glm::vec3& cameraPos, GLuint textureID, Camera* camera, const InputHandler* inputHandler, GLuint gameTextureID, bool isPlaying)
{
	ImVec2 displaySize = ImGui::GetIO().DisplaySize;
	float winWidth = displaySize.x;
	float winHeight = displaySize.y;
	float menuHeight = ImGui::GetFrameHeight();
	ImVec2 pos(windowState.leftWidth, menuHeight);
	ImVec2 size(winWidth - windowState.leftWidth - windowState.rightWidth, (winHeight - menuHeight) * windowState.midHeightRatio);

	if (windowState.maximizedWindowID == 1) { // Scene Maximized
		pos = ImVec2(0, menuHeight);
		size = ImVec2(winWidth, winHeight - menuHeight);
	} else if (windowState.maximizedWindowID != -1) { // Something ELSE is maximized
		return; // Completely skip rendering
	}

	ImGui::SetNextWindowPos(ImVec2(pos.x + ImGui::GetMainViewport()->Pos.x, pos.y + ImGui::GetMainViewport()->Pos.y), ImGuiCond_Always);
	ImGui::SetNextWindowSize(size, ImGuiCond_Always);


	ImGuiWindowFlags windowFlags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoTitleBar;

	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
	bool sceneOpen = ImGui::Begin("##ViewportHost", nullptr, windowFlags);
	ImGui::PopStyleVar();

	if (sceneOpen)
	{
		// ========== Tab Bar: Scene | Game ==========
		if (ImGui::BeginTabBar("ViewportTabs", ImGuiTabBarFlags_None))
		{
			// One-shot programmatic tab selection (only used when Application triggers a switch)
			ImGuiTabItemFlags sceneTabFlags = 0;
			ImGuiTabItemFlags gameTabFlags = 0;
			if (windowState.pendingTabSwitch >= 0)
			{
				if (windowState.pendingTabSwitch == 0) sceneTabFlags = ImGuiTabItemFlags_SetSelected;
				if (windowState.pendingTabSwitch == 1) gameTabFlags = ImGuiTabItemFlags_SetSelected;
				windowState.pendingTabSwitch = -1; // Consume the one-shot
			}

			// --- Scene Tab ---
			if (ImGui::BeginTabItem("Scene", nullptr, sceneTabFlags))
			{
				windowState.activeViewportTab = 0;

				// Save the content region start for overlay positioning
				ImVec2 tabContentStart = ImGui::GetCursorPos();
				ImVec2 viewportPanelSize = ImGui::GetContentRegionAvail();
				ImVec2 screenPos = ImGui::GetCursorScreenPos(); // For draw list overlays

				// Update exact viewport bounds for next frame's picking logic
				this->viewportSize = glm::vec2(viewportPanelSize.x, viewportPanelSize.y);
				this->viewportPos = glm::vec2(screenPos.x, screenPos.y);

				// Render the scene texture
				if (textureID != 0)
				{
					ImGui::Image((ImTextureID)(intptr_t)textureID, viewportPanelSize, ImVec2(0, 1), ImVec2(1, 0));
				}

		// Overlay interaction Capture (reset to tab content start, NOT window origin)
		ImGui::SetCursorPos(tabContentStart);
		ImGui::InvisibleButton("ViewportInteraction", viewportPanelSize, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);

		// Drag and Drop support for viewport
		if (ImGui::BeginDragDropTarget()) {
			const ImGuiPayload* payload = nullptr;
			bool isAsset = false;
			bool isMaterial = false;

			if (payload = ImGui::AcceptDragDropPayload("ASSET_PATH")) isAsset = true;
			else if (payload = ImGui::AcceptDragDropPayload("MATERIAL_PATH")) isMaterial = true;

			if (payload) {
				const char* pathStr = (const char*)payload->Data;
				std::filesystem::path path(pathStr);
				std::string ext = path.extension().string();
				for (auto& c : ext) c = tolower(c);

				if (isAsset && (ext == ".obj" || ext == ".fbx" || ext == ".dae" || ext == ".gltf" || ext == ".glb")) {
					// Calculate world position from mouse ray
					ImVec2 mousePos = ImGui::GetMousePos();
					ImVec2 winPos = ImGui::GetWindowPos();
					ImVec2 winSize = ImGui::GetWindowSize();
					glm::vec3 rayDir = scene.GetMouseRay(mousePos.x - winPos.x, mousePos.y - winPos.y, projection, view, winSize.x, winSize.y);
					// Spawn roughly 10 units in front of the camera along the mouse ray
					glm::vec3 spawnPos = cameraPos + rayDir * 10.0f;
					scene.InstantiateModel(path, spawnPos);
				}
				else if (isMaterial || ext == ".mat") {
					// Material drop: apply to object under mouse
					ImVec2 mousePos = ImGui::GetMousePos();
					ImVec2 winPos = ImGui::GetWindowPos();
					ImVec2 winSize = ImGui::GetWindowSize();
					int pickedID = scene.PickObject(mousePos.x - winPos.x, mousePos.y - winPos.y, projection, view, cameraPos, winSize.x, winSize.y);
					if (pickedID >= 0 && pickedID < (int)scene.GetObjects().size()) {
						Material* loadedMat = Material::LoadFromFile(pathStr);
						if (loadedMat) {
							scene.GetObjects()[pickedID]->SetMaterial(loadedMat);
							scene.SetSelectedIndex(pickedID);
						}
					}
				}
			}
			ImGui::EndDragDropTarget();
		}

		// Global Shortcut: Delete key handling for the Viewport
		if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
		{
			if (ImGui::IsKeyPressed(ImGuiKey_Delete))
			{
				if (!scene.GetSelectedObjectIndices().empty()) {
					scene.DeleteSelectedObjects();
				}
				else if (!scene.GetSelectedLightIndices().empty()) {
					scene.DeleteSelectedLights();
				}
			}
			
			// Gizmo tools: W move, E rotate, R scale, X global / local, Z center / pivot (not while
			// flying the camera with the right mouse button: WASD moves it then)
			ImGuiIO& io = ImGui::GetIO();
			TransformGizmo& gizmo = scene.GetGizmo();
			// Free camera (cursor captured, Esc / right mouse): WASD flies, it must not pick a tool
			bool freeCamera = glfwGetInputMode(glfwGetCurrentContext(), GLFW_CURSOR) == GLFW_CURSOR_DISABLED;
			if (!freeCamera && !io.KeyCtrl && !io.KeyAlt && !io.KeyShift && !io.WantTextInput && !gizmo.IsDragging() && !ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
				if (ImGui::IsKeyPressed(ImGuiKey_W, false)) gizmo.mode = TransformGizmo::Mode::Translate;
				if (ImGui::IsKeyPressed(ImGuiKey_E, false)) gizmo.mode = TransformGizmo::Mode::Rotate;
				if (ImGui::IsKeyPressed(ImGuiKey_R, false)) gizmo.mode = TransformGizmo::Mode::Scale;
				if (ImGui::IsKeyPressed(ImGuiKey_X, false))
					gizmo.space = gizmo.space == TransformGizmo::Space::World ? TransformGizmo::Space::Local : TransformGizmo::Space::World;
				if (ImGui::IsKeyPressed(ImGuiKey_Z, false))
					gizmo.pivot = gizmo.pivot == TransformGizmo::Pivot::Center ? TransformGizmo::Pivot::Origin : TransformGizmo::Pivot::Center;
			}

			// Copy/Paste
			if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C))
			{
				scene.CopySelected();
			}
			if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V))
			{
				scene.Paste();
			}

			// Undo/Redo: the global shortcuts in Render() (repeating them here undid two steps at once)
		}

		// Box Selection Overlay
		if (inputHandler && inputHandler->IsBoxSelecting())
		{
			ImDrawList* drawList = ImGui::GetWindowDrawList();

			// Convert viewport-relative coords to absolute screen coords
			glm::vec2 start = inputHandler->GetBoxSelectStart();
			glm::vec2 end = inputHandler->GetBoxSelectEnd();

			ImVec2 p1(screenPos.x + start.x, screenPos.y + start.y);
			ImVec2 p2(screenPos.x + end.x, screenPos.y + end.y);

			// Semi-transparent purple fill (matches engine theme)
			drawList->AddRectFilled(p1, p2, IM_COL32(120, 60, 180, 40));
			// Solid purple border
			drawList->AddRect(p1, p2, IM_COL32(120, 60, 180, 200), 0.0f, 0, 1.5f);
		}

		// Transform gizmo (drawn in screen space over the scene) and its toolbar
		{
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			drawList->PushClipRect(screenPos, ImVec2(screenPos.x + viewportPanelSize.x, screenPos.y + viewportPanelSize.y), true);
			scene.DrawGizmo(drawList, glm::vec2(screenPos.x, screenPos.y), view, projection, glm::vec2(viewportPanelSize.x, viewportPanelSize.y));
			drawList->PopClipRect();
			GizmoToolbar(scene.GetGizmo(), screenPos);
		}

		// --- Camera Speed Overlay ---
		if (camera) {
			float currentSpeed = camera->getMoveSpeed();
			if (abs(currentSpeed - lastCameraSpeed) > 0.001f) {
				speedOverlayTimer = 0.5f; // Show for 0.5 seconds
				lastCameraSpeed = currentSpeed;
			}

			if (speedOverlayTimer > 0.0f) {
				speedOverlayTimer -= ImGui::GetIO().DeltaTime;
				
				ImDrawList* drawList = ImGui::GetWindowDrawList();
				ImVec2 winPos = ImGui::GetWindowPos();
				ImVec2 winSize = ImGui::GetWindowSize();
				
				// Center of viewport
				ImVec2 center(winPos.x + winSize.x * 0.5f, winPos.y + winSize.y * 0.5f);
				
				char speedText[32];
				sprintf_s(speedText, "Speed: %.1f", currentSpeed);
				
				ImVec2 textSize = ImGui::CalcTextSize(speedText);
				ImVec2 textPos(center.x - textSize.x * 0.5f, center.y - textSize.y * 0.5f);
				
				// Draw semi-transparent background box
				float pad = 10.0f;
				drawList->AddRectFilled(ImVec2(textPos.x - pad, textPos.y - pad), 
									  ImVec2(textPos.x + textSize.x + pad, textPos.y + textSize.y + pad), 
									  IM_COL32(0, 0, 0, 150), 5.0f);
				
				// Draw text
				drawList->AddText(textPos, IM_COL32(255, 255, 255, 255), speedText);
			}
		}

				ImGui::EndTabItem();
			} // End Scene tab

			// --- Game Tab ---
			if (ImGui::BeginTabItem("Game", nullptr, gameTabFlags))
			{
				windowState.activeViewportTab = 1;
				ImVec2 gamePanelSize = ImGui::GetContentRegionAvail();
				ImVec2 screenPos = ImGui::GetCursorScreenPos();

				// Update exact viewport bounds for rendering to match Game view size
				this->viewportSize = glm::vec2(gamePanelSize.x, gamePanelSize.y);
				this->viewportPos = glm::vec2(screenPos.x, screenPos.y);

				if (!isPlaying)
				{
					// Not playing — show placeholder
					ImVec2 center(gamePanelSize.x * 0.5f, gamePanelSize.y * 0.5f);
					ImGui::SetCursorPos(ImVec2(center.x - 150.0f, center.y - 10.0f));
					ImGui::TextColored(ImVec4(0.6f, 0.8f, 0.6f, 1.0f), "Press Play to start physics simulation.");
				}
				else if (gameTextureID != 0)
				{
					ImGui::Image((ImTextureID)(intptr_t)gameTextureID, gamePanelSize, ImVec2(0, 1), ImVec2(1, 0));
				}

				ImGui::EndTabItem();
			} // End Game tab

			ImGui::EndTabBar();
		} // End tab bar
	}
	ImGui::End();
}

void EditorUI::RenderHierarchy(SceneManager& scene, int winHeight, Camera* camera)
{
	ImVec2 displaySize = ImGui::GetIO().DisplaySize;
	float winHeightParam = displaySize.y;
	float menuHeight = ImGui::GetFrameHeight();

	// Hierarchy on top-left
	ImVec2 pos(0, menuHeight);
	ImVec2 size(windowState.leftWidth, (winHeight - menuHeight) * windowState.leftHeightRatio);

	if (windowState.maximizedWindowID == 0) { // Hierarchy Maximized
		size = ImVec2(displaySize.x, winHeightParam - menuHeight);
	} else if (windowState.maximizedWindowID != -1) { // Something ELSE maximized
		return;
	}

	ImGui::SetNextWindowPos(ImVec2(pos.x + ImGui::GetMainViewport()->Pos.x, pos.y + ImGui::GetMainViewport()->Pos.y), ImGuiCond_Always);
	ImGui::SetNextWindowSize(size, ImGuiCond_Always);
	if (!windowState.isHierarchyOpen) return;

	ImGuiWindowFlags windowFlags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus;

	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 8.0f)); 
	bool hierarchyOpen = ImGui::Begin("Scene Hierarchy", &windowState.isHierarchyOpen, windowFlags);
	ImGui::PopStyleVar();

	if (hierarchyOpen)
	{
		windowState.CheckMaximize(0);


		auto& objects = scene.GetObjects();
		auto& lights = scene.GetLights();

		if (ImGui::CollapsingHeader("Objects", ImGuiTreeNodeFlags_DefaultOpen))
		{
			// Drop target for reparenting to ROOT
			ImGui::Selectable("##RootDropTarget", false, ImGuiSelectableFlags_Disabled, ImVec2(0, 5));
			if (ImGui::BeginDragDropTarget()) {
				if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("SCENE_OBJECT_INDEX")) {
					int draggedIdx = *(const int*)payload->Data;
					if (draggedIdx >= 0 && draggedIdx < (int)objects.size()) {
						objects[draggedIdx]->SetParent(nullptr);
					}
				}
				ImGui::EndDragDropTarget();
			}

			static int lastSelectedObjIdx = -1;
			int currentSelectedObjIdx = scene.GetSelectedIndex();
			bool focusSelection = (currentSelectedObjIdx != lastSelectedObjIdx && currentSelectedObjIdx != -1);
			lastSelectedObjIdx = currentSelectedObjIdx;

			for (int i = 0; i < (int)objects.size(); i++)
			{
				// Only start recursive draw from roots
				if (objects[i]->GetParent() == nullptr) {
					RenderHierarchyRecursive(scene, objects[i], i, camera, focusSelection, currentSelectedObjIdx);
				}
			}
		}

		if (ImGui::CollapsingHeader("Lights", ImGuiTreeNodeFlags_DefaultOpen))
		{
			for (int i = 0; i < (int)lights.size(); i++)
			{
				ImGui::PushID(1000 + i);
				const char* icon = (lights[i]->GetLightType() == LightType::Directional) ? "[D] " : 
								   (lights[i]->GetLightType() == LightType::Point) ? "[P] " : "[S] ";
				std::string label = std::string(icon) + lights[i]->GetName();
				bool isSelected = scene.IsLightSelected(i);
				if (ImGui::Selectable(label.c_str(), isSelected))
				{
					bool multiSelect = ImGui::GetIO().KeyCtrl;
					bool rangeSelect = ImGui::GetIO().KeyShift;
					scene.SetSelectedLightIndex(i, multiSelect, rangeSelect);
				}
				ScriptReference::LightDragSource(lights[i]); // drag into the Script Editor

				// Double-click to focus
				if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0) && camera) {
					glm::vec3* lp = lights[i]->GetPositionPtr();
					if (lp) camera->SetPositionAndLookAt(*lp);
				}

				ImGui::PopID();
			}
		}

		// Delete/Copy/Paste keys — only when this window is focused
		if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
		{
			if (ImGui::IsKeyPressed(ImGuiKey_Delete))
			{
				auto& selObjects = scene.GetSelectedObjectIndices();
				auto& selLights = scene.GetSelectedLightIndices();

				if (!selObjects.empty()) {
					scene.DeleteSelectedObjects();
				}
				else if (!selLights.empty()) {
					scene.DeleteSelectedLights();
				}
			}

			if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C))
			{
				scene.CopySelected();
			}
			if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V))
			{
				scene.Paste();
			}
		}

		// Right-click context menu
		if (ImGui::BeginPopupContextWindow("HierarchyContext", ImGuiPopupFlags_MouseButtonRight))
		{
			glm::vec3 spawnPos = camera ? camera->getCameraPosition() + camera->getCameraDirection() * 10.0f : glm::vec3(0.0f);
			if (ImGui::MenuItem("Create Empty")) scene.CreateGameObject("Empty Object", spawnPos);
			if (ImGui::BeginMenu("Create GameObject"))
			{
				if (ImGui::MenuItem("Plane")) scene.CreateGameObject("Plane", spawnPos);
				if (ImGui::MenuItem("Cube")) scene.CreateGameObject("Cube", spawnPos);
				if (ImGui::MenuItem("Sphere")) scene.CreateGameObject("Sphere", spawnPos);
				if (ImGui::MenuItem("Planet")) scene.CreateGameObject("Planet", spawnPos);
				ImGui::EndMenu();
			}
			if (ImGui::BeginMenu("Create Light"))
			{
				if (ImGui::MenuItem("Point Light")) scene.CreateLight(LightType::Point, spawnPos);
				if (ImGui::MenuItem("Spot Light")) scene.CreateLight(LightType::Spot, spawnPos);
				ImGui::EndMenu();
			}
			ImGui::Separator();
			{
				bool playerExists = (scene.FindPlayer() != nullptr);
				if (playerExists) ImGui::BeginDisabled();
				if (ImGui::MenuItem("Create Player")) scene.CreateGameObject("Player", spawnPos);
				if (playerExists) ImGui::EndDisabled();
			}
			ImGui::EndPopup();
		}

		// Drag-drop target (DRY: uses shared handler)
		if (ImGui::BeginDragDropTarget()) {
			glm::vec3 spawnPos = camera ? camera->getCameraPosition() + camera->getCameraDirection() * 10.0f : glm::vec3(0.0f);
			HandleAssetDrop(scene, spawnPos);
			ImGui::EndDragDropTarget();
		}
	}
	ImGui::End();
}

void EditorUI::RenderHierarchyRecursive(SceneManager& scene, GameObject* obj, int index, Camera* camera, bool focusSelection, int targetIndex)
{
	if (!obj) return;

	ImGui::PushID(index);

	ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick | ImGuiTreeNodeFlags_SpanAvailWidth;
	if (scene.IsObjectSelected(index)) flags |= ImGuiTreeNodeFlags_Selected;
	if (obj->GetChildren().empty()) flags |= ImGuiTreeNodeFlags_Leaf;

	if (focusSelection && targetIndex != -1) {
		auto& allObjs = scene.GetObjects();
		if (targetIndex >= 0 && targetIndex < (int)allObjs.size()) {
			GameObject* targetObj = allObjs[targetIndex];
			bool isAncestor = false;
			GameObject* p = targetObj->GetParent();
			while (p) {
				if (p == obj) { isAncestor = true; break; }
				p = p->GetParent();
			}
			if (isAncestor) {
				ImGui::SetNextItemOpen(true, ImGuiCond_Always);
			}
		}
	}

	if (!obj->GetVisible()) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.5f, 0.5f, 0.5f, 1.0f));
	bool isNodeOpen = ImGui::TreeNodeEx(obj->GetName().c_str(), flags);
	if (!obj->GetVisible()) ImGui::PopStyleColor();

	if (focusSelection && index == targetIndex) {
		ImGui::SetScrollHereY(0.5f);
	}

	// Selection logic
	if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) {
		bool multiSelect = ImGui::GetIO().KeyCtrl;
		bool rangeSelect = ImGui::GetIO().KeyShift;
		scene.SetSelectedIndex(index, multiSelect, rangeSelect);
	}

	// Double-click to focus
	if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0) && camera) {
		glm::vec3 bMin, bMax;
		obj->GetWorldBounds(bMin, bMax);
		
		glm::vec3 center;
		float size = 0.0f;
		
		// Handle invalid/empty bounds gracefully (default bounds are often 1e10f and -1e10f)
		if (bMin.x > bMax.x || bMin.y > bMax.y || bMin.z > bMax.z || 
			std::isnan(bMin.x) || std::isnan(bMax.x) || 
			std::isinf(bMin.x) || std::isinf(bMax.x)) {
			center = obj->GetTransform().GetPosition();
			size = 10.0f;
		} else {
			center = (bMin + bMax) * 0.5f;
			size = glm::length(bMax - bMin);
		}
		
		// Fallback for extreme or NaN center values
		if (std::isnan(center.x) || std::isinf(center.x) || 
			std::isnan(center.y) || std::isinf(center.y) || 
			std::isnan(center.z) || std::isinf(center.z)) {
			center = obj->GetTransform().GetPosition();
		}
		if (std::isnan(center.x) || std::isinf(center.x)) {
			center = glm::vec3(0.0f);
		}

		// Unity-style focus: Ensure camera is far enough to see the whole object, without an arbitrary small cap
		float focusDistance = glm::max(size * 0.65f, 5.0f);
		
		// Cap focus distance to a sensible maximum (e.g. 2000.0f, which is 10% of the 20km render distance)
		if (focusDistance > 2000.0f || std::isnan(focusDistance) || std::isinf(focusDistance)) {
			focusDistance = 2000.0f;
		}
		
		camera->SetPositionAndLookAt(center, focusDistance);
	}

	// --- Drag Source ---
	if (ImGui::BeginDragDropSource())
	{
		ImGui::SetDragDropPayload("SCENE_OBJECT_INDEX", &index, sizeof(int));
		ImGui::Text("Dragging %s", obj->GetName().c_str());
		ImGui::EndDragDropSource();
	}

	// --- Drag Target (Reparenting) ---
	if (ImGui::BeginDragDropTarget())
	{
		if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("SCENE_OBJECT_INDEX")) {
			int draggedIdx = *(const int*)payload->Data;
			auto& objects = scene.GetObjects();
			if (draggedIdx >= 0 && draggedIdx < (int)objects.size()) {
				GameObject* draggedObj = objects[draggedIdx];

				// Prevent cycle: check if 'obj' is a descendant of 'draggedObj'
				bool isDescendant = false;
				GameObject* p = obj;
				while (p) {
					if (p == draggedObj) { isDescendant = true; break; }
					p = p->GetParent();
				}

				if (!isDescendant && draggedObj != obj) {
					draggedObj->SetParent(obj);
				}
			}
		}

		// Accept material drops
		if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("MATERIAL_PATH")) {
			const char* matPath = (const char*)payload->Data;
			Material* mat = Material::LoadFromFile(matPath);
			if (mat) obj->SetMaterial(mat);
		}

		ImGui::EndDragDropTarget();
	}

	if (isNodeOpen) {
		for (auto* child : obj->GetChildren()) {
			// Find child index in the global objects list for selection
			int childIndex = -1;
			auto& allObjs = scene.GetObjects();
			for (int j = 0; j < (int)allObjs.size(); j++) {
				if (allObjs[j] == child) { childIndex = j; break; }
			}

			if (childIndex != -1) {
				RenderHierarchyRecursive(scene, child, childIndex, camera, focusSelection, targetIndex);
			}
		}
		ImGui::TreePop();
	}

	ImGui::PopID();
}

void EditorUI::RenderInspector(SceneManager& scene, int winWidth, int winHeight)
{
	auto& objects = scene.GetObjects();
	auto& lights = scene.GetLights();
	int selectedObj = scene.GetSelectedIndex();
	int selectedLight = scene.GetSelectedLightIndex();

	bool showObjectInspector = (selectedObj >= 0 && selectedLight < 0);
	bool showLightInspector = (selectedLight >= 0 && selectedObj < 0);

	// Check if any instances are selected
	int totalInstancesSelected = 0;
	for (auto* group : scene.GetInstancedGroups()) {
		if (group) totalInstancesSelected += (int)group->selectedInstanceIndices.size();
	}
	bool showInstanceInspector = (!showObjectInspector && !showLightInspector && totalInstancesSelected > 0);

	ImVec2 displaySize = ImGui::GetIO().DisplaySize;
	float winH = displaySize.y;
	float menuHeight = ImGui::GetFrameHeight();

	// Inspector on bottom-left
	ImVec2 pos(0, menuHeight + (winHeight - menuHeight) * windowState.leftHeightRatio);
	ImVec2 size(windowState.leftWidth, (winHeight - menuHeight) * (1.0f - windowState.leftHeightRatio));

	if (windowState.maximizedWindowID == 2) { // Inspector Maximized
		pos = ImVec2(0, menuHeight);
		size = ImVec2(displaySize.x, winH - menuHeight);
	} else if (windowState.maximizedWindowID != -1) { // Something ELSE maximized
		return;
	}

	ImGui::SetNextWindowPos(ImVec2(pos.x + ImGui::GetMainViewport()->Pos.x, pos.y + ImGui::GetMainViewport()->Pos.y), ImGuiCond_Always);
	ImGui::SetNextWindowSize(size, ImGuiCond_Always);
	if (!windowState.isInspectorOpen) return;

	ImGuiWindowFlags windowFlags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus;

	if (!showObjectInspector && !showLightInspector && !showInstanceInspector) {
		// Even if empty, show a blank Inspector window for docking consistency
		if (ImGui::Begin("Inspector", &windowState.isInspectorOpen, windowFlags)) {
			windowState.CheckMaximize(2);
			ImGui::TextDisabled("Select an object to inspect");
		}
		ImGui::End();
		return;
	}

	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 8.0f));
	bool inspectorOpen = ImGui::Begin("Inspector", &windowState.isInspectorOpen, windowFlags);
	ImGui::PopStyleVar();

	if (inspectorOpen)
	{
		windowState.CheckMaximize(2);

		// === Generic Undo Snapshot: Capture state when user starts editing continuous widgets ===
		{
			bool anyActive = ImGui::IsAnyItemActive();
			unsigned int currentActiveID = ImGui::GetActiveID();
			
			GameObject* currentObj = (showObjectInspector && selectedObj >= 0 && selectedObj < (int)objects.size()) ? objects[selectedObj] : nullptr;
			void* currentMatPtr = currentObj ? currentObj->GetMaterial() : nullptr;
			void* currentModelPtr = currentObj ? currentObj->GetModel() : nullptr;

			// Start new snapshot when a widget becomes active
			if (anyActive && !inspectorIsEditing) {
				inspectorIsEditing = true;
				inspectorLastActiveID = currentActiveID;
				inspectorLastMatPtr = currentMatPtr;
				inspectorLastModelPtr = currentModelPtr;
				inspectorSnapshotObj = nullptr;
				inspectorSnapshotLight = nullptr;
				if (currentObj) {
					inspectorSnapshotObj = currentObj;
					inspectorBeforeSnapshot = SceneSerializer::SnapshotObject(currentObj);
				}
				else if (showLightInspector && selectedLight >= 0 && selectedLight < (int)lights.size()) {
					inspectorSnapshotLight = lights[selectedLight];
					inspectorBeforeSnapshot = SceneSerializer::SnapshotLight(lights[selectedLight]);
				}
			}
		}

		if (showObjectInspector)
		{
			if (selectedObj >= (int)objects.size()) { ImGui::End(); return; }
			GameObject* selected = objects[selectedObj];
			Transform& transform = selected->GetTransform();
			char nameBuf[128];
			strncpy_s(nameBuf, sizeof(nameBuf), selected->GetName().c_str(), _TRUNCATE);
			
			bool isVis = selected->GetVisible();
			if (ImGui::Checkbox("##Visibility", &isVis)) {
				auto& selectedIndices = scene.GetSelectedObjectIndices();
				for (int idx : selectedIndices) {
					if (idx >= 0 && idx < (int)objects.size()) {
						objects[idx]->SetVisible(isVis);
					}
				}
			}
			ImGui::SameLine();

			ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.6f);
			if (ImGui::InputText("Name", nameBuf, sizeof(nameBuf)))
			{
				std::string oldName = selected->GetName();
				std::string newName = nameBuf;
				if (oldName != newName) {
					selected->SetName(newName);
					scene.NotifyAllGraphsObjectRenamed(oldName, newName);
				}
			}
			ImGui::PopItemWidth();
			ImGui::Separator();

			// --- Transform (collapsible) ---
			bool transformOpen = ImGui::CollapsingHeader("Transform", ImGuiTreeNodeFlags_DefaultOpen);
			ScriptReference::TransformDragSource(selected); // drag into the Script Editor
			if (transformOpen)
			{
				bool changed = false;
				if (DrawVec3Control("Position", *transform.GetPositionPtr(), 0.0f, 0.1f)) changed = true;
				if (DrawVec3Control("Rotation", *transform.GetRotationPtr(), 0.0f, 1.0f)) changed = true;
				if (DrawVec3Control("Scale", *transform.GetScalePtr(), 1.0f, 0.01f)) changed = true;

				if (changed) {
					selected->SetDirty();
				}
			}

			Planet* planet = dynamic_cast<Planet*>(selected);
			
			// --- Planet (collapsible) ---
			if (planet && ImGui::CollapsingHeader("Planet Generator", ImGuiTreeNodeFlags_DefaultOpen))
			{
				PlanetParams p = planet->GetParams();
				bool meshChanged = false;
				bool uniformsChanged = false;


				if (ImGui::SliderInt("Subdivisions", &p.subdivisions, 1, 8)) meshChanged = true;
				if (ImGui::DragInt("Seed", (int*)&p.seed, 1)) { meshChanged = true; uniformsChanged = true; }

				if (meshChanged || uniformsChanged) {
					planet->SetParams(p);
					if (meshChanged) {
						if (!ImGui::IsAnyItemActive()) planet->Generate();
					}
					planet->UpdateUniforms();
				}
			}

				// --- Texture Layers (collapsible) ---
			bool layersOpen = ImGui::CollapsingHeader("Texture Layers", ImGuiTreeNodeFlags_DefaultOpen);
			if (layersOpen)
			{
				auto& layers = selected->GetTextureLayers();
				float slotSize = 48.0f;
				int removeIdx = -1;

				for (int li = 0; li < (int)layers.size(); li++)
				{
					ImGui::PushID(li + 5000);
					TextureLayer& layer = layers[li];

					ImGui::Separator();
					ImGui::Text("Layer %d", li);
					ScriptReference::LayerDragSource(selected, li); // drag into the Script Editor
					ImGui::SameLine();
					if (ImGui::SmallButton("X##RemoveLayer")) removeIdx = li;

					// --- Diffuse slot ---
					ImGui::Text("Diffuse");
					ImGui::SameLine(70.0f);
					Texture* layerTex = layer.texture;
					if (layerTex && layerTex->GetTextureID() != 0) {
						ImGui::Image((ImTextureID)(intptr_t)layerTex->GetTextureID(), ImVec2(slotSize, slotSize), ImVec2(0, 1), ImVec2(1, 0));
					} else {
						ImGui::Button("None##D", ImVec2(slotSize, slotSize));
					}
					if (ImGui::BeginDragDropTarget()) {
						if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ASSET_PATH")) {
							const char* pathStr = (const char*)payload->Data;
							std::filesystem::path path(pathStr);
							std::string ext = path.extension().string();
							for (auto& c : ext) c = tolower(c);
							if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga") {
								SnapshotBeforeChange(scene);
								Texture* newTex = new Texture(pathStr);
								if (newTex->LoadTextureA()) {
									layer.texture = newTex;
									layer.texturePath = pathStr;
									CommitChange(scene, "Set Layer Diffuse");
								} else { delete newTex; }
							}
						}
						ImGui::EndDragDropTarget();
					}
					if (layerTex) { ImGui::SameLine(); if (ImGui::SmallButton("X##CD")) { SnapshotBeforeChange(scene); layer.texture = nullptr; layer.texturePath = ""; CommitChange(scene, "Clear Layer Diffuse"); } }

					// --- Normal map slot ---
					ImGui::Text("Normal");
					ImGui::SameLine(70.0f);
					Texture* layerNorm = layer.normalMap;
					if (layerNorm && layerNorm->GetTextureID() != 0) {
						ImGui::Image((ImTextureID)(intptr_t)layerNorm->GetTextureID(), ImVec2(slotSize, slotSize), ImVec2(0, 1), ImVec2(1, 0));
					} else {
						ImGui::Button("None##N", ImVec2(slotSize, slotSize));
					}
					if (ImGui::BeginDragDropTarget()) {
						if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ASSET_PATH")) {
							const char* pathStr = (const char*)payload->Data;
							std::filesystem::path path(pathStr);
							std::string ext = path.extension().string();
							for (auto& c : ext) c = tolower(c);
							if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga") {
								SnapshotBeforeChange(scene);
								Texture* newTex = new Texture(pathStr);
								if (newTex->LoadTextureA()) {
									layer.normalMap = newTex;
									layer.normalMapPath = pathStr;
									CommitChange(scene, "Set Layer Normal");
								} else { delete newTex; }
							}
						}
						ImGui::EndDragDropTarget();
					}
					if (layerNorm) { ImGui::SameLine(); if (ImGui::SmallButton("X##CN")) { SnapshotBeforeChange(scene); layer.normalMap = nullptr; layer.normalMapPath = ""; CommitChange(scene, "Clear Layer Normal"); } }

					// --- Displacement map slot ---
					ImGui::Text("Displace");
					ImGui::SameLine(70.0f);
					Texture* layerDisp = layer.displacementMap;
					if (layerDisp && layerDisp->GetTextureID() != 0) {
						ImGui::Image((ImTextureID)(intptr_t)layerDisp->GetTextureID(), ImVec2(slotSize, slotSize), ImVec2(0, 1), ImVec2(1, 0));
					} else {
						ImGui::Button("None##DP", ImVec2(slotSize, slotSize));
					}
					if (ImGui::BeginDragDropTarget()) {
						if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ASSET_PATH")) {
							const char* pathStr = (const char*)payload->Data;
							std::filesystem::path path(pathStr);
							std::string ext = path.extension().string();
							for (auto& c : ext) c = tolower(c);
							if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga") {
								SnapshotBeforeChange(scene);
								Texture* newTex = new Texture(pathStr);
								if (newTex->LoadTextureGrayscale()) {
									layer.displacementMap = newTex;
									layer.displacementMapPath = pathStr;
									CommitChange(scene, "Set Layer Displacement");
								} else { delete newTex; }
							}
						}
						ImGui::EndDragDropTarget();
					}
					if (layerDisp) { ImGui::SameLine(); if (ImGui::SmallButton("X##CDP")) { SnapshotBeforeChange(scene); layer.displacementMap = nullptr; layer.displacementMapPath = ""; CommitChange(scene, "Clear Layer Displacement"); } }

					// Blend mode dropdown
					const char* blendModes[] = { "Normal", "Height", "Slope", "Height+Slope" };
					int currentMode = (int)layer.blendMode;
					ImGui::PushItemWidth(120.0f);
					if (ImGui::Combo("Blend", &currentMode, blendModes, IM_ARRAYSIZE(blendModes))) {
						layer.blendMode = (LayerBlendMode)currentMode;
					}

					ImGui::DragFloat("Opacity", &layer.opacity, 0.01f, 0.0f, 1.0f);
					ImGui::DragFloat("Tiling", &layer.tiling, 0.1f, 0.01f, 100.0f);
					ImGui::DragFloat("Disp Scale", &layer.displacementScale, 0.01f, 0.0f, 1.0f);
					ImGui::Checkbox("Break repetition", &layer.breakRepetition);
					if (ImGui::IsItemHovered()) ImGui::SetTooltip("Hides the repeating of the texture on large ground.\nOff for bricks, planks and other patterns that must line up");

					if (layer.blendMode == LayerBlendMode::Height || layer.blendMode == LayerBlendMode::HeightSlope) {
						ImGui::DragFloat("Height Min", &layer.heightMin, 1.0f, -1000.0f, 10000.0f);
						ImGui::DragFloat("Height Max", &layer.heightMax, 1.0f, -1000.0f, 10000.0f);
					}
					if (layer.blendMode == LayerBlendMode::Slope || layer.blendMode == LayerBlendMode::HeightSlope) {
						ImGui::DragFloat("Slope Min", &layer.slopeMin, 0.01f, 0.0f, 1.0f);
						ImGui::DragFloat("Slope Max", &layer.slopeMax, 0.01f, 0.0f, 1.0f);
					}

					ImGui::Checkbox("Invert", &layer.invert);
					ImGui::PopItemWidth();

					ImGui::PopID();
				}

				if (removeIdx >= 0) {
					SnapshotBeforeChange(scene);
					selected->RemoveTextureLayer(removeIdx);
					CommitChange(scene, "Remove Layer");
				}

				ImGui::Separator();
				if ((int)layers.size() < MAX_TEXTURE_LAYERS) {
					if (ImGui::Button("+ Add Layer")) {
						SnapshotBeforeChange(scene);
						TextureLayer newLayer;
						selected->AddTextureLayer(newLayer);
						CommitChange(scene, "Add Layer");
					}
				} else {
					ImGui::TextDisabled("Max %d layers", MAX_TEXTURE_LAYERS);
				}
			}

			// --- GPU Tessellation ---
			{
				bool useTess = selected->GetUseTessellation();
				if (ImGui::Checkbox("GPU Tessellation", &useTess)) {
					selected->SetUseTessellation(useTess);
				}
				if (useTess) {
					bool hasDispMap = false;
					for (const auto& layer : selected->GetTextureLayers()) {
						if (layer.displacementMap) { hasDispMap = true; break; }
					}
					if (hasDispMap) {
						ImGui::SameLine();
						ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1.0f), "Active");
					} else {
						ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "Needs displacement map in a layer");
					}
				}
			}

			// Culling Settings removed to enforce Single Responsibility Principle (Global Culling only)

			// --- Material (collapsible, with preview sphere) ---
			bool materialOpen = ImGui::CollapsingHeader("Material", ImGuiTreeNodeFlags_DefaultOpen);
			ScriptReference::MaterialDragSource(selected); // drag into the Script Editor
			if (materialOpen)
			{
				Material* mat = selected->GetMaterial();
				
				if (mat) {
					Shader* currentShader = mat->GetShader() ? mat->GetShader() : scene.GetMainShader();
					
					// Shader Selection
					if (ImGui::BeginCombo("Shader", currentShader ? currentShader->GetVertexPath().c_str() : "None")) {
						// Crawl Assets/Shaders
						std::string shaderDir = "Assets/Shaders";
						if (std::filesystem::exists(shaderDir)) {
							for (const auto& entry : std::filesystem::directory_iterator(shaderDir)) {
								if (entry.path().extension() == ".vert") {
									std::string vPath = entry.path().string();
									// Replace backslashes with forward slashes for consistency
									std::replace(vPath.begin(), vPath.end(), '\\', '/');

									bool isSelected = (currentShader && currentShader->GetVertexPath() == vPath);
									if (ImGui::Selectable(entry.path().filename().string().c_str(), isSelected)) {
										// Match with .frag
										std::string fPath = vPath;
										size_t lastDot = fPath.find_last_of(".");
										if (lastDot != std::string::npos) {
											fPath = fPath.substr(0, lastDot) + ".frag";
										}
										if (vPath == "Assets/Shaders/shader.vert") {
											mat->SetShader(scene.GetMainShader());
										} else {
											// Try auto-loading a matching .mat file (e.g. water.vert -> Water.mat)
											std::filesystem::path shaderP(vPath);
											std::string stem = shaderP.stem().string();
											if (!stem.empty()) stem[0] = toupper(stem[0]);
											std::string matPath = "Assets/Materials/" + stem + ".mat";
											
											Material* loadedMat = nullptr;
											if (std::filesystem::exists(matPath)) {
												loadedMat = Material::LoadFromFile(matPath);
											}
											
											if (loadedMat) {
												selected->SetMaterial(loadedMat);
												printf("[EditorUI] Auto-loaded material: %s\n", matPath.c_str());
											} else {
												Shader* s = new Shader();
												s->CreateFromFiles(vPath.c_str(), fPath.c_str());
												mat->SetShader(s);
											}
										}
									}
									if (isSelected) ImGui::SetItemDefaultFocus();
								}
							}
						}

						ImGui::EndCombo();
					}
					
					// If using default shader, show some legacy controls or hide them if we want pure shader-driven
					// For now, let's always rely on the DiscoverUniforms list below.

					if (currentShader) {
						ImGui::Separator();
						ImGui::Text("Properties");

						for (auto const& [name, prop] : currentShader->GetUniformProperties()) {
							ImGui::PushID(name.c_str());
							ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
							if (prop.type == Shader::UniformType::Float) {
								float val = mat->GetFloat(name);
								if (ImGui::DragFloat(name.c_str(), &val, 0.01f)) {
									mat->SetFloat(name, val);
									if (name == "radius" && planet) {
										PlanetParams p = planet->GetParams();
										p.radius = val;
										planet->SetParams(p);
									}
								}
								// Defer heavy CPU mesh rebuild until the user finishes dragging to prevent lag
								if (ImGui::IsItemDeactivatedAfterEdit() && name == "radius" && planet) {
									planet->Generate();
								}
							}
							else if (prop.type == Shader::UniformType::Int) {
								int val = mat->GetInt(name);
								if (ImGui::DragInt(name.c_str(), &val, 1)) mat->SetInt(name, val);
							}
							else if (prop.type == Shader::UniformType::Vec3) {
								glm::vec3 val = mat->GetVec3(name);
								if (name.find("Color") != std::string::npos || name.find("color") != std::string::npos) {
									if (ImGui::ColorEdit3(name.c_str(), &val.x)) mat->SetVec3(name, val);
								} else {
									if (ImGui::DragFloat3(name.c_str(), &val.x, 0.01f)) mat->SetVec3(name, val);
								}
							}
							else if (prop.type == Shader::UniformType::Vec2) {
								glm::vec2 val = mat->GetVec2(name);
								if (ImGui::DragFloat2(name.c_str(), &val.x, 0.01f)) mat->SetVec2(name, val);
							}
							else if (prop.type == Shader::UniformType::Vec4) {
								glm::vec4 val = mat->GetVec4(name);
								if (name.find("Color") != std::string::npos || name.find("color") != std::string::npos) {
									if (ImGui::ColorEdit4(name.c_str(), &val.x)) mat->SetVec4(name, val);
								} else {
									if (ImGui::DragFloat4(name.c_str(), &val.x, 0.01f)) mat->SetVec4(name, val);
								}
							}
							ImGui::PopItemWidth();
							ImGui::PopID();
						}
					}

					ImGui::Separator();
					// Live preview sphere
					glm::vec3 previewColor = mat->GetColorRGB();

					RenderMaterialPreview(mat->GetFloat("material.specularIntensity"), mat->GetFloat("material.shininess"), previewColor, 
						(!selected->GetTextureLayers().empty()) ? selected->GetTextureLayers()[0].texture : selected->GetTexture(), 
						(!selected->GetTextureLayers().empty()) ? selected->GetTextureLayers()[0].normalMap : selected->GetNormalMap(), 
						mat->GetVec2("material.tiling"), mat->GetVec2("material.offset"));
						
					if (previewTexture) {
						ImGui::Image((ImTextureID)(intptr_t)previewTexture, ImVec2(PREVIEW_SIZE, PREVIEW_SIZE), ImVec2(0, 1), ImVec2(1, 0));
					}
					if (ImGui::Button("X##ClearMaterial")) { SnapshotBeforeChange(scene); selected->SetMaterial(nullptr); CommitChange(scene, "Clear Material"); }
				} else {
					ImGui::TextDisabled("No Material");
					if (ImGui::Button("Add Material")) {
						SnapshotBeforeChange(scene);
						Material* newMat = new Material(scene.GetMainShader());
						selected->SetMaterial(newMat);
						CommitChange(scene, "Add Material");
					}
				}
				
				// Accept material drop on this section
				if (ImGui::BeginDragDropTarget()) {
					if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("MATERIAL_PATH")) {
						const char* matPath = (const char*)payload->Data;
						Material* loadedMat = Material::LoadFromFile(matPath);
						if (loadedMat) {
							SnapshotBeforeChange(scene);
							selected->SetMaterial(loadedMat);
							CommitChange(scene, "Apply Material");
							printf("Applied material %s\n", matPath);
						}
					}
					ImGui::EndDragDropTarget();
				}
			}

			// --- Components ---
			Component* componentToRemove = nullptr;
			for (auto& comp : selected->GetComponents()) {
				ImGui::PushID(comp.get());
				comp->DrawInspector();
				if (ImGui::Button("Remove Component")) {
					componentToRemove = comp.get();
				}
				ImGui::PopID();
			}
			if (componentToRemove) {
				selected->RemoveComponent(componentToRemove);
			}

			ImGui::Separator();
			if (ImGui::Button("Add Component")) {
				ImGui::OpenPopup("AddComponentPopup");
			}
			if (ImGui::BeginPopup("AddComponentPopup")) {
				if (ImGui::MenuItem("Lua Script")) {
					selected->AddComponent<LuaScriptComponent>("");
				}
				if (ImGui::MenuItem("AudioSource")) {
					selected->AddComponent<AudioSource>("");
				}
				if (ImGui::MenuItem("BoxCollider")) {
					selected->AddComponent<BoxCollider>();
				}
				if (ImGui::MenuItem("MeshCollider")) {
					selected->AddComponent<MeshCollider>();
				}
				if (ImGui::MenuItem("CapsuleCollider")) {
					selected->AddComponent<CapsuleCollider>();
				}
				if (ImGui::MenuItem("RigidBody")) {
					if (!selected->GetComponent<RigidBody>()) {
						selected->AddComponent<RigidBody>();
					} else {
						printf("[EditorUI] WARNING: A RigidBody component already exists on this GameObject.\n");
					}
				}
				if (ImGui::MenuItem("Player")) {
					// Only allow one Player component per scene
					if (!scene.FindPlayer()) {
						selected->AddComponent<Player>();
					} else {
						printf("[EditorUI] WARNING: A Player component already exists in the scene.\n");
					}
				}
				ImGui::EndPopup();
			}
		}
		else if (showLightInspector)
		{
			if (selectedLight >= (int)lights.size()) { ImGui::End(); return; }
			LightObject* light = lights[selectedLight];
			char nameBuf[128];
			strncpy_s(nameBuf, sizeof(nameBuf), light->GetName().c_str(), _TRUNCATE);
			if (ImGui::InputText("Name", nameBuf, sizeof(nameBuf)))
			{
				light->SetName(nameBuf);
			}
			ImGui::Separator();
			ImGui::ColorEdit3("Color", &light->GetColorPtr()->x);
			ImGui::SliderFloat("Ambient", light->GetAmbientIntensityPtr(), 0.0f, 1.0f);
			ImGui::SliderFloat("Diffuse", light->GetDiffuseIntensityPtr(), 0.0f, 2.0f);
			
			if (light->GetPositionPtr()) DrawVec3Control("Position", *light->GetPositionPtr(), 0.0f, 0.1f);
			
			if (light->GetDirectionPtr()) {
				if (light->GetLightType() == LightType::Directional) {
					float* pitchPtr = light->GetPitchPtr();
					float* yawPtr = light->GetYawPtr();
					
					float oldP = *pitchPtr;
					float oldY = *yawPtr;
					
					DrawVec2Control("Rotation", *pitchPtr, *yawPtr, "P", "Y", 0.0f, 0.5f);

					if (*pitchPtr != oldP || *yawPtr != oldY) {
						light->GetDirectionalLight()->UpdateDirectionFromEuler();
					}
					
					glm::vec3& dir = *light->GetDirectionPtr();
					ImGui::TextDisabled("Direction Vector: %.2f, %.2f, %.2f", dir.x, dir.y, dir.z);
				}
				else {
					DrawVec3Control("Direction", *light->GetDirectionPtr(), 0.0f, 0.01f);
				}
			}
			
			if (light->GetConstantPtr()) {
				ImGui::Separator();
				ImGui::Text("Attenuation");
				ImGui::SliderFloat("Constant", light->GetConstantPtr(), 0.01f, 2.0f);
				ImGui::SliderFloat("Linear", light->GetLinearPtr(), 0.001f, 0.5f);
				ImGui::SliderFloat("Exponent", light->GetExponentPtr(), 0.001f, 0.5f);
				
				if (light->GetSpotEdgePtr()) {
					ImGui::Separator();
					ImGui::SliderFloat("Spot Edge", light->GetSpotEdgePtr(), 0.0f, 90.0f);
				}
			}
		}
		else if (showInstanceInspector)
		{
			ImGui::Text("Selected Instances: %d", totalInstancesSelected);
			ImGui::Separator();
			ImGui::Spacing();
			ImGui::TextWrapped("Instances are currently rendered efficiently on the GPU using hardware instancing. You can move them using the transform gizmo.");
			ImGui::Spacing();
			ImGui::Spacing();
			if (ImGui::Button("Extract to GameObjects", ImVec2(-1, 0))) {
				// We must extract group by group. Extracting modifies the cpuInstances and clears selection
				// so we must gather first or be careful
				GameObject* bulkParent = nullptr;
				bool anySelected = false;

				for (auto* group : scene.GetInstancedGroups()) {
					if (group && !group->selectedInstanceIndices.empty()) {
						anySelected = true;
						break;
					}
				}

				if (anySelected) {
					static int extractCounter = 1;
					bulkParent = new GameObject("Extracted Scatters " + std::to_string(extractCounter++));
					bulkParent->SetPrimitiveType("Empty");
					scene.AddObject(bulkParent);

					for (auto* group : scene.GetInstancedGroups()) {
						if (group && !group->selectedInstanceIndices.empty()) {
							group->ExtractInstances(group->selectedInstanceIndices, &scene, bulkParent, false);
						}
					}
				}

				// Clear any remaining selection to switch to the newly extracted objects
				scene.ClearSelection();
			}
			ImGui::Spacing();
			ImGui::TextDisabled("Warning: Extracting many instances will create individual GameObjects and draw calls, significantly decreasing FPS.");
		}

		// Drag-drop target for models (whole inspector area)
		if (ImGui::BeginDragDropTarget()) {
			HandleAssetDrop(scene);
			ImGui::EndDragDropTarget();
		}

		// === Inspector Undo: Finalize when editing ends (single unified finalization) ===
		{
			bool anyActive = ImGui::IsAnyItemActive();
			if (!anyActive && !ImGui::IsMouseDown(0) && inspectorIsEditing) {
				if (inspectorSnapshotObj) {
					auto& objs = scene.GetObjects();
					if (std::find(objs.begin(), objs.end(), inspectorSnapshotObj) != objs.end()) {
						std::string afterSnapshot = SceneSerializer::SnapshotObject(inspectorSnapshotObj);
						if (afterSnapshot != inspectorBeforeSnapshot) {
							scene.GetUndoManager().PushAction(std::make_unique<InspectorObjectAction>(
								&scene, inspectorSnapshotObj, inspectorBeforeSnapshot, afterSnapshot, "Edit Object"));
						}
					}
				}
				else if (inspectorSnapshotLight) {
					auto& lts = scene.GetLights();
					if (std::find(lts.begin(), lts.end(), inspectorSnapshotLight) != lts.end()) {
						std::string afterSnapshot = SceneSerializer::SnapshotLight(inspectorSnapshotLight);
						if (afterSnapshot != inspectorBeforeSnapshot) {
							scene.GetUndoManager().PushAction(std::make_unique<InspectorLightAction>(
								&scene, inspectorSnapshotLight, inspectorBeforeSnapshot, afterSnapshot, "Edit Light"));
						}
					}
				}
				inspectorIsEditing = false;
				inspectorLastActiveID = 0;
				inspectorBeforeSnapshot.clear();
				inspectorSnapshotObj = nullptr;
				inspectorSnapshotLight = nullptr;
			}
		}
	}
	ImGui::End();
}

// RenderViewport renamed to Render (which handles the Scene window)
// RenderViewportDropTarget removed as it's now handled by the Scene window logic

// Graphics settings edits become undo steps once the interaction ends (nothing held, no widget
// active), one per drag or click
void EditorUI::TrackSettingsHistory(SceneManager& scene)
{
	if (!graphicsSettingsPtr) return;
	if (!settingsBaselineValid) {
		std::memcpy(&settingsBaseline, graphicsSettingsPtr, sizeof(GraphicsSettings)); // Bytes, padding included: memcmp below
		settingsBaselineValid = true;
		return;
	}
	if (ImGui::IsAnyItemActive() || ImGui::IsMouseDown(0) || ImGui::IsMouseDown(1)) return;
	if (std::memcmp(&settingsBaseline, graphicsSettingsPtr, sizeof(GraphicsSettings)) == 0) return;
	GraphicsSettings before = settingsBaseline;
	std::memcpy(&settingsBaseline, graphicsSettingsPtr, sizeof(GraphicsSettings));
	scene.GetUndoManager().PushAction(std::make_unique<SettingsEditAction>(
		[this](const GraphicsSettings& s) {
			if (!graphicsSettingsPtr) return;
			std::memcpy(graphicsSettingsPtr, &s, sizeof(GraphicsSettings));
			std::memcpy(&settingsBaseline, &s, sizeof(GraphicsSettings));
		}, before, settingsBaseline, "Graphics settings"));
}

void EditorUI::RenderGraphicsSettings(SceneManager* sceneManager)
{
	if (!windowState.isGraphicsSettingsOpen || !graphicsSettingsPtr) return;

	ImGui::SetNextWindowSize(ImVec2(320, 380), ImGuiCond_FirstUseEver);

	if (ImGui::Begin("Graphics Settings", &windowState.isGraphicsSettingsOpen, ImGuiWindowFlags_NoCollapse))
	{
		// Every section has its own reset; this one restores the whole window (asks first)
		if (ImGui::Button("Reset All to Defaults", ImVec2(-1, 0))) ImGui::OpenPopup("Reset all graphics settings?");
		if (ImGui::BeginPopupModal("Reset all graphics settings?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
		{
			ImGui::Text("Every value in Graphics Settings goes back to its default.");
			if (ImGui::Button("Reset", ImVec2(120, 0))) {
				*graphicsSettingsPtr = GraphicsSettings();
				ImGui::CloseCurrentPopup();
			}
			ImGui::SameLine();
			if (ImGui::Button("Cancel", ImVec2(120, 0))) ImGui::CloseCurrentPopup();
			ImGui::EndPopup();
		}
		ImGui::Separator();

		if (ImGui::CollapsingHeader("Anti-Aliasing", ImGuiTreeNodeFlags_DefaultOpen))
		{
			GraphicsSettings& g = *graphicsSettingsPtr;
			ImGui::Checkbox("Temporal Anti-Aliasing (TAA)", &g.taaEnabled);
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("Smooths edges, leaves, needles and the dithered LOD fades by accumulating\n"
					"jittered frames. One full-screen pass: far cheaper than MSAA.");
			if (!g.taaEnabled) ImGui::BeginDisabled();
			ImGui::SliderFloat("Sharpening", &g.taaSharpness, 0.0f, 1.0f, "%.2f");
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Contrast-adaptive sharpening (AMD CAS) of the TAA result");
			if (!g.taaEnabled) ImGui::EndDisabled();
		}

		if (ImGui::CollapsingHeader("Exposure & Tone Mapping", ImGuiTreeNodeFlags_DefaultOpen))
		{
			GraphicsSettings& g = *graphicsSettingsPtr;
			const char* tonemappers[] = { "Neutral (keeps the look)", "AgX (filmic)", "ACES (filmic)" };
			ImGui::Combo("Tone Mapper", &g.tonemapper, tonemappers, 3);
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("Neutral: everything up to 0.75 as before, only the highlights roll off instead of clipping.\n"
					"AgX / ACES: filmic curves with their own contrast and colour.");
			ImGui::SliderFloat("Exposure (EV)", &g.exposureCompensation, -3.0f, 3.0f, "%+.2f");
			ImGui::Checkbox("Auto Exposure", &g.autoExposure);
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("The eye adapts: brighter in dark views, darker against a bright sky");
			if (!g.autoExposure) ImGui::BeginDisabled();
			ImGui::SliderFloat("Target Brightness", &g.exposureKey, 0.05f, 0.6f, "%.2f");
			ImGui::SliderFloat("Adaptation", &g.exposureStrength, 0.0f, 1.0f, "%.2f");
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("How much of the difference to the target the eye makes up (1 = all of it)");
			ImGui::SliderFloat("Adaptation Range (EV)", &g.exposureRange, 0.0f, 4.0f, "%.1f");
			ImGui::SliderFloat("Adaptation Speed", &g.exposureAdaptSpeed, 0.1f, 6.0f, "%.1f");
			if (!g.autoExposure) ImGui::EndDisabled();
			ImGui::SliderFloat("Bloom", &g.bloomIntensity, 0.0f, 0.3f, "%.3f");
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Share of the light the lens scatters around bright things:\nthe sun, its glints on the water, the lit edges of clouds. 0 = none");
			ImGui::SliderFloat("Bloom Spread", &g.bloomSpread, 0.0f, 0.95f, "%.2f");
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("A tight glow or a wide veil of light");
			if (ImGui::Button("Reset Defaults##Exposure", ImVec2(-1, 0))) {
				GraphicsSettings d;
				g.tonemapper = d.tonemapper; g.autoExposure = d.autoExposure; g.exposureCompensation = d.exposureCompensation;
				g.exposureKey = d.exposureKey; g.exposureStrength = d.exposureStrength; g.exposureRange = d.exposureRange;
				g.exposureAdaptSpeed = d.exposureAdaptSpeed;
				g.bloomIntensity = d.bloomIntensity; g.bloomSpread = d.bloomSpread;
			}
		}

		if (ImGui::CollapsingHeader("Global Illumination", ImGuiTreeNodeFlags_DefaultOpen))
		{
			GraphicsSettings& g = *graphicsSettingsPtr;
			ImGui::Checkbox("Global Illumination (ray traced)", &g.giEnabled);
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("Software ray tracing through a voxel copy of the scene (no RT hardware needed):\n"
					"shade under trees and indoors, light bounced off lit surfaces, colour bleeding.\n"
					"Replaces the sun's flat ambient light.");
			if (!g.giEnabled) ImGui::BeginDisabled();
			const char* qualities[] = { "Low (integrated GPUs)", "Medium", "High" };
			ImGui::Combo("Quality##GI", &g.giQuality, qualities, 3);
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("Voxel detail, probe density and rays per probe.\nLow: 64^3 voxels x 3 levels, 4k probes, 32 rays.\nHigh: 128^3 x 4, 32k probes, 64 rays.");
			ImGui::SliderFloat("Intensity##GI", &g.giIntensity, 0.0f, 2.0f, "%.2f");
			ImGui::SliderFloat("Bounce", &g.giBounce, 0.0f, 1.0f, "%.2f");
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("How much light keeps bouncing between surfaces");
			ImGui::SliderFloat("Sky Colour", &g.giSkyColour, 0.0f, 1.0f, "%.2f");
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("Colour of the light from the sky (the shade):\n"
					"0 = the sun's ambient colour, as without global illumination\n"
					"1 = the sky's own colours (blue shade by day, purple at dusk)");
			if (!g.giEnabled) ImGui::EndDisabled();
			if (ImGui::Button("Reset Defaults##GI", ImVec2(-1, 0))) {
				GraphicsSettings d;
				g.giEnabled = d.giEnabled; g.giQuality = d.giQuality; g.giIntensity = d.giIntensity; g.giBounce = d.giBounce;
				g.giSkyColour = d.giSkyColour;
			}
		}

		if (ImGui::CollapsingHeader("Reflections", ImGuiTreeNodeFlags_DefaultOpen))
		{
			GraphicsSettings& g = *graphicsSettingsPtr;
			ImGui::Checkbox("Screen-Space Reflections", &g.ssrEnabled);
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("Reflective materials trace their reflection on screen (one glossy ray per pixel,\n"
					"smoothed by TAA) and fall back to their reflection probe off screen.");
			if (!g.ssrEnabled) ImGui::BeginDisabled();
			ImGui::SliderFloat("Max Ray Distance (m)", &g.ssrMaxDistance, 5.0f, 300.0f, "%.0f");
			if (!g.ssrEnabled) ImGui::EndDisabled();
			ImGui::SliderInt("Probe Faces / Frame", &g.probeFacesPerFrame, 0, 6);
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("Cubemap faces of the reflection probes refreshed each frame (round-robin).\n"
					"0: captured once. Each face is one small view of the scene.");
			if (ImGui::Button("Reset Defaults##Reflections", ImVec2(-1, 0))) {
				GraphicsSettings d;
				g.ssrEnabled = d.ssrEnabled; g.ssrMaxDistance = d.ssrMaxDistance; g.probeFacesPerFrame = d.probeFacesPerFrame;
			}
		}

		if (ImGui::CollapsingHeader("Ambient Occlusion", ImGuiTreeNodeFlags_DefaultOpen))
		{
			GraphicsSettings& g = *graphicsSettingsPtr;
			ImGui::Checkbox("GTAO", &g.aoEnabled);
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Contact shadows in creases, under rocks and logs, where plants meet the ground.\nHalf resolution; TAA smooths its noise.");
			if (!g.aoEnabled) ImGui::BeginDisabled();
			ImGui::SliderFloat("Radius (m)", &g.aoRadius, 0.2f, 4.0f, "%.2f");
			ImGui::SliderFloat("Strength##AO", &g.aoStrength, 0.0f, 1.0f, "%.2f");
			if (!g.aoEnabled) ImGui::EndDisabled();
			if (ImGui::Button("Reset Defaults##AO", ImVec2(-1, 0))) {
				GraphicsSettings d;
				g.aoEnabled = d.aoEnabled; g.aoRadius = d.aoRadius; g.aoStrength = d.aoStrength;
			}
		}

		if (ImGui::CollapsingHeader("Level of Detail", ImGuiTreeNodeFlags_DefaultOpen))
		{
			GraphicsSettings& g = *graphicsSettingsPtr;

			// The stages an object goes through as it gets further away (LODPolicy.h). A stage
			// switched off is skipped; the last one in use reaches the render distance.
			ImGui::SeparatorText("Stages (distance from the camera)");
			int lastMesh = -1;
			for (int i = 0; i < 3; i++) if (g.lodEnabled[i]) lastMesh = i;
			static const char* stageNames[3] = { "LOD0", "LOD1", "LOD2" };
			float previousEnd = 0.0f;
			for (int i = 0; i < 3; i++) {
				ImGui::PushID(i);
				ImGui::Checkbox("##on", &g.lodEnabled[i]);
				if (ImGui::IsItemHovered())
					ImGui::SetTooltip("%s on/off. Off: never drawn, the next stage in use starts\nwhere the previous one ends (e.g. LOD2 off: LOD1, then the impostors).", stageNames[i]);
				ImGui::SameLine();
				bool reachesRenderDistance = g.lodEnabled[i] && i == lastMesh && !g.impostors;
				char format[64];
				if (!g.lodEnabled[i]) snprintf(format, sizeof(format), "off");
				else if (reachesRenderDistance) snprintf(format, sizeof(format), "%.0f m to the render distance", previousEnd);
				else snprintf(format, sizeof(format), "%.0f to %%.0f m", previousEnd);
				ImGui::BeginDisabled(!g.lodEnabled[i] || reachesRenderDistance);
				ImGui::DragFloat(stageNames[i], &g.lodDistance[i], 1.0f, previousEnd + 1.0f, 20000.0f, format, ImGuiSliderFlags_AlwaysClamp);
				ImGui::EndDisabled();
				if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
					ImGui::SetTooltip("Distance where %s ends (camera to the object's centre).\nLater stages are pushed out so they never start before it.", stageNames[i]);
				if (g.lodEnabled[i]) {
					g.lodDistance[i] = std::max(g.lodDistance[i], previousEnd + 1.0f);
					previousEnd = g.lodDistance[i];
				}
				ImGui::PopID();
			}
			ImGui::Checkbox("Impostors", &g.impostors);
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("Last stage: every tree is one card baked from its full LOD0 (8 x 8 views, lit live),\nthe whole crown for two triangles. Shadow cascades use the same cards.\nObjects without an impostor (rocks, plants) keep their last LOD in use.");
			if (g.impostors) {
				ImGui::SameLine();
				ImGui::TextDisabled("trees from %.0f m to the render distance", previousEnd);
				const int sizes[] = { 1024, 2048, 4096 };
				const char* labels[] = { "1024 (128 px views)", "2048 (256 px views)", "4096 (512 px views)" };
				int current = g.impostorResolution <= 1024 ? 0 : (g.impostorResolution >= 4096 ? 2 : 1);
				if (ImGui::Combo("Impostor Resolution", &current, labels, 3)) g.impostorResolution = sizes[current];
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("Atlas size per tree type (video memory: about 12 / 48 / 190 MB each).\nRaise it when the impostors start close to the camera.");
			}

			ImGui::Spacing();
			ImGui::Checkbox("LOD Cross-fade", &g.lodCrossfade);
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Dithered transition over the last 15%% of a stage instead of a pop");
			ImGui::DragFloat("Render Distance", &g.renderDistance, 10.0f, 10.0f, 20000.0f, "%.0f m");
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Hard cut-off; big objects (trees) are drawn up to 10x further");

			ImGui::SeparatorText("Detail Foliage (grass)");
			ImGui::DragFloat("Detail Distance", &g.detailDistance, 1.0f, 10.0f, 2000.0f, "%.0f m");
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Grass thins out to a quarter of its blades by this distance;\nthe remaining blades grow so the ground stays covered");
			ImGui::SliderFloat("Detail Density", &g.detailDensity, 0.1f, 1.0f, "%.2f");

			if (ImGui::Button("Reset Defaults##LOD", ImVec2(-1, 0))) {
				GraphicsSettings defaults;
				for (int i = 0; i < 3; i++) {
					g.lodEnabled[i] = defaults.lodEnabled[i];
					g.lodDistance[i] = defaults.lodDistance[i];
				}
				g.lodCrossfade = defaults.lodCrossfade;
				g.renderDistance = defaults.renderDistance;
				g.impostors = defaults.impostors;
				g.impostorResolution = defaults.impostorResolution;
				g.detailDistance = defaults.detailDistance;
				g.detailDensity = defaults.detailDensity;
			}
		}

		if (ImGui::CollapsingHeader("Wind", ImGuiTreeNodeFlags_DefaultOpen))
		{
			GraphicsSettings& g = *graphicsSettingsPtr;
			// Beaufort scale for the speed
			static const float beaufortLimits[] = { 0.5f, 1.6f, 3.4f, 5.5f, 8.0f, 10.8f, 13.9f, 17.2f, 20.8f, 24.5f, 28.5f, 32.7f };
			static const char* beaufortNames[] = { "calm", "light air", "light breeze", "gentle breeze", "moderate breeze",
				"fresh breeze", "strong breeze", "near gale", "gale", "strong gale", "storm", "violent storm", "hurricane" };
			int beaufort = 0;
			while (beaufort < 12 && g.windSpeed >= beaufortLimits[beaufort]) beaufort++;
			char speedFormat[64];
			snprintf(speedFormat, sizeof(speedFormat), "%%.1f m/s - %s", beaufortNames[beaufort]);
			ImGui::SliderFloat("Speed##wind", &g.windSpeed, 0.0f, 30.0f, speedFormat);
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Mean wind speed. Trees lean and sway, branches bob, leaves flutter, grass bends\nand the lake gets choppier as it rises (Beaufort scale shown).");

			// Direction: slider + a small top-down compass (+X right, +Z down)
			ImGui::SliderFloat("Direction##wind", &g.windDirection, 0.0f, 360.0f, "%.0f deg");
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Where the wind blows toward, in the xz plane (0 = +X, 90 = +Z).\nThe clouds and the fog wisps drift this way too.");
			{
				const float r = 22.0f;
				ImVec2 origin = ImGui::GetCursorScreenPos();
				ImVec2 c(origin.x + r + 4.0f, origin.y + r + 2.0f);
				ImDrawList* dl = ImGui::GetWindowDrawList();
				dl->AddCircle(c, r, IM_COL32(150, 150, 150, 160), 32, 1.5f);
				float a = g.windDirection * 3.14159265f / 180.0f;
				ImVec2 tip(c.x + std::cos(a) * (r - 3.0f), c.y + std::sin(a) * (r - 3.0f));
				ImVec2 tail(c.x - std::cos(a) * (r - 6.0f), c.y - std::sin(a) * (r - 6.0f));
				ImU32 arrow = IM_COL32(120, 200, 255, 255);
				dl->AddLine(tail, tip, arrow, 2.5f);
				ImVec2 side(-std::sin(a) * 5.0f, std::cos(a) * 5.0f);
				ImVec2 back(tip.x - std::cos(a) * 8.0f, tip.y - std::sin(a) * 8.0f);
				dl->AddTriangleFilled(tip, ImVec2(back.x + side.x, back.y + side.y), ImVec2(back.x - side.x, back.y - side.y), arrow);
				ImGui::Dummy(ImVec2(r * 2.0f + 8.0f, r * 2.0f + 4.0f));
				ImGui::SameLine();
				ImGui::TextDisabled("top-down: +X right, +Z down");
			}

			ImGui::SliderFloat("Gustiness", &g.windGustiness, 0.0f, 1.0f, "%.2f");
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("0 = steady wind. Higher: gusts sweep across the land downwind as wide fronts,\nvisible as waves over the grass and trees bowing one after another.");
			ImGui::SliderFloat("Turbulence", &g.windTurbulence, 0.0f, 1.0f, "%.2f");
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Small, fast swirls on top of the gusts: restless flicking and fluttering");

			ImGui::SeparatorText("Response");
			ImGui::SliderFloat("Tree Sway", &g.windTreeSway, 0.0f, 3.0f, "x %.2f");
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Trunks lean and sway (bigger trees slower), branches bob and swing");
			ImGui::SliderFloat("Leaf Flutter", &g.windLeafFlutter, 0.0f, 3.0f, "x %.2f");
			ImGui::SliderFloat("Grass Bend", &g.windGrassBend, 0.0f, 3.0f, "x %.2f");

			if (ImGui::Button("Reset Defaults##Wind", ImVec2(-1, 0))) {
				GraphicsSettings defaults;
				g.windSpeed = defaults.windSpeed;
				g.windDirection = defaults.windDirection;
				g.windGustiness = defaults.windGustiness;
				g.windTurbulence = defaults.windTurbulence;
				g.windTreeSway = defaults.windTreeSway;
				g.windLeafFlutter = defaults.windLeafFlutter;
				g.windGrassBend = defaults.windGrassBend;
			}
		}

		if (ImGui::CollapsingHeader("Water", ImGuiTreeNodeFlags_DefaultOpen))
		{
			GraphicsSettings& g = *graphicsSettingsPtr;
			ImGui::SliderFloat("Detail Distance##water", &g.waterDetail, 0.5f, 6.0f, "x %.1f", ImGuiSliderFlags_Logarithmic);
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("How far the fine ripples and the foam bubbles of lakes and rivers keep their detail.\nx 1 = until they would start to shimmer, x 2 = twice as far (more shimmer near the horizon).");
			ImGui::SliderFloat("Reflection Resolution##water", &g.waterReflectionScale, 0.25f, 1.0f, "x %.2f");
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Resolution of the mirrored scene, as a share of the viewport's.\nThe ripples blur it: x 0.5 is enough for most water, x 1 for a glassy lake.");
			ImGui::SliderFloat("Caustics##water", &g.waterCaustics, 0.0f, 2.0f, "%.2f");
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Sunlight the ripples focus on the bed of clear, shallow water (0 = none).");
			if (ImGui::Button("Reset Defaults##Water", ImVec2(-1, 0))) {
				GraphicsSettings defaults;
				g.waterDetail = defaults.waterDetail;
				g.waterReflectionScale = defaults.waterReflectionScale;
				g.waterCaustics = defaults.waterCaustics;
			}
		}

		if (ImGui::CollapsingHeader("Shadows", ImGuiTreeNodeFlags_DefaultOpen))
		{
			GraphicsSettings& g = *graphicsSettingsPtr;
			ImGui::DragFloat("Shadow Distance", &g.shadowDistance, 1.0f, 10.0f, 2000.0f, "%.0f m");
			ImGui::SliderInt("Cascades", &g.shadowCascades, 1, 4);
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("More cascades = sharper shadows near the camera.\nEach cascade only draws what lands in its own area, with cheaper LODs further out.");
			const char* resolutions[] = { "1024", "2048", "4096" };
			int resIndex = g.shadowResolution <= 1024 ? 0 : (g.shadowResolution <= 2048 ? 1 : 2);
			if (ImGui::Combo("Resolution", &resIndex, resolutions, 3)) g.shadowResolution = 1024 << resIndex;
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Per cascade");
			ImGui::SliderFloat("Cascade Split", &g.shadowCascadeSplit, 0.0f, 1.0f, "%.2f");
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("0 = even split distances, 1 = logarithmic (sharper near the camera, coarser far away)");
			ImGui::Checkbox("Spread Updates", &g.shadowSpreadUpdates);
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("The shadows near the camera are redrawn every frame, the further ones every 2nd and 4th.\nMuch cheaper in dense forests; off = everything, every frame.");
			ImGui::SliderInt("Shadow LOD Bias", &g.shadowLodBias, 0, 2);
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Each further cascade may draw a cheaper LOD (0 = always the LOD the camera sees)");
			ImGui::DragFloat("Grass Shadow Distance", &g.detailShadowDistance, 0.5f, 0.0f, 200.0f, "%.0f m");

			if (ImGui::Button("Reset Defaults##Shadows", ImVec2(-1, 0))) {
				GraphicsSettings defaults;
				g.shadowDistance = defaults.shadowDistance;
				g.shadowCascades = defaults.shadowCascades;
				g.shadowResolution = defaults.shadowResolution;
				g.shadowCascadeSplit = defaults.shadowCascadeSplit;
				g.shadowSpreadUpdates = defaults.shadowSpreadUpdates;
				g.shadowLodBias = defaults.shadowLodBias;
				g.detailShadowDistance = defaults.detailShadowDistance;
			}
		}

		if (ImGui::CollapsingHeader("Sky & Environment", ImGuiTreeNodeFlags_DefaultOpen))
		{
			ImGui::Checkbox("Enable Volumetric Sky", &graphicsSettingsPtr->volumetricSkyEnabled);
			ImGui::Separator();

			if (!graphicsSettingsPtr->volumetricSkyEnabled) {
				ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.4f);
				ImGui::BeginDisabled();
			}

			const char* skyTypes[] = { "Atmospheric", "Universe" };
			int currentSkyType = (int)graphicsSettingsPtr->skyboxType;
			if (ImGui::Combo("Skybox Type", &currentSkyType, skyTypes, IM_ARRAYSIZE(skyTypes))) {
				graphicsSettingsPtr->skyboxType = (SkyboxType)currentSkyType;
			}

			ImGui::Separator();

			if (graphicsSettingsPtr->skyboxType == SkyboxType::Atmospheric) {
				ImGui::Text("Atmosphere");
				ImGui::Checkbox("Physical Atmosphere", &graphicsSettingsPtr->physicalAtmosphere);
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("Air, haze and ozone over a round planet (Hillaire 2020, Unreal's SkyAtmosphere):\nthe sky's colours at every sun height - blue hour, the earth's shadow, pink clouds after sunset -\nand the scene fading into the same air with its distance. Off: the gradient colours");
				if (!graphicsSettingsPtr->physicalAtmosphere) ImGui::BeginDisabled();
				ImGui::SliderFloat("Visibility (km)", &graphicsSettingsPtr->atmosphereVisibility, 2.0f, 200.0f, "%.0f", ImGuiSliderFlags_Logarithmic);
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("How far one sees through the haze: 200 = crystal clear, 20 = a summer evening, 5 = misty");
				ImGui::SliderFloat("Aerial Perspective", &graphicsSettingsPtr->aerialPerspectiveScale, 0.0f, 30.0f, "%.1fx");
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("The scene's distances count this many times in the air (Unreal's Aerial Perspective View Distance Scale):\na 2 km map layered into the haze like a 12 km view. 0 = no haze on the scene");
				ImGui::SliderFloat("Sky Intensity", &graphicsSettingsPtr->skyIntensity, 0.5f, 30.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("The sun's illuminance on the sky and the haze");
				ImGui::SliderFloat("Time of Day Exposure", &graphicsSettingsPtr->timeOfDayExposure, 0.0f, 1.0f);
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("How much of the light lost at a low sun the exposure gives back, like a camera adapting:\n0 = the blue hour as dark as it is, 1 = as bright as noon");
				ImGui::SliderFloat("Sun Size", &graphicsSettingsPtr->sunSize, 1.0f, 10.0f, "%.1fx");
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("The sun's disc, times its real size. Near the horizon it looks bigger still");
				ImGui::SliderFloat("Sun Glow", &graphicsSettingsPtr->sunGlow, 0.0f, 3.0f, "%.2f");
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("The bright air close around the sun (the bloom comes on top)");
				ImGui::SliderFloat("Sun Rays", &graphicsSettingsPtr->sunRays, 0.0f, 3.0f, "%.2f");
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("The fine rays an eye sees around the sun. Part of the God Rays pass");
				if (!graphicsSettingsPtr->physicalAtmosphere) ImGui::EndDisabled();
				if (ImGui::Button("Reset Defaults##Atmosphere", ImVec2(-1, 0))) {
					GraphicsSettings defaults;
					graphicsSettingsPtr->physicalAtmosphere = defaults.physicalAtmosphere;
					graphicsSettingsPtr->atmosphereVisibility = defaults.atmosphereVisibility;
					graphicsSettingsPtr->aerialPerspectiveScale = defaults.aerialPerspectiveScale;
					graphicsSettingsPtr->skyIntensity = defaults.skyIntensity;
					graphicsSettingsPtr->timeOfDayExposure = defaults.timeOfDayExposure;
					graphicsSettingsPtr->sunSize = defaults.sunSize;
					graphicsSettingsPtr->sunGlow = defaults.sunGlow;
					graphicsSettingsPtr->sunRays = defaults.sunRays;
				}
				ImGui::Separator();

				ImGui::Text("Procedural Clouds");
				ImGui::Checkbox("Enable Clouds", &graphicsSettingsPtr->cloudsEnabled);
				
				if (!graphicsSettingsPtr->cloudsEnabled) {
					ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.4f);
					ImGui::BeginDisabled();
				}
				
				ImGui::SliderFloat("Cloud Density", &graphicsSettingsPtr->cloudsDensity, 0.1f, 0.9f);
				ImGui::SliderFloat("Cloud Type", &graphicsSettingsPtr->cloudsLayer, 0.0f, 1.0f);
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("0 = cumulus: towers with blue sky between them. 1 = stratocumulus: a broad low layer of sheets and rolls, lit from below at sunset");
				ImGui::SliderFloat("Cloud Speed", &graphicsSettingsPtr->cloudsSpeed, 0.0f, 0.5f);
				ImGui::SliderFloat("Cloud Sharpness", &graphicsSettingsPtr->cloudsSharpness, 0.05f, 1.0f);
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("How deep the fine billows and wisps are carved");
				ImGui::SliderFloat("High Clouds", &graphicsSettingsPtr->cloudsHigh, 0.0f, 1.0f);
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("Cirrus: thin combed veils of ice far above the other clouds, glowing around the sun. 0 = none");
				ImGui::Checkbox("Cloud Shadows", &graphicsSettingsPtr->cloudShadowsEnabled);
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("The clouds shade the ground, the water and the fog under them, and the shadows drift with them");
				if (!graphicsSettingsPtr->cloudShadowsEnabled) ImGui::BeginDisabled();
				ImGui::SliderFloat("Cloud Shadow Strength", &graphicsSettingsPtr->cloudShadowStrength, 0.0f, 1.0f);
				if (!graphicsSettingsPtr->cloudShadowsEnabled) ImGui::EndDisabled();

				if (ImGui::Button("Reset Defaults##Clouds", ImVec2(-1, 0))) {
					GraphicsSettings defaults;
					graphicsSettingsPtr->cloudsDensity = defaults.cloudsDensity;
					graphicsSettingsPtr->cloudsLayer = defaults.cloudsLayer;
					graphicsSettingsPtr->cloudsSpeed = defaults.cloudsSpeed;
					graphicsSettingsPtr->cloudsSharpness = defaults.cloudsSharpness;
					graphicsSettingsPtr->cloudsHigh = defaults.cloudsHigh;
					graphicsSettingsPtr->cloudShadowsEnabled = defaults.cloudShadowsEnabled;
					graphicsSettingsPtr->cloudShadowStrength = defaults.cloudShadowStrength;
				}

				if (!graphicsSettingsPtr->cloudsEnabled) {
					ImGui::EndDisabled();
					ImGui::PopStyleVar();
				}
			}
			else if (graphicsSettingsPtr->skyboxType == SkyboxType::Universe) {
				ImGui::Text("Universe Settings");
				ImGui::SliderFloat("Star Density", &graphicsSettingsPtr->universeStarDensity, 0.1f, 2.0f);
				ImGui::SliderFloat("Star Brightness", &graphicsSettingsPtr->universeStarBrightness, 0.1f, 5.0f);
				ImGui::SliderFloat("Nebula Intensity", &graphicsSettingsPtr->universeNebulaIntensity, 0.0f, 2.0f);
				ImGui::SliderFloat("Universe Speed", &graphicsSettingsPtr->universeSpeed, 0.0f, 0.1f);
				ImGui::ColorEdit3("Nebula Color 1", &graphicsSettingsPtr->universeNebulaColor1.x);
				ImGui::ColorEdit3("Nebula Color 2", &graphicsSettingsPtr->universeNebulaColor2.x);

				if (ImGui::Button("Reset Defaults##Universe", ImVec2(-1, 0))) {
					GraphicsSettings defaults;
					graphicsSettingsPtr->universeStarDensity = defaults.universeStarDensity;
					graphicsSettingsPtr->universeStarBrightness = defaults.universeStarBrightness;
					graphicsSettingsPtr->universeNebulaIntensity = defaults.universeNebulaIntensity;
					graphicsSettingsPtr->universeSpeed = defaults.universeSpeed;
					graphicsSettingsPtr->universeNebulaColor1 = defaults.universeNebulaColor1;
					graphicsSettingsPtr->universeNebulaColor2 = defaults.universeNebulaColor2;
				}
			}

			if (!graphicsSettingsPtr->volumetricSkyEnabled) {
				ImGui::EndDisabled();
				ImGui::PopStyleVar();
			}
		}

		if (ImGui::CollapsingHeader("Screen Space God Rays", ImGuiTreeNodeFlags_DefaultOpen))
		{
			ImGui::Checkbox("Enable God Rays", &graphicsSettingsPtr->godraysEnabled);
			ImGui::Separator();

			if (!graphicsSettingsPtr->godraysEnabled) {
				ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.4f);
				ImGui::BeginDisabled();
			}

			ImGui::SliderFloat("Decay", &graphicsSettingsPtr->godraysDecay, 0.8f, 1.0f);
			ImGui::SliderFloat("Density", &graphicsSettingsPtr->godraysDensity, 0.1f, 1.0f);

			if (ImGui::Button("Reset Defaults##GodRays", ImVec2(-1, 0))) {
				GraphicsSettings defaults;
				graphicsSettingsPtr->godraysDecay = defaults.godraysDecay;
				graphicsSettingsPtr->godraysDensity = defaults.godraysDensity;
			}

			if (!graphicsSettingsPtr->godraysEnabled) {
				ImGui::EndDisabled();
				ImGui::PopStyleVar();
			}
		}

		if (ImGui::CollapsingHeader("Volumetric Fog", ImGuiTreeNodeFlags_DefaultOpen))
		{
			GraphicsSettings& g = *graphicsSettingsPtr;
			ImGui::Checkbox("Enable Volumetric Fog", &g.volumetricFogEnabled);
			ImGui::Separator();

			if (!g.volumetricFogEnabled) {
				ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.4f);
				ImGui::BeginDisabled();
			}

			const char* qualities[] = { "Low (16px tiles, 64 slices)", "Medium (8px tiles, 64 slices)", "High (8px tiles, 128 slices)" };
			ImGui::Combo("Quality##Fog", &g.fogQuality, qualities, 3);

			ImGui::SeparatorText("Medium");
			ImGui::DragFloat("Density##Fog", &g.fogDensity, 0.0005f, 0.0f, 0.2f, "%.4f /m");
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Extinction per metre at and below the base height");
			ImGui::DragFloat("Base Height##Fog", &g.fogBaseHeight, 0.5f, -1000.0f, 5000.0f, "%.1f m");
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("World height below which the fog is at full density (valley fog)");
			ImGui::DragFloat("Height Falloff##Fog", &g.fogHeightFalloff, 0.001f, 0.0f, 1.0f, "%.3f /m");
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("How fast the fog thins out above the base height (0 = same density everywhere)");
			ImGui::DragFloat("Range##Fog", &g.fogRange, 1.0f, 20.0f, 2000.0f, "%.0f m");
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("View distance covered by the froxel grid; beyond it the fog stays as at this distance");
			ImGui::ColorEdit3("Albedo##Fog", &g.fogAlbedo.x);

			ImGui::SeparatorText("Lighting");
			ImGui::SliderFloat("Anisotropy (g)##Fog", &g.fogAnisotropy, -0.9f, 0.95f);
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Forward scattering: glow around the sun and light shafts through gaps");
			ImGui::SliderFloat("Sun Intensity##Fog", &g.fogSunIntensity, 0.0f, 3.0f);
			ImGui::SliderFloat("Ambient Intensity##Fog", &g.fogAmbientIntensity, 0.0f, 3.0f);

			ImGui::SeparatorText("Wisps");
			ImGui::SliderFloat("Noise Strength##Fog", &g.fogNoiseStrength, 0.0f, 1.0f);
			ImGui::DragFloat("Noise Scale##Fog", &g.fogNoiseScale, 0.0005f, 0.001f, 0.5f, "%.4f");
			ImGui::DragFloat("Wind Speed##Fog", &g.fogWindSpeed, 0.05f, 0.0f, 20.0f, "%.2f m/s");

			ImGui::SeparatorText("Temporal");
			ImGui::SliderFloat("New Frame Weight##Fog", &g.fogTemporalBlend, 0.05f, 1.0f);
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Lower = smoother fog (more frames averaged), higher = less ghosting when moving fast.\nChanging any fog or sun setting resets the history, so edits show up immediately.");

			if (ImGui::Button("Reset Defaults##Fog", ImVec2(-1, 0))) {
				GraphicsSettings defaults;
				g.fogQuality = defaults.fogQuality;
				g.fogDensity = defaults.fogDensity;
				g.fogBaseHeight = defaults.fogBaseHeight;
				g.fogHeightFalloff = defaults.fogHeightFalloff;
				g.fogRange = defaults.fogRange;
				g.fogAnisotropy = defaults.fogAnisotropy;
				g.fogAlbedo = defaults.fogAlbedo;
				g.fogSunIntensity = defaults.fogSunIntensity;
				g.fogAmbientIntensity = defaults.fogAmbientIntensity;
				g.fogNoiseStrength = defaults.fogNoiseStrength;
				g.fogNoiseScale = defaults.fogNoiseScale;
				g.fogWindSpeed = defaults.fogWindSpeed;
				g.fogTemporalBlend = defaults.fogTemporalBlend;
			}

			if (!g.volumetricFogEnabled) {
				ImGui::EndDisabled();
				ImGui::PopStyleVar();
			}
		}

		if (ImGui::CollapsingHeader("Debug Visualizers", ImGuiTreeNodeFlags_DefaultOpen))
		{
			ImGui::Checkbox("LOD Coloring (R=0, G=1, B=2)", &graphicsSettingsPtr->debugLODColoring);
			ImGui::Checkbox("Show Bounding Boxes & Spheres", &graphicsSettingsPtr->debugShowBounds);
			ImGui::Checkbox("Freeze Culling Frustum", &graphicsSettingsPtr->debugFreezeCulling);
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("Freezes the frustum used for culling to current camera position, allowing you to fly 'outside' and see what is being culled.");
			ImGui::Checkbox("Show Wireframe", &graphicsSettingsPtr->showWireframe);
			ImGui::Checkbox("Show Culling Debug (G=Vis, R=Cull)", &graphicsSettingsPtr->debugShowCulling);
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("Draws green wireframe over visible objects and red over culled ones.");

			ImGui::Separator();
			ImGui::Text("Occlusion Culling");
			ImGui::Checkbox("Enable Occlusion Culling", &graphicsSettingsPtr->enableOcclusionCulling);
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("Uses zero-latency Hi-Z depth map to cull objects behind terrain.");
			
			ImGui::Checkbox("Show Hi-Z Map", &graphicsSettingsPtr->debugShowHiZ);
			
			if (graphicsSettingsPtr->debugShowHiZ && sceneManager && sceneManager->GetHiZTexture() > 0)
			{
				// Generate linearized debug visualization (raw depth is all ~1.0 due to perspective compression)
				sceneManager->GenerateHiZDebug(0.1f, 20000.0f);
				
				GLuint debugTex = sceneManager->GetHiZDebugTexture();
				if (debugTex > 0) {
					ImGui::Text("Hi-Z Depth (Linearized, near=white):");
					ImVec2 size(ImGui::GetContentRegionAvail().x, ImGui::GetContentRegionAvail().x * (1080.0f / 1920.0f));
					ImGui::Image((void*)(intptr_t)debugTex, size, ImVec2(0, 1), ImVec2(1, 0));
				}
			}

			if (ImGui::Button("Reset Defaults##Debug", ImVec2(-1, 0))) {
				GraphicsSettings defaults;
				graphicsSettingsPtr->debugLODColoring = defaults.debugLODColoring;
				graphicsSettingsPtr->debugShowBounds = defaults.debugShowBounds;
				graphicsSettingsPtr->debugFreezeCulling = defaults.debugFreezeCulling;
				graphicsSettingsPtr->showWireframe = defaults.showWireframe;
				graphicsSettingsPtr->debugShowCulling = defaults.debugShowCulling;
				graphicsSettingsPtr->enableOcclusionCulling = defaults.enableOcclusionCulling;
				graphicsSettingsPtr->debugShowHiZ = defaults.debugShowHiZ;
			}
		}
	}
	ImGui::End();
}
