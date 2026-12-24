#include "Editor/EditorLog.h"
#include "Editor/EditorTheme.h"

#include "imgui.h"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <deque>
#include <fcntl.h>
#include <io.h>
#include <iostream>
#include <mutex>
#include <thread>

namespace
{
	constexpr size_t MAX_LINES = 5000;

	std::mutex mutex;
	std::deque<EditorLog::Line> lines;
	struct ToastEntry { EditorLog::Level level; std::string text; float left; };
	std::vector<ToastEntry> toasts;
	int unseenErrors = 0, unseenWarnings = 0;
	uint64_t version = 0;	// Changes with every line

	std::string Lower(std::string s)
	{
		std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
		return s;
	}

	void Append(EditorLog::Level level, const std::string& text)
	{
		std::lock_guard<std::mutex> lock(mutex);
		version++;
		if (level == EditorLog::Level::Error) unseenErrors++;
		if (level == EditorLog::Level::Warning) unseenWarnings++;
		if (!lines.empty() && lines.back().text == text) { lines.back().count++; return; }
		const std::time_t now = std::time(nullptr);
		std::tm local{};
		localtime_s(&local, &now);
		char clock[16];
		std::strftime(clock, sizeof(clock), "%H:%M:%S", &local);
		lines.push_back({ level, text, clock });
		if (lines.size() > MAX_LINES) lines.pop_front();
	}

	const char* Icon(EditorLog::Level level)
	{
		switch (level) {
		case EditorLog::Level::Error: return Icons::Error;
		case EditorLog::Level::Warning: return Icons::Warning;
		case EditorLog::Level::Success: return Icons::Check;
		default: return Icons::Info;
		}
	}

	ImVec4 Colour(EditorLog::Level level)
	{
		switch (level) {
		case EditorLog::Level::Error: return EditorTheme::Error;
		case EditorLog::Level::Warning: return EditorTheme::Warning;
		case EditorLog::Level::Success: return EditorTheme::Success;
		default: return EditorTheme::Info;
		}
	}
}

EditorLog::Level EditorLog::Classify(const std::string& line)
{
	const std::string s = Lower(line);
	auto has = [&](const char* word) { return s.find(word) != std::string::npos; };
	if (has("0 error") || has("no error")) return Level::Info;
	if (has("error") || has("failed") || has("exception") || has("could not")) return Level::Error;
	if (has("warning") || has("missing")) return Level::Warning;
	return Level::Info;
}

void EditorLog::Add(Level level, const std::string& text) { Append(level, text); }

void EditorLog::Toast(Level level, const std::string& text)
{
	Append(level, text);
	std::lock_guard<std::mutex> lock(mutex);
	toasts.push_back({ level, text, level == Level::Error ? 8.0f : 4.0f });
	if (toasts.size() > 5) toasts.erase(toasts.begin());
}

void EditorLog::Capture(const char* logFile)
{
	int ends[2];
	if (_pipe(ends, 1 << 20, _O_BINARY) != 0) return;
	const int console = _dup(_fileno(stdout));
	if (_dup2(ends[1], _fileno(stdout)) != 0 || _dup2(ends[1], _fileno(stderr)) != 0) { _close(ends[0]); _close(ends[1]); return; }
	_close(ends[1]);
	setvbuf(stdout, nullptr, _IONBF, 0);
	setvbuf(stderr, nullptr, _IONBF, 0);
	std::ios::sync_with_stdio(true);

	FILE* file = nullptr;
	if (logFile) file = _fsopen(logFile, "wb", _SH_DENYWR);
	std::thread([in = ends[0], console, file] {
		std::vector<char> buffer(1 << 16);
		std::string line;
		int got;
		while ((got = _read(in, buffer.data(), (unsigned)buffer.size())) > 0) {
			if (console >= 0) _write(console, buffer.data(), (unsigned)got);
			if (file) { fwrite(buffer.data(), 1, (size_t)got, file); fflush(file); }
			for (int i = 0; i < got; i++) {
				const char c = buffer[i];
				if (c == '\n') {
					if (line.find_first_not_of(" \t=-") != std::string::npos) Append(Classify(line), line);
					line.clear();
				}
				else if (c != '\r' && line.size() < 4000) line += c;
			}
		}
	}).detach();
}

int EditorLog::CountErrors() { std::lock_guard<std::mutex> lock(mutex); return unseenErrors; }
int EditorLog::CountWarnings() { std::lock_guard<std::mutex> lock(mutex); return unseenWarnings; }
void EditorLog::Clear() { std::lock_guard<std::mutex> lock(mutex); lines.clear(); unseenErrors = unseenWarnings = 0; version++; }
std::vector<EditorLog::Line> EditorLog::Lines() { std::lock_guard<std::mutex> lock(mutex); return { lines.begin(), lines.end() }; }

EditorLog::Line EditorLog::Last()
{
	std::lock_guard<std::mutex> lock(mutex);
	if (unseenErrors + unseenWarnings == 0) return {};
	for (auto it = lines.rbegin(); it != lines.rend(); ++it)
		if (it->level == Level::Error || it->level == Level::Warning) return *it;
	return {};
}

void EditorLog::RenderConsole(bool* open)
{
	if (!*open) return;
	if (!ImGui::Begin("Console", open)) { ImGui::End(); return; }

	static bool show[4] = { true, true, true, true };
	static ImGuiTextFilter filter;
	static bool follow = true;
	static std::vector<Line> shown;
	static uint64_t shownVersion = ~0ull;
	bool changed = false;
	{
		std::lock_guard<std::mutex> lock(mutex);
		unseenErrors = unseenWarnings = 0;
		if (version != shownVersion) { shown.assign(lines.begin(), lines.end()); shownVersion = version; changed = true; }
	}
	int totals[4] = {};
	for (const Line& l : shown) totals[(int)l.level] += l.count;

	if (ImGui::Button("Clear")) Clear();
	ImGui::SameLine();
	if (ImGui::Button("Copy")) {
		std::string all;
		for (const Line& l : shown) if (show[(int)l.level] && filter.PassFilter(l.text.c_str())) all += l.time + "  " + l.text + "\n";
		ImGui::SetClipboardText(all.c_str());
	}
	const struct { Level level; const char* name; } kinds[] = { { Level::Info, "messages" }, { Level::Warning, "warnings" }, { Level::Error, "errors" } };
	for (const auto& kind : kinds) {
		ImGui::SameLine();
		bool& on = show[(int)kind.level];
		char label[64];
		sprintf_s(label, "%s %d###%s", Icon(kind.level), totals[(int)kind.level], kind.name);
		ImGui::PushStyleColor(ImGuiCol_Text, on ? Colour(kind.level) : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
		if (ImGui::Button(label)) on = !on;
		ImGui::PopStyleColor();
		if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s %s", on ? "Hide" : "Show", kind.name);
	}
	ImGui::SameLine();
	filter.Draw("##Filter", ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() * 5.0f);
	if (!filter.IsActive()) {
		const ImVec2 at = ImGui::GetItemRectMin();
		ImGui::GetWindowDrawList()->AddText(ImVec2(at.x + 8.0f, at.y + ImGui::GetStyle().FramePadding.y), ImGui::GetColorU32(ImGuiCol_TextDisabled), "Filter");
	}
	ImGui::SameLine();
	ImGui::Checkbox("Follow", &follow);
	ImGui::Separator();

	if (ImGui::BeginChild("Lines", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar)) {
		static std::vector<int> rows;
		rows.clear();
		for (int i = 0; i < (int)shown.size(); i++) if (show[(int)shown[i].level] && filter.PassFilter(shown[i].text.c_str())) rows.push_back(i);
		if (rows.empty()) ImGui::TextDisabled("Nothing to show");
		const bool atEnd = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4.0f;
		ImGuiListClipper clipper;
		clipper.Begin((int)rows.size());
		while (clipper.Step())
			for (int r = clipper.DisplayStart; r < clipper.DisplayEnd; r++) {
				const Line& l = shown[rows[r]];
				ImGui::PushID(r);
				ImGui::TextDisabled("%s", l.time.c_str());
				ImGui::SameLine();
				ImGui::TextColored(Colour(l.level), "%s", Icon(l.level));
				ImGui::SameLine();
				const std::string text = l.count > 1 ? l.text + "   (x" + std::to_string(l.count) + ")" : l.text;
				if (l.level == Level::Error || l.level == Level::Warning) ImGui::PushStyleColor(ImGuiCol_Text, Colour(l.level));
				ImGui::Selectable(text.c_str());
				if (l.level == Level::Error || l.level == Level::Warning) ImGui::PopStyleColor();
				if (ImGui::BeginPopupContextItem()) {
					if (ImGui::MenuItem("Copy line")) ImGui::SetClipboardText(l.text.c_str());
					ImGui::EndPopup();
				}
				ImGui::PopID();
			}
		if (follow && (ImGui::IsWindowAppearing() || (changed && atEnd))) ImGui::SetScrollY(ImGui::GetScrollMaxY() + 1000.0f);
	}
	ImGui::EndChild();
	ImGui::End();
}

void EditorLog::RenderToasts()
{
	std::vector<ToastEntry> now;
	{
		std::lock_guard<std::mutex> lock(mutex);
		for (auto& t : toasts) t.left -= ImGui::GetIO().DeltaTime;
		toasts.erase(std::remove_if(toasts.begin(), toasts.end(), [](const ToastEntry& t) { return t.left <= 0.0f; }), toasts.end());
		now = toasts;
	}
	const ImGuiViewport* vp = ImGui::GetMainViewport();
	const float scale = ImGui::GetFontSize() / 16.0f;
	float y = vp->WorkPos.y + vp->WorkSize.y - 16.0f * scale;
	for (int i = (int)now.size() - 1; i >= 0; i--) {
		const ToastEntry& t = now[i];
		ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - 16.0f * scale, y), ImGuiCond_Always, ImVec2(1.0f, 1.0f));
		ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(460.0f * scale, FLT_MAX));
		ImGui::SetNextWindowViewport(vp->ID);
		ImGui::PushStyleVar(ImGuiStyleVar_Alpha, std::min(t.left / 0.4f, 1.0f));
		ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::GetStyleColorVec4(ImGuiCol_PopupBg));
		ImGui::PushStyleColor(ImGuiCol_Border, Colour(t.level));
		char id[32];
		sprintf_s(id, "##Toast%d", i);
		ImGui::Begin(id, nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
			ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoDocking);
		ImGui::TextColored(Colour(t.level), "%s", Icon(t.level));
		ImGui::SameLine();
		ImGui::PushTextWrapPos(420.0f * scale);
		ImGui::TextUnformatted(t.text.c_str());
		ImGui::PopTextWrapPos();
		y -= ImGui::GetWindowHeight() + 8.0f * scale;
		ImGui::End();
		ImGui::PopStyleColor(2);
		ImGui::PopStyleVar();
	}
}
