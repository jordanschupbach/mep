#ifndef MEP_PDF_FILTERS_H
#define MEP_PDF_FILTERS_H

// mep's own in-house PDF stream-filter decoder -- see
// PDFIUM_REMOVAL_PLAN.md. FlateDecode (+ PNG/TIFF Predictor) landed
// early, in Phase 3, since reading a PDF 1.5+ file's /Root at all
// depends on it (xdvipdfmx compresses nearly every small object into a
// compressed object stream). Phase 4 adds the rest of PDF's filter set
// (ASCIIHexDecode/ASCII85Decode/RunLengthDecode/LZWDecode/DCTDecode) and
// the general /Filter-array chain dispatch (pdffilter_decode_stream).

#include <stdbool.h>

#include "base/str.h"
#include "pdf_object.h"

#ifdef __cplusplus
extern "C" {
#endif


// Inflates zlib-wrapped `raw` (via deflate_inflate_zlib) and, if
// `decode_parms` is non-NULL and specifies `/Predictor` > 1, reverses a
// PNG (predictor 10-15, per-row filter-type byte, PNG spec section 6 --
// the predictor value itself doesn't distinguish which of the 5 PNG
// filter types was used per row, since that's carried in the row's own
// leading byte) or TIFF (predictor 2, horizontal differencing, no
// per-row tag byte) predictor using `/Columns` (default 1), `/Colors`
// (default 1), `/BitsPerComponent` (default 8) from decode_parms.
// decode_parms may be NULL (no predictor -- e.g. every xref stream in
// this plan's own Phase 1 fixtures uses none at all).
//
// Returns false only if the zlib stream itself is corrupt/truncated
// (deflate_inflate_zlib's own failure); an unrecognized `/Predictor`
// value or inconsistent row-length math is tolerated by skipping
// predictor reversal and returning the plain inflated bytes, matching
// this codebase's "skip bad content, don't fail the whole document"
// convention.
bool pdffilter_flate_decode(StrView raw, const PdfObj *decode_parms, Str *out);

// Each decoder replaces *out with its result (the ones that can fail
// leave it untouched when they do, except CCITT, which hands back
// whatever rows it decoded).

// Decodes an ASCIIHexDecode stream: hex digit pairs (interior whitespace
// ignored, same tolerance as pdf_object.cpp's literal hex-string parser)
// up to an optional trailing `>` terminator (absence tolerated -- decode
// whatever's there). An odd trailing digit is padded with an implicit
// low nibble of 0, per spec 7.4.2.
bool pdffilter_ascii_hex_decode(StrView raw, Str *out);

// Decodes an ASCII85Decode stream (spec 7.4.3): groups of 5 base-85
// digits -> 4 bytes each, the `z` shorthand for an all-zero group, up to
// an optional `~>` terminator. A final partial group of 2-5 digits
// (padded internally with the highest-value digit before dividing,
// per spec) yields one fewer byte than digits.
bool pdffilter_ascii85_decode(StrView raw, Str *out);

// Decodes a RunLengthDecode stream (spec 7.4.5): a length byte 0-127
// means "copy the next length+1 literal bytes"; 129-255 means "repeat
// the following single byte 257-length times"; 128 is the EOD marker.
bool pdffilter_run_length_decode(StrView raw, Str *out);

// Decodes an LZWDecode stream (spec 7.4.4): PDF's own LZW variant --
// MSB-first variable-width codes (9-12 bits, growing as the dictionary
// fills), a Clear-table code (256) and EOD code (257), `/EarlyChange`
// (default 1, from decode_parms) controlling whether the code width
// grows one code early. Distinct from gif_codec.cpp's own LZW (LSB-
// first bit order, different growth thresholds, no EarlyChange concept)
// despite both being "LZW" -- no code sharing between them beyond the
// general dictionary-scheme shape. Applies a PNG/TIFF `/Predictor` from
// decode_parms afterward, same as FlateDecode (LZWDecode can carry one
// too, per spec Table 8).
bool pdffilter_lzw_decode(StrView raw, const PdfObj *decode_parms, Str *out);

// Decodes a DCTDecode (baseline JPEG) stream via jpeg_decode, returning
// RGBA8 pixels (alpha always 255) plus the image's own dimensions --
// kept as its own entry point rather than folded into pdffilter_decode_stream's
// generic byte-in/byte-out chain, since per spec 7.4.8, DCTDecode is
// never combined with another filter in the same chain (it's always the
// sole or terminal filter for genuine image data), and its output needs
// interpreting as WxH pixels rather than treated as more encoded bytes.
bool pdffilter_dct_decode(StrView raw, Str *out_rgba, int *out_width, int *out_height);

// Decodes a CCITTFaxDecode stream (spec 7.4.6) via ccitt_codec.h into
// packed 1-bit-per-pixel samples with byte-aligned rows -- the sample
// layout a /BitsPerComponent 1 image expects, so the result feeds
// pdf_content.cpp's UnpackSamples like any other filter's output.
// `decode_parms` supplies /K, /Columns, /Rows, /BlackIs1 and
// /EncodedByteAlign (all defaulted per the spec when absent);
// `rows_fallback` is the image's own /Height, used when /Rows isn't
// stated, and may be 0 for "decode until the data runs out".
//
// Kept as its own entry point as well as a pdffilter_decode_stream stage so a
// test (or an inline image, whose abbreviated keys pdffilter_decode_stream's own
// `/Filter` lookup doesn't speak) can reach it directly.
bool pdffilter_ccitt_fax_decode(StrView raw, const PdfObj *decode_parms, int rows_fallback, Str *out);

// Applies every filter named in `stream_dict`'s `/Filter` (a single Name
// or an Array of Names) to `raw`, in order, using the matching
// `/DecodeParms` entry (a single Dict, an Array of Dicts/nulls parallel
// to `/Filter`, or absent) for each stage. Handles FlateDecode/
// ASCIIHexDecode/ASCII85Decode/RunLengthDecode/LZWDecode/
// CCITTFaxDecode -- NOT DCTDecode (see pdffilter_dct_decode's own doc comment for
// why that's a separate entry point) or the two scanned-image formats
// still scoped out (JBIG2Decode/JPXDecode, PDFIUM_REMOVAL_PLAN.md's
// Scoping decision 4; CCITTFaxDecode came back in, see ccitt_codec.h
// for why).
//
// CCITTFaxDecode is in the chain rather than beside it the way
// DCTDecode is, because unlike JPEG it produces plain packed samples
// (1 bit per pixel, rows byte-aligned) rather than pixels that need
// their own dimensions interpreting -- exactly the bytes-in/bytes-out
// shape every other filter here has. It needs its stage's own
// `/DecodeParms` for /Columns and /K, and falls back to the image
// dict's own /Height (or /H) when /Rows is absent, which is why this
// takes the whole stream dict rather than just the filter list.
//
// Returns false only if a stage that's supposed to produce more bytes
// fails outright (a corrupt Flate/LZW/CCITT stream). An absent
// `/Filter` simply returns `raw` unchanged (true); an unrecognized
// filter name mid-chain is tolerated by passing that stage's input
// through unchanged, matching this codebase's "skip bad content"
// convention, EXCEPT that DCTDecode/JBIG2Decode/JPXDecode named here
// short-circuit the whole call to false, since silently passing raw
// image-format bytes through as if they were plain data would corrupt
// whatever consumes the result -- callers that expect JPEG data should
// route through pdffilter_dct_decode (or accept the scoped-out non-goal) instead
// of calling pdffilter_decode_stream on an image XObject's stream.
bool pdffilter_decode_stream(StrView raw, const PdfObj *stream_dict, Str *out);


#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string>

#include "base/cxx_shim.h"

namespace pdffilter {

// Seeds a Str with `*out` so a decoder that leaves it untouched leaves the std::string untouched too.
inline bool CallFilter(bool (*fn)(StrView, const PdfObj *, Str *), const std::string &raw,
                       const pdfobj::Object *parms, std::string *out) {
    pdfobj::CObj p(parms);
    Str s = str_from(mepc::sv(*out));
    const bool ok = fn(mepc::sv(raw), p.get(), &s);
    *out = mepc::take_std(s);
    return ok;
}
inline bool CallFilter(bool (*fn)(StrView, Str *), const std::string &raw, std::string *out) {
    Str s = str_from(mepc::sv(*out));
    const bool ok = fn(mepc::sv(raw), &s);
    *out = mepc::take_std(s);
    return ok;
}

inline bool FlateDecode(const std::string &raw, const pdfobj::Object *decode_parms, std::string *out) {
    return CallFilter(pdffilter_flate_decode, raw, decode_parms, out);
}
inline bool ASCIIHexDecode(const std::string &raw, std::string *out) {
    return CallFilter(pdffilter_ascii_hex_decode, raw, out);
}
inline bool ASCII85Decode(const std::string &raw, std::string *out) {
    return CallFilter(pdffilter_ascii85_decode, raw, out);
}
inline bool RunLengthDecode(const std::string &raw, std::string *out) {
    return CallFilter(pdffilter_run_length_decode, raw, out);
}
inline bool LZWDecode(const std::string &raw, const pdfobj::Object *decode_parms, std::string *out) {
    return CallFilter(pdffilter_lzw_decode, raw, decode_parms, out);
}
inline bool DCTDecode(const std::string &raw, std::string *out_rgba, int *out_width, int *out_height) {
    Str s = str_from(mepc::sv(*out_rgba));
    const bool ok = pdffilter_dct_decode(mepc::sv(raw), &s, out_width, out_height);
    *out_rgba = mepc::take_std(s);
    return ok;
}
inline bool CCITTFaxDecode(const std::string &raw, const pdfobj::Object *decode_parms, int rows_fallback,
                           std::string *out) {
    pdfobj::CObj p(decode_parms);
    Str s = str_from(mepc::sv(*out));
    const bool ok = pdffilter_ccitt_fax_decode(mepc::sv(raw), p.get(), rows_fallback, &s);
    *out = mepc::take_std(s);
    return ok;
}
inline bool DecodeStream(const std::string &raw, const pdfobj::Object *stream_dict, std::string *out) {
    return CallFilter(pdffilter_decode_stream, raw, stream_dict, out);
}

}  // namespace pdffilter
#endif

#endif  // MEP_PDF_FILTERS_H
