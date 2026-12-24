#pragma once

#include "imgui.h"

struct ImNodesStyle;

// The look of the editor in one place: colours, spacing, fonts, icons.
namespace EditorTheme
{
	inline const ImVec4 Success(0.29f, 0.87f, 0.50f, 1.0f);
	inline const ImVec4 Warning(0.98f, 0.75f, 0.14f, 1.0f);
	inline const ImVec4 Error(0.97f, 0.44f, 0.44f, 1.0f);
	inline const ImVec4 Info(0.38f, 0.65f, 0.98f, 1.0f);
	inline const ImVec4 Accent(0.545f, 0.361f, 0.965f, 1.0f);
	inline const ImVec4 AxisX(0.90f, 0.33f, 0.29f, 1.0f), AxisY(0.42f, 0.75f, 0.29f, 1.0f), AxisZ(0.29f, 0.55f, 0.90f, 1.0f);

	void LoadFonts();	// Once, before the first frame
	// scale: of everything, on top of the monitor's own
	void Apply(float scale, float monitorScale, bool playing = false);
	ImFont* Bold();
	ImFont* Mono();
}

// Segoe MDL2 Assets (part of Windows), merged into the interface font
namespace Icons
{
	inline constexpr const char* Info = "\xEE\xA5\x86";
	inline constexpr const char* Warning = "\xEE\x9E\xBA";
	inline constexpr const char* Error = "\xEE\xA8\xB9";
	inline constexpr const char* Check = "\xEE\x9C\xBE";
	inline constexpr const char* Eye = "\xEE\x9E\xB3";
	inline constexpr const char* Hidden = "\xEE\x9C\xB8";
	inline constexpr const char* Cube = "\xEF\x85\x98";
	inline constexpr const char* Folder = "\xEE\xA2\xB7";
	inline constexpr const char* Sun = "\xEE\x9C\x86";
	inline constexpr const char* Bulb = "\xEE\xAA\x80";
	inline constexpr const char* Script = "\xEE\xA5\x83";
	inline constexpr const char* Player = "\xEE\x9D\xBB";
	inline constexpr const char* Play = "\xEE\x9D\xA8";
	inline constexpr const char* Stop = "\xEE\x9C\x9A";
	inline constexpr const char* Search = "\xEE\x9C\xA1";
	inline constexpr const char* Clear = "\xEE\x9C\x91";
	inline constexpr const char* Sound = "\xEE\x9D\xA7";
}
