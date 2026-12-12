#ifndef MEP_MUSIC_DECODE_H
#define MEP_MUSIC_DECODE_H

// Unified "decode any supported audio file to interleaved PCM16" entry point
// for the music-player pane. Dispatches .wav to the in-tree WAV decoder
// (src/wav_doc.h) and .mp3/.flac/.ogg to the vendored decoders behind
// audiodec_decode_compressed_file (src/audio_decoders.h). Strict-compiled -- it only references clean headers, never the vendored
// single-header implementations directly.

#include <stdbool.h>

#include "audio_decoders.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// Decode an entire audio file (.wav/.mp3/.flac/.ogg) to interleaved signed
// 16-bit PCM. On success fills `*out` and returns true; on failure sets
// `*err` and returns false.
bool audio_decode_file(const char *path, AudioPcm *out, Str *err);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstdint>
#include <string>
#include <vector>

inline bool DecodeAudioFile(const std::string &path, std::vector<int16_t> &samples, int &channels, int &rate,
                            std::string &err) {
    return audiodec::shim_detail::Run([&](AudioPcm *pcm, Str *e) { return audio_decode_file(path.c_str(), pcm, e); },
                                      samples, channels, rate, err);
}
#endif

#endif  // MEP_MUSIC_DECODE_H
