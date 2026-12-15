// Headless smoke test for audio_decode_file (music_decode.h): decodes each
// audio file passed on the command line and prints frames/channels/rate,
// exiting non-zero if any decode fails or yields no samples. No audio device
// is touched -- this only exercises the decoders. Built as the
// mep-music-decode-smoke target (CMakeLists.txt).

#include <stdint.h>
#include <stdio.h>

#include "base/str.h"
#include "music_decode.h"

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <audio-file>...\n", argv[0]);
        return 2;
    }
    int failures = 0;
    for (int i = 1; i < argc; i++) {
        AudioPcm pcm = {NULL, 0, 0, 0};
        Str err = STR_INIT;
        const bool ok = audio_decode_file(argv[i], &pcm, &err);
        const size_t nsamples = pcm.nsamples;
        const int channels = pcm.channels, rate = pcm.rate;
        audio_pcm_free(&pcm);
        if (!ok) {
            fprintf(stderr, "FAIL  %s: %s\n", argv[i], str_cstr(&err));
            failures++;
            str_free(&err);
            continue;
        }
        str_free(&err);
        if (nsamples == 0 || channels <= 0 || rate <= 0) {
            fprintf(stderr, "FAIL  %s: decoded empty/invalid (samples=%zu ch=%d rate=%d)\n", argv[i], nsamples, channels,
                    rate);
            failures++;
            continue;
        }
        const double seconds = (double)(nsamples / (size_t)channels) / rate;
        printf("OK    %s: %zu samples, %d ch, %d Hz, %.2fs\n", argv[i], nsamples, channels, rate, seconds);
    }
    return failures == 0 ? 0 : 1;
}
