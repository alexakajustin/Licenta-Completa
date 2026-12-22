#pragma once

#include <string>
#include <vector>
#include <unordered_map>
#include <mutex>
#include <glm/glm.hpp>

struct ma_engine;
struct ma_sound;

/**
 * @class AudioSystem
 * @brief 2D and 3D spatial audio engine powered by miniaudio.
 * Automatically falls back to a headless no-device mixer when no playback device is present.
 */
class AudioSystem
{
public:
	static AudioSystem& GetInstance()
	{
		static AudioSystem instance;
		return instance;
	}

	bool Init(bool forceHeadless = false);
	void Shutdown();

	bool IsInitialized() const { return m_Initialized; }
	bool HasPlaybackDevice() const { return m_HasDevice; }

	// Updates 3D listener pose and reaps finished one-shot sounds.
	void Update(const glm::vec3& listenerPos, const glm::vec3& listenerForward,
	            const glm::vec3& listenerUp = glm::vec3(0.0f, 1.0f, 0.0f));

	void SetMasterVolume(float volume);
	float GetMasterVolume() const { return m_MasterVolume; }

	// Fire-and-forget playback
	bool PlayOneShot(const std::string& path, float volume = 1.0f, float pitch = 1.0f);
	bool PlayOneShot3D(const std::string& path, const glm::vec3& position,
	                   float volume = 1.0f, float minDistance = 1.0f, float maxDistance = 50.0f, float pitch = 1.0f);
	void StopAll();
	size_t GetActiveOneShotCount() const;

	// Keyed clip playback backing AudioClip::Play() / AudioClip::Stop()
	bool PlayClipVoice(const std::string& path, float volume = 1.0f);
	void StopClipVoice(const std::string& path);
	bool IsClipVoicePlaying(const std::string& path) const;

	// Helpers used by AudioSource components (keeps miniaudio.h isolated to AudioSystem.cpp)
	struct VoiceParams
	{
		float volume = 1.0f;
		float pitch = 1.0f;
		float minDistance = 1.0f;
		float maxDistance = 50.0f;
		bool spatial = true;
		bool loop = false;
		glm::vec3 position{ 0.0f };
		glm::vec3 velocity{ 0.0f };
	};

	ma_sound* CreateVoice(const std::string& path, const VoiceParams& params);
	void DestroyVoice(ma_sound* voice);
	void ApplyVoiceParams(ma_sound* voice, const VoiceParams& params);
	void StartVoice(ma_sound* voice, bool restartFromBeginning = true);
	void StopVoice(ma_sound* voice, bool rewindToStart = true);
	bool IsVoicePlaying(const ma_sound* voice) const;
	float GetVoiceDuration(const ma_sound* voice) const;

	// Resolves relative audio paths ("click.wav" -> "Assets/Audio/click.wav") and probes duration via ma_decoder.
	static std::string ResolveAudioPath(const std::string& rawPath);
	static float ProbeDurationSeconds(const std::string& rawPath);

private:
	AudioSystem() = default;
	~AudioSystem();
	AudioSystem(const AudioSystem&) = delete;
	AudioSystem& operator=(const AudioSystem&) = delete;

	void ReapFinishedOneShotsLocked();

	mutable std::mutex m_Mutex;
	ma_engine* m_Engine = nullptr;
	std::vector<ma_sound*> m_OneShots;
	std::unordered_map<std::string, ma_sound*> m_ClipVoices;
	float m_MasterVolume = 1.0f;
	bool m_Initialized = false;
	bool m_HasDevice = false;
};
