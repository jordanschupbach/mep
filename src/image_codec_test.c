// Windowless test for image_codec.h's header-only dimension sniffer
// (image_codec_dimensions), the cheap "how big is this figure?" answer
// org inline images size themselves from (Buffer::org_image_rows ->
// OrgImageLayoutFor). Round-trips PNG/JPEG through this repo's own
// encoders and hand-builds the two formats that have no encoder here
// (BMP, GIF), then checks the sniffed size against what a full
// image_codec_decode reports.
// CHECK(), never assert(): the Release build strips assert() entirely.
#include "image_codec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jpeg_codec.h"
#include "png_codec.h"

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

static const unsigned char *bytes(const Str *s) { return (const unsigned char *)s->ptr; }

// A w*h RGBA gradient, the pixel source both encoders are fed. Caller frees.
static unsigned char *pixels(int w, int h) {
    unsigned char *px = malloc((size_t)w * (size_t)h * 4);
    if (!px) abort();
    for (int y = 0; y < h; y++) {
        for (int xx = 0; xx < w; xx++) {
            size_t i = ((size_t)y * (size_t)w + (size_t)xx) * 4;
            px[i + 0] = (unsigned char)(xx * 255 / (w > 1 ? w - 1 : 1));
            px[i + 1] = (unsigned char)(y * 255 / (h > 1 ? h - 1 : 1));
            px[i + 2] = 0x40;
            px[i + 3] = 0xFF;
        }
    }
    return px;
}

// png_encode of a w*h gradient.
static Str gradient_png(int w, int h) {
    unsigned char *px = pixels(w, h);
    Str png = STR_INIT;
    png_encode(w, h, 4, px, w * 4, &png);
    free(px);
    return png;
}

static void put_le16(Str *s, unsigned v) {
    str_push(s, (char)(v & 0xFF));
    str_push(s, (char)((v >> 8) & 0xFF));
}
static void put_le32(Str *s, unsigned v) {
    put_le16(s, v & 0xFFFF);
    put_le16(s, (v >> 16) & 0xFFFF);
}

// A 40-byte-DIB-header BMP with `h` negative meaning top-down rows --
// the sign is row order, not a dimension, so the sniff must report it
// as a positive height.
static Str make_bmp(int w, int h, bool top_down) {
    const unsigned row_bytes = ((unsigned)w * 3u + 3u) & ~3u;
    const unsigned pixel_bytes = row_bytes * (unsigned)h;
    Str s = str_from_cstr("BM");
    put_le32(&s, 54u + pixel_bytes);  // file size
    put_le32(&s, 0);                  // reserved
    put_le32(&s, 54);                 // pixel data offset
    put_le32(&s, 40);                 // DIB header size (BITMAPINFOHEADER)
    put_le32(&s, (unsigned)w);
    put_le32(&s, top_down ? (unsigned)-h : (unsigned)h);
    put_le16(&s, 1);   // planes
    put_le16(&s, 24);  // bits per pixel
    put_le32(&s, 0);   // BI_RGB
    put_le32(&s, pixel_bytes);
    put_le32(&s, 2835);  // x pixels/metre
    put_le32(&s, 2835);  // y pixels/metre
    put_le32(&s, 0);     // palette colors used
    put_le32(&s, 0);     // important colors
    for (unsigned i = 0; i < pixel_bytes; ++i) str_push(&s, '\x20');
    return s;
}

// The LZW bit packer make_gif drives (the old version's `emit` lambda).
typedef struct LzwWriter {
    Str codes;
    unsigned acc;
    int nbits;
    int width;
} LzwWriter;

static void lzw_emit(LzwWriter *lw, int code) {
    lw->acc |= (unsigned)code << lw->nbits;
    lw->nbits += lw->width;
    while (lw->nbits >= 8) {
        str_push(&lw->codes, (char)(lw->acc & 0xFF));
        lw->acc >>= 8;
        lw->nbits -= 8;
    }
}

// A single-frame GIF87a whose logical screen descriptor carries the size
// (a 2-color global table, one 2x2-ish LZW-coded frame -- just enough
// for gif_decode to agree with the sniff).
static Str make_gif(int w, int h) {
    Str s = str_from_cstr("GIF87a");
    put_le16(&s, (unsigned)w);
    put_le16(&s, (unsigned)h);
    str_push(&s, (char)0x80);                   // global color table, 2 entries
    str_push(&s, '\x00');                       // background index
    str_push(&s, '\x00');                       // pixel aspect ratio
    str_append_n(&s, "\x00\x00\x00", 3);        // color 0: black
    str_append_n(&s, "\xFF\xFF\xFF", 3);        // color 1: white
    str_push(&s, ',');                          // image descriptor
    put_le16(&s, 0);
    put_le16(&s, 0);
    put_le16(&s, (unsigned)w);
    put_le16(&s, (unsigned)h);
    str_push(&s, '\x00');  // no local table, not interlaced
    const int min_code_size = 2;
    str_push(&s, (char)min_code_size);
    // A deliberately naive LZW stream: every pixel as its own literal
    // code, no dictionary matches emitted. Still has to track the code
    // width exactly the way gif_codec's decoder grows it (one new
    // table entry per code after the first, widening when next_code
    // reaches 1<<width), because that is what the reader uses to decide
    // how many bits the *next* code occupies.
    const int clear_code = 1 << min_code_size;
    const int end_code = clear_code + 1;
    LzwWriter lw = {STR_INIT, 0, 0, min_code_size + 1};
    lzw_emit(&lw, clear_code);
    int next_code = end_code + 1;
    bool first = true;
    for (int i = 0; i < w * h; i++) {
        lzw_emit(&lw, 0);
        if (!first && next_code < 4096) {
            next_code++;
            if (next_code == (1 << lw.width) && lw.width < 12) lw.width++;
        }
        first = false;
    }
    lzw_emit(&lw, end_code);
    if (lw.nbits > 0) str_push(&lw.codes, (char)(lw.acc & 0xFF));
    str_push(&s, (char)lw.codes.len);
    str_append(&s, str_view(&lw.codes));
    str_push(&s, '\x00');  // block terminator
    str_push(&s, ';');     // trailer
    str_free(&lw.codes);
    return s;
}

// Sniffs `data` (consumed) and, when `also_decode`, checks a full decode agrees.
static void check_size(Str data, int want_w, int want_h, bool also_decode, const char *what) {
    int w = 0, h = 0;
    Str err = STR_INIT;
    if (!image_codec_dimensions(bytes(&data), data.len, &w, &h, &err)) {
        fprintf(stderr, "Dimensions(%s) failed: %s\n", what, str_cstr(&err));
        abort();
    }
    str_free(&err);
    if (w != want_w || h != want_h) {
        fprintf(stderr, "Dimensions(%s) = %dx%d, want %dx%d\n", what, w, h, want_w, want_h);
        abort();
    }
    if (!also_decode) {
        str_free(&data);
        return;
    }
    int dw = 0, dh = 0;
    Str derr = STR_INIT;
    unsigned char *px = image_codec_decode(bytes(&data), data.len, &dw, &dh, &derr);
    if (!px) {
        fprintf(stderr, "Decode(%s) failed: %s\n", what, str_cstr(&derr));
        abort();
    }
    str_free(&derr);
    free(px);
    if (dw != w || dh != h) {
        fprintf(stderr, "Decode(%s) = %dx%d, sniff said %dx%d\n", what, dw, dh, w, h);
        abort();
    }
    str_free(&data);
}

// image_codec_dimensions with `err` reset first, so it holds this call's error.
static bool dimensions(const unsigned char *data, size_t len, int *w, int *h, Str *err) {
    str_clear(err);
    return image_codec_dimensions(data, len, w, h, err);
}

int main(void) {
    // --- PNG: IHDR at its fixed offset, agreeing with a real decode.
    {
        const int w = 37, h = 11;
        Str png = gradient_png(w, h);
        CHECK(png.len != 0);
        check_size(png, w, h, true, "png");
    }
    // --- JPEG: found by walking the marker chain to SOF0, past whatever
    // header segments the encoder emitted first.
    {
        const int w = 64, h = 48;
        unsigned char *px = pixels(w, h);
        Str jpg = STR_INIT;
        jpeg_encode(w, h, 4, px, w * 4, 80, &jpg);
        free(px);
        CHECK(jpg.len != 0);
        check_size(jpg, w, h, true, "jpeg");
    }
    // --- BMP: both row orders report a positive height.
    {
        check_size(make_bmp(9, 5, false), 9, 5, true, "bmp bottom-up");
        check_size(make_bmp(9, 5, true), 9, 5, true, "bmp top-down");
    }
    // --- GIF: the logical screen descriptor, which is also the canvas
    // size gif_decode composites onto.
    {
        check_size(make_gif(6, 4), 6, 4, true, "gif");
    }
    // --- Rejections: nothing recognizable, and truncated headers.
    {
        int w = 0, h = 0;
        Str err = STR_INIT;
        const StrView junk = SV_LIT("not an image at all, just prose");
        CHECK(!dimensions((const unsigned char *)junk.ptr, junk.len, &w, &h, &err));
        CHECK(err.len != 0);
        CHECK(!dimensions(NULL, 0, &w, &h, &err));

        // A PNG signature with nothing behind it: recognized as PNG, but
        // no IHDR to read, so this must fail rather than report 0x0.
        const StrView stub_png = sv_make("\x89PNG\r\n\x1a\n", 8);
        CHECK(!dimensions((const unsigned char *)stub_png.ptr, stub_png.len, &w, &h, &err));
        // Likewise a bare SOI with no SOF segment behind it.
        const StrView stub_jpg = sv_make("\xFF\xD8\xFF\xD9", 4);
        CHECK(!dimensions((const unsigned char *)stub_jpg.ptr, stub_jpg.len, &w, &h, &err));

        // A truncated PNG still sniffs: the header is all this reads, so
        // it answers for a file a full decode would reject. That's the
        // documented contract (a claim about the header, not the file).
        Str png = gradient_png(20, 10);
        CHECK(png.len != 0);
        const StrView head = sv_sub(str_view(&png), 0, 30);
        CHECK(dimensions((const unsigned char *)head.ptr, head.len, &w, &h, &err));
        CHECK(w == 20 && h == 10);
        str_free(&png);
        str_free(&err);
    }
    // --- The file-reading wrapper, including a path that isn't there.
    {
        const int w = 12, h = 34;
        Str png = gradient_png(w, h);
        CHECK(png.len != 0);
        const char *path = "image_codec_test_tmp.png";
        FILE *fp = fopen(path, "wb");
        CHECK(fp != NULL);
        CHECK(fwrite(png.ptr, 1, png.len, fp) == png.len);
        fclose(fp);

        int fw = 0, fh = 0;
        Str err = STR_INIT;
        CHECK(image_codec_dimensions_file(path, &fw, &fh, &err));
        CHECK(fw == w && fh == h);
        remove(path);
        str_clear(&err);
        CHECK(!image_codec_dimensions_file(path, &fw, &fh, &err));
        CHECK(err.len != 0);
        str_free(&err);
        str_free(&png);
    }

    printf("image_codec_test: all checks passed\n");
    return 0;
}
