// Windowless tests for the native GAP language-server document API.
#include <stdio.h>
#include <stdlib.h>

#include "gap_lsp_document.h"
#include "gap_lsp_names.h"

static int checks;

static void check(bool ok, const char *expr, int line) {
    checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(expr) check((expr), #expr, __LINE__)

typedef struct Diagnostics {
    int total, syntax, unbound;
    bool first_syntax;
    int first_line, first_severity;
} Diagnostics;

static void collect_diagnostic(void *ctx, GapNativeDiagnostic d) {
    Diagnostics *out = ctx;
    bool syntax = sv_eq_cstr(d.code, "syntax-error");
    if (out->total++ == 0) {
        out->first_syntax = syntax;
        out->first_line = d.range.line;
        out->first_severity = d.severity;
    }
    out->syntax += syntax;
    out->unbound += sv_eq_cstr(d.code, "unbound-global");
}

static Diagnostics diagnostics(const GapLspDocument *doc) {
    Diagnostics out = {0};
    gap_document_diagnostics(doc, collect_diagnostic, &out);
    return out;
}

typedef struct DiagnosticMatch {
    const char *code, *part;
    int line;
    bool found;
} DiagnosticMatch;

static void match_diagnostic(void *ctx, GapNativeDiagnostic d) {
    DiagnosticMatch *match = ctx;
    if (d.range.line == match->line && sv_eq_cstr(d.code, match->code) &&
        sv_find(d.message, sv_from_cstr(match->part), 0) != SV_NPOS) match->found = true;
}

static bool has_diag(const GapLspDocument *doc, const char *code, int line, const char *part) {
    DiagnosticMatch match = {.code = code, .part = part, .line = line};
    gap_document_diagnostics(doc, match_diagnostic, &match);
    return match.found;
}

static int count_unbound(GapLspDocument *doc) {
    int count = diagnostics(doc).unbound;
    gap_document_free(doc);
    return count;
}

static bool contains_package_helper(const void *ctx, StrView name) {
    (void)ctx;
    return sv_eq_cstr(name, "PkgHelper");
}

typedef struct Completions {
    const char *label;
    bool found, first_matches;
    int count, start, end;
} Completions;

static void collect_completion(void *ctx, GapNativeCompletion item) {
    Completions *out = ctx;
    bool matches = sv_eq_cstr(item.label, out->label);
    if (out->count++ == 0) {
        out->first_matches = matches;
        out->start = item.start;
        out->end = item.end;
    }
    out->found |= matches;
}

static Completions completions(const GapLspDocument *doc, int line, int col, const char *label) {
    Completions out = {.label = label};
    gap_document_complete(doc, line, col, collect_completion, &out);
    return out;
}

typedef struct Ranges {
    int count;
    GapNativeRange first, second;
} Ranges;

static void collect_range(void *ctx, GapNativeRange range) {
    Ranges *out = ctx;
    if (out->count == 0) out->first = range;
    if (out->count == 1) out->second = range;
    out->count++;
}

static void collect_reference(void *ctx, GapNativeRange range, bool definition) {
    (void)definition;
    collect_range(ctx, range);
}

static void check_symbol(void *ctx, GapNativeSymbol symbol) {
    int *count = ctx;
    switch ((*count)++) {
    case 0: CHECK(sv_eq_cstr(symbol.name, "Weight") && symbol.kind == 7); break;
    case 1:
        CHECK(sv_eq_cstr(symbol.name, "Weight") && symbol.kind == 6 &&
              sv_eq_cstr(symbol.detail, "for a list"));
        break;
    case 2: CHECK(sv_eq_cstr(symbol.name, "Limit") && symbol.kind == 13); break;
    }
}

typedef struct Folds {
    bool comment, function, if_branch, else_branch;
} Folds;

static void collect_fold(void *ctx, GapNativeFold fold) {
    Folds *out = ctx;
    if (fold.comment && fold.start == 0 && fold.end == 1) out->comment = true;
    if (fold.start == 4 && fold.end == 10) out->function = true;
    if (fold.start == 5 && fold.end == 6) out->if_branch = true;
    if (fold.start == 7 && fold.end == 8) out->else_branch = true;
}

static bool contains(const Str *text, const char *part) {
    return sv_find(str_view(text), sv_from_cstr(part), 0) != SV_NPOS;
}

static bool format(StrView text, GapLspFormatEdit *edit, Str *error) {
    GapLspDocument *doc = gap_document_analyze(text, NULL);
    bool changed = gap_document_format(doc, edit, error);
    gap_document_free(doc);
    return changed;
}

static void TestSyntax(void) {
    // GAP's own first error, worded and placed as GAP reports it.
    GapLspDocument *doc = gap_document_analyze(SV_LIT("x := 1;\ny := ;\nz := 2;"), NULL);
    Diagnostics ds = diagnostics(doc);
    CHECK(ds.syntax == 1);
    CHECK(ds.first_syntax && ds.first_line == 1 && ds.first_severity == 1);
    GapLspDocument *clean = gap_document_analyze(SV_LIT("f := function(x) return x; end;"), NULL);
    CHECK(diagnostics(clean).total == 0);
    gap_document_free(clean);
    gap_document_free(doc);
}

static void TestUnboundGlobals(void) {
    // The cases checked against GAP 4.15's own "Syntax warning: Unbound global variable".
    GapLspDocument *doc = gap_document_analyze(SV_LIT("f := function(n)\n"
                                     "  local a;\n"
                                     "  yy := 3;\n"
                                     "  a := Lenght(n);\n"
                                     "  return a + Length(n) + zz;\n"
                                     "end;\n"
                                     "h := function() return Foo; end;\n"
                                     "Foo := 1;\n"
                                     "g := function() if IsBound(q1) then Unbind(q2); fi; return f; end;\n"
                                     "k := function() return k; end;\n"
                                     "DeclareGlobalFunction(\"Zap\");\n"
                                     "m := function() return [Zap, Size, \\<]; end;"), NULL);
    Diagnostics ds = diagnostics(doc);
    CHECK(has_diag(doc, "unbound-global", 2, "'yy'"));
    CHECK(has_diag(doc, "unbound-global", 2, "not declared local"));
    CHECK(has_diag(doc, "unbound-global", 3, "'Lenght'"));
    CHECK(has_diag(doc, "unbound-global", 4, "'zz'"));
    CHECK(has_diag(doc, "unbound-global", 6, "bound later, at line 8"));
    CHECK(has_diag(doc, "unbound-global", 8, "'q2'"));
    CHECK(!has_diag(doc, "unbound-global", 8, "'q1'"));  // IsBound's operand is exempt
    CHECK(!has_diag(doc, "unbound-global", 9, ""));      // the assignment's own target
    CHECK(!has_diag(doc, "unbound-global", 11, ""));     // declared in an earlier statement; `\<`
    CHECK(ds.unbound == 5);
    // At the top level nothing is reported: GAP only warns inside functions.
    CHECK(count_unbound(gap_document_analyze(SV_LIT("x := undefined1 + 1;"), NULL)) == 0);
    // A name the package binds elsewhere counts as bound.
    GapDocumentOptions o = {.contains = contains_package_helper};
    CHECK(count_unbound(gap_document_analyze(SV_LIT("f := function() return PkgHelper; end;"), &o)) == 0);
    CHECK(count_unbound(gap_document_analyze(SV_LIT("f := function() return PkgHelper; end;"), NULL)) == 1);
    // HasX / SetX come with an attribute X declared elsewhere.
    CHECK(count_unbound(gap_document_analyze(SV_LIT("f := function() return [HasPkgHelper, SetPkgHelper]; end;"), &o)) == 0);
    o.opaque = true;
    CHECK(count_unbound(gap_document_analyze(SV_LIT("f := function() return Nope; end;"), &o)) == 0);
    // A short lowercase name a package leaves bound at start-up is still reported.
    CHECK(count_unbound(gap_document_analyze(SV_LIT("f := function() return x; end;"), NULL)) == 1);
    gap_document_free(doc);
}

static void check_unused_local(void *ctx, GapNativeDiagnostic d) {
    (void)ctx;
    if (sv_eq_cstr(d.code, "unused-local")) CHECK(d.unnecessary && d.severity == 4);
}

static void TestLocals(void) {
    GapLspDocument *doc = gap_document_analyze(SV_LIT("f := function(p)\n"
                                     "  local a, b, c, d, i;\n"
                                     "  b := 1;\n"
                                     "  for i in [1..3] do od;\n"
                                     "  d := function() return c + p; end;\n"
                                     "  return d;\n"
                                     "end;"), NULL);
    gap_document_diagnostics(doc, check_unused_local, NULL);
    CHECK(has_diag(doc, "unused-local", 1, "'a' is never used"));
    CHECK(has_diag(doc, "unused-local", 1, "'b' is assigned but never read"));
    CHECK(has_diag(doc, "unassigned-local", 1, "'c'"));  // read (in a closure) but never assigned
    CHECK(!has_diag(doc, "unused-local", 1, "'d'") && !has_diag(doc, "unused-local", 1, "'i'"));
    gap_document_free(doc);
}

static void TestCompletion(void) {
    // Parameters, locals (also inside a statement that does not parse yet), keywords, file globals,
    // GAP's documented names.
    GapLspDocument *doc = gap_document_analyze(SV_LIT("MyHelper := function(alpha) return 1; end;\n"
                                     "f := function(arg1)\n"
                                     "  local albert;\n"
                                     "  al\n"), NULL);
    Completions items = completions(doc, 3, 4, "albert");
    CHECK(items.found && !completions(doc, 3, 4, "alpha").found);
    CHECK(items.first_matches && items.start == 2 && items.end == 4);
    CHECK(completions(doc, 3, 4, "albert").found);
    gap_document_free(doc);

    doc = gap_document_analyze(SV_LIT("x := MyH;\nMyHelper := 1;\ny := Leng;\nr := rec(field1 := 1);\nr.fi;"), NULL);
    CHECK(completions(doc, 0, 8, "MyHelper").found);
    CHECK(completions(doc, 2, 9, "Length").found);
    CHECK(completions(doc, 4, 4, "field1").found && !completions(doc, 4, 4, "Length").found);
    gap_document_free(doc);

    // Nothing inside a comment or a string.
    doc = gap_document_analyze(SV_LIT("# Leng\ns := \"Leng\";"), NULL);
    CHECK(completions(doc, 0, 6, "").count == 0 && completions(doc, 1, 10, "").count == 0);
    gap_document_free(doc);
}

static void TestHoverSignature(void) {
    GapLspDocument *doc = gap_document_analyze(SV_LIT("## Doubles x.\n"
                                     "Twice := function(x, y) local z; z := x; return 2*z; end;\n"
                                     "Print(Twice(1, 2), Size(G));"), NULL);
    GapNativeHover h = gap_document_hover(doc, 2, 7);
    CHECK(h.text.len && contains(&h.text, "Twice := function( x, y )") && contains(&h.text, "Doubles x."));
    str_free(&h.text);
    h = gap_document_hover(doc, 1, 33);
    CHECK(h.text.len && contains(&h.text, "local z") && contains(&h.text, "`Twice`"));
    str_free(&h.text);
    h = gap_document_hover(doc, 2, 21);
    CHECK(h.text.len && contains(&h.text, "Size(") && contains(&h.text, "attribute"));
    str_free(&h.text);

    GapNativeSignature signature = gap_document_signature(doc, 2, 15);
    CHECK(sv_eq_cstr(str_view(&signature.label), "Twice( x, y )") &&
          signature.active_param == 1 && signature.params.len == 2);
    gap_lsp_signature_free(&signature);
    signature = gap_document_signature(doc, 2, 24);
    CHECK(sv_starts_with(str_view(&signature.label), SV_LIT("Size(")));
    gap_lsp_signature_free(&signature);
    gap_document_free(doc);
}

static void TestNavigation(void) {
    GapLspDocument *doc = gap_document_analyze(SV_LIT("DeclareGlobalFunction(\"Foo\");\n"
                                     "InstallGlobalFunction(Foo, function(n)\n"
                                     "  local acc;\n"
                                     "  acc := n;\n"
                                     "  return acc + Foo(n - 1);\n"
                                     "end);"), NULL);
    // A local: its declaration; all of its uses.
    Ranges def = {0}, refs = {0};
    gap_document_definition(doc, 4, 10, collect_range, &def);
    CHECK(def.count == 1 && def.first.line == 2 && def.first.col == 8);
    gap_document_references(doc, 3, 2, collect_reference, &refs);
    CHECK(refs.count == 3);
    // A global: the declaration's string and the Install call.
    def = (Ranges){0};
    refs = (Ranges){0};
    gap_document_definition(doc, 4, 16, collect_range, &def);
    CHECK(def.count == 2 && def.first.line == 0 && def.first.col == 23 && def.second.line == 1);
    gap_document_references(doc, 4, 16, collect_reference, &refs);
    CHECK(refs.count == 3);

    // Rename a global defined here: the string's contents too.
    Str error = {0};
    Ranges edits = {0};
    CHECK(gap_document_rename(doc, 1, 23, SV_LIT("Bar"), collect_range, &edits, &error) &&
          error.len == 0 && edits.count == 3);
    CHECK(edits.first.line == 0 && edits.first.col == 23 && edits.first.end_col == 26);
    // Rename a local; refuse a clash and a non-identifier; refuse a library name.
    edits = (Ranges){0};
    CHECK(gap_document_rename(doc, 2, 8, SV_LIT("total"), collect_range, &edits, &error) && edits.count == 3);
    edits = (Ranges){0};
    CHECK(!gap_document_rename(doc, 2, 8, SV_LIT("n"), collect_range, &edits, &error) &&
          edits.count == 0 && error.len);
    str_free(&error);
    CHECK(!gap_document_rename(doc, 2, 8, SV_LIT("end"), collect_range, &edits, &error) &&
          edits.count == 0 && error.len);
    str_free(&error);
    GapLspDocument *lib = gap_document_analyze(SV_LIT("x := Size(G);"), NULL);
    CHECK(!gap_document_prepare_rename(lib, 0, 6).found);
    GapNativeRenameTarget target = gap_document_prepare_rename(doc, 2, 9);
    CHECK(target.found && sv_eq_cstr(target.placeholder, "acc"));
    gap_document_free(lib);
    gap_document_free(doc);
}

static void TestSymbolsFolds(void) {
    GapLspDocument *doc = gap_document_analyze(SV_LIT("#############\n"
                                     "## header\n"
                                     "DeclareAttribute(\"Weight\", IsObject);\n"
                                     "InstallMethod(Weight, \"for a list\", [IsList],\n"
                                     "function(l)\n"
                                     "  if l = [] then\n"
                                     "    return 0;\n"
                                     "  else\n"
                                     "    return 1;\n"
                                     "  fi;\n"
                                     "end);\n"
                                     "Limit := 10;"), NULL);
    int symbols = 0;
    gap_document_symbols(doc, check_symbol, &symbols);
    CHECK(symbols == 3);
    Folds folds = {0};
    gap_document_folds(doc, collect_fold, &folds);
    CHECK(folds.comment && folds.function && folds.if_branch && folds.else_branch);
    gap_document_free(doc);
}

static void TestFormatEdits(void) {
    Str error = {0};
    GapLspFormatEdit edit = {0};
    CHECK(format(SV_LIT("f := function()\nreturn 1;\nend;"), &edit, &error) &&
          error.len == 0 && edit.line == 1 && sv_eq_cstr(str_view(&edit.text), "    return 1;\n"));
    str_free(&edit.text);
    CHECK(!format(SV_LIT("f := function()\n    return 1;\nend;"), &edit, &error));
    CHECK(!format(SV_LIT("x := ;"), &edit, &error) && error.len);
    str_free(&error);
}

static void TestTopLevelNames(void) {
    StrList names = gap_lsp_top_level_names(SV_LIT("DeclareProperty(\"IsNice\", IsGroup);\nx := 1;\n"
                                                  "f := function() local y; y := 2; end;\n"
                                                  "DeclareAutoreadableVariables(\"pkg\", \"f.g\", [\"T1\", \"T2\"]);"));
    const char *want[] = {"HasIsNice", "IsNice", "SetIsNice", "T1", "T2", "f", "x"};
    bool equal = names.len == sizeof(want) / sizeof(want[0]);
    for (size_t i = 0; equal && i < names.len; i++) equal = sv_eq_cstr(str_view(&names.items[i]), want[i]);
    CHECK(equal);
    strlist_free(&names);
}

static void count_symbol(void *ctx, GapNativeSymbol symbol) {
    (void)symbol;
    (*(int *)ctx)++;
}

static void TestRobustness(void) {
    // Every query on every prefix of a file must not crash.
    const char src[] =
        "#############################################################################\n"
        "##\n"
        "#M  Weight( <l> )\n"
        "##\n"
        "DeclareAttribute( \"Weight\", IsList );\n"
        "InstallMethod( Weight, \"for a list\", [ IsList ],\n"
        "    function( l )\n"
        "    local s, x, f;\n"
        "    s := 0;\n"
        "    for x in l do\n"
        "        if IsInt( x ) then s := s + x; elif IsBound( x.w ) then s := s + x!.w; else continue; fi;\n"
        "    od;\n"
        "    f := {a, b} -> a + b;\n"
        "    repeat s := s - 1; until s < 10 or not s mod 2 = 0;\n"
        "    atomic readwrite l do s := Length( l ); od;\n"
        "    Info( InfoWarning, 1, \"done\" ); Assert( 0, s >= 0 );\n"
        "    return rec( total := s, (\"a\") := [ 1 .. 3 ], p := (1,2)(3,4), q := List( l, y -> y^2 : opt ) );\n"
        "    end );\n"
        "g := atomic function( readonly a ) return a[1]{[1]}; end;\n"
        "s := \"\"\"multi\nline\"\"\";\n";
    int last = 0, col = 0;
    for (size_t n = 0; n < sizeof(src); n++) {
        GapLspDocument *doc = gap_document_analyze((StrView){src, n}, NULL);
        diagnostics(doc);
        completions(doc, last, col, "");
        GapNativeHover hover = gap_document_hover(doc, last, col);
        str_free(&hover.text);
        GapNativeSignature signature = gap_document_signature(doc, last, col);
        gap_lsp_signature_free(&signature);
        int symbols = 0;
        gap_document_symbols(doc, count_symbol, &symbols);
        Folds folds = {0};
        gap_document_folds(doc, collect_fold, &folds);
        Ranges ranges = {0};
        gap_document_definition(doc, last, col, collect_range, &ranges);
        gap_document_references(doc, last, col, collect_reference, &ranges);
        gap_document_prepare_rename(doc, last, col);
        Str error = {0};
        gap_document_rename(doc, last, col, SV_LIT("zz"), collect_range, &ranges, &error);
        str_free(&error);
        GapLspFormatEdit edit = {0};
        gap_document_format(doc, &edit, &error);
        str_free(&edit.text);
        str_free(&error);
        for (int line = 0; line <= last; line++) {
            hover = gap_document_hover(doc, line, 5);
            str_free(&hover.text);
            completions(doc, line, 3, "");
        }
        if (src[n] == '\n') {
            last++;
            col = 0;
        } else {
            col++;
        }
        gap_document_free(doc);
    }
    GapLspDocument *doc = gap_document_analyze((StrView){src, sizeof(src) - 1}, NULL);
    Diagnostics full = diagnostics(doc);
    CHECK(full.syntax == 0 && full.unbound == 0);
    gap_document_free(doc);
}

int main(void) {
    TestSyntax();
    TestUnboundGlobals();
    TestLocals();
    TestCompletion();
    TestHoverSignature();
    TestNavigation();
    TestSymbolsFolds();
    TestFormatEdits();
    TestTopLevelNames();
    TestRobustness();
    printf("gap_lsp_test: %d checks passed\n", checks);
    return 0;
}
