// Coal: audio tracks for AI clips.
//
// Recordings and Clip It saves carry three audio tracks:
//   Track 1  everything (what viewers hear; the only track sent to the stream)
//   Track 2  microphones only   -> the clipper transcribes this (clean voice)
//   Track 3  everything except microphones (game, Discord, music)
// Tracks 4-6 keep OBS's default (everything).
#pragma once

#include <obs.h>

#include <cstring>

namespace coal {

constexpr uint32_t kVoiceTrackBit = 1u << 1; // track 2
constexpr uint32_t kGameTrackBit = 1u << 2;  // track 3
constexpr uint32_t kDefaultMixers = 0xFF;    // libobs default: all tracks
constexpr uint64_t kRecordTracks = 0x7;      // record tracks 1, 2 and 3

inline bool IsMicSource(obs_source_t *source)
{
	if (!source)
		return false;
	const char *id = obs_source_get_unversioned_id(source);
	// wasapi_input_capture, pulse_input_capture, coreaudio_input_capture, alsa_input_capture
	return id && strstr(id, "input_capture") != nullptr;
}

inline bool HasAudio(obs_source_t *source)
{
	return source && (obs_source_get_output_flags(source) & OBS_SOURCE_AUDIO) != 0 &&
	       !obs_scene_from_source(source) && !obs_group_from_source(source);
}

// Only touches sources still on the libobs default, so a user's own choices stand.
inline void AssignAudioTracks(obs_source_t *source)
{
	if (!HasAudio(source) || obs_source_get_audio_mixers(source) != kDefaultMixers)
		return;
	uint32_t mixers = kDefaultMixers & ~(IsMicSource(source) ? kGameTrackBit : kVoiceTrackBit);
	obs_source_set_audio_mixers(source, mixers);
}

inline void AssignAllAudioTracks()
{
	obs_enum_sources(
		[](void *, obs_source_t *source) {
			AssignAudioTracks(source);
			return true;
		},
		nullptr);
	for (uint32_t ch = 1; ch <= 6; ch++) {
		obs_source_t *src = obs_get_output_source(ch);
		AssignAudioTracks(src);
		obs_source_release(src);
	}
}

} // namespace coal
