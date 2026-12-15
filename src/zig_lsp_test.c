#include <stdio.h>
#include <stdlib.h>

#include "zig_check.h"
#include "zig_parse_expr.h"
#include "zig_lsp_entry.h"
#include "zig_lsp_text.h"

static int checks;

static void check(bool ok, const char *expression, int line) {
    checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}

#define CHECK(c) check((c), #c, __LINE__)

static void test_completion(void) {
    const StrView lines[] = {SV_LIT("alpha beta"), SV_LIT("al")};
    ZigLspSource *source = zig_lsp_source_create(lines, 2);
    ZigLspWords result = zig_lsp_complete_words(source, 1, 2);
    CHECK(result.words.len == 1 && sv_eq(result.words.items[0], SV_LIT("alpha")));
    CHECK(result.replace_start == 0 && result.replace_end == 2);
    array_free(&result.words);
    zig_lsp_source_free(source);
}

static void test_prefixes(void) {
    StrView text = SV_LIT("replace with a realistic Zig file\n");
    for (size_t n = 0; n <= text.len; n++) {
        ZigLspLines lines = zig_lsp_split_lines(sv_sub(text, 0, n));
        ZigLspSource *source = zig_lsp_source_create(lines.items, lines.len);
        size_t last = lines.len - 1;
        int column = (int)lines.items[last].len;
        ZigLspWords words = zig_lsp_complete_words(source, (int)last, column);
        CHECK(words.replace_start >= 0 && words.replace_start <= words.replace_end);
        CHECK(words.replace_end == column);
        array_free(&words.words);
        zig_lsp_source_free(source);
        array_free(&lines);
    }
}

static void test_formatting(void) {
    const StrView lines[] = {SV_LIT("const value=1;")};
    ZigLspFormatEdit edit = zig_lsp_format_lines(lines, 1, 100);
    CHECK(edit.ok && edit.changed);
    CHECK(edit.end_line == 0 && edit.end_column == (int)lines[0].len);
    CHECK(sv_eq(str_view(&edit.text), SV_LIT("const value = 1;\n")));
    zig_lsp_format_edit_free(&edit);
}

static void test_checker(void) {
    const StrView text = SV_LIT(
        "fn example(arg: i32) i32 {\n"
        "    const unused = 1;\n"
        "    return arg;\n"
        "}\n");
    ZigParseTokens tokens = zig_parse_collect_tokens(text);
    ZigParseState parser = zig_parse_state(text, tokens.items, tokens.len);
    zig_parse_root(&parser, false);
    CHECK(parser.errors.len == 0);
    ZigCheckResult result = zig_check_run(zig_parse_ast_view(&parser), text, false);
    CHECK(result.diagnostics.len == 1);
    const ZigCheckDiagnostic *diagnostic = &result.diagnostics.items[0];
    CHECK(sv_eq_cstr(str_view(&diagnostic->message), "unused local constant"));
    CHECK(sv_eq(sv_sub(text, diagnostic->byte_offset, diagnostic->end_offset - diagnostic->byte_offset),
                SV_LIT("unused")));
    CHECK(result.references.len == 1);
    const ZigCheckReference *reference = &result.references.items[0];
    CHECK(reference->binding >= 0 && (size_t)reference->binding < result.bindings.len);
    CHECK(reference->token != result.bindings.items[reference->binding].name_token);
    zig_check_result_free(&result);
    zig_parse_state_free(&parser);
    array_free(&tokens);
}

int main(void) {
    test_completion();
    test_prefixes();
    test_formatting();
    test_checker();
    printf("zig_lsp_test: %d checks passed\n", checks);
    return 0;
}
