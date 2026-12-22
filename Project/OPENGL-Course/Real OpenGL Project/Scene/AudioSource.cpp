#define NOMINMAX
#include <windows.h>
#include <commdlg.h>

#include "Scene/AudioSource.h"
#include "Scene/GameObject.h"
#include "Core/AudioSystem.h"
#include "Editor/ScriptReference.h"
#include "imgui.h"

#include <algorithm>
#include <cctype>
#include <filesystem>

namespace {
	bool IsAudioExtension(std::string ext) {
		for (char& c : ext) c = (char)std::tolower((unsigned char)c);
		return ext == ".wav" || ext == ".mp3" || ext == ".ogg" || ext == ".flac";
	}

	std::string NormalizeRelPath(std::string p) {
		for (char& c : p) if (c == '\\') c = '/';
		std::string lower = p;
		for (char& c : lower) c = (char)std::tolower((unsigned char)c);
		size_t pos = lower.find("assets/");
		if (pos != std::string::npos && pos > 0) p = p.substr(pos);
		return p;
	}
}

AudioSource::AudioSource(GameObject* owner, const std::string& clipPath)
	: Component(owner), m_ClipPath(NormalizeRelPath(clipPath))
{
}

AudioSource::~AudioSource()
{
	if (m_Voice) {
		AudioSystem::GetInstance().DestroyVoice(m_Voice);
		m_Voice = nullptr;
	}
}

glm::vec3 AudioSource::WorldPosition() const
{
	if (!gameObject) return glm::vec3(0.0f);
	glm::mat4 world = gameObject->GetWorldMatrix();
	return glm::vec3(world[3]);
}

void AudioSource::RebuildVoice()
{
	auto& sys = AudioSystem::GetInstance();
	if (m_Voice) {
		sys.DestroyVoice(m_Voice);
		m_Voice = nullptr;
	}
	m_LoadedPath.clear();
	if (m_ClipPath.empty()) return;

	AudioSystem::VoiceParams params;
	params.volume = m_Volume;
	params.pitch = m_Pitch;
	params.minDistance = m_MinDistance;
	params.maxDistance = m_MaxDistance;
	params.spatial = m_Spatial;
	params.loop = m_Loop;
	params.position = WorldPosition();

	m_Voice = sys.CreateVoice(m_ClipPath, params);
	if (m_Voice) {
		m_LoadedPath = m_ClipPath;
		m_LastWorldPos = params.position;
		m_HasLastPos = true;
	}
}

void AudioSource::SyncVoice(float deltaTime)
{
	if (!m_Voice) return;

	glm::vec3 pos = WorldPosition();
	glm::vec3 vel(0.0f);
	if (m_HasLastPos && deltaTime > 1e-4f) {
		vel = (pos - m_LastWorldPos) / deltaTime;
	}
	m_LastWorldPos = pos;
	m_HasLastPos = true;

	AudioSystem::VoiceParams params;
	params.volume = m_Volume;
	params.pitch = m_Pitch;
	params.minDistance = m_MinDistance;
	params.maxDistance = m_MaxDistance;
	params.spatial = m_Spatial;
	params.loop = m_Loop;
	params.position = pos;
	params.velocity = vel;

	AudioSystem::GetInstance().ApplyVoiceParams(m_Voice, params);
}

void AudioSource::Start()
{
	// Do nothing on add in Edit mode; Play Mode invokes OnPlayStart().
}

void AudioSource::OnPlayStart()
{
	m_HasLastPos = false;
	if (m_PlayOnStart && !m_ClipPath.empty()) {
		Play();
	}
}

void AudioSource::OnPlayStop()
{
	if (m_Voice) {
		AudioSystem::GetInstance().DestroyVoice(m_Voice);
		m_Voice = nullptr;
	}
	m_LoadedPath.clear();
	m_HasLastPos = false;
}

void AudioSource::Update(float deltaTime)
{
	if (m_Voice) {
		SyncVoice(deltaTime);
	}
}

bool AudioSource::Play()
{
	if (m_ClipPath.empty()) return false;
	if (!m_Voice || m_LoadedPath != m_ClipPath) {
		RebuildVoice();
	}
	if (!m_Voice) return false;
	SyncVoice(0.0f);
	AudioSystem::GetInstance().StartVoice(m_Voice, true);
	return true;
}

void AudioSource::Stop()
{
	if (m_Voice) {
		AudioSystem::GetInstance().StopVoice(m_Voice, true);
	}
}

void AudioSource::Pause()
{
	if (m_Voice) {
		AudioSystem::GetInstance().StopVoice(m_Voice, false);
	}
}

void AudioSource::Resume()
{
	if (m_Voice) {
		SyncVoice(0.0f);
		AudioSystem::GetInstance().StartVoice(m_Voice, false);
	}
}

bool AudioSource::IsPlaying() const
{
	return m_Voice && AudioSystem::GetInstance().IsVoicePlaying(m_Voice);
}

bool AudioSource::PlayOneShot(const std::string& overridePath, float volumeScale)
{
	const std::string& path = overridePath.empty() ? m_ClipPath : overridePath;
	if (path.empty()) return false;
	float vol = std::max(0.0f, m_Volume * volumeScale);
	if (m_Spatial) {
		return AudioSystem::GetInstance().PlayOneShot3D(path, WorldPosition(), vol, m_MinDistance, m_MaxDistance, m_Pitch);
	}
	return AudioSystem::GetInstance().PlayOneShot(path, vol, m_Pitch);
}

void AudioSource::SetClipPath(const std::string& path)
{
	std::string norm = NormalizeRelPath(path);
	if (norm == m_ClipPath) return;
	bool wasPlaying = IsPlaying();
	m_ClipPath = norm;
	if (m_Voice) {
		AudioSystem::GetInstance().DestroyVoice(m_Voice);
		m_Voice = nullptr;
		m_LoadedPath.clear();
	}
	if (wasPlaying && !m_ClipPath.empty()) {
		Play();
	}
}

void AudioSource::SetVolume(float v) { m_Volume = std::max(0.0f, v); SyncVoice(0.0f); }
void AudioSource::SetPitch(float p) { m_Pitch = std::clamp(p, 0.05f, 4.0f); SyncVoice(0.0f); }
void AudioSource::SetMinDistance(float d) { m_MinDistance = std::max(0.01f, d); SyncVoice(0.0f); }
void AudioSource::SetMaxDistance(float d) { m_MaxDistance = std::max(m_MinDistance + 0.01f, d); SyncVoice(0.0f); }
void AudioSource::SetSpatial(bool s) { m_Spatial = s; SyncVoice(0.0f); }
void AudioSource::SetLooping(bool l) { m_Loop = l; SyncVoice(0.0f); }

float AudioSource::GetDuration() const
{
	if (m_Voice) {
		float d = AudioSystem::GetInstance().GetVoiceDuration(m_Voice);
		if (d > 0.0f) return d;
	}
	return m_ClipPath.empty() ? 0.0f : AudioSystem::ProbeDurationSeconds(m_ClipPath);
}

void AudioSource::DrawInspector()
{
	ImGui::PushID(this);
	bool headerOpen = ImGui::CollapsingHeader("Audio Source", ImGuiTreeNodeFlags_DefaultOpen);
	ScriptReference::ComponentDragSource(this);
	if (headerOpen)
	{
		std::string clipLabel = m_ClipPath.empty() ? "None (Drop Audio File)" : std::filesystem::path(m_ClipPath).filename().string();
		ImGui::Text("Clip");
		ImGui::SameLine(80.0f);

		float avail = ImGui::GetContentRegionAvail().x;
		float dotW = 24.0f;
		float btnW = std::max(40.0f, avail - dotW - ImGui::GetStyle().ItemSpacing.x);

		ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.2f, 0.2f, 0.2f, 1.0f));
		ImGui::Button(clipLabel.c_str(), ImVec2(btnW, 0.0f));
		ImGui::PopStyleColor();

		if (ImGui::BeginDragDropTarget())
		{
			if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ASSET_PATH"))
			{
				const char* dropped = static_cast<const char*>(payload->Data);
				if (dropped && IsAudioExtension(std::filesystem::path(dropped).extension().string())) {
					SetClipPath(dropped);
				}
			}
			ImGui::EndDragDropTarget();
		}

		if (ImGui::IsItemHovered() && !m_ClipPath.empty()) {
			ImGui::SetTooltip("%s", m_ClipPath.c_str());
		}

		ImGui::SameLine();
		if (ImGui::Button("O", ImVec2(dotW, 0.0f)))
		{
			OPENFILENAMEA ofn;
			CHAR szFile[260] = { 0 };
			ZeroMemory(&ofn, sizeof(OPENFILENAMEA));
			ofn.lStructSize = sizeof(OPENFILENAMEA);
			ofn.lpstrFile = szFile;
			ofn.nMaxFile = sizeof(szFile);
			ofn.lpstrFilter = "Audio Files (*.wav;*.mp3;*.ogg;*.flac)\0*.wav;*.mp3;*.ogg;*.flac\0All Files\0*.*\0";
			ofn.nFilterIndex = 1;
			ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
			if (GetOpenFileNameA(&ofn) == TRUE) {
				SetClipPath(ofn.lpstrFile);
			}
		}

		if (ImGui::SliderFloat("Volume", &m_Volume, 0.0f, 2.0f, "%.2f")) SyncVoice(0.0f);
		if (ImGui::SliderFloat("Pitch", &m_Pitch, 0.1f, 3.0f, "%.2f")) SyncVoice(0.0f);
		if (ImGui::Checkbox("3D Spatial", &m_Spatial)) SyncVoice(0.0f);
		ImGui::SameLine();
		if (ImGui::Checkbox("Loop", &m_Loop)) SyncVoice(0.0f);
		ImGui::SameLine();
		ImGui::Checkbox("Play On Start", &m_PlayOnStart);

		if (m_Spatial) {
			if (ImGui::DragFloat("Min Distance", &m_MinDistance, 0.25f, 0.05f, m_MaxDistance)) SyncVoice(0.0f);
			if (ImGui::DragFloat("Max Distance", &m_MaxDistance, 0.5f, m_MinDistance + 0.05f, 5000.0f)) SyncVoice(0.0f);
		}

		if (!m_ClipPath.empty()) {
			if (IsPlaying()) {
				if (ImGui::Button("Stop Preview")) Stop();
			} else {
				if (ImGui::Button("Preview")) Play();
			}
		}
	}
	ImGui::PopID();
}
