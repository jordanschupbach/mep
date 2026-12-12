#include "wav_doc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"

static uint16_t read16(const unsigned char *p) { return (uint16_t)((uint16_t)p[0] | (uint16_t)(p[1] << 8U)); }
static uint32_t read32(const unsigned char *p) { return (uint32_t)read16(p) | (uint32_t)read16(p + 2) << 16U; }

void wav_init(WavData *w) { memset(w, 0, sizeof *w); }

void wav_free(WavData *w) {
    free(w->samples);
    str_free(&w->error);
    wav_init(w);
}

bool wav_load(WavData *w, const unsigned char *bytes, size_t length) {
    free(w->samples);
    w->samples = NULL;
    w->nsamples = 0;
    w->sample_rate = w->channels = 0;
    str_clear(&w->error);
    if (!bytes || length < 12 || memcmp(bytes, "RIFF", 4) != 0 || memcmp(bytes + 8, "WAVE", 4) != 0) {
        str_set(&w->error, SV_LIT("not a RIFF/WAVE file"));
        return false;
    }
    bool format_seen = false;
    const unsigned char *audio = NULL;
    size_t audio_size = 0;
    for (size_t offset = 12; offset + 8 <= length;) {
        const unsigned char *chunk = bytes + offset;
        const uint32_t size = read32(chunk + 4);
        offset += 8;
        if (size > length - offset) {
            str_set(&w->error, SV_LIT("truncated WAVE chunk"));
            return false;
        }
        if (memcmp(chunk, "fmt ", 4) == 0) {
            if (size < 16 || read16(bytes + offset) != 1 || read16(bytes + offset + 14) != 16) {
                str_set(&w->error, SV_LIT("only PCM16 WAVE is supported"));
                return false;
            }
            w->channels = (int)read16(bytes + offset + 2);
            w->sample_rate = (int)read32(bytes + offset + 4);
            format_seen = w->channels > 0 && w->sample_rate > 0;
        } else if (memcmp(chunk, "data", 4) == 0) {
            audio = bytes + offset;
            audio_size = size;
        }
        offset += size + (size & 1U);
    }
    if (!format_seen || !audio || audio_size % 2U != 0) {
        str_set(&w->error, SV_LIT("missing WAVE format or data"));
        return false;
    }
    w->nsamples = audio_size / 2U;
    w->samples = (int16_t *)xmalloc(xmul(w->nsamples ? w->nsamples : 1, sizeof(int16_t)));
    for (size_t i = 0; i < w->nsamples; ++i) w->samples[i] = (int16_t)read16(audio + i * 2U);
    return true;
}

static void put16(Str *out, uint32_t v) {
    str_push(out, (char)(v & 0xFFU));
    str_push(out, (char)((v >> 8U) & 0xFFU));
}

static void put32(Str *out, uint32_t v) {
    put16(out, v & 0xFFFFU);
    put16(out, v >> 16U);
}

void wav_encode_pcm16(Str *out, const int16_t *samples, size_t count, int sample_rate, int channels) {
    const uint32_t data_bytes = (uint32_t)(count * 2U);
    const uint32_t ch = (uint32_t)channels, rate = (uint32_t)sample_rate;
    str_reserve(out, out->len + 44U + data_bytes);
    str_append(out, SV_LIT("RIFF"));
    put32(out, 36U + data_bytes);
    str_append(out, SV_LIT("WAVE"));
    str_append(out, SV_LIT("fmt "));
    put32(out, 16U);
    put16(out, 1U);  // PCM
    put16(out, ch);
    put32(out, rate);
    put32(out, rate * ch * 2U);  // byte rate
    put16(out, ch * 2U);         // block align
    put16(out, 16U);             // bits per sample
    str_append(out, SV_LIT("data"));
    put32(out, data_bytes);
    for (size_t i = 0; i < count; ++i) put16(out, (uint16_t)samples[i]);
}

bool wav_write_pcm16(const char *path, const int16_t *samples, size_t count, int sample_rate, int channels, Str *error) {
    Str bytes = STR_INIT;
    wav_encode_pcm16(&bytes, samples, count, sample_rate, channels);
    Str tmp = str_from_cstr(path);
    str_append(&tmp, SV_LIT(".part"));
    bool ok = false;
    FILE *f = fopen(str_cstr(&tmp), "wb");
    if (!f) {
        if (error) {
            str_set(error, SV_LIT("cannot write "));
            str_append(error, str_view(&tmp));
        }
    } else {
        const bool wrote = fwrite(str_cstr(&bytes), 1, bytes.len, f) == bytes.len;
        const bool closed = fclose(f) == 0;
        if (!wrote || !closed) {
            remove(str_cstr(&tmp));
            if (error) {
                str_set(error, SV_LIT("short write to "));
                str_append(error, str_view(&tmp));
            }
        } else {
            remove(path);  // Windows rename() does not replace
            if (rename(str_cstr(&tmp), path) != 0) {
                remove(str_cstr(&tmp));
                if (error) str_set(error, SV_LIT("cannot rename "));
                if (error) {
                    str_append(error, str_view(&tmp));
                    str_append(error, SV_LIT(" to "));
                    str_append_cstr(error, path);
                }
            } else {
                ok = true;
            }
        }
    }
    str_free(&tmp);
    str_free(&bytes);
    return ok;
}
