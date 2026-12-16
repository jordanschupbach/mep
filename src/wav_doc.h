#ifndef MEP_WAV_DOC_H
#define MEP_WAV_DOC_H



#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"

typedef struct WavData {
    int sample_rate, channels;
    int16_t *samples;  // interleaved PCM16
    size_t nsamples;
    Str error;
} WavData;

void wav_init(WavData *w);
void wav_free(WavData *w);
/** @brief Parses a PCM16 RIFF/WAVE file, replacing what `w` held; false with `w->error` set otherwise. */
bool wav_load(WavData *w, const unsigned char *bytes, size_t length);
/** @brief Appends a complete PCM16 WAVE file of `count` interleaved samples to `out`. */
void wav_encode_pcm16(Str *out, const int16_t *samples, size_t count, int sample_rate, int channels);
/** @brief Writes a PCM16 WAVE file via `path`.part and a rename; false with `*error` set (when given) on failure. */
bool wav_write_pcm16(const char *path, const int16_t *samples, size_t count, int sample_rate, int channels, Str *error);

#endif  // MEP_WAV_DOC_H
