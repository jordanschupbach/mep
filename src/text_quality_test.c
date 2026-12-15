// text_quality.h: telling a page whose glyphs map to arbitrary letters
// from a page of real text.
//
// The threshold here decides whether asking a model about a page quotes
// its words or sends the page as a picture, so both directions of
// mistake matter: calling real text garbage sends an image nobody asked
// for and loses the exact wording, and calling garbage real text sends
// a prompt quoting "D D C D DD D".
//
// The real-world numbers these assertions encode, measured with
// `mep-pdf-probe quality`: The Art of Computer Programming vol. 4A (all
// Type 3 bitmap fonts, no /ToUnicode) scores 3-5 distinct characters per
// page and 457 of its 901 pages trip the test; across about 2,500 pages
// of real books and every generated fixture, nothing is flagged and no
// page scores below 33.

#include "text_quality.h"

#include <stdio.h>
#include <stdlib.h>

static int g_checks = 0;

// stderr, not stdout: stdout is fully buffered when the test runner
// pipes it and abort() does not flush, so a printf'd failure would print
// nothing at all. Same reasoning as the other tests here.
static void check(bool condition, const char *expression, int line) {
    ++g_checks;
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

static Str repeat(const char *unit, int times) {
    Str out = STR_INIT;
    for (int i = 0; i < times; ++i) str_append_cstr(&out, unit);
    return out;
}

static TextQuality measure_str(const Str *s) { return text_quality_measure(str_view(s)); }
static bool degenerate(TextQuality q) { return text_quality_degenerate(&q); }

// The shape of a real TAOCP page: a few letters and spaces, nothing else.
static void test_mismapped_glyphs_are_degenerate(void) {
    Str garbage = repeat("D D C D DD D D B D D D\n", 20);
    const TextQuality q = measure_str(&garbage);
    CHECK(q.chars >= TEXT_QUALITY_MIN_CHARS);
    CHECK(q.distinct <= 5);  // B, C, D and nothing else
    CHECK(q.digits == 0);
    CHECK(degenerate(q));
    str_free(&garbage);
}

// Ordinary prose must never be flagged, however long or short.
static void test_prose_is_not_degenerate(void) {
    Str prose = repeat(
        "The quick brown fox jumps over the lazy dog, and the examiner "
        "notes that this sentence uses a wide spread of letters. ",
        6);
    const TextQuality q = measure_str(&prose);
    CHECK(q.chars >= TEXT_QUALITY_MIN_CHARS);
    CHECK(q.distinct > 20);
    CHECK(!degenerate(q));
    str_free(&prose);
}

// A page of numbers -- a results table, a log -- uses few distinct
// characters by nature, and its text is perfectly good. This is what
// the digit guard is for.
static void test_numeric_table_is_not_degenerate(void) {
    Str table = repeat("12.5 -3.7 408.1 0.02 99.9 7.0 -1.3 256.4\n", 12);
    const TextQuality q = measure_str(&table);
    CHECK(q.chars >= TEXT_QUALITY_MIN_CHARS);
    CHECK(q.distinct <= TEXT_QUALITY_MAX_DISTINCT + 2);  // digits, '.', '-'
    CHECK(q.digits * 4 >= q.chars);                       // mostly digits
    CHECK(!degenerate(q));
    str_free(&table);
}

// Short text is never judged: a two-word selection, or a heading, can
// legitimately use very few distinct characters.
static void test_short_text_is_never_degenerate(void) {
    CHECK(!degenerate(text_quality_measure(SV_LIT("SEE ALSO"))));
    CHECK(!degenerate(text_quality_measure(SV_LIT("AAAA"))));
    CHECK(!degenerate(text_quality_measure(SV_LIT(""))));
    CHECK(text_quality_measure(SV_LIT("")).chars == 0);
    // ...right up to the length floor, so the boundary is where it says.
    Str just_under = repeat("D", (int)TEXT_QUALITY_MIN_CHARS - 1);
    CHECK(!degenerate(measure_str(&just_under)));
    Str just_over = repeat("D", (int)TEXT_QUALITY_MIN_CHARS);
    CHECK(degenerate(measure_str(&just_over)));
    str_free(&just_under);
    str_free(&just_over);
}

// A non-Latin script must never be mistaken for garbage, however small
// its repeated vocabulary. Any non-ASCII byte exempts the text, which is
// what makes this hold: five Greek letters repeated score only six
// distinct BYTES, so counting those alone called this garbage until the
// exemption was added.
static void test_non_latin_script_is_not_degenerate(void) {
    // Greek and CJK, repeated past the length floor and using a
    // deliberately narrow vocabulary -- the hard case, since diversity
    // alone would not save them.
    Str greek = repeat("αβγδε ", 40);
    const TextQuality gq = measure_str(&greek);
    CHECK(gq.chars >= TEXT_QUALITY_MIN_CHARS);
    CHECK(!degenerate(gq));
    CHECK(gq.nonascii > 0);
    Str cjk = repeat("漢字のテキスト ", 30);
    const TextQuality cq = measure_str(&cjk);
    CHECK(cq.chars >= TEXT_QUALITY_MIN_CHARS);
    CHECK(!degenerate(cq));
    // Even a single typographic character in otherwise-ASCII garbage is
    // enough, which is the conservative direction: better to quote text
    // that might be poor than to replace good text with a picture.
    Str mixed_text = repeat("D D C D DD D\n", 20);
    str_append_cstr(&mixed_text, "\xe2\x80\x94");
    const TextQuality mixed = measure_str(&mixed_text);
    CHECK(mixed.nonascii > 0);
    CHECK(!degenerate(mixed));
    str_free(&greek);
    str_free(&cjk);
    str_free(&mixed_text);
}

// Whitespace is not content: it must not count toward the length that
// makes a page judgeable, or a mostly-blank page would qualify.
static void test_whitespace_is_not_counted(void) {
    Str text = repeat(" \t\n", 500);
    str_append_cstr(&text, "hello");
    const TextQuality q = measure_str(&text);
    CHECK(q.chars == 5);
    CHECK(!degenerate(q));
    str_free(&text);
}

// The margin the threshold relies on: real pages measured at 33 distinct
// characters and up (over ~2,500 pages), garbage at 5 and below.
// Asserted so that moving the constant toward either observation is a
// deliberate act rather than a tweak.
static void test_threshold_sits_in_the_measured_gap(void) {
    CHECK(TEXT_QUALITY_MAX_DISTINCT > 5);
    CHECK(TEXT_QUALITY_MAX_DISTINCT < 33);
}

int main(void) {
    test_mismapped_glyphs_are_degenerate();
    test_prose_is_not_degenerate();
    test_numeric_table_is_not_degenerate();
    test_short_text_is_never_degenerate();
    test_non_latin_script_is_not_degenerate();
    test_whitespace_is_not_counted();
    test_threshold_sits_in_the_measured_gap();
    printf("text_quality_test: all %d checks passed\n", g_checks);
    return 0;
}
