#pragma once

#include "Scene/Component.h"
#include <string>
#include <glm/glm.hpp>

struct ma_sound;

/**
 * @class AudioSource
 * @brief Component playing 2D or 3D spatialized audio attached to a GameObject.
 */
class AudioSource : public Component
{
public:
	AudioSource(GameObject* owner, const std::string& clipPath = "");
	~AudioSource() override;

	void Start() override;
	void Update(float deltaTime) override;
	void DrawInspector() override;
	std::string GetName() const override { return "AudioSource"; }

	// Play Mode lifecycle
	void OnPlayStart();
	void OnPlayStop();

	// Playback controls
	bool Play();
	void Stop();
	void Pause();
	void Resume();
	bool IsPlaying() const;
	bool PlayOneShot(const std::string& overridePath = "", float volumeScale = 1.0f);

	// Properties
	const std::string& GetClipPath() const { return m_ClipPath; }
	void SetClipPath(const std::string& path);

	float GetVolume() const { return m_Volume; }
	void SetVolume(float v);

	float GetPitch() const { return m_Pitch; }
	void SetPitch(float p);

	float GetMinDistance() const { return m_MinDistance; }
	void SetMinDistance(float d);

	float GetMaxDistance() const { return m_MaxDistance; }
	void SetMaxDistance(float d);

	bool IsSpatial() const { return m_Spatial; }
	void SetSpatial(bool s);

	bool IsLooping() const { return m_Loop; }
	void SetLooping(bool l);

	bool GetPlayOnStart() const { return m_PlayOnStart; }
	void SetPlayOnStart(bool p) { m_PlayOnStart = p; }

	float GetDuration() const;

private:
	void RebuildVoice();
	void SyncVoice(float deltaTime = 0.0f);
	glm::vec3 WorldPosition() const;

	std::string m_ClipPath;
	float m_Volume = 1.0f;
	float m_Pitch = 1.0f;
	float m_MinDistance = 1.0f;
	float m_MaxDistance = 50.0f;
	bool m_Spatial = true;
	bool m_Loop = false;
	bool m_PlayOnStart = true;

	ma_sound* m_Voice = nullptr;
	std::string m_LoadedPath;
	glm::vec3 m_LastWorldPos{ 0.0f };
	bool m_HasLastPos = false;
};
