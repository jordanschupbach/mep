// Vendored-decoder implementations for audiodec_decode_compressed_file. This
// translation unit is the ONE place the dr_libs / stb_vorbis implementations
// are compiled (the DR_*_IMPLEMENTATION defines + the stb_vorbis.c body), and
// it is built into the mep_audiodec static library WITHOUT mep's strict
// -Werror flags, since these public-domain single-header decoders are not
// warning-clean under -Wall -Werror. Keep this file free of any mep_core
// dependency so the isolation holds.

#include "audio_decoders.h"

#include <ctype.h>
#include <stdlib.h>

// Disable the decoders' SSE/NEON paths: dr_flac's SSE2 support pulls in
// <emmintrin.h>/<mmintrin.h>, which under this repo's nix clang toolchain
// resolves to gfortran's GCC intrinsic headers and fails to compile (clang
// doesn't provide GCC's __builtin_ia32_* MMX builtins). Scalar decode is
// plenty fast for one-shot per-track loading, so we just turn SIMD off.
#define DR_MP3_NO_SIMD
#define DRFLAC_NO_SSE2
#define DRFLAC_NO_SSE41
#define DRFLAC_NO_NEON

#define DR_MP3_IMPLEMENTATION
#include "dr_mp3.h"

#define DR_FLAC_IMPLEMENTATION
#include "dr_flac.h"

// stb_vorbis ships as a single .c file carrying both declarations and the
// implementation; include the whole thing here (compiled as part of this TU)
// rather than adding it as its own source, so all vendored audio code lands
// in this one non-strict object.
#include "stb_vorbis.c"

void audio_pcm_free(AudioPcm *pcm) {
    free(pcm->samples);
    pcm->samples = NULL;
    pcm->nsamples = 0;
}

// Takes ownership of a decoder's malloc'd output (each decoder here
// allocates with plain malloc when given no allocation callbacks).
static void take_samples(AudioPcm *out, int16_t *pcm, size_t n) {
    audio_pcm_free(out);
    out->samples = pcm;
    out->nsamples = n;
}

bool audiodec_decode_compressed_file(const char *path, AudioPcm *out, Str *err) {
    audio_pcm_free(out);
    const char *dot = strrchr(path, '.');
    Str ext = STR_INIT;
    if (dot) {
        str_append_cstr(&ext, dot + 1);
        str_ascii_lower(&ext);
    }
    const char *e = str_cstr(&ext);
    bool ok = false;
    if (strcmp(e, "mp3") == 0) {
        drmp3_config cfg;
        memset(&cfg, 0, sizeof cfg);
        drmp3_uint64 frames = 0;
        drmp3_int16 *pcm = drmp3_open_file_and_read_pcm_frames_s16(path, &cfg, &frames, NULL);
        if (pcm == NULL) {
            str_set(err, SV_LIT("mp3 decode failed"));
        } else {
            out->channels = (int)cfg.channels;
            out->rate = (int)cfg.sampleRate;
            take_samples(out, pcm, (size_t)(frames * cfg.channels));
            ok = out->channels > 0 && out->rate > 0;
        }
    } else if (strcmp(e, "flac") == 0) {
        unsigned int channels = 0, rate = 0;
        drflac_uint64 frames = 0;
        drflac_int16 *pcm = drflac_open_file_and_read_pcm_frames_s16(path, &channels, &rate, &frames, NULL);
        if (pcm == NULL) {
            str_set(err, SV_LIT("flac decode failed"));
        } else {
            out->channels = (int)channels;
            out->rate = (int)rate;
            take_samples(out, pcm, (size_t)(frames * channels));
            ok = out->channels > 0 && out->rate > 0;
        }
    } else if (strcmp(e, "ogg") == 0) {
        int channels = 0, rate = 0;
        short *pcm = NULL;
        const int frames = stb_vorbis_decode_filename(path, &channels, &rate, &pcm);
        if (frames < 0 || pcm == NULL) {
            str_set(err, SV_LIT("ogg decode failed"));
        } else {
            out->channels = channels;
            out->rate = rate;
            take_samples(out, pcm, (size_t)frames * (size_t)channels);
            ok = out->channels > 0 && out->rate > 0;
        }
    } else {
        str_set(err, SV_LIT("unsupported audio extension: "));
        str_append(err, str_view(&ext));
    }
    str_free(&ext);
    return ok;
}
