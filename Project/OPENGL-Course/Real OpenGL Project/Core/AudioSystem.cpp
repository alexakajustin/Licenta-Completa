#define NOMINMAX
#define MINIAUDIO_IMPLEMENTATION
#include "External Libs/miniaudio/miniaudio.h"

#include "Core/AudioSystem.h"
#include <filesystem>
#include <algorithm>
#include <iostream>
#include <cmath>

AudioSystem::~AudioSystem()
{
	Shutdown();
}

std::string AudioSystem::ResolveAudioPath(const std::string& rawPath)
{
	if (rawPath.empty()) return "";
	std::string norm = rawPath;
	for (char& c : norm) {
		if (c == '\\') c = '/';
	}
	std::error_code ec;
	if (std::filesystem::exists(norm, ec) && !std::filesystem::is_directory(norm, ec)) {
		return norm;
	}
	std::string cand1 = "Assets/Audio/" + norm;
	if (std::filesystem::exists(cand1, ec) && !std::filesystem::is_directory(cand1, ec)) {
		return cand1;
	}
	std::string cand2 = "Assets/" + norm;
	if (std::filesystem::exists(cand2, ec) && !std::filesystem::is_directory(cand2, ec)) {
		return cand2;
	}
	return "";
}

float AudioSystem::ProbeDurationSeconds(const std::string& rawPath)
{
	std::string resolved = ResolveAudioPath(rawPath);
	if (resolved.empty()) return 0.0f;

	ma_decoder decoder;
	if (ma_decoder_init_file(resolved.c_str(), nullptr, &decoder) != MA_SUCCESS) {
		return 0.0f;
	}

	ma_uint64 lengthFrames = 0;
	float seconds = 0.0f;
	if (ma_decoder_get_length_in_pcm_frames(&decoder, &lengthFrames) == MA_SUCCESS && decoder.outputSampleRate > 0) {
		seconds = static_cast<float>(static_cast<double>(lengthFrames) / static_cast<double>(decoder.outputSampleRate));
	}
	ma_decoder_uninit(&decoder);
	return seconds;
}

bool AudioSystem::Init(bool forceHeadless)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (m_Initialized) return true;

	m_Engine = new ma_engine();

	ma_result res = MA_ERROR;
	if (!forceHeadless) {
		res = ma_engine_init(nullptr, m_Engine);
		if (res == MA_SUCCESS) {
			m_HasDevice = true;
		}
	}

	if (res != MA_SUCCESS) {
		ma_engine_config cfg = ma_engine_config_init();
		cfg.noDevice = MA_TRUE;
		cfg.channels = 2;
		cfg.sampleRate = 48000;
		res = ma_engine_init(&cfg, m_Engine);
		m_HasDevice = false;
	}

	if (res != MA_SUCCESS) {
		std::cerr << "[AudioSystem] Failed to initialize miniaudio engine (code " << (int)res << ")." << std::endl;
		delete m_Engine;
		m_Engine = nullptr;
		return false;
	}

	ma_engine_set_volume(m_Engine, m_MasterVolume);
	m_Initialized = true;
	std::cout << "[AudioSystem] Initialized miniaudio (" << (m_HasDevice ? "hardware device" : "headless mixer") << ")." << std::endl;
	return true;
}

void AudioSystem::Shutdown()
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (!m_Initialized) return;

	for (ma_sound* s : m_OneShots) {
		if (s) {
			ma_sound_uninit(s);
			delete s;
		}
	}
	m_OneShots.clear();

	for (auto& [key, s] : m_ClipVoices) {
		if (s) {
			ma_sound_uninit(s);
			delete s;
		}
	}
	m_ClipVoices.clear();

	if (m_Engine) {
		ma_engine_uninit(m_Engine);
		delete m_Engine;
		m_Engine = nullptr;
	}
	m_Initialized = false;
	m_HasDevice = false;
}

void AudioSystem::ReapFinishedOneShotsLocked()
{
	for (auto it = m_OneShots.begin(); it != m_OneShots.end(); ) {
		ma_sound* s = *it;
		if (!s || (!ma_sound_is_playing(s) && ma_sound_at_end(s))) {
			if (s) {
				ma_sound_uninit(s);
				delete s;
			}
			it = m_OneShots.erase(it);
		} else {
			++it;
		}
	}
}

void AudioSystem::Update(const glm::vec3& listenerPos, const glm::vec3& listenerForward, const glm::vec3& listenerUp)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (!m_Initialized || !m_Engine) return;

	glm::vec3 fwd = glm::length(listenerForward) > 1e-5f ? glm::normalize(listenerForward) : glm::vec3(0.0f, 0.0f, -1.0f);
	glm::vec3 up = glm::length(listenerUp) > 1e-5f ? glm::normalize(listenerUp) : glm::vec3(0.0f, 1.0f, 0.0f);

	ma_engine_listener_set_position(m_Engine, 0, listenerPos.x, listenerPos.y, listenerPos.z);
	ma_engine_listener_set_direction(m_Engine, 0, fwd.x, fwd.y, fwd.z);
	ma_engine_listener_set_world_up(m_Engine, 0, up.x, up.y, up.z);

	// In headless mode, advance the mixer clock slightly so short sounds complete naturally
	if (!m_HasDevice) {
		float scratch[256 * 2];
		ma_engine_read_pcm_frames(m_Engine, scratch, 256, nullptr);
	}

	ReapFinishedOneShotsLocked();
}

void AudioSystem::SetMasterVolume(float volume)
{
	m_MasterVolume = std::max(0.0f, volume);
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (m_Initialized && m_Engine) {
		ma_engine_set_volume(m_Engine, m_MasterVolume);
	}
}

bool AudioSystem::PlayOneShot(const std::string& path, float volume, float pitch)
{
	if (!m_Initialized && !Init()) return false;
	std::string resolved = ResolveAudioPath(path);
	if (resolved.empty()) return false;

	std::lock_guard<std::mutex> lock(m_Mutex);
	ReapFinishedOneShotsLocked();

	auto* sound = new ma_sound();
	ma_uint32 flags = MA_SOUND_FLAG_NO_SPATIALIZATION;
	if (ma_sound_init_from_file(m_Engine, resolved.c_str(), flags, nullptr, nullptr, sound) != MA_SUCCESS) {
		delete sound;
		return false;
	}

	ma_sound_set_volume(sound, std::max(0.0f, volume));
	ma_sound_set_pitch(sound, std::max(0.05f, pitch));
	if (ma_sound_start(sound) != MA_SUCCESS) {
		ma_sound_uninit(sound);
		delete sound;
		return false;
	}

	m_OneShots.push_back(sound);
	return true;
}

bool AudioSystem::PlayOneShot3D(const std::string& path, const glm::vec3& position,
                                float volume, float minDistance, float maxDistance, float pitch)
{
	if (!m_Initialized && !Init()) return false;
	std::string resolved = ResolveAudioPath(path);
	if (resolved.empty()) return false;

	std::lock_guard<std::mutex> lock(m_Mutex);
	ReapFinishedOneShotsLocked();

	auto* sound = new ma_sound();
	if (ma_sound_init_from_file(m_Engine, resolved.c_str(), 0, nullptr, nullptr, sound) != MA_SUCCESS) {
		delete sound;
		return false;
	}

	ma_sound_set_spatialization_enabled(sound, MA_TRUE);
	ma_sound_set_attenuation_model(sound, ma_attenuation_model_inverse);
	ma_sound_set_position(sound, position.x, position.y, position.z);
	ma_sound_set_min_distance(sound, std::max(0.01f, minDistance));
	ma_sound_set_max_distance(sound, std::max(minDistance + 0.01f, maxDistance));
	ma_sound_set_volume(sound, std::max(0.0f, volume));
	ma_sound_set_pitch(sound, std::max(0.05f, pitch));

	if (ma_sound_start(sound) != MA_SUCCESS) {
		ma_sound_uninit(sound);
		delete sound;
		return false;
	}

	m_OneShots.push_back(sound);
	return true;
}

void AudioSystem::StopAll()
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (!m_Initialized) return;

	for (ma_sound* s : m_OneShots) {
		if (s) {
			ma_sound_stop(s);
			ma_sound_uninit(s);
			delete s;
		}
	}
	m_OneShots.clear();

	for (auto& [key, s] : m_ClipVoices) {
		if (s) {
			ma_sound_stop(s);
			ma_sound_seek_to_pcm_frame(s, 0);
		}
	}
}

size_t AudioSystem::GetActiveOneShotCount() const
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	return m_OneShots.size();
}

bool AudioSystem::PlayClipVoice(const std::string& path, float volume)
{
	if (!m_Initialized && !Init()) return false;
	std::string resolved = ResolveAudioPath(path);
	if (resolved.empty()) return false;

	std::lock_guard<std::mutex> lock(m_Mutex);
	ma_sound* sound = nullptr;
	auto it = m_ClipVoices.find(resolved);
	if (it != m_ClipVoices.end()) {
		sound = it->second;
	} else {
		sound = new ma_sound();
		if (ma_sound_init_from_file(m_Engine, resolved.c_str(), MA_SOUND_FLAG_NO_SPATIALIZATION, nullptr, nullptr, sound) != MA_SUCCESS) {
			delete sound;
			return false;
		}
		m_ClipVoices[resolved] = sound;
	}

	ma_sound_set_volume(sound, std::max(0.0f, volume));
	ma_sound_seek_to_pcm_frame(sound, 0);
	return ma_sound_start(sound) == MA_SUCCESS;
}

void AudioSystem::StopClipVoice(const std::string& path)
{
	std::string resolved = ResolveAudioPath(path);
	if (resolved.empty()) resolved = path;

	std::lock_guard<std::mutex> lock(m_Mutex);
	auto it = m_ClipVoices.find(resolved);
	if (it != m_ClipVoices.end() && it->second) {
		ma_sound_stop(it->second);
		ma_sound_seek_to_pcm_frame(it->second, 0);
	}
}

bool AudioSystem::IsClipVoicePlaying(const std::string& path) const
{
	std::string resolved = ResolveAudioPath(path);
	if (resolved.empty()) resolved = path;

	std::lock_guard<std::mutex> lock(m_Mutex);
	auto it = m_ClipVoices.find(resolved);
	return it != m_ClipVoices.end() && it->second && ma_sound_is_playing(it->second);
}

ma_sound* AudioSystem::CreateVoice(const std::string& path, const VoiceParams& params)
{
	if (!m_Initialized && !Init()) return nullptr;
	std::string resolved = ResolveAudioPath(path);
	if (resolved.empty()) return nullptr;

	std::lock_guard<std::mutex> lock(m_Mutex);
	auto* sound = new ma_sound();
	ma_uint32 flags = params.spatial ? 0 : MA_SOUND_FLAG_NO_SPATIALIZATION;
	if (ma_sound_init_from_file(m_Engine, resolved.c_str(), flags, nullptr, nullptr, sound) != MA_SUCCESS) {
		delete sound;
		return nullptr;
	}

	ApplyVoiceParams(sound, params);
	return sound;
}

void AudioSystem::DestroyVoice(ma_sound* voice)
{
	if (!voice) return;
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (m_Initialized) {
		ma_sound_stop(voice);
		ma_sound_uninit(voice);
	}
	delete voice;
}

void AudioSystem::ApplyVoiceParams(ma_sound* voice, const VoiceParams& params)
{
	if (!voice) return;
	ma_sound_set_volume(voice, std::max(0.0f, params.volume));
	ma_sound_set_pitch(voice, std::max(0.05f, params.pitch));
	ma_sound_set_looping(voice, params.loop ? MA_TRUE : MA_FALSE);
	ma_sound_set_spatialization_enabled(voice, params.spatial ? MA_TRUE : MA_FALSE);
	if (params.spatial) {
		ma_sound_set_attenuation_model(voice, ma_attenuation_model_inverse);
		ma_sound_set_min_distance(voice, std::max(0.01f, params.minDistance));
		ma_sound_set_max_distance(voice, std::max(params.minDistance + 0.01f, params.maxDistance));
		ma_sound_set_position(voice, params.position.x, params.position.y, params.position.z);
		ma_sound_set_velocity(voice, params.velocity.x, params.velocity.y, params.velocity.z);
	}
}

void AudioSystem::StartVoice(ma_sound* voice, bool restartFromBeginning)
{
	if (!voice) return;
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (!m_Initialized) return;
	if (restartFromBeginning) {
		ma_sound_seek_to_pcm_frame(voice, 0);
	}
	ma_sound_start(voice);
}

void AudioSystem::StopVoice(ma_sound* voice, bool rewindToStart)
{
	if (!voice) return;
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (!m_Initialized) return;
	ma_sound_stop(voice);
	if (rewindToStart) {
		ma_sound_seek_to_pcm_frame(voice, 0);
	}
}

bool AudioSystem::IsVoicePlaying(const ma_sound* voice) const
{
	if (!voice || !m_Initialized) return false;
	return ma_sound_is_playing(voice) == MA_TRUE;
}

float AudioSystem::GetVoiceDuration(const ma_sound* voice) const
{
	if (!voice || !m_Initialized) return 0.0f;
	float len = 0.0f;
	if (ma_sound_get_length_in_seconds(voice, &len) == MA_SUCCESS) {
		return len;
	}
	return 0.0f;
}
