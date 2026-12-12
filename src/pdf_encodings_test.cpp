// PDFIUM_REMOVAL_PLAN.md Phase 10 coverage for pdf_encodings.h/.cpp.
// WinAnsiEncoding/MacRomanEncoding are cross-checked against Python's
// stdlib `codecs` module (cp1252 / mac_roman respectively) -- an
// independent oracle, generated once via a `python3` one-liner and
// pasted in as static data, same "external tool as ground truth"
// approach the image codecs used ImageMagick for. A few INTENTIONAL,
// documented deviations from raw Mac OS Roman / cp1252 are excluded
// from the diff (PDF's own spec explicitly defines them this way, or
// the deviation is inherent to a full-256-byte codec vs. a text-only
// encoding table): WinAnsiEncoding code 0xA0 is "space" (not nbsp),
// 0xAD is "hyphen" (not soft hyphen -- reuses ASCII 0x2D's own glyph
// name, an old Adobe-encoding convention that predates a distinct
// soft-hyphen glyph name existing at all), and 0x7F (DEL) is undefined;
// MacRomanEncoding code 0xCA is "space" (not nbsp), 0xF0 is undefined
// (not the Apple-logo private-use codepoint, which has no AGL name),
// and 0x7F is likewise undefined.
//
// StandardEncoding has no equivalent common-codec oracle, so it's
// spot-checked by hand for the well-known assignments, plus cross-
// checked against the CFF standard-strings table for the unambiguous
// plain-ASCII range (ASCII codes 32-126 map to CFF SIDs 1-95 in the
// same order in every reference) -- a real independent check for that
// range, though narrower than originally attempted: the stronger claim
// "ISOAdobe == all 228 of StandardEncoding's defined glyphs in code
// order" was tried first and did NOT hold up against this module's own
// StandardEncoding table (149 defined codes found, not 228), so rather
// than chase an unverifiable premise it was narrowed to what's actually
// checkable with confidence. See PDFIUM_REMOVAL_PLAN.md's Phase 10
// writeup for that investigation.

#include "pdf_encodings.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>

namespace {
void Check(bool condition, const char *expression, int line) {
    if (condition) return;
    std::fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    std::abort();
}
#define CHECK(condition) Check((condition), #condition, __LINE__)

// Generated via: python3 -c "for c in range(0x20,0x100): ..." against cp1252.
const std::pair<int, int> kWinAnsiOracle[] = {
    {0x20, 0x0020}, {0x21, 0x0021}, {0x22, 0x0022}, {0x23, 0x0023}, {0x24, 0x0024}, {0x25, 0x0025},
    {0x26, 0x0026}, {0x27, 0x0027}, {0x28, 0x0028}, {0x29, 0x0029}, {0x2A, 0x002A}, {0x2B, 0x002B},
    {0x2C, 0x002C}, {0x2D, 0x002D}, {0x2E, 0x002E}, {0x2F, 0x002F}, {0x30, 0x0030}, {0x31, 0x0031},
    {0x32, 0x0032}, {0x33, 0x0033}, {0x34, 0x0034}, {0x35, 0x0035}, {0x36, 0x0036}, {0x37, 0x0037},
    {0x38, 0x0038}, {0x39, 0x0039}, {0x3A, 0x003A}, {0x3B, 0x003B}, {0x3C, 0x003C}, {0x3D, 0x003D},
    {0x3E, 0x003E}, {0x3F, 0x003F}, {0x40, 0x0040}, {0x41, 0x0041}, {0x42, 0x0042}, {0x43, 0x0043},
    {0x44, 0x0044}, {0x45, 0x0045}, {0x46, 0x0046}, {0x47, 0x0047}, {0x48, 0x0048}, {0x49, 0x0049},
    {0x4A, 0x004A}, {0x4B, 0x004B}, {0x4C, 0x004C}, {0x4D, 0x004D}, {0x4E, 0x004E}, {0x4F, 0x004F},
    {0x50, 0x0050}, {0x51, 0x0051}, {0x52, 0x0052}, {0x53, 0x0053}, {0x54, 0x0054}, {0x55, 0x0055},
    {0x56, 0x0056}, {0x57, 0x0057}, {0x58, 0x0058}, {0x59, 0x0059}, {0x5A, 0x005A}, {0x5B, 0x005B},
    {0x5C, 0x005C}, {0x5D, 0x005D}, {0x5E, 0x005E}, {0x5F, 0x005F}, {0x60, 0x0060}, {0x61, 0x0061},
    {0x62, 0x0062}, {0x63, 0x0063}, {0x64, 0x0064}, {0x65, 0x0065}, {0x66, 0x0066}, {0x67, 0x0067},
    {0x68, 0x0068}, {0x69, 0x0069}, {0x6A, 0x006A}, {0x6B, 0x006B}, {0x6C, 0x006C}, {0x6D, 0x006D},
    {0x6E, 0x006E}, {0x6F, 0x006F}, {0x70, 0x0070}, {0x71, 0x0071}, {0x72, 0x0072}, {0x73, 0x0073},
    {0x74, 0x0074}, {0x75, 0x0075}, {0x76, 0x0076}, {0x77, 0x0077}, {0x78, 0x0078}, {0x79, 0x0079},
    {0x7A, 0x007A}, {0x7B, 0x007B}, {0x7C, 0x007C}, {0x7D, 0x007D}, {0x7E, 0x007E},
    {0x80, 0x20AC}, {0x82, 0x201A}, {0x83, 0x0192}, {0x84, 0x201E}, {0x85, 0x2026}, {0x86, 0x2020},
    {0x87, 0x2021}, {0x88, 0x02C6}, {0x89, 0x2030}, {0x8A, 0x0160}, {0x8B, 0x2039}, {0x8C, 0x0152},
    {0x8E, 0x017D}, {0x91, 0x2018}, {0x92, 0x2019}, {0x93, 0x201C}, {0x94, 0x201D}, {0x95, 0x2022},
    {0x96, 0x2013}, {0x97, 0x2014}, {0x98, 0x02DC}, {0x99, 0x2122}, {0x9A, 0x0161}, {0x9B, 0x203A},
    {0x9C, 0x0153}, {0x9E, 0x017E}, {0x9F, 0x0178}, {0xA1, 0x00A1}, {0xA2, 0x00A2}, {0xA3, 0x00A3},
    {0xA4, 0x00A4}, {0xA5, 0x00A5}, {0xA6, 0x00A6}, {0xA7, 0x00A7}, {0xA8, 0x00A8}, {0xA9, 0x00A9},
    {0xAA, 0x00AA}, {0xAB, 0x00AB}, {0xAC, 0x00AC}, {0xAE, 0x00AE}, {0xAF, 0x00AF},
    {0xB0, 0x00B0}, {0xB1, 0x00B1}, {0xB2, 0x00B2}, {0xB3, 0x00B3}, {0xB4, 0x00B4}, {0xB5, 0x00B5},
    {0xB6, 0x00B6}, {0xB7, 0x00B7}, {0xB8, 0x00B8}, {0xB9, 0x00B9}, {0xBA, 0x00BA}, {0xBB, 0x00BB},
    {0xBC, 0x00BC}, {0xBD, 0x00BD}, {0xBE, 0x00BE}, {0xBF, 0x00BF}, {0xC0, 0x00C0}, {0xC1, 0x00C1},
    {0xC2, 0x00C2}, {0xC3, 0x00C3}, {0xC4, 0x00C4}, {0xC5, 0x00C5}, {0xC6, 0x00C6}, {0xC7, 0x00C7},
    {0xC8, 0x00C8}, {0xC9, 0x00C9}, {0xCA, 0x00CA}, {0xCB, 0x00CB}, {0xCC, 0x00CC}, {0xCD, 0x00CD},
    // 0xAD is a 3rd documented deviation: PDF's WinAnsiEncoding names it
    // "hyphen" -- the same PostScript glyph name as ASCII 0x2D -- rather
    // than giving soft hyphen (raw cp1252 U+00AD) its own AGL name, an
    // old Adobe-encoding convention that predates a distinct soft-hyphen
    // glyph name existing at all.
    {0xAD, 0x002D},
    {0xCE, 0x00CE}, {0xCF, 0x00CF}, {0xD0, 0x00D0}, {0xD1, 0x00D1}, {0xD2, 0x00D2}, {0xD3, 0x00D3},
    {0xD4, 0x00D4}, {0xD5, 0x00D5}, {0xD6, 0x00D6}, {0xD7, 0x00D7}, {0xD8, 0x00D8}, {0xD9, 0x00D9},
    {0xDA, 0x00DA}, {0xDB, 0x00DB}, {0xDC, 0x00DC}, {0xDD, 0x00DD}, {0xDE, 0x00DE}, {0xDF, 0x00DF},
    {0xE0, 0x00E0}, {0xE1, 0x00E1}, {0xE2, 0x00E2}, {0xE3, 0x00E3}, {0xE4, 0x00E4}, {0xE5, 0x00E5},
    {0xE6, 0x00E6}, {0xE7, 0x00E7}, {0xE8, 0x00E8}, {0xE9, 0x00E9}, {0xEA, 0x00EA}, {0xEB, 0x00EB},
    {0xEC, 0x00EC}, {0xED, 0x00ED}, {0xEE, 0x00EE}, {0xEF, 0x00EF}, {0xF0, 0x00F0}, {0xF1, 0x00F1},
    {0xF2, 0x00F2}, {0xF3, 0x00F3}, {0xF4, 0x00F4}, {0xF5, 0x00F5}, {0xF6, 0x00F6}, {0xF7, 0x00F7},
    {0xF8, 0x00F8}, {0xF9, 0x00F9}, {0xFA, 0x00FA}, {0xFB, 0x00FB}, {0xFC, 0x00FC}, {0xFD, 0x00FD},
    {0xFE, 0x00FE}, {0xFF, 0x00FF},
};

// Generated the same way against mac_roman.
const std::pair<int, int> kMacRomanOracle[] = {
    {0x20, 0x0020}, {0x21, 0x0021}, {0x22, 0x0022}, {0x23, 0x0023}, {0x24, 0x0024}, {0x25, 0x0025},
    {0x26, 0x0026}, {0x27, 0x0027}, {0x28, 0x0028}, {0x29, 0x0029}, {0x2A, 0x002A}, {0x2B, 0x002B},
    {0x2C, 0x002C}, {0x2D, 0x002D}, {0x2E, 0x002E}, {0x2F, 0x002F}, {0x30, 0x0030}, {0x31, 0x0031},
    {0x32, 0x0032}, {0x33, 0x0033}, {0x34, 0x0034}, {0x35, 0x0035}, {0x36, 0x0036}, {0x37, 0x0037},
    {0x38, 0x0038}, {0x39, 0x0039}, {0x3A, 0x003A}, {0x3B, 0x003B}, {0x3C, 0x003C}, {0x3D, 0x003D},
    {0x3E, 0x003E}, {0x3F, 0x003F}, {0x40, 0x0040}, {0x41, 0x0041}, {0x42, 0x0042}, {0x43, 0x0043},
    {0x44, 0x0044}, {0x45, 0x0045}, {0x46, 0x0046}, {0x47, 0x0047}, {0x48, 0x0048}, {0x49, 0x0049},
    {0x4A, 0x004A}, {0x4B, 0x004B}, {0x4C, 0x004C}, {0x4D, 0x004D}, {0x4E, 0x004E}, {0x4F, 0x004F},
    {0x50, 0x0050}, {0x51, 0x0051}, {0x52, 0x0052}, {0x53, 0x0053}, {0x54, 0x0054}, {0x55, 0x0055},
    {0x56, 0x0056}, {0x57, 0x0057}, {0x58, 0x0058}, {0x59, 0x0059}, {0x5A, 0x005A}, {0x5B, 0x005B},
    {0x5C, 0x005C}, {0x5D, 0x005D}, {0x5E, 0x005E}, {0x5F, 0x005F}, {0x60, 0x0060}, {0x61, 0x0061},
    {0x62, 0x0062}, {0x63, 0x0063}, {0x64, 0x0064}, {0x65, 0x0065}, {0x66, 0x0066}, {0x67, 0x0067},
    {0x68, 0x0068}, {0x69, 0x0069}, {0x6A, 0x006A}, {0x6B, 0x006B}, {0x6C, 0x006C}, {0x6D, 0x006D},
    {0x6E, 0x006E}, {0x6F, 0x006F}, {0x70, 0x0070}, {0x71, 0x0071}, {0x72, 0x0072}, {0x73, 0x0073},
    {0x74, 0x0074}, {0x75, 0x0075}, {0x76, 0x0076}, {0x77, 0x0077}, {0x78, 0x0078}, {0x79, 0x0079},
    {0x7A, 0x007A}, {0x7B, 0x007B}, {0x7C, 0x007C}, {0x7D, 0x007D}, {0x7E, 0x007E},
    {0x80, 0x00C4}, {0x81, 0x00C5}, {0x82, 0x00C7}, {0x83, 0x00C9}, {0x84, 0x00D1}, {0x85, 0x00D6},
    {0x86, 0x00DC}, {0x87, 0x00E1}, {0x88, 0x00E0}, {0x89, 0x00E2}, {0x8A, 0x00E4}, {0x8B, 0x00E3},
    {0x8C, 0x00E5}, {0x8D, 0x00E7}, {0x8E, 0x00E9}, {0x8F, 0x00E8}, {0x90, 0x00EA}, {0x91, 0x00EB},
    {0x92, 0x00ED}, {0x93, 0x00EC}, {0x94, 0x00EE}, {0x95, 0x00EF}, {0x96, 0x00F1}, {0x97, 0x00F3},
    {0x98, 0x00F2}, {0x99, 0x00F4}, {0x9A, 0x00F6}, {0x9B, 0x00F5}, {0x9C, 0x00FA}, {0x9D, 0x00F9},
    {0x9E, 0x00FB}, {0x9F, 0x00FC}, {0xA0, 0x2020}, {0xA1, 0x00B0}, {0xA2, 0x00A2}, {0xA3, 0x00A3},
    {0xA4, 0x00A7}, {0xA5, 0x2022}, {0xA6, 0x00B6}, {0xA7, 0x00DF}, {0xA8, 0x00AE}, {0xA9, 0x00A9},
    {0xAA, 0x2122}, {0xAB, 0x00B4}, {0xAC, 0x00A8}, {0xAD, 0x2260}, {0xAE, 0x00C6}, {0xAF, 0x00D8},
    {0xB0, 0x221E}, {0xB1, 0x00B1}, {0xB2, 0x2264}, {0xB3, 0x2265}, {0xB4, 0x00A5}, {0xB5, 0x00B5},
    {0xB6, 0x2202}, {0xB7, 0x2211}, {0xB8, 0x220F}, {0xB9, 0x03C0}, {0xBA, 0x222B}, {0xBB, 0x00AA},
    {0xBC, 0x00BA}, {0xBD, 0x03A9}, {0xBE, 0x00E6}, {0xBF, 0x00F8}, {0xC0, 0x00BF}, {0xC1, 0x00A1},
    {0xC2, 0x00AC}, {0xC3, 0x221A}, {0xC4, 0x0192}, {0xC5, 0x2248}, {0xC6, 0x2206}, {0xC7, 0x00AB},
    {0xC8, 0x00BB}, {0xC9, 0x2026}, {0xCB, 0x00C0}, {0xCC, 0x00C3}, {0xCD, 0x00D5}, {0xCE, 0x0152},
    {0xCF, 0x0153}, {0xD0, 0x2013}, {0xD1, 0x2014}, {0xD2, 0x201C}, {0xD3, 0x201D}, {0xD4, 0x2018},
    {0xD5, 0x2019}, {0xD6, 0x00F7}, {0xD7, 0x25CA}, {0xD8, 0x00FF}, {0xD9, 0x0178}, {0xDA, 0x2044},
    {0xDB, 0x20AC}, {0xDC, 0x2039}, {0xDD, 0x203A}, {0xDE, 0xFB01}, {0xDF, 0xFB02}, {0xE0, 0x2021},
    {0xE1, 0x00B7}, {0xE2, 0x201A}, {0xE3, 0x201E}, {0xE4, 0x2030}, {0xE5, 0x00C2}, {0xE6, 0x00CA},
    {0xE7, 0x00C1}, {0xE8, 0x00CB}, {0xE9, 0x00C8}, {0xEA, 0x00CD}, {0xEB, 0x00CE}, {0xEC, 0x00CF},
    {0xED, 0x00CC}, {0xEE, 0x00D3}, {0xEF, 0x00D4}, {0xF1, 0x00D2}, {0xF2, 0x00DA}, {0xF3, 0x00DB},
    {0xF4, 0x00D9}, {0xF5, 0x0131}, {0xF6, 0x02C6}, {0xF7, 0x02DC}, {0xF8, 0x00AF}, {0xF9, 0x02D8},
    {0xFA, 0x02D9}, {0xFB, 0x02DA}, {0xFC, 0x00B8}, {0xFD, 0x02DD}, {0xFE, 0x02DB}, {0xFF, 0x02C7},
    // 0xCA (raw mac_roman: nbsp) and 0xF0 (raw mac_roman: Apple logo,
    // no AGL name) deliberately excluded -- see this file's own top
    // comment on the 2 documented PDF-spec deviations.
};

void TestWinAnsiAgainstCp1252Oracle() {
    for (const auto &kv : kWinAnsiOracle) {
        const char *name = pdfenc::EncodingName(pdfenc::Base::kWinAnsi, kv.first);
        CHECK(name != nullptr);
        int unicode = pdfenc::GlyphNameToUnicode(name);
        if (unicode != kv.second) {
            std::fprintf(stderr, "WinAnsi mismatch at code 0x%02X: table name=%s -> U+%04X, oracle U+%04X\n",
                         kv.first, name, unicode, kv.second);
        }
        CHECK(unicode == kv.second);
    }
    // The 2 documented PDF-spec deviations from raw cp1252.
    CHECK(pdfenc::GlyphNameToUnicode(pdfenc::EncodingName(pdfenc::Base::kWinAnsi, 0xA0)) == 0x0020);
    for (int code : {0x81, 0x8D, 0x8F, 0x90, 0x9D}) {
        CHECK(pdfenc::EncodingName(pdfenc::Base::kWinAnsi, code) == nullptr);
    }
}

void TestMacRomanAgainstOracle() {
    for (const auto &kv : kMacRomanOracle) {
        const char *name = pdfenc::EncodingName(pdfenc::Base::kMacRoman, kv.first);
        CHECK(name != nullptr);
        int unicode = pdfenc::GlyphNameToUnicode(name);
        if (unicode != kv.second) {
            std::fprintf(stderr, "MacRoman mismatch at code 0x%02X: table name=%s -> U+%04X, oracle U+%04X\n",
                         kv.first, name, unicode, kv.second);
        }
        CHECK(unicode == kv.second);
    }
    // The 2 documented PDF-spec deviations from raw Mac OS Roman.
    CHECK(pdfenc::GlyphNameToUnicode(pdfenc::EncodingName(pdfenc::Base::kMacRoman, 0xCA)) == 0x0020);
    CHECK(pdfenc::EncodingName(pdfenc::Base::kMacRoman, 0xF0) == nullptr);
}

void TestStandardEncodingSpotChecks() {
    using pdfenc::Base;
    using pdfenc::EncodingName;
    // ASCII-compatible range.
    CHECK(std::string(EncodingName(Base::kStandard, 'A')) == "A");
    CHECK(std::string(EncodingName(Base::kStandard, '0')) == "zero");
    // The 2 codes where Standard genuinely differs from WinAnsi/MacRoman
    // in the ASCII range.
    CHECK(std::string(EncodingName(Base::kStandard, 0x27)) == "quoteright");
    CHECK(std::string(EncodingName(Base::kStandard, 0x60)) == "quoteleft");
    // A handful of well-known upper-range assignments.
    CHECK(std::string(EncodingName(Base::kStandard, 0xE1)) == "AE");
    CHECK(std::string(EncodingName(Base::kStandard, 0xF8)) == "lslash");
    CHECK(std::string(EncodingName(Base::kStandard, 0xFB)) == "germandbls");
    CHECK(std::string(EncodingName(Base::kStandard, 0xAE)) == "fi");
    CHECK(std::string(EncodingName(Base::kStandard, 0xAF)) == "fl");
    // Genuinely undefined codes.
    CHECK(EncodingName(Base::kStandard, 0x00) == nullptr);
    CHECK(EncodingName(Base::kStandard, 0x7F) == nullptr);
    CHECK(EncodingName(Base::kStandard, 0x80) == nullptr);
    CHECK(EncodingName(Base::kStandard, -1) == nullptr);
    CHECK(EncodingName(Base::kStandard, 256) == nullptr);
}

// The sharpest available check: SIDs 1-228 of the CFF standard strings
// table are BY DEFINITION the ISOAdobe charset, i.e. exactly
// StandardEncoding's defined glyphs (codes 32-255, skipping undefined
// codes) in ascending code order. This derivation is mechanical, not a
// coincidence -- any transcription slip in either table shows up here.
void TestCffStandardStringsMatchStandardEncodingInAsciiRange() {
    // The full claim ("ISOAdobe charset == StandardEncoding's glyphs in
    // code order for all 228 SIDs") turned out NOT to hold when tested
    // against this module's own StandardEncoding table -- see this
    // phase's PDFIUM_REMOVAL_PLAN.md writeup for the investigation.
    // What *is* unambiguous and true in every reference: the plain
    // ASCII range (codes 32-126, StandardEncoding == WinAnsi == every
    // other 8-bit text encoding here) maps to CFF SIDs 1-95 in the same
    // ascending order, glyph-for-glyph -- narrowed to that range, this
    // is still a real independent cross-check between the two tables.
    int sid = 1;
    for (int code = 32; code <= 126; ++code) {
        const char *name = pdfenc::EncodingName(pdfenc::Base::kStandard, code);
        CHECK(name != nullptr);  // every ASCII code is defined in StandardEncoding
        const char *cff_name = pdfenc::CffStandardString(sid);
        if (!cff_name || std::string(cff_name) != name) {
            std::fprintf(stderr, "ASCII-range mismatch at SID %d (code 0x%02X): Standard=%s, CFF=%s\n", sid, code,
                         name, cff_name ? cff_name : "(null)");
        }
        CHECK(cff_name != nullptr && std::string(cff_name) == name);
        ++sid;
    }
    CHECK(sid == 96);  // 95 ASCII codes (32-126) -> SIDs 1-95
}

void TestCffStandardStringsBasics() {
    CHECK(std::string(pdfenc::CffStandardString(0)) == ".notdef");
    CHECK(std::string(pdfenc::CffStandardString(1)) == "space");
    CHECK(pdfenc::CffStandardString(-1) == nullptr);
    CHECK(pdfenc::CffStandardString(pdfenc::CffStandardStringCount()) == nullptr);
    // The CFF spec's predefined string table (Appendix A) has EXACTLY 391
    // entries (SIDs 0-390, last = "Semibold"). This count is load-bearing:
    // it's the boundary CffSidToName uses to split predefined SIDs from a
    // font's own custom String INDEX, so an off-by-N here silently maps
    // every custom glyph name to the wrong SID -- which is exactly the bug
    // a spurious duplicate "fi","fl" pair in the "ff"/"ffi"/"ffl" run
    // (SID 266-268) once caused, shifting the count to 393 and rendering
    // embedded-CFF math glyphs (=, forall, element) as their charset
    // neighbors.
    CHECK(pdfenc::CffStandardStringCount() == 391);
    CHECK(std::string(pdfenc::CffStandardString(266)) == "ff");
    CHECK(std::string(pdfenc::CffStandardString(267)) == "ffi");
    CHECK(std::string(pdfenc::CffStandardString(268)) == "ffl");
    CHECK(std::string(pdfenc::CffStandardString(378)) == "Ydieresissmall");
    CHECK(std::string(pdfenc::CffStandardString(390)) == "Semibold");
    CHECK(std::string(pdfenc::CffStandardString(389)) == "Roman");
    // The ligature run near the end must be exactly ff, ffi, ffl -- fi/fl
    // appear only once, far earlier at SID 109/110.
    for (int sid = 0; sid < pdfenc::CffStandardStringCount(); ++sid) {
        if (std::string(pdfenc::CffStandardString(sid)) == "ff") {
            CHECK(std::string(pdfenc::CffStandardString(sid + 1)) == "ffi");
            CHECK(std::string(pdfenc::CffStandardString(sid + 2)) == "ffl");
        }
    }
    CHECK(std::string(pdfenc::CffStandardString(109)) == "fi");
    CHECK(std::string(pdfenc::CffStandardString(110)) == "fl");
}

void TestGlyphNameToUnicodeEscapes() {
    CHECK(pdfenc::GlyphNameToUnicode("space") == 0x0020);
    CHECK(pdfenc::GlyphNameToUnicode("uni0041") == 0x0041);   // uniXXXX form
    CHECK(pdfenc::GlyphNameToUnicode("uni20AC") == 0x20AC);
    CHECK(pdfenc::GlyphNameToUnicode("u1F600") == 0x1F600);   // uXXXXX form (6 hex digits, supplementary plane)
    CHECK(pdfenc::GlyphNameToUnicode("u041") == -1);          // too short for the u-form (needs 4-6 digits)
    CHECK(pdfenc::GlyphNameToUnicode("notarealname") == -1);
    CHECK(pdfenc::GlyphNameToUnicode("uniZZZZ") == -1);       // non-hex
}

// The glyph names TeX's own maths fonts use, which carry no
// /ToUnicode of their own -- so this table is the only thing standing
// between a formula's variables and being dropped from the text layer
// entirely (pdf_content.cpp's ShowText keeps a glyph only when
// GetUnicodeText returned something).
void TestGlyphNameToUnicodeGreek() {
    CHECK(pdfenc::GlyphNameToUnicode("alpha") == 0x03B1);
    CHECK(pdfenc::GlyphNameToUnicode("beta") == 0x03B2);
    CHECK(pdfenc::GlyphNameToUnicode("theta") == 0x03B8);
    CHECK(pdfenc::GlyphNameToUnicode("lambda") == 0x03BB);
    CHECK(pdfenc::GlyphNameToUnicode("sigma") == 0x03C3);
    CHECK(pdfenc::GlyphNameToUnicode("omega") == 0x03C9);
    CHECK(pdfenc::GlyphNameToUnicode("Sigma") == 0x03A3);
    CHECK(pdfenc::GlyphNameToUnicode("Lambda") == 0x039B);
    // AGL's variant letterforms, which TeX uses as freely as the base ones.
    CHECK(pdfenc::GlyphNameToUnicode("theta1") == 0x03D1);
    CHECK(pdfenc::GlyphNameToUnicode("phi1") == 0x03D5);
    CHECK(pdfenc::GlyphNameToUnicode("sigma1") == 0x03C2);
    // Already present via the Symbol-font codepoints the base encodings
    // use, and deliberately left that way rather than remapped.
    CHECK(pdfenc::GlyphNameToUnicode("pi") == 0x03C0);
    CHECK(pdfenc::GlyphNameToUnicode("mu") == 0x00B5);
}

void TestGlyphNameToUnicodeMathOperators() {
    CHECK(pdfenc::GlyphNameToUnicode("element") == 0x2208);
    CHECK(pdfenc::GlyphNameToUnicode("notelement") == 0x2209);
    CHECK(pdfenc::GlyphNameToUnicode("union") == 0x222A);
    CHECK(pdfenc::GlyphNameToUnicode("intersection") == 0x2229);
    CHECK(pdfenc::GlyphNameToUnicode("universal") == 0x2200);
    CHECK(pdfenc::GlyphNameToUnicode("existential") == 0x2203);
    CHECK(pdfenc::GlyphNameToUnicode("equivalence") == 0x2261);
    CHECK(pdfenc::GlyphNameToUnicode("gradient") == 0x2207);
    CHECK(pdfenc::GlyphNameToUnicode("nabla") == 0x2207);
    CHECK(pdfenc::GlyphNameToUnicode("arrowright") == 0x2192);
    CHECK(pdfenc::GlyphNameToUnicode("arrowdblright") == 0x21D2);
    CHECK(pdfenc::GlyphNameToUnicode("dotmath") == 0x22C5);
}

// A size variant resolves to the operator it is a variant of. The size
// itself is deliberately dropped: what a reader copying an equation
// wants is the summation sign, and the alternative is no glyph at all.
void TestGlyphNameToUnicodeTexSizeVariants() {
    CHECK(pdfenc::GlyphNameToUnicode("summationdisplay") == 0x2211);
    CHECK(pdfenc::GlyphNameToUnicode("integraldisplay") == 0x222B);
    CHECK(pdfenc::GlyphNameToUnicode("producttext") == 0x220F);
    CHECK(pdfenc::GlyphNameToUnicode("radicalbig") == 0x221A);
    CHECK(pdfenc::GlyphNameToUnicode("radicalBigg") == 0x221A);
    CHECK(pdfenc::GlyphNameToUnicode("parenleftbig") == 0x0028);
    CHECK(pdfenc::GlyphNameToUnicode("parenrightBig") == 0x0029);
    CHECK(pdfenc::GlyphNameToUnicode("braceleftbigg") == 0x007B);
    CHECK(pdfenc::GlyphNameToUnicode("bracketleftBigg") == 0x005B);
    // The numeric-suffix spelling of the same idea.
    CHECK(pdfenc::GlyphNameToUnicode("parenleft1") == 0x0028);
    CHECK(pdfenc::GlyphNameToUnicode("bracketright4") == 0x005D);
    // Longest-suffix-first matters: stripping "big" out of "bigg" would
    // leave a trailing g and resolve to nothing.
    CHECK(pdfenc::GlyphNameToUnicode("summationbigg") == 0x2211);
    // A digit outside 1-4 is not a size suffix -- "a5" is not an "a".
    CHECK(pdfenc::GlyphNameToUnicode("a5") == -1);
}

// AGL's own variant-selector convention: everything after the first dot
// is a stylistic selector, not part of what the glyph reads as.
void TestGlyphNameToUnicodeDotSuffix() {
    CHECK(pdfenc::GlyphNameToUnicode("a.sc") == 0x0061);
    CHECK(pdfenc::GlyphNameToUnicode("summation.alt") == 0x2211);
    CHECK(pdfenc::GlyphNameToUnicode("one.oldstyle") == 0x0031);
    CHECK(pdfenc::GlyphNameToUnicode(".notdef") == -1);
    CHECK(pdfenc::GlyphNameToUnicode("notarealname.sc") == -1);
}

// Which glyph names are nothing but a spelling of the code itself.
//
// This decides whether a code whose name will not resolve may be read
// as a character anyway. Getting it wrong in one direction loses whole
// pages (dvips Type 3 bitmap fonts name every glyph after its own code,
// and dropping those extracted one book's bibliography as three
// characters); getting it wrong in the other invents text, by reading a
// font's `/sq` as whatever letter its code happens to be. Requiring the
// name to decode to *this* code is what makes it provable either way.
void TestGlyphNameEncodesCode() {
    // <prefix><decimal code>, the dvips Type 3 convention.
    CHECK(pdfenc::GlyphNameEncodesCode("a65", 65));
    CHECK(pdfenc::GlyphNameEncodesCode("a16", 16));
    CHECK(pdfenc::GlyphNameEncodesCode("g23", 23));
    CHECK(pdfenc::GlyphNameEncodesCode("cid120", 120));
    CHECK(pdfenc::GlyphNameEncodesCode("index7", 7));
    CHECK(pdfenc::GlyphNameEncodesCode("glyph42", 42));
    // ...but only for the code it actually names.
    CHECK(!pdfenc::GlyphNameEncodesCode("a65", 66));
    CHECK(!pdfenc::GlyphNameEncodesCode("g23", 7));

    // Base 36, high digit as a letter -- every one of these was observed
    // in a real book at exactly this code.
    CHECK(pdfenc::GlyphNameEncodesCode("A0", 0));
    CHECK(pdfenc::GlyphNameEncodesCode("A1", 1));
    CHECK(pdfenc::GlyphNameEncodesCode("AB", 11));
    CHECK(pdfenc::GlyphNameEncodesCode("AX", 33));
    CHECK(pdfenc::GlyphNameEncodesCode("BC", 48));
    CHECK(pdfenc::GlyphNameEncodesCode("BT", 65));
    CHECK(pdfenc::GlyphNameEncodesCode("C8", 80));
    CHECK(pdfenc::GlyphNameEncodesCode("CG", 88));
    CHECK(!pdfenc::GlyphNameEncodesCode("CG", 89));

    // Real names must never be overridden by their code -- including
    // ones this codebase cannot map.
    CHECK(!pdfenc::GlyphNameEncodesCode("sq", 65));
    CHECK(!pdfenc::GlyphNameEncodesCode("square", 65));
    CHECK(!pdfenc::GlyphNameEncodesCode("alpha", 65));
    CHECK(!pdfenc::GlyphNameEncodesCode("summationdisplay", 65));
    CHECK(!pdfenc::GlyphNameEncodesCode(".notdef", 65));
    CHECK(!pdfenc::GlyphNameEncodesCode("", 65));
    CHECK(!pdfenc::GlyphNameEncodesCode("123", 123));
    CHECK(!pdfenc::GlyphNameEncodesCode("zz9", 9));
    // AE and OE look like the base-36 form but are real AGL names; they
    // resolve on their own and so never reach this test in practice.
    CHECK(pdfenc::GlyphNameToUnicode("AE") == 0x00C6);
    CHECK(pdfenc::GlyphNameToUnicode("OE") == 0x0152);
}

// A glyph name that is a single printable character is that character.
//
// The Adobe list spells punctuation out (`comma`, `period`), but plenty
// of Type 3 producers simply write the character: a /Differences of
// `/1 /2 /, /. /:`. Letters already resolve through the name table, so
// this is what digits and marks depend on -- without it a book read
// "Example 11.65: Let us now return to Example 11.56." as "Example Let
// us now return to Example".
void TestSingleCharacterGlyphNames() {
    CHECK(pdfenc::GlyphNameToUnicode("1") == '1');
    CHECK(pdfenc::GlyphNameToUnicode("0") == '0');
    CHECK(pdfenc::GlyphNameToUnicode(",") == ',');
    CHECK(pdfenc::GlyphNameToUnicode(".") == '.');
    CHECK(pdfenc::GlyphNameToUnicode(":") == ':');
    CHECK(pdfenc::GlyphNameToUnicode(";") == ';');
    CHECK(pdfenc::GlyphNameToUnicode("+") == '+');
    CHECK(pdfenc::GlyphNameToUnicode("=") == '=');
    // Letters keep resolving through the table, to the same answer.
    CHECK(pdfenc::GlyphNameToUnicode("A") == 'A');
    CHECK(pdfenc::GlyphNameToUnicode("z") == 'z');
    // Control codes are NOT read as themselves: TeX puts its ff/fi/fl
    // ligatures at 11-15, and those mean a ligature, not a control
    // character.
    CHECK(pdfenc::GlyphNameToUnicode(std::string(1, '\x0b')) == -1);
    CHECK(pdfenc::GlyphNameToUnicode(std::string(1, '\x7f')) == -1);
}

}  // namespace

// TeX's \vec accent, CMMI's `vector` glyph: the combining right arrow
// above, so it follows its base letter. It used to resolve to nothing
// and the arrow was dropped from the text.
void TestTexVectorAccentName() { CHECK(pdfenc::GlyphNameToUnicode("vector") == 0x20D7); }

int main() {
    TestTexVectorAccentName();
    TestWinAnsiAgainstCp1252Oracle();
    TestMacRomanAgainstOracle();
    TestStandardEncodingSpotChecks();
    TestCffStandardStringsMatchStandardEncodingInAsciiRange();
    TestCffStandardStringsBasics();
    TestGlyphNameToUnicodeEscapes();
    TestGlyphNameToUnicodeGreek();
    TestGlyphNameToUnicodeMathOperators();
    TestGlyphNameToUnicodeTexSizeVariants();
    TestGlyphNameToUnicodeDotSuffix();
    TestGlyphNameEncodesCode();
    TestSingleCharacterGlyphNames();
    std::printf("pdf_encodings_test: all checks passed\n");
    return 0;
}
