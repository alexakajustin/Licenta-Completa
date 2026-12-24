#define NOMINMAX
#include <Windows.h>
#include "Editor/EditorTheme.h"
#include "External Libs/imnodes/imnodes.h"
#include "Editor/ScriptEditor.h"

namespace
{
	ImFont* bold = nullptr;
	ImFont* mono = nullptr;

	bool Exists(const char* path) { return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES; }

	ImVec4 Hex(unsigned rgb, float alpha = 1.0f)
	{
		return ImVec4(((rgb >> 16) & 255) / 255.0f, ((rgb >> 8) & 255) / 255.0f, (rgb & 255) / 255.0f, alpha);
	}
}

ImFont* EditorTheme::Bold() { return bold ? bold : ImGui::GetFont(); }
ImFont* EditorTheme::Mono() { return mono ? mono : ImGui::GetFont(); }

void EditorTheme::LoadFonts()
{
	ImFontAtlas* fonts = ImGui::GetIO().Fonts;
	auto addIcons = [&](float size) {
		const char* path = "C:\\Windows\\Fonts\\segmdl2.ttf";
		if (!Exists(path)) return;
		ImFontConfig config;
		config.MergeMode = true;
		config.GlyphMinAdvanceX = size;
		config.GlyphOffset = ImVec2(0.0f, 2.0f);
		fonts->AddFontFromFileTTF(path, size, &config);
	};
	const char* text = "C:\\Windows\\Fonts\\segoeui.ttf";
	if (Exists(text)) fonts->AddFontFromFileTTF(text, 17.0f);
	else fonts->AddFontDefault();
	addIcons(14.0f);
	const char* heavy = "C:\\Windows\\Fonts\\seguisb.ttf";
	if (Exists(heavy)) { bold = fonts->AddFontFromFileTTF(heavy, 17.0f); addIcons(14.0f); }
	for (const char* path : { "C:\\Windows\\Fonts\\CascadiaMono.ttf", "C:\\Windows\\Fonts\\consola.ttf" })
		if (Exists(path)) { mono = fonts->AddFontFromFileTTF(path, 16.0f); ScriptEditor::SetCodeFont(mono); break; }
}

void EditorTheme::Apply(float scale, float monitorScale, bool playing)
{
	// Sizes start over every time: ScaleAllSizes multiplies what is there
	ImGuiStyle style;
	style.WindowPadding = ImVec2(10, 8);
	style.FramePadding = ImVec2(8, 4);
	style.CellPadding = ImVec2(6, 3);
	style.ItemSpacing = ImVec2(8, 6);
	style.IndentSpacing = 16.0f;
	style.ScrollbarSize = 12.0f;
	style.WindowRounding = 0.0f;	// Panels dragged out are real windows: square
	style.ChildRounding = style.FrameRounding = style.GrabRounding = style.TabRounding = 4.0f;
	style.PopupRounding = style.ScrollbarRounding = 6.0f;
	style.WindowBorderSize = style.PopupBorderSize = 1.0f;
	style.FrameBorderSize = 1.0f;
	style.WindowMenuButtonPosition = ImGuiDir_None;
	style.SeparatorTextBorderSize = 1.0f;
	style.ScaleAllSizes(scale * monitorScale);
	style.FontScaleMain = scale;
	style.FontScaleDpi = monitorScale;

	ImVec4* c = style.Colors;
	ImGui::StyleColorsDark(&style);
	c[ImGuiCol_Text] = Hex(0xE4E4E8);
	c[ImGuiCol_TextDisabled] = Hex(0x8C8C96);
	c[ImGuiCol_WindowBg] = Hex(0x1E1E22);
	c[ImGuiCol_ChildBg] = Hex(0x000000, 0.0f);
	c[ImGuiCol_PopupBg] = Hex(0x26262B);
	c[ImGuiCol_Border] = Hex(0x37373F);
	c[ImGuiCol_FrameBg] = Hex(0x141417);
	c[ImGuiCol_FrameBgHovered] = Hex(0x2C2C33);
	c[ImGuiCol_FrameBgActive] = Hex(0x35353E);
	c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = c[ImGuiCol_TitleBgCollapsed] = Hex(0x161619);
	// While the game runs the frame of the editor is tinted: changes made now go back when it stops
	c[ImGuiCol_MenuBarBg] = playing ? Hex(0x3A2160) : Hex(0x161619);
	c[ImGuiCol_ScrollbarBg] = Hex(0x000000, 0.0f);
	c[ImGuiCol_ScrollbarGrab] = Hex(0x43434C);
	c[ImGuiCol_ScrollbarGrabHovered] = Hex(0x55555F);
	c[ImGuiCol_ScrollbarGrabActive] = Hex(0x686873);
	c[ImGuiCol_CheckMark] = Hex(0xB48CFF);
	c[ImGuiCol_SliderGrab] = Hex(0x8B5CF6);
	c[ImGuiCol_SliderGrabActive] = Hex(0xA78BFA);
	c[ImGuiCol_Button] = Hex(0x32323A);
	c[ImGuiCol_ButtonHovered] = Hex(0x40404A);
	c[ImGuiCol_ButtonActive] = Hex(0x6D3FD1);
	c[ImGuiCol_Header] = Hex(0x7C4DDB, 0.34f);
	c[ImGuiCol_HeaderHovered] = Hex(0xFFFFFF, 0.07f);
	c[ImGuiCol_HeaderActive] = Hex(0x7C4DDB, 0.6f);
	c[ImGuiCol_Separator] = Hex(0x37373F);
	c[ImGuiCol_SeparatorHovered] = c[ImGuiCol_SeparatorActive] = Hex(0x8B5CF6);
	c[ImGuiCol_ResizeGrip] = Hex(0xFFFFFF, 0.06f);
	c[ImGuiCol_ResizeGripHovered] = c[ImGuiCol_ResizeGripActive] = Hex(0x8B5CF6);
	c[ImGuiCol_Tab] = c[ImGuiCol_TabDimmed] = Hex(0x161619);
	c[ImGuiCol_TabHovered] = Hex(0x35353E);
	c[ImGuiCol_TabSelected] = c[ImGuiCol_TabDimmedSelected] = Hex(0x1E1E22);
	c[ImGuiCol_TabSelectedOverline] = Hex(0x8B5CF6);
	c[ImGuiCol_TabDimmedSelectedOverline] = Hex(0x55555F);
	c[ImGuiCol_DockingPreview] = Hex(0x8B5CF6, 0.5f);
	c[ImGuiCol_DockingEmptyBg] = Hex(0x121214);
	c[ImGuiCol_TableHeaderBg] = Hex(0x26262B);
	c[ImGuiCol_TextSelectedBg] = Hex(0x8B5CF6, 0.45f);
	c[ImGuiCol_NavCursor] = Hex(0x8B5CF6);
	c[ImGuiCol_DragDropTarget] = Hex(0xB48CFF);
	ImGui::GetStyle() = style;

	if (!ImNodes::GetCurrentContext()) return;
	unsigned* n = ImNodes::GetStyle().Colors;
	auto set = [&](int index, unsigned rgb, float alpha = 1.0f) { n[index] = ImGui::ColorConvertFloat4ToU32(Hex(rgb, alpha)); };
	set(ImNodesCol_TitleBar, 0x32323A);
	set(ImNodesCol_TitleBarHovered, 0x40404A);
	set(ImNodesCol_TitleBarSelected, 0x6D3FD1);
	set(ImNodesCol_NodeBackground, 0x26262B);
	set(ImNodesCol_NodeBackgroundHovered, 0x2C2C33);
	set(ImNodesCol_NodeBackgroundSelected, 0x2C2C33);
	set(ImNodesCol_GridBackground, 0x161619);
	set(ImNodesCol_GridLine, 0xFFFFFF, 0.05f);
	set(ImNodesCol_Link, 0x8B5CF6);
	set(ImNodesCol_LinkHovered, 0xA78BFA);
	set(ImNodesCol_LinkSelected, 0xC4B5FD);
	set(ImNodesCol_Pin, 0x8B5CF6);
	set(ImNodesCol_PinHovered, 0xC4B5FD);
	set(ImNodesCol_BoxSelector, 0x8B5CF6, 0.25f);
	set(ImNodesCol_BoxSelectorOutline, 0x8B5CF6, 0.75f);
}
