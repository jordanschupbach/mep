// Windowless tests of the native Octave LSP analysis APIs.
#include "base/fs.h"
#include "base/mem.h"
#include "octave_lsp_diagnostics.h"
#include "octave_lsp_docs.h"
#include "octave_lsp_document.h"
#include "octave_lsp_help.h"
#include "octave_lsp_navigation.h"
#include "octave_lsp_paths.h"
#include "octave_lsp_queries.h"
#include "octave_lsp_signature.h"
#include "octave_lsp_vocab.h"

#include <stdio.h>
#include <string.h>

typedef struct Cleanup {
    struct Cleanup *next;
    void *value;
    void (*free_value)(void *);
} Cleanup;

typedef struct TestLines {
    const StrView *items;
    size_t len;
} TestLines;

static int checks;
static Arena scratch;
static Cleanup *cleanups;

static void check(bool ok, const char *expr, int line) {
    ++checks;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

static void require(bool ok) {
    if (!ok) {
        fputs("Octave fixture setup failed\n", stderr);
        abort();
    }
}

static void keep(void *value, void (*free_value)(void *)) {
    Cleanup *cleanup = arena_alloc(&scratch, sizeof(*cleanup));
    *cleanup = (Cleanup){cleanups, value, free_value};
    cleanups = cleanup;
}

static void reset(void) {
    for (Cleanup *cleanup = cleanups; cleanup; cleanup = cleanup->next) {
        cleanup->free_value(cleanup->value);
    }
    cleanups = NULL;
    arena_free(&scratch);
}

#define KEEP_TYPE(tag, Type, destroy)                                                                                  \
    static void free_##tag(void *value) { destroy(value); }                                                            \
    static Type *new_##tag(void) {                                                                                     \
        Type *value = arena_calloc(&scratch, 1, sizeof(*value));                                                       \
        keep(value, free_##tag);                                                                                       \
        return value;                                                                                                  \
    }

KEEP_TYPE(string, Str, str_free)
KEEP_TYPE(list, StrList, strlist_free)
KEEP_TYPE(document, OctaveLspNativeDocument, octave_lsp_document_free)
KEEP_TYPE(diagnostics, OctaveLspDiagnosticsList, octave_lsp_diagnostics_free)
KEEP_TYPE(completions, OctaveLspCompletionList, octave_lsp_completions_free)
KEEP_TYPE(symbols, OctaveLspSymbolList, octave_lsp_symbols_free)
KEEP_TYPE(signature, OctaveLspNativeSignature, octave_lsp_signature_free)
KEEP_TYPE(lookup, OctaveLspNativeDoc, octave_lsp_doc_free)

static void free_match(void *value) {
    OctaveLspNameMatch *match = value;
    array_free(&match->references);
}

static void free_folds(void *value) {
    OctaveLspFoldList *folds = value;
    array_free(folds);
}

static TestLines lines_of(StrView text) {
    size_t count = 1;
    for (size_t i = 0; i < text.len; ++i)
        if (text.ptr[i] == '\n') ++count;
    StrView *lines = arena_calloc(&scratch, count, sizeof(*lines));
    StrView line;
    size_t i = 0;
    while (sv_split_next(&text, '\n', &line)) lines[i++] = line;
    return (TestLines){lines, count};
}
#define L(text) lines_of(sv_from_cstr(text))

static const OctaveLspNativeDocument *analyze(TestLines lines, const char *path) {
    OctaveLspNativeDocument *doc = new_document();
    octave_lsp_document_build(lines.items, lines.len, sv_from_cstr(path), doc);
    return doc;
}

static OctaveLspOutlineInput outline(const OctaveLspNativeDocument *doc) {
    OctaveLspOutlineInput input;
    octave_lsp_document_outline_input(doc, &input);
    return input;
}

static OctaveLspDiagnosticsList diagnostics_of(const OctaveLspNativeDocument *doc) {
    const OctaveParseResult *tree = octave_lsp_document_tree(doc);
    const OctaveParseResult *original = &doc->syntax.original;
    const OctaveLspDiagnosticInput input = {
        str_view(&doc->syntax.text),
        doc->line_views,
        doc->lines.len,
        doc->syntax.line_start.items,
        doc->syntax.line_start.len,
        str_view(&original->error),
        original->error_line,
        original->error_col,
        original->error_tok,
        &original->tokens,
        &tree->tokens,
        &tree->nodes,
        &doc->analysis,
    };
    OctaveLspDiagnosticsList *ds = new_diagnostics();
    octave_lsp_diagnostics(&input, ds);
    return *ds;
}

static OctaveLspDiagnosticsList diagnostics(const char *source, const char *path) {
    return diagnostics_of(analyze(L(source), path));
}

static int count_code(OctaveLspDiagnosticsList ds, const char *code) {
    int count = 0;
    for (size_t i = 0; i < ds.len; ++i)
        if (!strcmp(ds.items[i].code, code)) ++count;
    return count;
}

static const char *check_message(const char *source, const char *path) {
    Str *message = new_string();
    octave_lsp_octave_check(sv_from_cstr(source), sv_from_cstr(path), message);
    return str_cstr(message);
}

static OctaveLspCompletionList completions(const OctaveLspNativeDocument *doc, int line, int col) {
    const OctaveLspOutlineInput input = outline(doc);
    OctaveLspCompletionList *items = new_completions();
    octave_lsp_completions(&input, doc->line_views, doc->lines.len, str_view(&doc->path), line, col, items);
    return *items;
}

static bool has_label(OctaveLspCompletionList items, const char *label) {
    for (size_t i = 0; i < items.len; ++i)
        if (sv_eq_cstr(str_view(&items.items[i].label), label)) return true;
    return false;
}

static void free_hover(void *value) {
    OctaveLspNativeHover *hover = value;
    str_free(&hover->text);
}

static OctaveLspNativeHover hover_at(const OctaveLspNativeDocument *doc, int line, int col) {
    const OctaveLspOutlineInput input = outline(doc);
    OctaveLspNativeHover *hover = arena_calloc(&scratch, 1, sizeof(*hover));
    keep(hover, free_hover);
    octave_lsp_hover(&input, doc->line_views, doc->lines.len, str_view(&doc->path), line, col, hover);
    return *hover;
}

static OctaveLspNativeSignature signature_at(const OctaveLspNativeDocument *doc, int line, int col) {
    const OctaveLspOutlineInput input = outline(doc);
    OctaveLspNativeSignature *signature = new_signature();
    octave_lsp_signature_at(&input, doc->line_views, doc->lines.len, str_view(&doc->path), line, col, signature);
    return *signature;
}

static OctaveLspNameMatch match_name(const OctaveLspNativeDocument *doc, int line, int col) {
    const OctaveParseResult *tree = octave_lsp_document_tree(doc);
    OctaveLspNameMatch *match = arena_calloc(&scratch, 1, sizeof(*match));
    keep(match, free_match);
    octave_lsp_match_name(&tree->tokens, &doc->analysis, line, col, match);
    return *match;
}

static bool rename_to(const OctaveLspNativeDocument *doc, int line, int col, const char *name,
                      OctaveLspNameMatch *match, Str *error) {
    const OctaveParseResult *tree = octave_lsp_document_tree(doc);
    return octave_lsp_match_rename(&tree->tokens, &doc->analysis, line, col, !doc->syntax.original.error.len,
                                   sv_from_cstr(name), match, error);
}

static OctaveLspSymbolList symbols_of(const OctaveLspNativeDocument *doc) {
    const OctaveLspOutlineInput input = outline(doc);
    OctaveLspSymbolList *symbols = new_symbols();
    octave_lsp_symbols(&input, symbols);
    return *symbols;
}

static OctaveLspFoldList folds_of(const OctaveLspNativeDocument *doc) {
    const OctaveLspOutlineInput input = outline(doc);
    const OctaveParseResult *tree = octave_lsp_document_tree(doc);
    OctaveLspFoldList *folds = arena_calloc(&scratch, 1, sizeof(*folds));
    keep(folds, free_folds);
    octave_lsp_folds(&input, tree->comments.items, tree->comments.len, folds);
    return *folds;
}

static bool has(Str str, const char *needle) { return sv_find(str_view(&str), sv_from_cstr(needle), 0) != SV_NPOS; }

static bool equal(Str str, const char *text) { return sv_eq_cstr(str_view(&str), text); }
static bool starts(Str str, const char *text) { return sv_starts_with(str_view(&str), sv_from_cstr(text)); }
static bool same_text(const char *a, const char *b) { return a && b && strcmp(a, b) == 0; }

static Str help_of(TestLines lines, int line, bool first) {
    Str *help = new_string();
    octave_lsp_function_help(lines.items, lines.len, line, first, help);
    return *help;
}

static const char *join(const char *base, const char *relative) {
    Str *str = new_string();
    *str = path_join(sv_from_cstr(base), sv_from_cstr(relative));
    return str_cstr(str);
}

static const char *temp_root(const char *prefix) {
    Str folder = {0};
    fs_temp_dir(&folder);
    Str suffix = {0};
    uint64_t random;
    require(os_random_bytes(&random, sizeof(random)));
    str_appendf(&suffix, "%s%llu", prefix, (unsigned long long)random);
    const char *path = join(str_cstr(&folder), str_cstr(&suffix));
    str_free(&folder);
    str_free(&suffix);
    return path;
}

static void write_fixture(const char *path, const char *text) { require(fs_write_file(path, sv_from_cstr(text))); }

static StrList search_path(const OctaveLspNativeDocument *doc) {
    StrList *dirs = new_list();
    octave_lsp_search_path(&octave_lsp_document_tree(doc)->tokens, str_view(&doc->path), dirs);
    return *dirs;
}

static StrList imports_of(const OctaveLspNativeDocument *doc) {
    StrList *imports = new_list();
    octave_lsp_imports(&octave_lsp_document_tree(doc)->tokens, imports);
    return *imports;
}

static OctaveLspNativeDoc find_on_path(const char *name, TestLines dirs) {
    OctaveLspNativeDoc *doc = new_lookup();
    octave_lsp_doc_find_path(sv_from_cstr(name), dirs.items, dirs.len, doc);
    return *doc;
}

static OctaveLspNativeDoc find_in_file(const char *name, const char *path) {
    OctaveLspNativeDoc *doc = new_lookup();
    octave_lsp_doc_find_file(sv_from_cstr(name), sv_from_cstr(path), doc);
    return *doc;
}

static OctaveLspNativeDoc resolve_name(const char *name, TestLines dirs, TestLines imports, StrList *candidates) {
    OctaveLspNativeDoc *doc = new_lookup();
    StrList *found = new_list();
    const bool listed =
        octave_lsp_doc_resolve(sv_from_cstr(name), dirs.items, dirs.len, imports.items, imports.len, found, doc);
    if (listed && candidates) *candidates = *found;
    return *doc;
}

static Str markdown(const OctaveLspNativeDoc *doc) {
    Str *out = new_string();
    octave_lsp_doc_markdown(str_view(&doc->signature), str_view(&doc->help), str_view(&doc->note),
                            sv_from_cstr(doc->kind), str_view(&doc->qualified), str_view(&doc->path), out);
    return *out;
}

static void test_syntax_error(void) {
    const OctaveLspDiagnosticsList ds = diagnostics("function r = f(x)\n  r = x +;\nend\n", "");
    CHECK(ds.len == 1);
    CHECK(same_text(ds.items[0].code, "syntax-error"));
    CHECK(ds.items[0].severity == OCTAVE_LSP_ERROR);
    CHECK(ds.items[0].range.line == 1);
    CHECK(octave_lsp_diagnostic_fails(ds.items[0].severity));
    CHECK(!same_text(check_message("x = 1;\ny = (2;\n", "s.m"), "ok"));
    CHECK(same_text(check_message("x = 1;\ny = (2);\n", "s.m"), "ok"));
    // Checked against Octave 11.3's __parse_file__: `arguments` outside an
    // arguments block is never a command word; an open method at the end of a
    // classdef file is a function body open; command/variable columns carry the
    // lexer's unput-comma drift.
    CHECK(same_text(check_message("arguments are given,\n", "s.m"), "syntax error near line 1, column 13"));
    CHECK(same_text(check_message("arguments = 3;\n", "s.m"), "ok"));
    CHECK(same_text(check_message("classdef c1\n  methods\n    function f(o)\n      x = 1;\n", "c1.m"),
                    "function body open at end of input near line 5, column 0"));
    CHECK(same_text(check_message("function f\nex = 1;\ny = [1 2];ex ey\n", "f.m"),
                    "ex: invalid use of symbol as both variable and command near line 3, column 11"));
    // Octave-only syntax parses.
    CHECK(diagnostics("x = 0;\ndo\n  x++;\nuntil x > 3\nif x != 4, disp(x); endif\n# comment\n", "").len == 0);
    CHECK(diagnostics("unwind_protect\n  a = 1;\nunwind_protect_cleanup\n  disp(a);\nend_unwind_protect\n", "").len ==
          0);
    // A file running out mid-block is an error.
    CHECK(count_code(diagnostics("if true\n  x = 1;\n", ""), "syntax-error") == 1);
}

static void test_unused_local(void) {
    const OctaveLspDiagnosticsList ds = diagnostics("function r = f(x)\n  y = 3;\n  r = x;\nend\n", "");
    CHECK(count_code(ds, "unused-local") == 1);
    CHECK(ds.items[0].range.line == 1 && ds.items[0].range.col == 2);
    CHECK(ds.items[0].severity == OCTAVE_LSP_HINT && ds.items[0].unnecessary);
    CHECK(!octave_lsp_diagnostic_fails(ds.items[0].severity));
    // Parameters, outputs, loop variables, globals and read names are not flagged.
    CHECK(count_code(
              diagnostics("function r = f(x, unused)\n  global g\n  g = 1;\n  for k = 1:3\n  end\n  r = x;\nend\n", ""),
              "unused-local") == 0);
    // eval can read anything: no hints in that function.
    CHECK(count_code(diagnostics("function f()\n  y = 3;\n  eval('disp(y)');\nend\n", ""), "unused-local") == 0);
    // A nested function reading its parent's variable.
    CHECK(count_code(diagnostics("function f()\n  y = 3;\n  g();\n  function g()\n    disp(y);\n  end\nend\n", ""),
                     "unused-local") == 0);
    // `%#ok` silences it.
    CHECK(count_code(diagnostics("function f()\n  [a, b] = size(1); %#ok<ASGLU>\n  disp(b);\nend\n", ""),
                     "unused-local") == 0);
    // Scripts are not checked (their variables live on in the workspace).
    CHECK(count_code(diagnostics("y = 3;\n", ""), "unused-local") == 0);
}

static void test_unreachable_and_duplicate_case(void) {
    const OctaveLspDiagnosticsList ds = diagnostics("function f()\n  return;\n  disp(1);\nend\n", "");
    CHECK(count_code(ds, "unreachable-code") == 1);
    const OctaveLspDiagnosticsList dc = diagnostics("switch x\n  case 1\n    a = 1;\n  case 1\n    a = 2;\nend\n", "");
    CHECK(count_code(dc, "duplicate-case") == 1);
    for (size_t i = 0; i < dc.len; ++i) {
        const OctaveLspNativeDiagnostic d = dc.items[i];
        if (same_text(d.code, "duplicate-case")) {
            CHECK(d.range.line == 3);
            CHECK(d.severity == OCTAVE_LSP_WARNING);
            CHECK(has(d.message, "line 2"));
        }
    }
    CHECK(count_code(diagnostics("switch x\n  case 1\n  case 2\nend\n", ""), "duplicate-case") == 0);
    const OctaveLspNativeDiagnostic *last = &dc.items[dc.len - 1];
    Str text = {0};
    octave_lsp_format_diagnostic(SV_LIT("a.m"), &last->range, last->severity, str_view(&last->message),
                                 sv_from_cstr(last->code), &text);
    CHECK(starts(text, "a.m:4:") && has(text, "[duplicate-case]"));
    str_free(&text);
}

static void test_vocabulary_lookup(void) {
    const char name[] = "abs";
    CHECK(OctaveVocabFind(name, sizeof(name) - 1) != NULL);
    CHECK(OctaveVocabFind(name, sizeof(name)) == NULL);
    const char embedded[] = {'a', 'b', 's', '\0', 'x'};
    CHECK(OctaveVocabFind(embedded, sizeof(embedded)) == NULL);
}

static void test_completion(void) {
    const OctaveLspNativeDocument *doc = analyze(L("alpha = 1;\nbeta = 2;\nal"), "");
    const OctaveLspCompletionList items = completions(doc, 2, 2);
    CHECK(has_label(items, "alpha"));
    CHECK(!has_label(items, "beta"));
    for (size_t i = 0; i < items.len; ++i) CHECK(items.items[i].replace_start == 0 && items.items[i].replace_end == 2);
    // Octave's own functions and keywords.
    const OctaveLspNativeDocument *d2 = analyze(L("x = linsp"), "");
    CHECK(has_label(completions(d2, 0, 9), "linspace"));
    const OctaveLspNativeDocument *d3 = analyze(L("endf"), "");
    CHECK(has_label(completions(d3, 0, 4), "endfunction"));
    // Fields after a dot.
    const OctaveLspNativeDocument *d4 = analyze(L("s.width = 1;\ns.height = 2;\ns.w"), "");
    const OctaveLspCompletionList f = completions(d4, 2, 3);
    CHECK(has_label(f, "width") && !has_label(f, "height"));
    // Nothing inside comments or strings.
    const OctaveLspNativeDocument *d5 = analyze(L("alpha = 1;\n% al"), "");
    CHECK(!completions(d5, 1, 4).len);
    const OctaveLspNativeDocument *d6 = analyze(L("alpha = 1;\nx = 'al"), "");
    CHECK(!completions(d6, 1, 7).len);
    // A function's locals are not visible in another function.
    const OctaveLspNativeDocument *d7 =
        analyze(L("function f()\n  secret = 1;\n  disp(secret);\nend\nfunction g()\n  sec\nend\n"), "");
    CHECK(!has_label(completions(d7, 5, 5), "secret"));
    // ... and completion still works in a broken document.
    const OctaveLspNativeDocument *d8 = analyze(L("function f()\n  counter = 1;\n  x = (\n  cou\nend\n"), "");
    CHECK(has_label(completions(d8, 3, 5), "counter"));
}

static void test_hover_and_signature(void) {
    const OctaveLspNativeDocument *doc =
        analyze(L("function r = add2(a, b)\n  r = a + b;\nend\nx = add2(1, zeros(2));\n"), "");
    const OctaveLspNativeHover h = hover_at(doc, 3, 5);
    CHECK(h.found && has(h.text, "add2"));
    const OctaveLspNativeHover hz = hover_at(doc, 3, 13);
    CHECK(hz.found && has(hz.text, "zeros"));
    const OctaveLspNativeSignature sh = signature_at(doc, 3, 12);
    CHECK(sh.found && has(sh.label, "add2"));
    CHECK(sh.parameters.len == 2 && sh.active_parameter == 1);
    const OctaveLspNativeSignature sz = signature_at(doc, 3, 18);
    CHECK(sz.found && has(sz.label, "zeros"));
}

static void test_navigation(void) {
    const char *src = "function r = f(x)\n  total = x;\n  total = total + 1;\n  r = g(total);\nend\n"
                      "function y = g(v)\n  y = v;\nend\n";
    const OctaveLspNativeDocument *doc = analyze(L(src), "");
    const OctaveLspNameMatch def = match_name(doc, 2, 11);
    CHECK(def.has_definition && def.definition.line == 1 && def.definition.col == 2);
    const OctaveLspNameMatch gdef = match_name(doc, 3, 7);
    CHECK(gdef.has_definition && gdef.definition.line == 5);
    const OctaveLspNameMatch refs = match_name(doc, 1, 3);
    CHECK(refs.references.len == 4);
    const OctaveLspNameMatch pr = match_name(doc, 1, 3);
    CHECK(pr.references.len && sv_eq_cstr(pr.placeholder, "total"));
    Str error = {0};
    OctaveLspNameMatch edits = {0};
    const bool renamed = rename_to(doc, 1, 3, "sum1", &edits, &error);
    CHECK(renamed && edits.references.len == 4 && !error.len);
    // Native edits borrow the replacement name from the caller.
    for (size_t i = 0; i < edits.references.len; ++i)
        CHECK(edits.references.items[i].range.end_col - edits.references.items[i].range.col == 5);
    array_free(&edits.references);
    CHECK(match_name(doc, 0, 15).references.len == 2);
    CHECK(!rename_to(doc, 1, 3, "1bad", &edits, &error) && error.len);
    str_free(&error);
    const OctaveLspNativeDocument *d2 = analyze(L("x = zeros(3);\n"), "");
    CHECK(!match_name(d2, 0, 5).references.len);
}

static void test_symbols_and_folds(void) {
    const char *src = "classdef Point\n  properties\n    x = 0;\n  end\n  methods\n"
                      "    function obj = Point(x)\n      obj.x = x;\n    end\n  end\nend\n";
    const OctaveLspNativeDocument *doc = analyze(L(src), "Point.m");
    CHECK(!diagnostics(src, "Point.m").len);
    const OctaveLspSymbolList syms = symbols_of(doc);
    bool cls = false, prop = false, meth = false;
    for (size_t i = 0; i < syms.len; ++i) {
        const OctaveLspNativeSymbol s = syms.items[i];
        if (equal(s.name, "Point") && s.kind == 5) cls = true;
        if (equal(s.name, "x") && s.kind == 7) prop = true;
        if (equal(s.name, "Point") && s.kind == 6 && s.parent >= 0) meth = true;
    }
    CHECK(cls && prop && meth);
    // A classdef in a file of another name is Octave's error.
    CHECK(count_code(diagnostics(src, "Other.m"), "syntax-error") == 1);
    const OctaveLspFoldList folds = folds_of(doc);
    bool whole = false;
    for (size_t i = 0; i < folds.len; ++i)
        if (folds.items[i].start == 0 && folds.items[i].end >= 8) whole = true;
    CHECK(whole);
    const OctaveLspNativeDocument *d2 = analyze(L("%{\nblock\ncomment\n%}\nx = 1;\n"), "");
    bool cf = false;
    const OctaveLspFoldList comments = folds_of(d2);
    for (size_t i = 0; i < comments.len; ++i)
        if (comments.items[i].comment && comments.items[i].start == 0) cf = true;
    CHECK(cf);
    const OctaveLspSymbolList fsyms = symbols_of(analyze(L("function a()\nend\nfunction b()\nend\n"), ""));
    CHECK(fsyms.len == 2 && fsyms.items[0].kind == 12);
}

static void test_robustness(void) {
    // Every query on every prefix of a file must not crash.
    const char *src =
        "## -*- texinfo -*-\nfunction [m, s] = stats(x, varargin)\n  if nargin < 1\n    print_usage();\n  endif\n"
        "  m = mean(x(:));\n  s = struct('a', {1, 2});\n  f = @(t) t.^2 + m;\n  c = {1, 'two', [3 4]'};\n"
        "  switch class(x)\n    case {'double', 'single'}\n      s.k = f(2);\n    otherwise\n      error(\"bad: "
        "%s\\n\", "
        "class(x));\n  endswitch\n  do\n    m--;\n  until m < 0\n  hold on\n  try\n    q = x{end};\n  catch err\n"
        "    disp(err.message);\n  end_try_catch\n%{\nblock\n%}\nendfunction\n";
    for (size_t n = 0; n <= strlen(src); ++n) {
        const TestLines lines = lines_of(sv_make(src, n));
        const OctaveLspNativeDocument *doc = analyze(lines, "");
        const int last = (int)lines.len - 1;
        const int col = (int)lines.items[last].len;
        diagnostics_of(doc);
        completions(doc, last, col);
        hover_at(doc, last, col);
        signature_at(doc, last, col);
        match_name(doc, last, col);
        symbols_of(doc);
        folds_of(doc);
        reset();
    }
    CHECK(!diagnostics(src, "").len || count_code(diagnostics(src, ""), "syntax-error") == 0);
    // Out-of-range positions.
    const OctaveLspNativeDocument *doc = analyze(L("x = 1;"), "");
    completions(doc, 5, 99);
    hover_at(doc, -1, -1);
    signature_at(doc, 9, 0);
    match_name(doc, 0, 99);
}

// Help text: Octave's rules for where a function's comment block sits, and
// NAME.m found on the search path (the document's own directory, addpath
// literals, the server-wide directories) for hover, signature help and --doc.
static void test_help_text_and_path(void) {
    // Above the function line, copyright skipped.
    CHECK(equal(help_of(L("% BEFORE  Help above.\n%   y = f (x)\nfunction y = f (x)\n  y = x;\nend"), 2, true),
                "BEFORE  Help above.\n  y = f (x)\n"));
    CHECK(equal(help_of(L("function y = g (x)\n  % G doubles x.\n  %\n  %   y = g (x)\n  y = 2*x;\nend"), 0, true),
                "G doubles x.\n\n  y = g (x)\n"));
    CHECK(equal(help_of(L("## Copyright (C) 2024 A\n\nfunction y = h (x)\n  ## H after.\n  y = x;\nend"), 2, true),
                "H after.\n"));
    CHECK(help_of(L("function y = n (x)\n  y = x;\nend"), 0, true).len == 0);
    CHECK(equal(help_of(L("%{\nBlock help.\n%}\nfunction k ()\nend"), 3, true), "Block help.\n"));
    // Texinfo, rendered as Octave's help does.
    const Str tex =
        help_of(L("## -*- texinfo -*-\n## @deftypefn {} {@var{y} =} t (@var{x})\n## Returns @var{x} as @code{double}.\n"
                  "## @seealso{d, e}\n## @end deftypefn\n\nfunction y = t (x)\nend"),
                6, true);
    CHECK(has(tex, " -- Y = t (X)"));
    CHECK(has(tex, "Returns X as 'double'."));
    CHECK(has(tex, "See also: d, e."));
    CHECK(!has(tex, "@"));
    // A command-line function of a script: the block above it.
    const OctaveLspNativeDocument *script =
        analyze(L("1;\n% HELPER adds one.\nfunction r = helper (a)\n  r = a + 1;\nend\nhelper (2)"), "");
    const OctaveLspNativeHover hs = hover_at(script, 5, 2);
    CHECK(hs.found && has(hs.text, "HELPER adds one."));
    CHECK(has(signature_at(script, 5, 8).documentation, "HELPER adds one."));

    // The search path.
    const char *root = temp_root("mep-octave-lsp-test-");
    require(fs_mkdir_p(join(root, "lib/+pkg")));
    require(fs_mkdir_p(join(root, "proj")));
    write_fixture(join(root, "lib/Dual_add.m"),
                  "## -*- texinfo -*-\n## @deftypefn {} {@var{r} =} Dual_add (@var{a}, @var{b})\n## Adds two duals.\n"
                  "## @end deftypefn\nfunction r = Dual_add (a, b)\n  error ('stub');\nend\n");
    write_fixture(join(root, "lib/+pkg/inner.m"), "function inner ()\n  % INNER lives in a package.\nend\n");
    write_fixture(join(root, "proj/local_fn.m"), "% LOCAL_FN is next to the script.\nfunction local_fn (x)\nend\n");
    const char *script_path = join(root, "proj/main.m");
    Str *script_uri = new_string();
    str_set(script_uri, SV_LIT("file://"));
    str_append_cstr(script_uri, script_path);
    const OctaveLspNativeDocument *doc =
        analyze(L("addpath ('../lib');\nr = Dual_add (1, 2);\nlocal_fn (r);\npkg.inner ();"), str_cstr(script_uri));
    const StrList dirs = search_path(doc);
    CHECK(dirs.len >= 2 && equal(dirs.items[0], join(root, "proj/../lib")) && equal(dirs.items[1], join(root, "proj")));
    const OctaveLspNativeHover h = hover_at(doc, 1, 6);
    CHECK(h.found && has(h.text, "function r = Dual_add (a, b)"));
    CHECK(has(h.text, "Adds two duals.") && has(h.text, "Dual_add.m"));
    const OctaveLspNativeSignature sh = signature_at(doc, 1, 15);
    CHECK(sh.found && equal(sh.label, "r = Dual_add (a, b)") && sh.parameters.len == 2);
    CHECK(has(sh.documentation, "Adds two duals."));
    CHECK(has(hover_at(doc, 2, 2).text, "LOCAL_FN is next to the script."));
    // Without the addpath, only the server-wide directories find it.
    const OctaveLspNativeDocument *bare = analyze(L("Dual_add (1, 2)"), script_path);
    CHECK(!has(hover_at(bare, 0, 2).text, "Adds two duals."));
    const TestLines lib = L(join(root, "lib"));
    octave_lsp_set_search_path(lib.items, lib.len);
    CHECK(has(hover_at(bare, 0, 2).text, "Adds two duals."));
    octave_lsp_set_search_path(NULL, 0);
    // pkg.fn -> +pkg/fn.m; a missing name; a builtin still comes from the vocabulary.
    const OctaveLspNativeDoc in = find_on_path("pkg.inner", lib);
    CHECK(in.found && equal(in.help, "INNER lives in a package.\n"));
    CHECK(!find_on_path("nope_nothing", lib).found);
    CHECK(has(hover_at(analyze(L("disp (1)"), script_path), 0, 1).text, "Octave"));
    // A command-line function inside a script file.
    write_fixture(join(root, "proj/script1.m"), "1;\nfunction r = helper (a)\n  % helper doc after\n  r = a;\nend\n");
    const OctaveLspNativeDoc sf = find_in_file("helper", join(root, "proj/script1.m"));
    CHECK(sf.found && equal(sf.signature, "function r = helper (a)") && equal(sf.help, "helper doc after\n") &&
          sf.line == 1);
    Str uri = {0};
    octave_lsp_uri_to_path(SV_LIT("file:///a%20b/c.m"), &uri);
    CHECK(equal(uri, "/a b/c.m"));
    str_free(&uri);
    require(fs_remove_all(root));
}

// Classdef files in +package directories: class and method help, members of
// typed variables, imports and bare names.
static void test_classdef_packages(void) {
    const char *root = temp_root("mep-octave-lsp-cls-");
    require(fs_mkdir_p(join(root, "+geo/+sub")));
    require(fs_mkdir_p(join(root, "+other")));
    write_fixture(
        join(root, "+geo/Shape.m"),
        "classdef Shape < handle\n  % SHAPE  The base of every shape.\n  properties (Hidden)\n    ptr\n  end\n"
        "  properties\n    label\n  end\n  methods\n    function obj = Shape ()\n      % The constructor.\n    end\n"
        "    function r = area (obj)\n      % AREA  The shape's area.\n      %\n      % Output:\n      %   r  double\n"
        "      r = 0;\n    end\n  end\n  methods (Static)\n    function r = unit ()\n      % UNIT  A unit circle.\n"
        "      %\n      % Output:\n      %   r  geo.Circle\n      r = geo.Circle (1);\n    end\n  end\nend\n");
    write_fixture(
        join(root, "+geo/Circle.m"),
        "classdef Circle < geo.Shape\n  % CIRCLE  A round shape.\n  properties\n    radius\n  end\n  methods\n"
        "    function obj = Circle (r)\n      % Makes a circle.\n      obj.radius = r;\n    end\n"
        "    function r = scaled (obj, k)\n      % SCALED  A bigger circle.\n      %\n      % Output:\n"
        "      %   r  geo.Circle or []\n      r = geo.Circle (obj.radius * k);\n    end\n  end\nend\n");
    write_fixture(join(root, "+geo/scale.m"), "function y = scale (x, k)\n  % SCALE  Multiplies.\n  y = x * k;\nend\n");
    write_fixture(join(root, "+geo/+sub/deep.m"), "function deep ()\n  % DEEP  In a subpackage.\nend\n");
    write_fixture(join(root, "+other/scale.m"), "function y = scale (x)\n  % Another scale.\nend\n");
    const TestLines dirs = L(root);

    // The class: its own help block (not the constructor's), then members.
    const OctaveLspNativeDoc c = find_on_path("geo.Circle", dirs);
    CHECK(c.found && same_text(c.kind, "class") && equal(c.qualified, "geo.Circle"));
    CHECK(equal(c.signature, "classdef Circle < geo.Shape"));
    CHECK(starts(c.help, "CIRCLE  A round shape.") && !has(c.help, "Makes a circle"));
    CHECK(has(c.help, "Properties:\n  radius\n"));
    CHECK(has(c.help, "Methods:\n  r = scaled (obj, k)\n"));
    const OctaveLspNativeDoc sh = find_on_path("geo.Shape", dirs);
    CHECK(has(sh.help, "Static methods:\n  r = unit ()"));
    CHECK(!has(sh.help, "ptr")); // Hidden
    // Methods: the block after their function line; inherited ones through the superclass.
    const OctaveLspNativeDoc m = find_on_path("geo.Circle.scaled", dirs);
    CHECK(m.found && same_text(m.kind, "method") && equal(m.signature, "function r = scaled (obj, k)"));
    CHECK(starts(m.help, "SCALED  A bigger circle."));
    const OctaveLspNativeDoc inh = find_on_path("geo.Circle.area", dirs);
    CHECK(inh.found && equal(inh.qualified, "geo.Shape.area") && starts(inh.help, "AREA"));
    CHECK(same_text(find_on_path("geo.Shape.unit", dirs).kind, "static method"));
    CHECK(!find_on_path("geo.Circle.nope", dirs).found);
    CHECK(has(markdown(&m), "method `geo.Circle.scaled`"));

    // Bare names: through imports, else the one package member so named.
    StrList cand = {0};
    CHECK(equal(resolve_name("Circle", dirs, (TestLines){0}, &cand).qualified, "geo.Circle"));
    CHECK(!resolve_name("scale", dirs, (TestLines){0}, &cand).found && cand.len == 2);
    CHECK(equal(resolve_name("scale", dirs, L("other.*"), NULL).qualified, "other.scale"));
    CHECK(equal(resolve_name("scale", dirs, L("geo.scale"), NULL).qualified, "geo.scale"));
    CHECK(equal(resolve_name("Circle.scaled", dirs, L("geo.*"), NULL).qualified, "geo.Circle.scaled"));

    // In a document: variables typed by their assignments, chained calls by `Output:` blocks.
    octave_lsp_set_search_path(dirs.items, dirs.len);
    const OctaveLspNativeDocument *doc =
        analyze(L("import geo.*\nc = geo.Circle (2);\nd = c.scaled (3).scaled (2);\nu = geo.Shape.unit ();\nu.area ()\n"
                  "x.scaled\ng = Circle (1);\nn = geo.scale (1, 2);"),
                join(root, "main.m"));
    const StrList imports = imports_of(doc);
    CHECK(imports.len == 1 && equal(imports.items[0], "geo.*"));
    CHECK(has(hover_at(doc, 1, 9).text, "CIRCLE  A round shape."));
    CHECK(has(hover_at(doc, 1, 5).text, "package `geo`"));
    CHECK(equal(hover_at(doc, 1, 0).text, "(variable) `c`: `geo.Circle`"));
    CHECK(has(hover_at(doc, 2, 8).text, "SCALED  A bigger circle."));
    CHECK(has(hover_at(doc, 2, 20).text, "method `geo.Circle.scaled`"));
    CHECK(equal(hover_at(doc, 2, 0).text, "(variable) `d`: `geo.Circle`"));
    CHECK(equal(hover_at(doc, 3, 0).text, "(variable) `u`: `geo.Circle`"));
    CHECK(has(hover_at(doc, 4, 3).text, "AREA  The shape's area."));
    // An untyped receiver: the methods of that name across the known classes.
    CHECK(has(hover_at(doc, 5, 4).text, "SCALED"));
    CHECK(has(hover_at(doc, 6, 6).text, "CIRCLE")); // via the import
    CHECK(equal(hover_at(doc, 6, 0).text, "(variable) `g`: `geo.Circle`"));
    // Signature help: an instance call drops obj; a package function keeps its parameters.
    const OctaveLspNativeSignature s1 = signature_at(doc, 2, 15);
    CHECK(s1.found && equal(s1.label, "r = scaled (k)") && s1.parameters.len == 1);
    const OctaveLspNativeSignature s2 = signature_at(doc, 7, 17);
    CHECK(s2.found && equal(s2.label, "y = scale (x, k)") && s2.active_parameter == 1);
    octave_lsp_set_search_path(NULL, 0);

    // Completion after a dot: instance members, static methods, package contents.
    const OctaveLspNativeDocument *comp =
        analyze(L("c = geo.Circle (2);\nc.\ngeo.Shape.\ngeo.\nc.scaled (2)."), join(root, "main.m"));
    octave_lsp_set_search_path(dirs.items, dirs.len);
    const OctaveLspCompletionList i1 = completions(comp, 1, 2);
    CHECK(has_label(i1, "scaled") && has_label(i1, "area") && has_label(i1, "radius") && has_label(i1, "label"));
    CHECK(!has_label(i1, "Circle") && !has_label(i1, "ptr"));
    const OctaveLspCompletionList i2 = completions(comp, 2, 10);
    CHECK(has_label(i2, "unit") && !has_label(i2, "area"));
    const OctaveLspCompletionList i3 = completions(comp, 3, 4);
    CHECK(has_label(i3, "Circle") && has_label(i3, "scale") && has_label(i3, "sub") && !has_label(i3, "deep"));
    CHECK(has_label(completions(comp, 4, 13), "radius"));
    octave_lsp_set_search_path(NULL, 0);
    require(fs_remove_all(root));
}

int main(void) {
    static void (*const tests[])(void) = {
        test_syntax_error,       test_unused_local,      test_unreachable_and_duplicate_case,
        test_vocabulary_lookup,  test_completion,        test_hover_and_signature,
        test_navigation,         test_symbols_and_folds, test_robustness,
        test_help_text_and_path, test_classdef_packages,
    };
    arena_init(&scratch);
    for (size_t i = 0; i < sizeof(tests) / sizeof(*tests); ++i) {
        tests[i]();
        reset();
    }
    printf("octave_lsp_test: %d checks passed\n", checks);
    return 0;
}
