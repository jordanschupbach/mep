#include "music_decode.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "wav_doc.h"

static bool decode_wav(const char *path, AudioPcm *out, Str *err) {
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        str_clear(err);
        str_appendf(err, "failed to open '%s'", path);
        return false;
    }
    uint64_t size = 0;
    if (!fs_seek_end(f, &size) || size == 0 || !fs_seek(f, 0)) {
        fclose(f);
        str_clear(err);
        str_appendf(err, "empty file '%s'", path);
        return false;
    }
    unsigned char *bytes = (unsigned char *)malloc((size_t)size);
    const size_t got = bytes ? fread(bytes, 1, (size_t)size, f) : 0;
    fclose(f);
    WavData wav;
    wav_init(&wav);
    bool ok = got == size && wav_load(&wav, bytes, (size_t)size);
    free(bytes);
    if (!ok) {
        if (wav.error.len) str_set(err, str_view(&wav.error));
        else str_set(err, SV_LIT("wav decode failed"));
    } else {
        audio_pcm_free(out);
        out->samples = wav.samples;  // taken over, not copied
        out->nsamples = wav.nsamples;
        out->channels = wav.channels;
        out->rate = wav.sample_rate;
        wav.samples = NULL;
        ok = out->channels > 0 && out->rate > 0;
    }
    wav_free(&wav);
    return ok;
}

bool audio_decode_file(const char *path, AudioPcm *out, Str *err) {
    audio_pcm_free(out);
    // The text after the last '.' anywhere in the path, as the C++ took it.
    const char *dot = strrchr(path, '.');
    Str ext = str_from_cstr(dot ? dot + 1 : "");
    str_ascii_lower(&ext);
    const bool wav = sv_eq_cstr(str_view(&ext), "wav");
    str_free(&ext);
    if (wav) return decode_wav(path, out, err);
    return audiodec_decode_compressed_file(path, out, err);
}
