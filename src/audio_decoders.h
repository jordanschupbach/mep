#ifndef MEP_AUDIO_DECODERS_H
#define MEP_AUDIO_DECODERS_H

// Thin wrapper over the vendored single-header audio decoders (dr_mp3,
// dr_flac, stb_vorbis) -- see src/audio_decoders.c. Kept in its own
// static library (mep_audiodec, CMakeLists.txt) compiled WITHOUT mep's
// -Werror/-Wall strict flags, because those third-party decoders are not
// warning-clean; this header itself stays clean so anything can include it.
// The .wav case is handled separately by wav_doc.h; this only
// covers the compressed formats.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"

/** @brief Decoded interleaved signed-16-bit PCM. `samples` is malloc'd; release it with audio_pcm_free. */
typedef struct AudioPcm {
    int16_t *samples;
    size_t nsamples;  // frames * channels
    int channels;
    int rate;
} AudioPcm;

void audio_pcm_free(AudioPcm *pcm);

// Decode an entire compressed audio file to interleaved signed-16-bit PCM,
// dispatched on the lowercased extension of `path` (.mp3 / .flac / .ogg).
// On success fills `*out` (replacing its samples) and returns true; on
// any failure (unknown extension, open/parse error) sets `*err` and returns
// false. A file that decodes to zero channels or a zero rate also returns
// false, with `*err` left alone.
bool audiodec_decode_compressed_file(const char *path, AudioPcm *out, Str *err);

#endif  // MEP_AUDIO_DECODERS_H
