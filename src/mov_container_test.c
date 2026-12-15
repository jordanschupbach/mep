// ANIMATION_VIDEO_PLAN.md Phase 3 coverage for mov_container.h:
// mov_write_file -> mov_open_file -> mov_read_frame_jpeg round-tripped
// against synthetic JPEG frames from jpeg_codec.h's jpeg_encode (already
// covered on its own by jpeg_encoder_test.c), confirming frame
// count/dimensions/fps and an exact byte-for-byte match on every frame's
// stored bytes, plus that each stored frame still decodes. Opt-in sample
// dump (pass a directory as argv[1]) so a real .mov can be
// inspected/played outside mep, matching mep-jpeg-codec-test's own shape.

#include "mov_container.h"

#include "jpeg_codec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

// A small solid-color frame, distinguishable per index by its red
// channel -- enough to confirm frames come back in the right order with
// the right bytes, without needing a full image comparison.
static Str make_frame(int width, int height, int index) {
    const size_t n = (size_t)width * (size_t)height * 4;
    unsigned char *px = malloc(n);
    if (!px) abort();
    unsigned char r = (unsigned char)((index * 37) % 256);
    for (size_t i = 0; i < n; i += 4) {
        px[i + 0] = r;
        px[i + 1] = (unsigned char)(index * 5);
        px[i + 2] = 128;
        px[i + 3] = 255;
    }
    Str jpeg = STR_INIT;
    jpeg_encode(width, height, 4, px, width * 4, 85, &jpeg);
    free(px);
    CHECK(jpeg.len != 0);
    return jpeg;
}

// mov_read_frame_jpeg's bytes, or nothing (an empty string) when it fails.
static Str read_frame(const char *path, const MovInfo *mf, int index) {
    Str s = STR_INIT;
    if (!mov_read_frame_jpeg(path, mf, index, &s)) str_free(&s);
    return s;
}

int main(int argc, char **argv) {
    const bool dump_sample = argc > 1;
    Str out_path = STR_INIT;
    if (dump_sample)
        str_appendf(&out_path, "%s/sample.mov", argv[1]);
    else
        str_append_cstr(&out_path, "/tmp/mov_container_test_tmp.mov");

    enum { width = 64, height = 48, num_frames = 12 };
    const int fps_num = 24, fps_den = 1;
    Str frames[num_frames];
    StrView views[num_frames];
    for (int i = 0; i < num_frames; i++) {
        frames[i] = make_frame(width, height, i);
        views[i] = str_view(&frames[i]);
    }

    Str error = STR_INIT;
    CHECK(mov_write_file(str_cstr(&out_path), width, height, fps_num, fps_den, views, num_frames, &error));

    MovInfo mf = {0, 0, 0.0, NULL, 0};
    CHECK(mov_open_file(str_cstr(&out_path), &mf, &error));
    CHECK(mf.width == width);
    CHECK(mf.height == height);
    CHECK(mf.fps > 23.9 && mf.fps < 24.1);
    CHECK((int)mf.nframes == num_frames);

    for (int i = 0; i < num_frames; i++) {
        Str got = read_frame(str_cstr(&out_path), &mf, i);
        const Str *want = &frames[i];
        CHECK(got.len == want->len);
        // Compared as raw bytes (the old std::string version had to
        // dodge signed-char promotion here; memcmp never had that issue).
        CHECK(got.len == 0 || memcmp(got.ptr, want->ptr, got.len) == 0);

        int dw = 0, dh = 0;
        Str decode_error = STR_INIT;
        unsigned char *decoded = jpeg_decode((const unsigned char *)got.ptr, got.len, &dw, &dh, &decode_error);
        CHECK(decoded != NULL);
        CHECK(dw == width);
        CHECK(dh == height);
        free(decoded);
        str_free(&decode_error);
        str_free(&got);
    }

    // Out-of-range frame index -> empty, not a crash.
    Str none = read_frame(str_cstr(&out_path), &mf, -1);
    CHECK(none.len == 0);
    str_free(&none);
    none = read_frame(str_cstr(&out_path), &mf, num_frames);
    CHECK(none.len == 0);
    str_free(&none);

    // Malformed/missing file -> mov_open_file fails cleanly.
    MovInfo bad = {0, 0, 0.0, NULL, 0};
    CHECK(!mov_open_file("/nonexistent/path/does_not_exist.mov", &bad, &error));
    mov_info_free(&bad);

    if (!dump_sample) remove(str_cstr(&out_path));

    mov_info_free(&mf);
    for (int i = 0; i < num_frames; i++) str_free(&frames[i]);
    str_free(&error);
    str_free(&out_path);
    printf("mov_container_test: all checks passed\n");
    return 0;
}
