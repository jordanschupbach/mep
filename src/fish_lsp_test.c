// Windowless regression tests for the Fish language server analysis.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fish_lsp_completion.h"
#include "fish_lsp_document.h"
#include "fish_lsp_format.h"
#include "fish_lsp_help.h"
#include "fish_lsp_navigation.h"
#include "fish_lsp_outline.h"

static int checks;

static void check(bool ok, const char *expr, int line) {
    checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

typedef ARRAY(StrView) TestLines;

static TestLines lines_of(StrView source) {
    TestLines lines = ARRAY_INIT;
    size_t start = 0;
    for (size_t i = 0; i < source.len; i++) {
        if (source.ptr[i] != '\n') continue;
        array_push(&lines, sv_sub(source, start, i - start));
        start = i + 1;
    }
    array_push(&lines, sv_tail(source, start));
    return lines;
}

static FishLspDocument *analyze(const char *text) {
    TestLines lines = lines_of(sv_from_cstr(text));
    FishLspDocument *doc = fish_lsp_analyze(lines.items, lines.len);
    array_free(&lines);
    return doc;
}

static void check_syntax(const char *text, const char *message) {
    FishLspDocument *doc = analyze(text);
    size_t count;
    const FishLspNativeDiagnostic *diagnostics = fish_lsp_document_diagnostics(doc, &count);
    CHECK(count && sv_eq_cstr(str_view(&diagnostics[0].message), message));
    fish_lsp_document_free(doc);
}

static bool has_code(const FishLspDocument *doc, const char *code) {
    size_t count;
    const FishLspNativeDiagnostic *diagnostics = fish_lsp_document_diagnostics(doc, &count);
    for (size_t i = 0; i < count; i++) if (sv_eq_cstr(diagnostics[i].code, code)) return true;
    return false;
}

static const char sample[] =
    "# greet things\n"                       // 0
    "set -g greeting hello\n"                // 1
    "function greet -a name -d 'Say hello'\n"  // 2
    "    set -l msg \"$greeting, $name\"\n"   // 3
    "    echo $msg (count $argv)\n"           // 4
    "end\n"                                  // 5
    "greet world\n"                          // 6
    "echo $greeting\n";                      // 7

static void test_syntax_errors(void) {
    size_t count;
    FishLspDocument *doc = analyze("if true\n    echo hi\n");
    const FishLspNativeDiagnostic *ds = fish_lsp_document_diagnostics(doc, &count);
    CHECK(count == 1 && sv_eq_cstr(ds[0].code, "syntax-error"));
    CHECK(sv_eq_cstr(str_view(&ds[0].message), "Missing end to balance this if statement"));
    CHECK(ds[0].range.line == 0 && ds[0].range.col == 0 && ds[0].range.end_col == 2);
    fish_lsp_document_free(doc);

    doc = analyze("echo ${HOME}");
    ds = fish_lsp_document_diagnostics(doc, &count);
    CHECK(count == 1 && sv_eq_cstr(str_view(&ds[0].message), "Variables cannot be bracketed. In fish, please use {$HOME}."));
    CHECK(ds[0].range.col == 6);
    fish_lsp_document_free(doc);
    check_syntax("echo $?", "$? is not the exit status. In fish, please use $status.");
    check_syntax("a=b", "Unsupported use of '='. In fish, please use 'set a b'.");
    check_syntax("break", "'break' while not inside of loop");
    check_syntax("echo (echo 'x)", "Unexpected end of string, quotes are not balanced");
    check_syntax("begin; end foo", "'end' does not take arguments. Did you forget a ';'?");
    check_syntax("true | and false", "The 'and' command can not be used in a pipeline");
    check_syntax("echo }", "Unexpected '}' for unopened brace");
    doc = analyze("{ echo a; } && { echo b }");
    fish_lsp_document_diagnostics(doc, &count);
    CHECK(count == 0);
    fish_lsp_document_free(doc);
    doc = analyze(sample);
    fish_lsp_document_diagnostics(doc, &count);
    CHECK(count == 0);
    fish_lsp_document_free(doc);

    Str verdict = fish_lsp_fish_check(SV_LIT("echo ok\n"), SV_LIT("f.fish"));
    CHECK(verdict.len == 0);
    str_free(&verdict);
    verdict = fish_lsp_fish_check(SV_LIT("echo ok\nend\n"), SV_LIT("f.fish"));
    CHECK(sv_eq_cstr(str_view(&verdict), "f.fish (line 2): 'end' outside of a block"));
    str_free(&verdict);
    verdict = fish_lsp_fish_check(SV_LIT("echo |"), SV_LIT("f.fish"));
    CHECK(sv_eq_cstr(str_view(&verdict), "f.fish: Expected a command, but found end of the input"));
    str_free(&verdict);
}

static void test_lints(void) {
    FishLspDocument *doc = analyze("function test\nend");
    CHECK(has_code(doc, "reserved-function-name"));
    fish_lsp_document_free(doc);
    doc = analyze("set -g status 1");
    CHECK(has_code(doc, "read-only-variable"));
    fish_lsp_document_free(doc);
    size_t count;
    doc = analyze("string frob x\npath basename x\nstatus is-interactive");
    const FishLspNativeDiagnostic *ds = fish_lsp_document_diagnostics(doc, &count);
    CHECK(count == 1 && sv_eq_cstr(ds[0].code, "unknown-subcommand") && ds[0].range.line == 0);
    fish_lsp_document_free(doc);
    doc = analyze("[ -n foo\n[ -n foo ]");
    ds = fish_lsp_document_diagnostics(doc, &count);
    CHECK(count == 1 && sv_eq_cstr(ds[0].code, "unclosed-test"));
    fish_lsp_document_free(doc);
    doc = analyze("function f\n    return 1\n    echo no\nend");
    ds = fish_lsp_document_diagnostics(doc, &count);
    CHECK(count == 1 && sv_eq_cstr(ds[0].code, "unreachable-code") && ds[0].unnecessary && ds[0].range.line == 2);
    fish_lsp_document_free(doc);
    doc = analyze("function f\n    true; or return\n    echo yes\nend");
    fish_lsp_document_diagnostics(doc, &count);
    CHECK(count == 0);
    fish_lsp_document_free(doc);
}

typedef struct CompletionCheck {
    const char *name;
    int kind;
    bool found, first;
    size_t start, count;
} CompletionCheck;

static void completion_item(void *ctx, FishLspNativeCompletion item) {
    CompletionCheck *result = ctx;
    if (sv_eq_cstr(item.label, result->name) && (!result->kind || item.kind == result->kind)) {
        result->found = true;
        result->first = result->count == 0;
        result->start = item.start;
    }
    result->count++;
}

static CompletionCheck completion(const FishLspDocument *doc, int line, int col, const char *name, int kind) {
    size_t count;
    const StrView *lines = fish_lsp_document_lines(doc, &count);
    CompletionCheck result = {.name = name, .kind = kind};
    fish_lsp_complete(fish_lsp_document_index(doc), lines[line], (size_t)col,
                      fish_lsp_document_offset(doc, line, col), completion_item, &result);
    return result;
}

static void test_completion(void) {
    Str text = str_from_cstr(sample);
    str_append_cstr(&text, "gre\necho $gr\nset -");
    FishLspDocument *doc = analyze(str_cstr(&text));
    str_free(&text);
    CHECK(completion(doc, 8, 3, "greet", 3).found);
    CompletionCheck greeting = completion(doc, 9, 8, "greeting", 0);
    CHECK(greeting.first && greeting.start == 6);
    CHECK(completion(doc, 10, 5, "-l", 0).found);
    fish_lsp_document_free(doc);
    doc = analyze("function f -a xy\n    echo $x\nend\necho $x");
    CHECK(completion(doc, 1, 11, "xy", 0).found);
    CHECK(!completion(doc, 3, 7, "xy", 0).found);
    fish_lsp_document_free(doc);
}

static FishLspNativeHover hover(const FishLspDocument *doc, int line, int col) {
    size_t count;
    const StrView *lines = fish_lsp_document_lines(doc, &count);
    return fish_lsp_hover(fish_lsp_document_index(doc), fish_lsp_document_source(doc), lines, count,
                          fish_lsp_document_offset(doc, line, col));
}

static FishLspNativeSignature signature(const FishLspDocument *doc, int line, size_t col) {
    size_t count;
    const StrView *lines = fish_lsp_document_lines(doc, &count);
    return fish_lsp_signature(fish_lsp_document_index(doc), lines[line], col);
}

static void test_hover_and_signature(void) {
    FishLspDocument *doc = analyze(sample);
    FishLspNativeHover h = hover(doc, 6, 2);
    CHECK(h.found && strstr(str_cstr(&h.text), "function greet name"));
    CHECK(strstr(str_cstr(&h.text), "Say hello"));
    str_free(&h.text);
    h = hover(doc, 4, 4);
    CHECK(h.found && strstr(str_cstr(&h.text), "echo") && strstr(str_cstr(&h.text), "builtin"));
    str_free(&h.text);
    h = hover(doc, 7, 7);
    CHECK(h.found && strstr(str_cstr(&h.text), "line 2"));
    str_free(&h.text);
    FishLspNativeSignature sh = signature(doc, 6, 6);
    CHECK(sh.found && sv_eq_cstr(str_view(&sh.label), "greet name") && sh.params.len == 1 && sh.active_param == 0);
    fish_lsp_signature_free(&sh);
    fish_lsp_document_free(doc);
    doc = analyze("string replace ");
    sh = signature(doc, 0, 15);
    CHECK(sh.found && strncmp(str_cstr(&sh.label), "string replace ", 15) == 0);
    fish_lsp_signature_free(&sh);
    fish_lsp_document_free(doc);
}

typedef struct References {
    const FishLspDocument *doc;
    size_t count;
    FishLspDocumentRange first;
} References;

static void add_reference(void *ctx, FishCheckRange range, bool definition) {
    (void)definition;
    References *refs = ctx;
    if (refs->count++ == 0) refs->first = fish_lsp_document_range(refs->doc, range);
}

static References references(const FishLspDocument *doc, int line, int col, bool defs_only) {
    References refs = {.doc = doc};
    fish_lsp_references(fish_lsp_document_index(doc), fish_lsp_document_offset(doc, line, col), defs_only,
                        add_reference, &refs);
    return refs;
}

static FishCheckText source_text(const FishLspDocument *doc) {
    FishLspSourceView source = fish_lsp_document_source(doc);
    return (FishCheckText){source.text, source.len};
}

static void test_navigation(void) {
    FishLspDocument *doc = analyze(sample);
    References defs = references(doc, 3, 31, true);
    CHECK(defs.count == 1 && defs.first.line == 2);
    defs = references(doc, 3, 21, true);
    CHECK(defs.count == 1 && defs.first.line == 1 && defs.first.col == 7);
    CHECK(references(doc, 1, 9, false).count == 3);
    CHECK(references(doc, 6, 1, false).count == 2);
    References edits = {.doc = doc};
    const FishLspIndex *index = fish_lsp_document_index(doc);
    FishCheckText source = source_text(doc);
    size_t offset = fish_lsp_document_offset(doc, 6, 1);
    Str err = fish_lsp_rename(index, source, offset, SV_LIT("welcome"), add_reference, &edits);
    CHECK(edits.count == 2 && err.len == 0);
    str_free(&err);
    edits.count = 0;
    offset = fish_lsp_document_offset(doc, 3, 12);
    err = fish_lsp_rename(index, source, offset, SV_LIT("text"), add_reference, &edits);
    CHECK(edits.count == 2);
    str_free(&err);
    edits.count = 0;
    err = fish_lsp_rename(index, source, offset, SV_LIT("bad name"), add_reference, &edits);
    CHECK(edits.count == 0 && err.len);
    str_free(&err);
    CHECK(!fish_lsp_prepare_rename(index, source, fish_lsp_document_offset(doc, 4, 25)).found);
    fish_lsp_document_free(doc);
    doc = analyze("set -g x 1\nfunction f\n    set -l x 2\n    echo $x\nend\necho $x");
    CHECK(references(doc, 3, 11, false).count == 2);
    CHECK(references(doc, 5, 6, false).count == 2);
    fish_lsp_document_free(doc);
}

typedef struct OutlineCheck { bool function, variable, abbreviation; } OutlineCheck;
typedef struct FoldCheck { bool block, comment; } FoldCheck;

static void check_symbol(void *ctx, FishLspNativeSymbol symbol) {
    OutlineCheck *out = ctx;
    if (sv_eq_cstr(symbol.name, "greet") && symbol.kind == 12 && sv_eq_cstr(symbol.detail, "Say hello"))
        out->function = true;
    if (sv_eq_cstr(symbol.name, "greeting") && symbol.kind == 13) out->variable = true;
    if (sv_eq_cstr(symbol.name, "gco")) out->abbreviation = true;
}

static void check_fold(void *ctx, int start, int end, bool comment) {
    FoldCheck *out = ctx;
    if (start == 2 && end == 5) out->block = true;
    if (start == 0 && end == 1 && comment) out->comment = true;
}

static void test_outline_and_folds(void) {
    Str text = str_from_cstr(sample);
    str_append_cstr(&text, "abbr -a gco git checkout\n");
    FishLspDocument *doc = analyze(str_cstr(&text));
    str_free(&text);
    OutlineCheck outline = {0};
    fish_lsp_symbols(fish_lsp_document_index(doc), check_symbol, &outline);
    CHECK(outline.function && outline.variable && outline.abbreviation);
    fish_lsp_document_free(doc);

    doc = analyze("# a\n# b\nif true\n    echo\nelse\n    echo\nend");
    FoldCheck folds = {0};
    fish_lsp_folds(fish_lsp_document_index(doc), fish_lsp_document_tree(doc), fish_lsp_document_source(doc),
                   check_fold, &folds);
    CHECK(folds.block && folds.comment);
    fish_lsp_document_free(doc);
}

static void test_format(void) {
    TestLines lines = lines_of(SV_LIT("if true\necho  hi\nend"));
    FishLspFormatEdit edit = fish_lsp_format_lines(lines.items, lines.len);
    CHECK(edit.found && strstr(str_cstr(&edit.replacement), "    echo hi"));
    fish_lsp_format_edit_free(&edit);
    array_free(&lines);
    lines = lines_of(SV_LIT("echo hi"));
    edit = fish_lsp_format_lines(lines.items, lines.len);
    CHECK(!edit.found);
    fish_lsp_format_edit_free(&edit);
    array_free(&lines);
}

static void test_robustness(void) {
    Str src = str_from_cstr(sample);
    str_append_cstr(&src,
                            "switch $x\n    case 'a*' b\n        echo (string upper $x | string trim)\nend\n"
                            "for i in (seq 3); echo $i; end\nwhile read -l line; and test -n \"$line\"\n"
                            "    { echo $line } 2>/dev/null &\nend\nargparse h/help 'n/name=' -- $argv\n"
                            "echo $_flag_name \"$(date)\" 'x\\'y' \\\n    continued\n");
    for (size_t n = 0; n <= src.len; n++) {
        TestLines lines = lines_of(sv_sub(str_view(&src), 0, n));
        FishLspDocument *doc = fish_lsp_analyze(lines.items, lines.len);
        int last = (int)lines.len - 1;
        int col = (int)lines.items[last].len;
        size_t count;
        fish_lsp_document_diagnostics(doc, &count);
        completion(doc, last, col, "", 0);
        FishLspNativeHover h = hover(doc, last, col);
        str_free(&h.text);
        FishLspNativeSignature sh = signature(doc, last, (size_t)col);
        fish_lsp_signature_free(&sh);
        references(doc, last, col, true);
        references(doc, last, col, false);
        OutlineCheck outline = {0};
        fish_lsp_symbols(fish_lsp_document_index(doc), check_symbol, &outline);
        FoldCheck folds = {0};
        fish_lsp_folds(fish_lsp_document_index(doc), fish_lsp_document_tree(doc), fish_lsp_document_source(doc),
                       check_fold, &folds);
        FishLspFormatEdit edit = fish_lsp_format_lines(lines.items, lines.len);
        fish_lsp_format_edit_free(&edit);
        fish_lsp_document_free(doc);
        array_free(&lines);
    }
    FishLspDocument *doc = analyze(str_cstr(&src));
    References defs = references(doc, 17, 7, true);
    CHECK(defs.count == 1 && defs.first.line == 16);
    fish_lsp_document_free(doc);
    str_free(&src);
}

int main(void) {
    test_syntax_errors();
    test_lints();
    test_completion();
    test_hover_and_signature();
    test_navigation();
    test_outline_and_folds();
    test_format();
    test_robustness();
    printf("fish_lsp_test: %d checks passed\n", checks);
    return 0;
}
