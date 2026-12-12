#ifndef MEP_WAV_DOC_H
#define MEP_WAV_DOC_H



#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

class WavDoc {
public:
    bool LoadFromMemory(const unsigned char *bytes, size_t length) {
        WavData w;
        wav_init(&w);
        const bool ok = wav_load(&w, bytes, length);
        sample_rate_ = w.sample_rate;
        channels_ = w.channels;
        samples_.assign(w.samples, w.samples + w.nsamples);
        error_ = mepc::to_std(w.error);
        wav_free(&w);
        return ok;
    }
    int SampleRate() const { return sample_rate_; }
    int Channels() const { return channels_; }
    const std::vector<int16_t> &Samples() const { return samples_; }
    const std::string &Error() const { return error_; }

private:
    int sample_rate_ = 0, channels_ = 0;
    std::vector<int16_t> samples_;
    std::string error_;
};

inline std::vector<unsigned char> EncodeWavPcm16(const int16_t *samples, size_t count, int sample_rate, int channels) {
    Str s = STR_INIT;
    wav_encode_pcm16(&s, samples, count, sample_rate, channels);
    std::vector<unsigned char> out(reinterpret_cast<const unsigned char *>(str_cstr(&s)),
                                   reinterpret_cast<const unsigned char *>(str_cstr(&s)) + s.len);
    str_free(&s);
    return out;
}
inline bool WriteWavPcm16(const std::string &path, const int16_t *samples, size_t count, int sample_rate, int channels,
                          std::string *error) {
    Str e = STR_INIT;
    const bool ok = wav_write_pcm16(path.c_str(), samples, count, sample_rate, channels, &e);
    if (!ok && error) *error = mepc::to_std(e);
    str_free(&e);
    return ok;
}
#endif

#endif  // MEP_WAV_DOC_H
