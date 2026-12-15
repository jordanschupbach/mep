// Windowless tests for the Nix parser and language-server analysis.
// Parser diagnostics are checked against Nix's wording and positions.
#include <stdio.h>
#include <stdlib.h>

#include "nix_lsp_diagnostics.h"
#include "nix_lsp_document.h"
#include "nix_lsp_format.h"
#include "nix_lsp_inspect.h"
#include "nix_lsp_outline.h"

static int g_checks;

static void Check(bool ok, const char *expr, int line) {
    ++g_checks;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) Check((c), #c, __LINE__)

static NixParseOptions DefaultOptions(void) {
    return (NixParseOptions){SV_LIT("«string»"), false};
}

static NixLspAnalyzed *Analyze(StrView source) {
    NixLspLines lines = nix_lsp_split_lines(source);
    NixLspAnalyzed *doc = nix_lsp_analyze(lines.items, lines.len, DefaultOptions());
    array_free(&lines);
    return doc;
}

static NixDiagnostics Diags(const NixLspAnalyzed *doc) {
    return nix_lsp_diagnostics(nix_lsp_document_text(doc), doc->parse, doc->index);
}

static const NixDiagnostic *Find(const NixDiagnostics *ds, const char *code) {
    for (size_t i = 0; i < ds->items.len; ++i) {
        if (sv_eq_cstr(ds->items.items[i].code, code)) return &ds->items.items[i];
    }
    return NULL;
}

static size_t Count(const NixDiagnostics *ds, const char *code) {
    size_t count = 0;
    for (size_t i = 0; i < ds->items.len; ++i) {
        if (sv_eq_cstr(ds->items.items[i].code, code)) ++count;
    }
    return count;
}

static size_t CountIn(const char *source, const char *code) {
    NixLspAnalyzed *doc = Analyze(sv_from_cstr(source));
    NixDiagnostics ds = Diags(doc);
    const size_t count = Count(&ds, code);
    nix_lsp_diagnostics_free(&ds);
    nix_lsp_document_free(doc);
    return count;
}

// What Nix would say, as "line:col: message" (1-based), or "ok".
static bool NixSays(const char *source, const char *expected) {
    const StrView text = sv_from_cstr(source);
    NixCheckResult check = nix_lsp_check(text, DefaultOptions());
    Str output = STR_INIT;
    int line = 0, col = 0;
    if (check.parse_error) {
        nix_parse_line_col(text, check.offset, &line, &col);
        str_appendf(&output, "%d:%d: %s", line, col, str_cstr(&check.message));
    } else if (check.undefined.len) {
        const NixCheckName *name = &check.undefined.items[0];
        nix_parse_line_col(text, name->offset, &line, &col);
        str_appendf(&output, "%d:%d: undefined variable '%s'", line, col, str_cstr(&name->name));
    } else {
        str_append_cstr(&output, "ok");
    }
    const bool matches = sv_eq_cstr(str_view(&output), expected);
    str_free(&output);
    nix_lsp_check_free(&check);
    return matches;
}

static void TestParseErrors(void) {
    CHECK(NixSays("1 + 2", "ok"));
    CHECK(NixSays("{ a = 1; }", "ok"));
    CHECK(NixSays("{ a = 1 }", "1:9: syntax error, unexpected '}', expecting ';'"));
    CHECK(NixSays("1 % 2", "1:3: syntax error, unexpected invalid token, expecting end of file"));
    CHECK(NixSays("\"abc$", "1:6: syntax error, unexpected end of file, expecting '\"'"));
    CHECK(NixSays("[ ./a", "1:3: syntax error, unexpected end of file"));
    CHECK(NixSays("{ a = 1; a = 2; }", "1:10: attribute 'a' already defined at «string»:1:3"));
    CHECK(NixSays("{ a.b = 1; a.c = 2; }", "ok"));
    CHECK(NixSays("{ a.b = 1; a = { c = 2; }; }", "ok"));
    CHECK(NixSays("{ a.b = 1; a.b = 2; }", "1:12: attribute 'a.b' already defined at «string»:1:3"));
    CHECK(NixSays("{ x, x }: x", "1:6: duplicate formal function argument 'x'"));
    CHECK(NixSays("let ${\"a\"} = 1; in 1", "ok"));  // a static string is a plain name
    CHECK(NixSays("let a = \"x\"; ${a} = 1; in 1", "1:1: dynamic attributes not allowed in let"));
    CHECK(NixSays("x", "1:1: undefined variable 'x'"));
    CHECK(NixSays("with {}; x", "ok"));
    CHECK(NixSays("let a = b; b = 1; in a", "ok"));
    CHECK(NixSays("rec { a = b; b = 1; }", "ok"));
    CHECK(NixSays("{ a = b; b = 1; }", "1:7: undefined variable 'b'"));
    CHECK(NixSays("x: y: x + y", "ok"));
    CHECK(NixSays("{ a ? b, b }: a", "ok"));
    CHECK(NixSays("map builtins.map __attrNames", "ok"));
    CHECK(NixSays("attrNames", "1:1: undefined variable 'attrNames'"));
    CHECK(NixSays("''\n  a\n  ${x}\n''", "3:5: undefined variable 'x'"));
    CHECK(NixSays("9999999999999999999", "1:1: invalid integer '9999999999999999999'"));
    CHECK(NixSays("./a/", "1:1: path has a trailing slash"));
    // The cursed or: `or` is a variable, placed where the expression before it starts -- also when an
    // argument follows (`(3.14 or) 1`).
    CHECK(NixSays("map or", "1:1: undefined variable 'or'"));
    CHECK(NixSays("{ x = 3.14 or 1; }", "1:7: undefined variable 'or'"));
    CHECK(NixSays("[ (http://a.b or false) ]", "1:4: undefined variable 'or'"));
}

static void TestDiagnostics(void) {
    // A syntax error is reported, and recovery keeps going.
    {
        NixLspAnalyzed *doc = Analyze(SV_LIT("{\n  a = 1\n  b = 2;\n}"));
        NixDiagnostics ds = Diags(doc);
        CHECK(Count(&ds, "syntax-error") == 1);
        const NixDiagnostic *d = Find(&ds, "syntax-error");
        CHECK(d && d->range.line == 2);
        nix_lsp_diagnostics_free(&ds);
        nix_lsp_document_free(doc);
    }
    // undefined-variable: precise range.
    {
        NixLspAnalyzed *doc = Analyze(SV_LIT("let a = 1; in a + bb"));
        NixDiagnostics ds = Diags(doc);
        const NixDiagnostic *d = Find(&ds, "undefined-variable");
        CHECK(d && d->range.col == 18 && d->range.end_col == 20);
        CHECK(d->severity == NIX_DIAGNOSTIC_ERROR);
        nix_lsp_diagnostics_free(&ds);
        nix_lsp_document_free(doc);
    }
    // Every undefined variable, not just Nix's first.
    CHECK(CountIn("[ p q r ]", "undefined-variable") == 3);
    // Not under a `with`.
    CHECK(CountIn("with import <nixpkgs> {}; [ hello ]", "undefined-variable") == 0);

    // unused-let, but not `_x` and not used ones.
    {
        NixLspAnalyzed *doc = Analyze(SV_LIT("let a = 1; b = 2; _c = 3; in a"));
        NixDiagnostics ds = Diags(doc);
        CHECK(Count(&ds, "unused-let") == 1);
        const NixDiagnostic *d = Find(&ds, "unused-let");
        CHECK(d && sv_find(d->message, SV_LIT("'b'"), 0) != SV_NPOS && d->unnecessary);
        nix_lsp_diagnostics_free(&ds);
        nix_lsp_document_free(doc);
    }
    // A binding used only by another (used) binding counts as used.
    CHECK(CountIn("let a = 1; b = a; in b", "unused-let") == 0);
    // An inherit makes a use.
    CHECK(CountIn("let a = 1; in { inherit a; }", "unused-let") == 0);

    // unused-argument: a hint.
    {
        NixLspAnalyzed *doc = Analyze(SV_LIT("{ pkgs, lib }: pkgs"));
        NixDiagnostics ds = Diags(doc);
        const NixDiagnostic *d = Find(&ds, "unused-argument");
        CHECK(d && d->severity == NIX_DIAGNOSTIC_HINT && sv_find(d->message, SV_LIT("'lib'"), 0) != SV_NPOS);
        nix_lsp_diagnostics_free(&ds);
        nix_lsp_document_free(doc);
    }
    CHECK(CountIn("x: 1", "unused-argument") == 1);
    CHECK(CountIn("_: 1", "unused-argument") == 0);

    // unused-with.
    CHECK(CountIn("let a = 1; in with {}; a", "unused-with") == 1);
    CHECK(CountIn("with {}; a", "unused-with") == 0);
    // An inner `with` that catches the name makes the outer one used too: either may supply it.
    CHECK(CountIn("with {}; with {}; a", "unused-with") == 0);

    CHECK(CountIn("let in 1", "empty-let") == 1);
    CHECK(CountIn("rec { a = 1; b = 2; }", "redundant-rec") == 1);
    CHECK(CountIn("rec { a = 1; b = a; }", "redundant-rec") == 0);
    CHECK(CountIn("let { body = 1; }", "deprecated-let") == 1);
    CHECK(CountIn("http://example.org", "url-literal") == 1);
    CHECK(CountIn("\"http://example.org\"", "url-literal") == 0);

    // The linter's line format.
    {
        NixLspAnalyzed *doc = Analyze(SV_LIT("x"));
        NixDiagnostics ds = Diags(doc);
        CHECK(ds.items.len > 0);
        Str formatted = nix_lsp_format_diagnostic(SV_LIT("f.nix"), &ds.items.items[0]);
        CHECK(sv_eq_cstr(str_view(&formatted), "f.nix:1:1: error: undefined variable 'x' [undefined-variable]"));
        str_free(&formatted);
        CHECK(nix_lsp_diagnostic_fails(ds.items.items[0].severity));
        nix_lsp_diagnostics_free(&ds);
        nix_lsp_document_free(doc);
    }
    // A clean file is clean.
    NixLspAnalyzed *doc = Analyze(SV_LIT("{ pkgs ? import <nixpkgs> { } }:\npkgs.mkShell { packages = [ pkgs.hello ]; }"));
    NixDiagnostics ds = Diags(doc);
    CHECK(ds.items.len == 0);
    nix_lsp_diagnostics_free(&ds);
    nix_lsp_document_free(doc);
}

typedef struct Completions {
    StrList labels;
    int replace_start, replace_end;
} Completions;

static void CollectCompletion(NixCompletion item, void *context) {
    Completions *items = context;
    if (items->labels.len == 0) {
        items->replace_start = item.replace_start;
        items->replace_end = item.replace_end;
    }
    strlist_push(&items->labels, item.label);
}

static Completions Complete(const NixLspAnalyzed *doc, int line, int col) {
    Completions result = {0};
    nix_lsp_completions(nix_lsp_document_text(doc), doc->parse, doc->index, line, col, CollectCompletion, &result);
    return result;
}

static bool HasLabel(const Completions *items, const char *label) {
    for (size_t i = 0; i < items->labels.len; ++i) {
        if (sv_eq_cstr(str_view(&items->labels.items[i]), label)) return true;
    }
    return false;
}

static void TestCompletion(void) {
    // Names in scope, innermost first, then builtins and keywords.
    {
        NixLspAnalyzed *doc = Analyze(SV_LIT("let alpha = 1; beta = 2; in al"));
        Completions items = Complete(doc, 0, 30);
        CHECK(HasLabel(&items, "alpha"));
        CHECK(HasLabel(&items, "beta"));
        CHECK(HasLabel(&items, "map"));
        CHECK(HasLabel(&items, "builtins"));
        CHECK(!HasLabel(&items, "attrNames"));  // only builtins.attrNames
        CHECK(items.labels.len && items.replace_start == 28 && items.replace_end == 30);
        strlist_free(&items.labels);
        nix_lsp_document_free(doc);
    }
    {
        NixLspAnalyzed *doc = Analyze(SV_LIT("builtins.at"));
        Completions items = Complete(doc, 0, 11);
        CHECK(HasLabel(&items, "attrNames"));
        CHECK(!HasLabel(&items, "alpha"));
        strlist_free(&items.labels);
        nix_lsp_document_free(doc);
    }
    // The attributes of a let-bound set.
    {
        NixLspAnalyzed *doc = Analyze(SV_LIT("let cfg = { port = 80; host = \"x\"; }; in cfg.po"));
        Completions items = Complete(doc, 0, 47);
        CHECK(HasLabel(&items, "port"));
        CHECK(HasLabel(&items, "host"));
        CHECK(!HasLabel(&items, "map"));
        strlist_free(&items.labels);
        nix_lsp_document_free(doc);
    }
    {
        NixLspAnalyzed *doc = Analyze(SV_LIT("{ pkgs, lib, ... }: p"));
        Completions items = Complete(doc, 0, 21);
        CHECK(HasLabel(&items, "pkgs"));
        strlist_free(&items.labels);
        nix_lsp_document_free(doc);
    }
    // Nothing inside a comment or string.
    {
        NixLspAnalyzed *doc = Analyze(SV_LIT("# ma\n\"ma\""));
        Completions comment = Complete(doc, 0, 4), string = Complete(doc, 1, 3);
        CHECK(comment.labels.len == 0);
        CHECK(string.labels.len == 0);
        strlist_free(&comment.labels);
        strlist_free(&string.labels);
        nix_lsp_document_free(doc);
    }
}

static int Offset(const NixLspAnalyzed *doc, int line, int col) {
    return nix_lsp_offset(nix_lsp_document_text(doc), line, col);
}

static NixHover Hover(const NixLspAnalyzed *doc, int line, int col) {
    return nix_lsp_hover(nix_lsp_document_text(doc), doc->parse, doc->index, Offset(doc, line, col));
}

static NixSignature Signature(const NixLspAnalyzed *doc, int line, int col) {
    return nix_lsp_signature_at(nix_lsp_document_text(doc), doc->parse, doc->index, Offset(doc, line, col));
}

static bool HasText(const Str *text, StrView part) {
    return sv_find(str_view(text), part, 0) != SV_NPOS;
}

static void TestHoverAndSignature(void) {
    {
        NixLspAnalyzed *doc = Analyze(SV_LIT("let\n  # The port.\n  port = 80;\nin port"));
        NixHover hover = Hover(doc, 3, 4);
        CHECK(hover.found);
        CHECK(HasText(&hover.markdown, SV_LIT("port = 80")));
        CHECK(HasText(&hover.markdown, SV_LIT("The port.")));
        str_free(&hover.markdown);
        nix_lsp_document_free(doc);
    }
    {
        NixLspAnalyzed *doc = Analyze(SV_LIT("map (x: x) [ ]"));
        NixHover hover = Hover(doc, 0, 1);
        CHECK(hover.found && HasText(&hover.markdown, SV_LIT("builtins.map f list")));
        str_free(&hover.markdown);
        nix_lsp_document_free(doc);
    }
    {
        NixLspAnalyzed *doc = Analyze(SV_LIT("builtins.attrNames { }"));
        NixHover hover = Hover(doc, 0, 12);
        CHECK(hover.found && HasText(&hover.markdown, SV_LIT("builtins.attrNames set")));
        str_free(&hover.markdown);
        nix_lsp_document_free(doc);
    }
    {
        NixLspAnalyzed *doc = Analyze(SV_LIT("with { a = 1; }; a"));
        NixHover hover = Hover(doc, 0, 17);
        CHECK(hover.found && HasText(&hover.markdown, SV_LIT("with")) && HasText(&hover.markdown, SV_LIT("= `1`")));
        str_free(&hover.markdown);
        nix_lsp_document_free(doc);
    }
    {
        NixLspAnalyzed *doc = Analyze(SV_LIT("map (x: x) "));
        NixSignature signature = Signature(doc, 0, 11);
        CHECK(signature.found && signature.active_param == 1 && signature.params.len == 2);
        nix_lsp_signature_free(&signature);
        nix_lsp_document_free(doc);
    }
    {
        NixLspAnalyzed *doc = Analyze(SV_LIT("let f = a: { b, c ? 1 }: a; in f 1 "));
        NixSignature signature = Signature(doc, 0, 35);
        CHECK(signature.found && signature.active_param == 1);
        CHECK(signature.params.len == 2 && sv_eq_cstr(str_view(&signature.params.items[1]), "{ b, c ? … }"));
        nix_lsp_signature_free(&signature);
        nix_lsp_document_free(doc);
    }
}

static NixOccurrences Rename(const NixLspAnalyzed *doc, int line, int col, const char *name, Str *error) {
    NixLspText text = nix_lsp_document_text(doc);
    return nix_lsp_rename(doc->index, doc->parse->root, Offset(doc, line, col), sv_from_cstr(name),
                          text.line_starts, text.line_count, error);
}

static bool RenameFails(const NixLspAnalyzed *doc, int line, int col, const char *name) {
    Str error = STR_INIT;
    NixOccurrences edits = Rename(doc, line, col, name, &error);
    const bool failed = error.len > 0;
    nix_lsp_occurrences_free(&edits);
    str_free(&error);
    return failed;
}

static void TestNavigation(void) {
    NixLspAnalyzed *doc = Analyze(SV_LIT("let\n  a = 1;\n  b = a + a;\nin b"));
    {
        NixOccurrences defs = nix_lsp_definition(doc->index, doc->parse->root, Offset(doc, 2, 6));
        CHECK(defs.len == 1 && defs.items[0].start == Offset(doc, 1, 2));
        nix_lsp_occurrences_free(&defs);
    }
    {
        NixOccurrences refs = nix_lsp_references(doc->index, doc->parse->root, Offset(doc, 1, 2));
        CHECK(refs.len == 3);
        CHECK(refs.items[0].declaration);
        nix_lsp_occurrences_free(&refs);
    }
    {
        NixRenameTarget target = nix_lsp_prepare_rename(doc->index, doc->parse->root, Offset(doc, 2, 6));
        CHECK(target.found && sv_eq_cstr(target.name, "a"));
        Str error = STR_INIT;
        NixOccurrences edits = Rename(doc, 2, 6, "z", &error);
        CHECK(!error.len && edits.len == 3);
        nix_lsp_occurrences_free(&edits);
        str_free(&error);
        CHECK(RenameFails(doc, 2, 6, "b"));
        CHECK(RenameFails(doc, 2, 6, "if"));
    }
    nix_lsp_document_free(doc);
    // A formal's name is its callers' too.
    doc = Analyze(SV_LIT("{ x }: x"));
    CHECK(RenameFails(doc, 0, 7, "y"));
    nix_lsp_document_free(doc);
    // Renaming must not capture a `with` name.
    doc = Analyze(SV_LIT("let a = 1; in with {}; [ a b ]"));
    CHECK(RenameFails(doc, 0, 4, "b"));
    nix_lsp_document_free(doc);
    // Definition of an attribute of a known set.
    doc = Analyze(SV_LIT("let s = { k = 1; }; in s.k"));
    NixOccurrences defs = nix_lsp_definition(doc->index, doc->parse->root, Offset(doc, 0, 25));
    CHECK(defs.len == 1 && defs.items[0].start == Offset(doc, 0, 10));
    nix_lsp_occurrences_free(&defs);
    nix_lsp_document_free(doc);
}

static void TestOutline(void) {
    NixLspAnalyzed *doc = Analyze(SV_LIT("{ pkgs }:\n{\n  name = \"x\";\n  meta = {\n    license = 1;\n  };\n  "
                                        "inherit (pkgs) hello;\n}"));
    NixOutline outline = nix_lsp_outline(nix_lsp_document_text(doc), doc->parse->root);
    const NixOutlineSymbol *symbols = outline.symbols.items;
    CHECK(outline.symbols.len == 4);
    CHECK(sv_eq_cstr(symbols[0].name, "name") && symbols[0].kind == 15);  // String
    CHECK(sv_eq_cstr(symbols[1].name, "meta") && symbols[1].kind == 19);  // Object
    CHECK(sv_eq_cstr(symbols[2].name, "license") && symbols[2].parent == 1);
    CHECK(sv_eq_cstr(symbols[3].name, "hello") && sv_eq_cstr(symbols[3].detail, "inherit (pkgs)"));
    NixFoldRanges folds = nix_lsp_folds(nix_lsp_document_text(doc), doc->parse);
    CHECK(folds.len == 2);
    CHECK(folds.items[0].start_line == 1 && folds.items[0].end_line == 6);
    nix_lsp_folds_free(&folds);
    nix_lsp_outline_free(&outline);
    nix_lsp_document_free(doc);
}

static NixFormatEdit Format(StrView source) {
    NixLspLines lines = nix_lsp_split_lines(source);
    NixFormatEdit edit = nix_lsp_format_edit(lines.items, lines.len, 100);
    array_free(&lines);
    return edit;
}

static void TestFormat(void) {
    NixFormatEdit edit = Format(SV_LIT("{a=1;}"));
    CHECK(!edit.error.len && edit.changed && sv_eq_cstr(str_view(&edit.new_text), "{ a = 1; }\n"));
    nix_lsp_format_edit_free(&edit);
    edit = Format(SV_LIT("{ a = 1; }\n"));
    CHECK(!edit.changed && !edit.error.len);
    nix_lsp_format_edit_free(&edit);
    edit = Format(SV_LIT("{ a = "));
    CHECK(edit.error.len > 0);
    nix_lsp_format_edit_free(&edit);
}

static void TestRobustness(void) {
    // Every prefix of a realistic file analyses without crashing, and every query works on it.
    const StrView source = SV_LIT(
        "{ lib, stdenv, fetchurl, ... }:\n"
        "let\n"
        "  version = \"1.0\";\n"
        "  src = fetchurl { url = \"https://x/${version}.tar.gz\"; sha256 = \"\"; };\n"
        "in stdenv.mkDerivation rec {\n"
        "  pname = \"x\";\n"
        "  inherit version src;\n"
        "  buildPhase = ''\n"
        "    make ${lib.optionalString true \"-j\"}\n"
        "  '';\n"
        "  meta = with lib; { license = licenses.mit; };\n"
        "}\n");
    for (size_t n = 0; n <= source.len; ++n) {
        NixLspAnalyzed *doc = Analyze(sv_sub(source, 0, n));
        NixLspText text = nix_lsp_document_text(doc);
        int line, col;
        nix_lsp_position(text, (int)text.source.len, &line, &col);
        NixDiagnostics ds = Diags(doc);
        Completions completions = Complete(doc, line, col);
        NixHover hover = Hover(doc, line, col);
        NixSignature signature = Signature(doc, line, col);
        NixOutline outline = nix_lsp_outline(text, doc->parse->root);
        NixFoldRanges folds = nix_lsp_folds(text, doc->parse);
        nix_lsp_folds_free(&folds);
        nix_lsp_outline_free(&outline);
        nix_lsp_signature_free(&signature);
        str_free(&hover.markdown);
        strlist_free(&completions.labels);
        nix_lsp_diagnostics_free(&ds);
        nix_lsp_document_free(doc);
    }
    CHECK(CountIn(source.ptr, "syntax-error") == 0);
}

int main(void) {
    TestParseErrors();
    TestDiagnostics();
    TestCompletion();
    TestHoverAndSignature();
    TestNavigation();
    TestOutline();
    TestFormat();
    TestRobustness();
    printf("nix_lsp_test: %d checks passed\n", g_checks);
    return 0;
}
