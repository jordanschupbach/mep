// Julia parser unit checks and dump modes for tools/julia_parse_check.py.
#include "julia_parse.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "base/fs.h"

static int failures;

#define CHECK(cond)                                                                                     \
    do {                                                                                                \
        if (!(cond)) {                                                                                  \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);                    \
            ++failures;                                                                                 \
        }                                                                                               \
    } while (0)

static void dump_tree(const JuliaGreenTree *tree, Str *out) {
    ARRAY(uint32_t) ends = {0};
    for (size_t i = 0; i < tree->len; ++i) {
        while (ends.len && i >= ends.items[ends.len - 1]) --ends.len;
        const JuliaGreenNode *node = &tree->items[i];
        str_appendf(out, "%zu\t%s\t%u\t%" PRIu32 "\t%c\n", ends.len, julia_kind_name(node->kind),
                    (unsigned)node->flags, node->span, node->leaf ? 'L' : 'N');
        array_push(&ends, node->end);
    }
    array_free(&ends);
}

static void dump_diagnostics(const JuliaDiagnostics *diags, Str *out) {
    for (size_t i = 0; i < diags->len; ++i) {
        const JuliaDiagnostic *diag = &diags->items[i];
        str_appendf(out, "%" PRId64 "\t%" PRId64 "\t%s\t", diag->first_byte, diag->last_byte,
                    diag->level == JULIA_DIAG_ERROR ? "error" : "warning");
        StrView text = str_view(&diag->message);
        for (size_t j = 0; j < text.len; ++j) {
            if (text.ptr[j] == '\n') str_append_cstr(out, "\\n");
            else str_push(out, text.ptr[j]);
        }
        str_push(out, '\n');
    }
}

static bool is_error_kind(JuliaKind kind) {
    return (kind >= julia_kind_from_name(SV_LIT("BEGIN_ERRORS")) &&
            kind <= julia_kind_from_name(SV_LIT("END_ERRORS"))) ||
           kind == julia_kind_from_name(SV_LIT("ErrorInvalidOperator")) ||
           kind == julia_kind_from_name(SV_LIT("Error**"));
}

static bool omit(const JuliaGreenNode *node) {
    return (node->flags & 1u) && !is_error_kind(node->kind);
}

static void sexpr(Str *out, const JuliaGreenNode *nodes, StrView text, uint32_t i) {
    const JuliaGreenNode *node = &nodes[i];
    if (node->leaf) {
        str_append(out, sv_sub(text, node->offset, node->span));
        return;
    }
    str_push(out, '(');
    Str head = julia_head_string(node->kind, node->flags, true);
    str_append(out, str_view(&head));
    str_free(&head);
    for (uint32_t c = i + 1; c < node->end; c = nodes[c].end) {
        if (omit(&nodes[c])) continue;
        str_push(out, ' ');
        sexpr(out, nodes, text, c);
    }
    str_push(out, ')');
}

static bool parse_equals(StrView text, StrView expected) {
    JuliaParseResult result;
    julia_parse(text, &result);
    const JuliaGreenNode *nodes = result.tree.items;
    Str actual = {0};
    for (uint32_t c = 1; c < nodes[0].end; c = nodes[c].end) {
        if (omit(&nodes[c])) continue;
        if (actual.len) str_push(&actual, ' ');
        sexpr(&actual, nodes, text, c);
    }
    bool equal = sv_eq(str_view(&actual), expected);
    str_free(&actual);
    julia_parse_result_free(&result);
    return equal;
}

static bool spans_cover(const JuliaGreenTree *tree, size_t text_size) {
    const JuliaGreenNode *nodes = tree->items;
    if (!tree->len || nodes[0].offset != 0 || nodes[0].span != text_size) return false;
    for (uint32_t i = 0; i < tree->len; ++i) {
        const JuliaGreenNode *node = &nodes[i];
        if (node->leaf) {
            if (node->end != i + 1) return false;
            continue;
        }
        uint32_t pos = node->offset;
        for (uint32_t c = i + 1; c < node->end; c = nodes[c].end) {
            if (nodes[c].offset != pos) return false;
            pos += nodes[c].span;
        }
        if (pos != node->offset + node->span) return false;
    }
    return true;
}

static bool head_equals(StrView name, uint16_t flags, StrView expected) {
    Str actual = julia_head_string(julia_kind_from_name(name), flags, true);
    bool equal = sv_eq(str_view(&actual), expected);
    str_free(&actual);
    return equal;
}

static bool in_kind_range(StrView name, StrView lo, StrView hi) {
    JuliaKind kind = julia_kind_from_name(name);
    return kind >= julia_kind_from_name(lo) && kind <= julia_kind_from_name(hi);
}

static bool diagnostic_equals(const JuliaParseResult *result, size_t index, StrView message) {
    return index < result->diagnostics.len && sv_eq(str_view(&result->diagnostics.items[index].message), message);
}

static size_t diagnostic_count(StrView input) {
    JuliaParseResult result;
    julia_parse(input, &result);
    size_t n = result.diagnostics.len;
    julia_parse_result_free(&result);
    return n;
}

static void repeat(Str *out, StrView segment, size_t count) {
    for (size_t i = 0; i < count; ++i) str_append(out, segment);
}

static void check_depth(Str *text, bool require_limited, bool require_diagnostic) {
    JuliaParseResult result;
    julia_parse(str_view(text), &result);
    CHECK(!require_limited || result.depth_limited);
    CHECK(spans_cover(&result.tree, text->len));
    if (require_diagnostic)
        CHECK(diagnostic_equals(&result, 0, SV_LIT("expression nested too deeply")));
    julia_parse_result_free(&result);
    str_clear(text);
}

static void unit_checks(void) {
    CHECK(sv_eq_cstr(SV_LIT("call"), julia_kind_name(julia_kind_from_name(SV_LIT("call")))));
    CHECK(sv_eq_cstr(SV_LIT("+="), julia_kind_name(julia_kind_from_name(SV_LIT("+=")))));
    CHECK(julia_kind_from_name(SV_LIT("BEGIN_OPS")) == julia_kind_from_name(SV_LIT("ErrorInvalidOperator")));
    CHECK(julia_kind_from_name(SV_LIT("no such kind")) == julia_kind_from_name(SV_LIT("None")));
    CHECK(in_kind_range(SV_LIT("+"), SV_LIT("BEGIN_OPS"), SV_LIT("END_OPS")));
    CHECK(!in_kind_range(SV_LIT("Identifier"), SV_LIT("BEGIN_OPS"), SV_LIT("END_OPS")));
    CHECK(in_kind_range(SV_LIT("function"), SV_LIT("BEGIN_KEYWORDS"), SV_LIT("END_KEYWORDS")));
    CHECK(in_kind_range(SV_LIT("mutable"), SV_LIT("BEGIN_CONTEXTUAL_KEYWORDS"), SV_LIT("END_CONTEXTUAL_KEYWORDS")));
    CHECK(in_kind_range(SV_LIT("+="), SV_LIT("BEGIN_ASSIGNMENTS"), SV_LIT("END_ASSIGNMENTS")));
    CHECK(in_kind_range(SV_LIT("<:"), SV_LIT("BEGIN_COMPARISON"), SV_LIT("END_COMPARISON")));
    CHECK(in_kind_range(SV_LIT("^"), SV_LIT("BEGIN_POWER"), SV_LIT("END_POWER")));
    CHECK(head_equals(SV_LIT("call"), 1u << 3, SV_LIT("call-i")));
    CHECK(head_equals(SV_LIT("+"), 1u << 1, SV_LIT(".+")));

    CHECK(parse_equals(SV_LIT("a + b + c"), SV_LIT("(call-i a + b c)")));
    CHECK(parse_equals(SV_LIT("a .+ b"), SV_LIT("(dotcall-i a + b)")));
    CHECK(parse_equals(SV_LIT("x, = xs"), SV_LIT("(= (tuple x) xs)")));
    CHECK(parse_equals(SV_LIT("a ? b : c"), SV_LIT("(? a b c)")));
    CHECK(parse_equals(SV_LIT("x -> y"), SV_LIT("(-> x y)")));
    CHECK(parse_equals(SV_LIT("f(a; b=2)"), SV_LIT("(call f a (parameters (= b 2)))")));
    CHECK(parse_equals(SV_LIT("[x y ; z w]"), SV_LIT("(vcat (row x y) (row z w))")));
    CHECK(parse_equals(SV_LIT("[x ; y ;; z ]"), SV_LIT("(ncat-2 (nrow-1 x y) z)")));
    CHECK(parse_equals(SV_LIT("x\"str\""), SV_LIT("(macrocall x (string-r str))")));
    CHECK(parse_equals(SV_LIT("2x"), SV_LIT("(juxtapose 2 x)")));
    CHECK(parse_equals(SV_LIT("-2^x"), SV_LIT("(call-pre - (call-i 2 ^ x))")));
    CHECK(parse_equals(SV_LIT("function f() end"), SV_LIT("(function (call f) (block))")));
    CHECK(parse_equals(SV_LIT("mutable struct A end"), SV_LIT("(struct-mut A (block))")));
    CHECK(parse_equals(SV_LIT("import A: x, y"), SV_LIT("(import (: (importpath A) (importpath x) (importpath y)))")));
    CHECK(parse_equals(SV_LIT("for x in xs end"), SV_LIT("(for (= x xs) (block))")));

    const char *samples[] = {"", "x", "  # c\n\nf(x) = 2x  #= c =# \n", "\"\"\"\n  a\n  $b\n  \"\"\"",
                             "(((", "end end", "\xff\xfe", "'", "x = 1 +", "[1 2; 3 4"};
    JuliaParseResult result;
    for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); ++i) {
        StrView text = sv_from_cstr(samples[i]);
        julia_parse(text, &result);
        CHECK(spans_cover(&result.tree, text.len));
        julia_parse_result_free(&result);
    }

    julia_parse(SV_LIT("x = (1, 2]"), &result);
    CHECK(result.diagnostics.len == 2);
    if (result.diagnostics.len)
        CHECK(result.diagnostics.items[0].first_byte == 10 && result.diagnostics.items[0].last_byte == 9);
    CHECK(diagnostic_equals(&result, 0, SV_LIT("Expected `)` or `,`")));
    CHECK(diagnostic_equals(&result, 1, SV_LIT("extra tokens after end of expression")));
    julia_parse_result_free(&result);

    julia_parse(SV_LIT("x = \"\xff\x80\" + 1e500"), &result);
    CHECK(result.diagnostics.len == 2);
    CHECK(diagnostic_equals(&result, 0, SV_LIT("invalid UTF-8 sequence \"\\xff\\x80\"")));
    CHECK(diagnostic_equals(&result, 1, SV_LIT("overflow in floating point literal")));
    julia_parse_result_free(&result);

    julia_parse(SV_LIT("function `a` end"), &result);
    CHECK(result.diagnostics.len == 1);
    CHECK(diagnostic_equals(&result, 0, SV_LIT("Invalid signature in function definition")));
    julia_parse_result_free(&result);
    CHECK(diagnostic_count(SV_LIT("function x`a` end")) == 0);
    CHECK(diagnostic_count(SV_LIT("function @m(x) end")) == 0);
    CHECK(diagnostic_count(SV_LIT("function (`a`) end")) == 0);
    CHECK(diagnostic_count(SV_LIT("function (@m(x)) end")) == 1);

    JuliaSourceIndex index;
    julia_source_init(&index, SV_LIT("ab\ncαd\n"));
    JuliaLineCol location = julia_source_location(&index, 7);
    CHECK(location.line == 2 && location.column == 3);
    julia_source_free(&index);

    Str deep = {0};
    repeat(&deep, SV_LIT("("), 20000);
    str_push(&deep, 'x');
    repeat(&deep, SV_LIT(")"), 20000);
    check_depth(&deep, true, true);

    repeat(&deep, SV_LIT("-"), 50000);
    str_push(&deep, 'x');
    check_depth(&deep, true, false);

    str_append_cstr(&deep, "if a\n");
    repeat(&deep, SV_LIT("elseif\n"), 30000);
    str_append_cstr(&deep, "end");
    check_depth(&deep, false, false);

    repeat(&deep, SV_LIT("a = "), 30000);
    str_push(&deep, '1');
    check_depth(&deep, false, false);

    repeat(&deep, SV_LIT("["), 200);
    repeat(&deep, SV_LIT("]"), 200);
    julia_parse(str_view(&deep), &result);
    CHECK(!result.depth_limited && !result.diagnostics.len);
    julia_parse_result_free(&result);
    str_free(&deep);
}

int main(int argc, char **argv) {
    if (argc >= 2 && (!strcmp(argv[1], "--tree") || !strcmp(argv[1], "--diag"))) {
        bool tree = !strcmp(argv[1], "--tree");
        Str out = {0}, text = {0};
        for (int i = 2; i < argc; ++i) {
            str_appendf(&out, "### %d\n", i - 2);
            if (!fs_read_file(argv[i], &text)) {
                str_append_cstr(&out, "CRASH unreadable\n");
                continue;
            }
            JuliaParseResult result;
            julia_parse(str_view(&text), &result);
            if (tree) dump_tree(&result.tree, &out);
            else dump_diagnostics(&result.diagnostics, &out);
            julia_parse_result_free(&result);
            if (out.len > (1u << 20)) {
                fwrite(str_cstr(&out), 1, out.len, stdout);
                str_clear(&out);
            }
        }
        fwrite(str_cstr(&out), 1, out.len, stdout);
        str_free(&text);
        str_free(&out);
        return 0;
    }
    unit_checks();
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    puts("julia_parse_test: all checks passed");
    return 0;
}
