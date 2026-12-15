// PDFIUM_REMOVAL_PLAN.md Phase 4 coverage for pdf_filters.h/.c's
// remaining filters (FlateDecode + Predictor were already covered by
// pdf_xref_test.c in Phase 3, since xref streams/ObjStm needed them
// first): ASCIIHexDecode/ASCII85Decode/RunLengthDecode/LZWDecode/
// DCTDecode, and the /Filter-array chain dispatcher
// (pdffilter_decode_stream).
//
// ASCII85 test vectors come from Python's stdlib `base64.a85encode`/
// `a85decode` (an independent, spec-conformant implementation) rather
// than hand-derivation. LZWDecode's test vectors come from a real
// LZW-compressed TIFF strip produced by ImageMagick+libtiff (an
// independent real-world LZW encoder, the same "external tool as
// oracle" rigor STB_IMAGE_REMOVAL_PLAN.md used for JPEG/BMP/GIF) --
// both a plain-LZW strip and one libtiff wrote with its own default
// TIFF horizontal-differencing Predictor, exercising LZWDecode's
// Predictor pass-through in the same real data. Both byte arrays are
// embedded directly (not read from a file at runtime) since test/ is
// gitignored in this repo (confirmed in Phase 1).

#include "pdf_filters.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/str.h"
#include "deflate.h"
#include "jpeg_codec.h"
#include "pdf_object.h"

static int g_checks;

static void check(bool condition, const char *expression, int line) {
    g_checks++;
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

typedef struct IntEntry {
    const char *key;
    long long value;
} IntEntry;

// Sets `*slot` (initialized) to a Dict of the given Int entries.
static void make_int_dict(PdfObj *slot, const IntEntry *entries, size_t count) {
    pdf_obj_free(slot);
    slot->type = PDF_DICT;
    for (size_t i = 0; i < count; ++i) {
        PdfObj *v = pdf_dict_put(slot, sv_from_cstr(entries[i].key));
        pdf_obj_free(v);
        v->type = PDF_INT;
        v->int_val = entries[i].value;
    }
}

// Sets dict[key] to the Name `name`.
static void put_name(PdfObj *dict, const char *key, const char *name) {
    PdfObj *v = pdf_dict_put(dict, sv_from_cstr(key));
    pdf_obj_free(v);
    v->type = PDF_NAME;
    str_set(&v->str_val, sv_from_cstr(name));
}

static bool is(const Str *s, const char *text) { return sv_eq_cstr(str_view(s), text); }

static void test_ascii_hex_decode(void) {
    Str out = STR_INIT;
    CHECK(pdffilter_ascii_hex_decode(SV_LIT("48656C6C6F>"), &out));
    CHECK(is(&out, "Hello"));
    CHECK(pdffilter_ascii_hex_decode(SV_LIT("48 65 6C\n6C 6F>"), &out));  // interior whitespace tolerated
    CHECK(is(&out, "Hello"));
    CHECK(pdffilter_ascii_hex_decode(SV_LIT("901>"), &out));  // odd digit count: implicit trailing 0
    CHECK(out.len == 2);
    CHECK((unsigned char)out.ptr[0] == 0x90);
    CHECK((unsigned char)out.ptr[1] == 0x10);
    CHECK(pdffilter_ascii_hex_decode(SV_LIT("48656C6C6F"), &out));  // no terminator: decode what's there
    CHECK(is(&out, "Hello"));
    str_free(&out);
}

static void test_ascii85_decode(void) {
    Str out = STR_INIT;
    // Reference vectors from Python's base64.a85encode/a85decode.
    CHECK(pdffilter_ascii85_decode(SV_LIT("9jqo^~>"), &out));
    CHECK(is(&out, "Man "));
    CHECK(pdffilter_ascii85_decode(SV_LIT("9jn~>"), &out));  // partial group: 3 digits -> 2 bytes
    CHECK(is(&out, "Ma"));
    CHECK(pdffilter_ascii85_decode(SV_LIT("z~>"), &out));  // 'z' shorthand: 4 zero bytes
    CHECK(out.len == 4);
    for (size_t i = 0; i < out.len; ++i) CHECK(out.ptr[i] == '\0');
    CHECK(pdffilter_ascii85_decode(SV_LIT("87cURD_*#4DfTZ)+T~>"), &out));
    CHECK(is(&out, "Hello, World!"));
    str_free(&out);
}

static void test_run_length_decode(void) {
    Str out = STR_INIT;
    // Literal run: length byte 4 -> copy next 5 literal bytes.
    Str literal_input = STR_INIT;
    str_push(&literal_input, (char)4);
    str_append_cstr(&literal_input, "ABCDE");
    str_push(&literal_input, (char)(unsigned char)128);  // EOD
    CHECK(pdffilter_run_length_decode(str_view(&literal_input), &out));
    CHECK(is(&out, "ABCDE"));

    // Repeat run: length byte 253 (257-253=4 repeats) of 'X'.
    Str repeat_input = STR_INIT;
    str_push(&repeat_input, (char)(unsigned char)253);
    str_push(&repeat_input, 'X');
    str_push(&repeat_input, (char)(unsigned char)128);
    CHECK(pdffilter_run_length_decode(str_view(&repeat_input), &out));
    CHECK(is(&out, "XXXX"));

    // Mixed, no explicit EOD (tolerated: decode falls off the end).
    Str mixed = STR_INIT;
    str_push(&mixed, (char)1);
    str_append_cstr(&mixed, "hi");
    str_push(&mixed, (char)(unsigned char)255);
    str_push(&mixed, '!');
    CHECK(pdffilter_run_length_decode(str_view(&mixed), &out));
    CHECK(is(&out, "hi!!"));  // 255 -> 257-255=2 repeats of '!'

    str_free(&mixed);
    str_free(&repeat_input);
    str_free(&literal_input);
    str_free(&out);
}

static void test_lzw_decode_no_predictor(void) {
    // Real LZW-compressed strip from a 16x4 8-bit grayscale TIFF written
    // by ImageMagick/libtiff with Predictor explicitly disabled
    // (`-define tiff:predictor=1`) -- ground truth captured via
    // `magick raw.tiff -depth 8 gray:` on the uncompressed source.
    static const unsigned char kLzwNoPredictor[] = {
        0x80, 0x02, 0xa0, 0x41, 0x40, 0xa0, 0x78, 0x51, 0x07, 0x14, 0x0c, 0x87, 0x84, 0x62, 0x31, 0x40,
        0xb4, 0x0f, 0x88, 0x06, 0x43, 0x22, 0x31, 0x6c, 0x54, 0x5a, 0x37, 0x20, 0x92, 0xc9, 0x65, 0x52,
        0xfc, 0x12, 0x0b, 0x06, 0x19, 0x48, 0x61, 0x50, 0xd8, 0x71, 0x92, 0x25, 0x13, 0x8a, 0x0d, 0xe5,
        0x51, 0x88, 0xdc, 0x70, 0xd3, 0x01,
    };
    static const unsigned char kGroundTruth[] = {
        0x0a, 0x0a, 0x0a, 0x14, 0x14, 0x1e, 0x28, 0x28, 0x28, 0x28, 0x32, 0x3c, 0x46, 0x46, 0x50, 0x5a,
        0x0f, 0x0f, 0x0f, 0x19, 0x19, 0x23, 0x2d, 0x2d, 0x2d, 0x2d, 0x37, 0x41, 0x4b, 0x4b, 0x55, 0x5f,
        0x14, 0x14, 0x14, 0x1e, 0x1e, 0x28, 0x32, 0x32, 0x32, 0x32, 0x3c, 0x46, 0x50, 0x50, 0x5a, 0x64,
        0x19, 0x19, 0x19, 0x23, 0x23, 0x2d, 0x37, 0x37, 0x37, 0x37, 0x41, 0x4b, 0x55, 0x55, 0x5f, 0x69,
    };
    StrView raw = sv_make((const char *)kLzwNoPredictor, sizeof(kLzwNoPredictor));
    Str out = STR_INIT;
    CHECK(pdffilter_lzw_decode(raw, NULL, &out));
    CHECK(out.len == sizeof(kGroundTruth));
    CHECK(memcmp(out.ptr, kGroundTruth, sizeof(kGroundTruth)) == 0);
    str_free(&out);
}

static void test_lzw_decode_with_tiff_predictor(void) {
    // Same source image, but this time libtiff applied ITS OWN default
    // Predictor 2 (horizontal differencing) on top of LZW, exactly the
    // combination a real PDF's /Filter [/LZWDecode] + /DecodeParms
    // << /Predictor 2 /Columns 16 >> represents.
    static const unsigned char kLzwWithPredictor[] = {
        0x80, 0x02, 0x80, 0x00, 0x08, 0x10, 0x2a, 0x05, 0x03, 0x83, 0x41, 0x41, 0x40, 0xf8, 0x44, 0x12,
        0x0f, 0x0e, 0x85, 0x05, 0x21, 0xb0, 0x68, 0x1c, 0x42, 0x1c, 0x19, 0x89, 0xc3, 0xe1, 0x30, 0xe8,
        0x08,
    };
    static const unsigned char kGroundTruth[] = {
        0x0a, 0x0a, 0x0a, 0x14, 0x14, 0x1e, 0x28, 0x28, 0x28, 0x28, 0x32, 0x3c, 0x46, 0x46, 0x50, 0x5a,
        0x0f, 0x0f, 0x0f, 0x19, 0x19, 0x23, 0x2d, 0x2d, 0x2d, 0x2d, 0x37, 0x41, 0x4b, 0x4b, 0x55, 0x5f,
        0x14, 0x14, 0x14, 0x1e, 0x1e, 0x28, 0x32, 0x32, 0x32, 0x32, 0x3c, 0x46, 0x50, 0x50, 0x5a, 0x64,
        0x19, 0x19, 0x19, 0x23, 0x23, 0x2d, 0x37, 0x37, 0x37, 0x37, 0x41, 0x4b, 0x55, 0x55, 0x5f, 0x69,
    };
    StrView raw = sv_make((const char *)kLzwWithPredictor, sizeof(kLzwWithPredictor));
    static const IntEntry kParms[] = {{"Predictor", 2}, {"Columns", 16}};
    PdfObj parms = PDF_OBJ_INIT;
    make_int_dict(&parms, kParms, 2);
    Str out = STR_INIT;
    CHECK(pdffilter_lzw_decode(raw, &parms, &out));
    CHECK(out.len == sizeof(kGroundTruth));
    CHECK(memcmp(out.ptr, kGroundTruth, sizeof(kGroundTruth)) == 0);
    str_free(&out);
    pdf_obj_free(&parms);
}

static void test_dct_decode(void) {
    // Light smoke test only -- jpeg_decode itself is already covered
    // rigorously by mep-jpeg-codec-test; this just confirms the
    // pdffilter_dct_decode wrapper plumbs dimensions/pixels through.
    int w = 4, h = 4;
    unsigned char *pixels = calloc((size_t)(w * h * 3), 1);
    if (!pixels) abort();
    for (int i = 0; i < w * h; ++i) {
        pixels[(size_t)i * 3 + 0] = (unsigned char)(i * 10);
        pixels[(size_t)i * 3 + 1] = (unsigned char)(i * 20);
        pixels[(size_t)i * 3 + 2] = (unsigned char)(i * 30);
    }
    Str jpeg_bytes = STR_INIT;
    jpeg_encode(w, h, 3, pixels, w * 3, 90, &jpeg_bytes);
    CHECK(jpeg_bytes.len != 0);

    Str rgba = STR_INIT;
    int out_w = 0, out_h = 0;
    CHECK(pdffilter_dct_decode(str_view(&jpeg_bytes), &rgba, &out_w, &out_h));
    CHECK(out_w == w && out_h == h);
    CHECK(rgba.len == (size_t)(w * h * 4));

    CHECK(!pdffilter_dct_decode(SV_LIT("not a jpeg"), &rgba, &out_w, &out_h));
    str_free(&rgba);
    str_free(&jpeg_bytes);
    free(pixels);
}

// A PDF stream object's own /Length routinely counts the EOL byte that
// separates the data from `endstream`, so the raw bytes handed to
// FlateDecode are one or two longer than the zlib stream itself.
// InflateZlib used to read its Adler-32 from the last four bytes of
// whatever buffer it was given, which that stray byte shifts out from
// under it -- the data inflated perfectly and was then thrown away as
// corrupt. (Real-world: every /FlateDecode figure in the last chapter
// of the Causality.pdf fixture.)
static void test_flate_decode_tolerates_trailing_bytes(void) {
    Str payload = STR_INIT;
    for (int i = 0; i < 5000; ++i) str_push(&payload, 'q');
    Str zlib = STR_INIT;
    deflate_zlib((const unsigned char *)payload.ptr, payload.len, &zlib);
    Str out = STR_INIT;
    CHECK(pdffilter_flate_decode(str_view(&zlib), NULL, &out));
    CHECK(sv_eq(str_view(&out), str_view(&payload)));
    static const char *const kTails[] = {"\r", "\n", "\r\n", "   "};
    for (size_t t = 0; t < sizeof kTails / sizeof kTails[0]; ++t) {
        Str with_tail = str_from(str_view(&zlib));
        str_append_cstr(&with_tail, kTails[t]);
        CHECK(pdffilter_flate_decode(str_view(&with_tail), NULL, &out));
        CHECK(sv_eq(str_view(&out), str_view(&payload)));
        str_free(&with_tail);
    }
    // A trailer that is actually wrong is still a failure, not
    // something to wave through.
    Str corrupt = str_from(str_view(&zlib));
    corrupt.ptr[corrupt.len - 1] = (char)(corrupt.ptr[corrupt.len - 1] ^ 0xFF);
    CHECK(!pdffilter_flate_decode(str_view(&corrupt), NULL, &out));
    // A stream cut off before its trailer keeps what inflated.
    CHECK(pdffilter_flate_decode(sv_sub(str_view(&zlib), 0, zlib.len - 4), NULL, &out));
    CHECK(sv_eq(str_view(&out), str_view(&payload)));
    str_free(&corrupt);
    str_free(&out);
    str_free(&zlib);
    str_free(&payload);
}

// CCITTFaxDecode decodes in the chain like any other byte-producing
// filter (ccitt_codec_test covers the codec itself against
// libtiff; this is about pdffilter_decode_stream routing to it at all, and
// reading its /DecodeParms). "10011" is the white terminating code for
// a run of 8, so one byte of input is one all-white 8x1 row.
static void test_ccitt_fax_decode_in_chain(void) {
    PdfObj dict = PDF_OBJ_INIT;
    dict.type = PDF_DICT;
    put_name(&dict, "Filter", "CCITTFaxDecode");
    static const IntEntry kParms[] = {{"K", 0}, {"Columns", 8}, {"Rows", 1}};
    make_int_dict(pdf_dict_put(&dict, SV_LIT("DecodeParms")), kParms, 3);
    Str out = STR_INIT;
    CHECK(pdffilter_decode_stream(sv_make("\x98", 1), &dict, &out));
    CHECK(out.len == 1);
    CHECK((unsigned char)out.ptr[0] == 0xFF);

    // Four white then four black: "1011" + "011".
    Str out2 = STR_INIT;
    CHECK(pdffilter_decode_stream(sv_make("\xB6", 1), &dict, &out2));
    CHECK(out2.len == 1);
    CHECK((unsigned char)out2.ptr[0] == 0xF0);

    // /Rows absent: the image's own /Height stands in for it.
    PdfObj dict2 = PDF_OBJ_INIT;
    dict2.type = PDF_DICT;
    put_name(&dict2, "Filter", "CCITTFaxDecode");
    static const IntEntry kParms2[] = {{"K", 0}, {"Columns", 8}};
    make_int_dict(pdf_dict_put(&dict2, SV_LIT("DecodeParms")), kParms2, 2);
    PdfObj *height = pdf_dict_put(&dict2, SV_LIT("Height"));
    height->type = PDF_INT;
    height->int_val = 2;
    Str out3 = STR_INIT;
    CHECK(pdffilter_decode_stream(sv_make("\x98\x98", 2), &dict2, &out3));
    CHECK(out3.len == 2);  // two rows, one byte each

    // JPX is still refused outright rather than passed through.
    PdfObj jpx = PDF_OBJ_INIT;
    jpx.type = PDF_DICT;
    put_name(&jpx, "Filter", "JPXDecode");
    Str ignored = STR_INIT;
    CHECK(!pdffilter_decode_stream(SV_LIT("jpeg2000 bytes"), &jpx, &ignored));

    str_free(&ignored);
    pdf_obj_free(&jpx);
    str_free(&out3);
    pdf_obj_free(&dict2);
    str_free(&out2);
    str_free(&out);
    pdf_obj_free(&dict);
}

static void test_decode_stream_chain(void) {
    // Single filter, Name form (not array).
    {
        PdfObj dict = PDF_OBJ_INIT;
        dict.type = PDF_DICT;
        put_name(&dict, "Filter", "ASCIIHexDecode");
        Str out = STR_INIT;
        CHECK(pdffilter_decode_stream(SV_LIT("48656C6C6F>"), &dict, &out));
        CHECK(is(&out, "Hello"));
        str_free(&out);
        pdf_obj_free(&dict);
    }
    // Chain: [ASCII85Decode, ...] -- decode ASCII85 to get raw bytes,
    // matching a real-world "/Filter [/ASCII85Decode /FlateDecode]"
    // shape (tested here with just the first stage isolated via a
    // 1-element array, since FlateDecode's own chain behavior is
    // already covered by pdf_xref_test.c).
    {
        PdfObj dict = PDF_OBJ_INIT;
        dict.type = PDF_DICT;
        PdfObj *filter = pdf_dict_put(&dict, SV_LIT("Filter"));
        filter->type = PDF_ARRAY;
        PdfObj name = PDF_OBJ_INIT;
        name.type = PDF_NAME;
        str_set(&name.str_val, SV_LIT("ASCII85Decode"));
        pdf_array_push(filter, &name);
        Str out = STR_INIT;
        CHECK(pdffilter_decode_stream(SV_LIT("9jqo^~>"), &dict, &out));
        CHECK(is(&out, "Man "));
        str_free(&out);
        pdf_obj_free(&dict);
    }
    // No /Filter at all: passthrough.
    {
        PdfObj dict = PDF_OBJ_INIT;
        dict.type = PDF_DICT;
        Str out = STR_INIT;
        CHECK(pdffilter_decode_stream(SV_LIT("raw bytes"), &dict, &out));
        CHECK(is(&out, "raw bytes"));
        str_free(&out);
        pdf_obj_free(&dict);
    }
    // Unrecognized filter name: tolerated, passthrough for that stage.
    {
        PdfObj dict = PDF_OBJ_INIT;
        dict.type = PDF_DICT;
        put_name(&dict, "Filter", "SomeFutureFilter");
        Str out = STR_INIT;
        CHECK(pdffilter_decode_stream(SV_LIT("unchanged"), &dict, &out));
        CHECK(is(&out, "unchanged"));
        str_free(&out);
        pdf_obj_free(&dict);
    }
    // DCTDecode named in /Filter: pdffilter_decode_stream refuses rather than
    // mangling image bytes as if they were plain data.
    {
        PdfObj dict = PDF_OBJ_INIT;
        dict.type = PDF_DICT;
        put_name(&dict, "Filter", "DCTDecode");
        Str out = STR_INIT;
        CHECK(!pdffilter_decode_stream(SV_LIT("jpeg bytes here"), &dict, &out));
        str_free(&out);
        pdf_obj_free(&dict);
    }
}

int main(void) {
    test_ascii_hex_decode();
    test_ascii85_decode();
    test_run_length_decode();
    test_lzw_decode_no_predictor();
    test_lzw_decode_with_tiff_predictor();
    test_dct_decode();
    test_flate_decode_tolerates_trailing_bytes();
    test_ccitt_fax_decode_in_chain();
    test_decode_stream_chain();
    printf("pdf_filters_test: all checks passed\n");
    return 0;
}
