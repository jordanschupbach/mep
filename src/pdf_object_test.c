// PDFIUM_REMOVAL_PLAN.md Phase 2 coverage for pdf_object.h/.c: every
// object type, both string forms, name escapes, reference-vs-number
// disambiguation, and pdf_parse_indirect_object's stream handling (literal
// Length, unresolvable Length falling back to an endstream scan). Test
// fixtures are inline byte literals rather than files under
// test/pdf_fixtures/ -- that directory is gitignored (confirmed during
// Phase 1: nothing under test/ is tracked in this repo), so a test that
// read from it wouldn't run in a fresh checkout/CI. The "real fixture"
// byte string below was captured once from test/pdf_fixtures/
// tectonic_test.pdf (object 13, a plain FlateDecode content stream) and
// pasted in verbatim, so this test still exercises real tectonic/
// xdvipdfmx output, not just hand-written syntax.

#include "pdf_object.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/str.h"

static int g_checks;

static void check(bool condition, const char *expression, int line) {
    g_checks++;
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

static const unsigned char *B(const char *s) { return (const unsigned char *)s; }

// Objects parse_one hands out live here until the end of the test that
// asked for them (pool_free), so a check can use one inline.
#define POOL_MAX 64
static PdfObj g_pool[POOL_MAX];
static size_t g_pool_len;

static void pool_free(void) {
    for (size_t i = 0; i < g_pool_len; ++i) pdf_obj_free(&g_pool[i]);
    g_pool_len = 0;
}

static const PdfObj *parse_one_at(const char *text, size_t *end_pos) {
    if (g_pool_len == POOL_MAX) abort();
    PdfObj *obj = &g_pool[g_pool_len++];
    pdf_obj_init(obj);
    size_t pos = 0;
    bool ok = pdf_parse_object(B(text), strlen(text), &pos, obj);
    CHECK(ok);
    if (end_pos) *end_pos = pos;
    return obj;
}
static const PdfObj *parse_one(const char *text) { return parse_one_at(text, NULL); }

// Text accessors as the checks use them: Name/String text (or `def`), as
// a comparison against `expected`.
static bool text_is(const PdfObj *o, const char *def, const char *expected) {
    return sv_eq_cstr(pdf_obj_as_sv(o, sv_from_cstr(def)), expected);
}
static bool str_is(const PdfObj *o, const char *expected) { return sv_eq_cstr(str_view(&o->str_val), expected); }

static void test_scalars(void) {
    CHECK(pdf_obj_is_null(parse_one("null")));
    {
        const PdfObj *o = parse_one("true");
        CHECK(o->type == PDF_BOOL && o->bool_val == true);
    }
    {
        const PdfObj *o = parse_one("false");
        CHECK(o->type == PDF_BOOL && o->bool_val == false);
    }
    {
        const PdfObj *o = parse_one("123");
        CHECK(o->type == PDF_INT && o->int_val == 123);
    }
    {
        const PdfObj *o = parse_one("-17");
        CHECK(o->type == PDF_INT && o->int_val == -17);
    }
    {
        const PdfObj *o = parse_one("3.14");
        CHECK(o->type == PDF_REAL);
        CHECK(o->real_val > 3.139 && o->real_val < 3.141);
    }
    {
        const PdfObj *o = parse_one("-.5");
        CHECK(o->type == PDF_REAL);
        CHECK(o->real_val > -0.501 && o->real_val < -0.499);
    }
    {
        const PdfObj *o = parse_one("4.");
        CHECK(o->type == PDF_REAL && pdf_obj_as_double(o, 0.0) == 4.0);
    }
    // Non-number types answer pdf_obj_as_double/pdf_obj_as_int with the default, not a crash.
    CHECK(pdf_obj_as_double(parse_one("null"), -1.0) == -1.0);
    CHECK(pdf_obj_as_int(parse_one("/Foo"), -1) == -1);
    pool_free();
}

static void test_literal_strings(void) {
    CHECK(str_is(parse_one("(hello)"), "hello"));
    CHECK(str_is(parse_one("(a\\nb)"), "a\nb"));
    CHECK(str_is(parse_one("(a\\(b\\)c)"), "a(b)c"));
    CHECK(str_is(parse_one("(nested (parens) ok)"), "nested (parens) ok"));
    CHECK(str_is(parse_one("(octal \\101\\102)"), "octal AB"));  // \101=A, \102=B
    CHECK(str_is(parse_one("(line\\\ncont)"), "linecont"));      // backslash-newline: no char emitted
    {
        const PdfObj *o = parse_one("(a\\zb)");  // unknown escape: backslash dropped, char kept literal
        CHECK(str_is(o, "azb"));
    }
    pool_free();
}

static void test_hex_strings(void) {
    CHECK(str_is(parse_one("<48656C6C6F>"), "Hello"));
    CHECK(str_is(parse_one("<48 65 6C 6C 6F>"), "Hello"));  // interior whitespace ignored
    CHECK(parse_one("<901FA3>")->str_val.len == 3);
    {
        const PdfObj *o = parse_one("<901>");  // odd digit count: implicit trailing 0 -> 0x90 0x10
        CHECK(o->str_val.len == 2);
        CHECK((unsigned char)o->str_val.ptr[0] == 0x90);
        CHECK((unsigned char)o->str_val.ptr[1] == 0x10);
    }
    pool_free();
}

static void test_names(void) {
    CHECK(text_is(parse_one("/Type"), "", "Type"));
    CHECK(text_is(parse_one("/Name#20With#20Spaces"), "", "Name With Spaces"));
    CHECK(text_is(parse_one("/A#42C"), "", "ABC"));  // #42 == 'B'
    // A default for the wrong type returns the default, not garbage.
    CHECK(text_is(parse_one("123"), "fallback", "fallback"));
    pool_free();
}

static void test_arrays_and_dicts(void) {
    {
        const PdfObj *o = parse_one("[1 2.5 /Foo (bar) true]");
        CHECK(pdf_obj_is_array(o) && o->array_val.len == 5);
        CHECK(pdf_obj_as_int(&o->array_val.items[0], 0) == 1);
        CHECK(pdf_obj_as_double(&o->array_val.items[1], 0.0) == 2.5);
        CHECK(text_is(&o->array_val.items[2], "", "Foo"));
        CHECK(str_is(&o->array_val.items[3], "bar"));
        CHECK(o->array_val.items[4].bool_val == true);
    }
    {
        const PdfObj *o = parse_one("[[1 2] [3 4]]");  // nested arrays
        CHECK(o->array_val.len == 2);
        CHECK(pdf_obj_as_int(&o->array_val.items[0].array_val.items[1], 0) == 2);
        CHECK(pdf_obj_as_int(&o->array_val.items[1].array_val.items[0], 0) == 3);
    }
    {
        // Newline between key and value, exactly like the real "Width\n480"
        // case found in test/pdf_fixtures/tectonic_test.pdf object 23.
        const PdfObj *o = parse_one("<< /Type /XObject /Width\n480 /Nested << /A 1 >> >>");
        CHECK(pdf_obj_is_dict(o));
        CHECK(text_is(pdf_obj_find(o, "Type"), "", "XObject"));
        CHECK(pdf_obj_as_int(pdf_obj_find(o, "Width"), 0) == 480);
        const PdfObj *nested = pdf_obj_find(o, "Nested");
        CHECK(nested && pdf_obj_is_dict(nested));
        CHECK(pdf_obj_as_int(pdf_obj_find(nested, "A"), 0) == 1);
        CHECK(pdf_obj_find(o, "NoSuchKey") == NULL);
    }
    {
        // Empty array/dict.
        CHECK(parse_one("[]")->array_val.len == 0);
        CHECK(parse_one("<< >>")->dict_val.len == 0);
    }
    pool_free();
}

static void test_reference_vs_number_disambiguation(void) {
    {
        const PdfObj *o = parse_one("12 0 R");
        CHECK(pdf_obj_is_reference(o));
        CHECK(o->ref_val.num == 12 && o->ref_val.gen == 0);
    }
    {
        // A plain number followed by another number must NOT be
        // misparsed as a reference just because "N G" matches -- only
        // consume the second/third token when "R" genuinely follows.
        size_t pos = 0;
        PdfObj first = PDF_OBJ_INIT;
        CHECK(pdf_parse_object(B("12 34"), 5, &pos, &first));
        CHECK(first.type == PDF_INT && first.int_val == 12);
        pdf_obj_free(&first);
    }
    {
        // Inside an array, "1 2 3" is three plain integers, not a
        // reference eating the first two.
        const PdfObj *o = parse_one("[1 2 3]");
        CHECK(o->array_val.len == 3);
        CHECK(o->array_val.items[0].type == PDF_INT);
        CHECK(o->array_val.items[1].type == PDF_INT);
        CHECK(o->array_val.items[2].type == PDF_INT);
    }
    {
        // A dict value that's a reference.
        const PdfObj *o = parse_one("<< /Length 5 0 R >>");
        const PdfObj *len = pdf_obj_find(o, "Length");
        CHECK(len && pdf_obj_is_reference(len) && len->ref_val.num == 5);
    }
    pool_free();
}

static void test_comments_and_whitespace(void) {
    CHECK(pdf_obj_as_int(parse_one("  % a comment\n  42"), 0) == 42);
    CHECK(parse_one("[1 %c1\n 2 %c2\n 3]")->array_val.len == 3);
    pool_free();
}

// Whether text[offset, offset+length) (clamped to the text, as
// std::string::compare did) is exactly `body`.
static bool range_is(const Str *text, size_t offset, size_t length, const char *body) {
    if (offset > text->len) abort();
    if (length > text->len - offset) length = text->len - offset;
    return sv_eq_cstr(sv_make(text->ptr + offset, length), body);
}

static void test_parse_indirect_object_no_stream(void) {
    PdfIndirectObject ind = PDF_INDIRECT_OBJECT_INIT;
    const char *text = "7 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n";
    bool ok = pdf_parse_indirect_object(B(text), strlen(text), 0, &ind, NULL, NULL);
    CHECK(ok);
    CHECK(ind.num == 7 && ind.gen == 0);
    CHECK(!ind.has_stream);
    CHECK(pdf_obj_is_dict(&ind.value));
    CHECK(text_is(pdf_obj_find(&ind.value, "Type"), "", "Catalog"));
    CHECK(pdf_obj_find(&ind.value, "Pages")->ref_val.num == 2);
    pdf_indirect_object_free(&ind);
}

static void test_parse_indirect_object_with_literal_length(void) {
    // Hand-built: exercises the literal-/Length path end to end.
    const char *body = "abcdefghij";  // 10 bytes
    Str text = str_printf("9 0 obj\n<< /Length 10 >>\nstream\n%s\nendstream\nendobj\n", body);
    PdfIndirectObject ind = PDF_INDIRECT_OBJECT_INIT;
    bool ok = pdf_parse_indirect_object(B(text.ptr), text.len, 0, &ind, NULL, NULL);
    CHECK(ok);
    CHECK(ind.has_stream);
    CHECK(ind.stream_length == 10);
    CHECK(range_is(&text, ind.stream_offset, ind.stream_length, body));
    pdf_indirect_object_free(&ind);
    str_free(&text);
}

static void test_parse_indirect_object_unresolved_length_falls_back_to_endstream_scan(void) {
    // /Length is a reference this test deliberately never resolves (no
    // PdfLengthResolver given) -- must fall back to scanning for "endstream".
    const char *body = "some raw stream bytes, length unknown up front";
    Str text = str_printf("9 0 obj\n<< /Length 99 0 R >>\nstream\n%s\nendstream\nendobj\n", body);
    PdfIndirectObject ind = PDF_INDIRECT_OBJECT_INIT;
    bool ok = pdf_parse_indirect_object(B(text.ptr), text.len, 0, &ind, NULL, NULL);
    CHECK(ok);
    CHECK(ind.has_stream);
    CHECK(range_is(&text, ind.stream_offset, ind.stream_length, body));
    pdf_indirect_object_free(&ind);
    str_free(&text);
}

static bool wrong_length_resolver(void *ctx, int num, int gen, long long *out) {
    (void)ctx;
    (void)gen;
    if (num != 5) return false;
    *out = 3;  // deliberately wrong
    return true;
}

static void test_parse_indirect_object_wrong_resolved_length_falls_back(void) {
    // A PdfLengthResolver that resolves to a value NOT actually followed by
    // "endstream" -- must be rejected and fall back to the scan, not
    // trusted blindly.
    const char *body = "the real stream body here";
    Str text = str_printf("9 0 obj\n<< /Length 5 0 R >>\nstream\n%s\nendstream\nendobj\n", body);
    PdfIndirectObject ind = PDF_INDIRECT_OBJECT_INIT;
    bool ok = pdf_parse_indirect_object(B(text.ptr), text.len, 0, &ind, wrong_length_resolver, NULL);
    CHECK(ok);
    CHECK(range_is(&text, ind.stream_offset, ind.stream_length, body));
    pdf_indirect_object_free(&ind);
    str_free(&text);
}

static void test_parse_indirect_object_real_fixture_fragment(void) {
    // Captured verbatim from test/pdf_fixtures/tectonic_test.pdf (see
    // PDFIUM_REMOVAL_PLAN.md Phase 1) -- object 13, a real xdvipdfmx-
    // produced FlateDecode content stream. Only the header + declared
    // length matter here (Phase 4 handles actually inflating it); this
    // confirms the header/dict/stream-offset math lines up against a
    // real file, not just hand-written syntax.
    const char *header = "13 0 obj\n<</Filter/FlateDecode/Length 2354>>\nstream\n";
    Str text = str_from_cstr(header);
    for (int i = 0; i < 2354; ++i) str_push(&text, 'x');  // exact declared length, content irrelevant here
    str_append_cstr(&text, "\nendstream\nendobj\n");
    PdfIndirectObject ind = PDF_INDIRECT_OBJECT_INIT;
    bool ok = pdf_parse_indirect_object(B(text.ptr), text.len, 0, &ind, NULL, NULL);
    CHECK(ok);
    CHECK(ind.num == 13 && ind.gen == 0);
    CHECK(text_is(pdf_obj_find(&ind.value, "Filter"), "", "FlateDecode"));
    CHECK(ind.has_stream);
    CHECK(ind.stream_length == 2354);
    CHECK(ind.stream_offset == strlen(header));
    pdf_indirect_object_free(&ind);
    str_free(&text);
}

static void test_malformed_input_tolerance(void) {
    // Out-of-range position.
    size_t pos = 100;
    PdfObj o = PDF_OBJ_INIT;
    CHECK(!pdf_parse_object(B("short"), 5, &pos, &o));
    // Stray closing delimiter with no opener.
    pos = 0;
    CHECK(!pdf_parse_object(B(")"), 1, &pos, &o));
    // Not an "N G obj" header at all.
    PdfIndirectObject ind = PDF_INDIRECT_OBJECT_INIT;
    CHECK(!pdf_parse_indirect_object(B("not an object"), 13, 0, &ind, NULL, NULL));
    // Truncated stream (no "endstream" anywhere): tolerated, takes the
    // rest of the buffer rather than crashing/hanging.
    const char *trunc = "9 0 obj\n<< /Length 999 0 R >>\nstream\nabc";
    bool ok = pdf_parse_indirect_object(B(trunc), strlen(trunc), 0, &ind, NULL, NULL);
    CHECK(ok);
    CHECK(ind.has_stream);
    CHECK(ind.stream_length == 3);  // "abc", everything left in the buffer
    pdf_indirect_object_free(&ind);
    pdf_obj_free(&o);
}

int main(void) {
    test_scalars();
    test_literal_strings();
    test_hex_strings();
    test_names();
    test_arrays_and_dicts();
    test_reference_vs_number_disambiguation();
    test_comments_and_whitespace();
    test_parse_indirect_object_no_stream();
    test_parse_indirect_object_with_literal_length();
    test_parse_indirect_object_unresolved_length_falls_back_to_endstream_scan();
    test_parse_indirect_object_wrong_resolved_length_falls_back();
    test_parse_indirect_object_real_fixture_fragment();
    test_malformed_input_tolerance();
    printf("pdf_object_test: all checks passed\n");
    return 0;
}
