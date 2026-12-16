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

// Decode an entire audio file (.wav/.mp3/.flac/.ogg) to interleaved signed
// 16-bit PCM. On success fills `*out` and returns true; on failure sets
// `*err` and returns false.
bool audio_decode_file(const char *path, AudioPcm *out, Str *err);

#endif  // MEP_MUSIC_DECODE_H
