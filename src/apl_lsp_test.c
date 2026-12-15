// Windowless tests for the APL language server and its formatter.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apl_lsp.h"
#include "apl_lsp_index.h"
#include "apl_lsp_vocab.h"

static int g_checks;

static void Check(bool ok, const char *expr, int line) {
    g_checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) Check((c), #c, __LINE__)

/* Keep test results alive until the end of each case, including those used
 * directly in CHECK expressions or superseded by the next query. */
typedef struct CleanupEntry { void *pointer; void (*free)(void *); } CleanupEntry;
static ARRAY(CleanupEntry) cleanup;

static void Keep(void *pointer, void (*release)(void *)) {
    if (pointer) array_push(&cleanup, ((CleanupEntry){pointer, release}));
}

static void Cleanup(void) {
    while (cleanup.len) {
        const CleanupEntry entry = cleanup.items[--cleanup.len];
        entry.free(entry.pointer);
    }
    array_free(&cleanup);
}

static StrView ViewStr(Str s) { return str_view(&s); }
static StrView ViewBorrowed(StrView s) { return s; }
#define View(value) _Generic((value), Str: ViewStr, StrView: ViewBorrowed, default: sv_from_cstr)(value)
#define Eq(value, literal) sv_eq_cstr(View(value), (literal))
#define Has(value, literal) (sv_find(View(value), SV_LIT(literal), 0) != SV_NPOS)

static Str KeepStr(Str str) {
    Keep(str.ptr, free);
    return str;
}

static StrList L(const char *text) {
    StrList lines = apl_split_lines(sv_from_cstr(text));
    Keep(lines.items, free);
    for (size_t i = 0; i < lines.len; i++) KeepStr(lines.items[i]);
    return lines;
}

static StrView *LineViews(StrList lines) {
    StrView *views = malloc(lines.len * sizeof(*views));
    if (!views && lines.len) abort();
    for (size_t i = 0; i < lines.len; i++) views[i] = str_view(&lines.items[i]);
    return views;
}

static void FreeAnalysis(void *ptr) { apl_lsp_analysis_free(ptr); }

static AplAnalysis *Analyze(StrList lines, const char *path) {
    StrView *views = LineViews(lines);
    AplAnalysis *doc = apl_lsp_analyze(views, lines.len, sv_from_cstr(path));
    free(views);
    Keep(doc, FreeAnalysis);
    return doc;
}

static AplTokens Lex(const char *line) {
    AplTokens tokens = apl_lex_line(sv_from_cstr(line));
    Keep(tokens.items, free);
    return tokens;
}

typedef struct P { int line, col; } P;

// The position of the nth occurrence of needle, plus offset bytes.
static P Find(StrList lines, const char *needle, int nth, int offset) {
    for (size_t li = 0; li < lines.len; li++) {
        size_t from = 0;
        while (true) {
            const size_t at = sv_find(str_view(&lines.items[li]), sv_from_cstr(needle), from);
            if (at == SV_NPOS) break;
            if (nth-- == 0) return (P){(int)li, (int)at + offset};
            from = at + 1;
        }
    }
    fprintf(stderr, "needle not found: %s\n", needle);
    abort();
}

typedef struct DiagnosticList { const AplAnalysisDiagnostic *items; size_t len; } DiagnosticList;
typedef struct DefinitionList { const AplAnalysisDefinition *items; size_t len; } DefinitionList;
typedef struct FoldList { const AplAnalysisFold *items; size_t len; } FoldList;

static DiagnosticList Diagnostics(const AplAnalysis *doc) {
    return (DiagnosticList){doc->diagnostics.items, doc->diagnostics.len};
}

static DefinitionList Definitions(const AplAnalysisDefinition *defs, size_t count) {
    return (DefinitionList){defs, count};
}

static FoldList Folds(const AplAnalysis *doc) { return (FoldList){doc->folds.items, doc->folds.len}; }

static bool HasCode(DiagnosticList diagnostics, const char *code, int line) {
    for (size_t i = 0; i < diagnostics.len; i++) {
        const AplAnalysisDiagnostic *d = &diagnostics.items[i];
        if (!strcmp(d->code, code) && (line < 0 || d->range.line == line)) return true;
    }
    return false;
}

static Str FormatDiagnostic(const char *path, const AplAnalysisDiagnostic *d) {
    return KeepStr(apl_lsp_format_diagnostic(sv_from_cstr(path), d->range.line, d->range.col, d->severity,
                                            str_view(&d->message), sv_from_cstr(d->code)));
}

typedef struct Workspace {
    const AplResolveDocument *items[8];
    size_t len;
} Workspace;

static void WorkspaceAdd(Workspace *ws, const AplAnalysis *doc) {
    if (ws->len == sizeof(ws->items) / sizeof(ws->items[0])) abort();
    ws->items[ws->len++] = &doc->resolve_view;
}

static AplAnalysisHover Hover(const AplAnalysis *doc, int row, int col, const Workspace *ws) {
    AplAnalysisHover hover = apl_lsp_hover(doc, ws ? ws->items : NULL, ws ? ws->len : 0, row, col);
    KeepStr(hover.text);
    return hover;
}

static Str DocFor(const char *name, const AplAnalysis *doc, const Workspace *ws) {
    return KeepStr(apl_lsp_doc_for(sv_from_cstr(name), doc, ws ? ws->items : NULL, ws ? ws->len : 0));
}

static AplQueryCompletions Complete(const AplAnalysis *doc, int row, int col, const Workspace *ws) {
    AplQueryCompletions result = apl_lsp_completions_at(doc, ws ? ws->items : NULL, ws ? ws->len : 0, row, col);
    Keep(result.items.items, free);
    for (size_t i = 0; i < result.items.len; i++) {
        const AplBuiltinCompletion *item = &result.items.items[i];
        KeepStr(item->label);
        KeepStr(item->insert_text);
        KeepStr(item->filter_text);
        KeepStr(item->detail);
        KeepStr(item->documentation);
    }
    return result;
}

static const AplBuiltinCompletion *Item(AplQueryCompletions result, const char *label) {
    for (size_t i = 0; i < result.items.len; i++) {
        if (Eq(result.items.items[i].label, label)) return &result.items.items[i];
    }
    return NULL;
}

static AplQuerySignature Signature(const AplAnalysis *doc, int row, int col, const Workspace *ws) {
    AplQuerySignature signature = apl_lsp_signature_at(doc, ws ? ws->items : NULL, ws ? ws->len : 0, row, col);
    KeepStr(signature.signature.label);
    return signature;
}

static AplQueryLocations Definition(const AplAnalysis *doc, int row, int col, const Workspace *ws) {
    AplQueryLocations result = apl_lsp_definition_at(doc, ws ? ws->items : NULL, ws ? ws->len : 0, row, col);
    Keep(result.items, free);
    return result;
}

static AplQueryReferences References(const AplAnalysis *doc, int row, int col) {
    AplQueryReferences result = apl_lsp_references_at(doc, row, col);
    Keep(result.items, free);
    return result;
}

static AplQueryRenameTarget PrepareRename(const AplAnalysis *doc, int row, int col) {
    return apl_lsp_prepare_rename(doc, row, col);
}

static AplQueryRename Rename(const AplAnalysis *doc, int row, int col, const char *name) {
    AplQueryRename rename = apl_lsp_rename_at(doc, row, col, sv_from_cstr(name));
    Keep(rename.ranges.items, free);
    KeepStr(rename.error);
    return rename;
}

static AplOutline Outline(const AplAnalysis *doc) {
    AplOutline outline = apl_lsp_outline(&doc->resolve_view);
    Keep(outline.items, free);
    return outline;
}

static AplLspFormatEdit Format(StrList lines) {
    StrView *views = LineViews(lines);
    AplLspFormatEdit edit = apl_lsp_format_edit(views, lines.len, 100);
    free(views);
    KeepStr(edit.new_text);
    KeepStr(edit.error);
    return edit;
}

// --- a datamunge-like namespace, as the Rosetta APL backend generates -------------------

static const char *const kBinding =
    ":Namespace datamunge\n"                            // 0
    "⍝ Bindings to the datamunge C++ library.\n"        // 1
    "\n"                                                // 2
    "    ∇ R←A Add B;T\n"                               // 3
    "    ⍝ Adds two arrays elementwise.\n"              // 4
    "    ⍝\n"                                           // 5
    "    ⍝ **Parameters**\n"                            // 6
    "    ⍝ - `A`: left array\n"                         // 7
    "    ⍝ - `B`: right array\n"                        // 8
    "      T←A\n"                                       // 9
    "      R←T+B\n"                                     // 10
    "    ∇\n"                                           // 11
    "\n"                                                // 12
    "    ⍝ The mean of a vector.\n"                     // 13
    "    Mean←{(+/⍵)÷≢⍵}\n"                             // 14
    "\n"                                                // 15
    "    :Namespace Tensor\n"                           // 16
    "        ∇ R←zeros Shape\n"                         // 17
    "        ⍝ A tensor of zeros.\n"                    // 18
    "          R←Shape⍴0\n"                             // 19
    "        ∇\n"                                       // 20
    "    :EndNamespace\n"                               // 21
    "\n"                                                // 22
    "    Version←'0.0.1' ⍝ the library version\n"       // 23
    ":EndNamespace\n";                                  // 24

static void TestLexer(void) {
    AplTokens t = Lex("x←¯1.5E¯3 1J¯2 'it''s' ⍝ c");
    CHECK(t.len == 6);
    CHECK(t.items[0].kind == APL_TOK_NAME && t.items[1].kind == APL_TOK_ASSIGN);
    CHECK(t.items[2].kind == APL_TOK_NUMBER && Eq(t.items[2].text, "¯1.5E¯3"));
    CHECK(t.items[3].kind == APL_TOK_NUMBER && Eq(t.items[3].text, "1J¯2"));
    CHECK(t.items[4].kind == APL_TOK_STRING && Eq(t.items[4].text, "'it''s'"));
    CHECK(t.items[5].kind == APL_TOK_COMMENT);
    t = Lex("#.ns.fn ⎕IO ⎕ ##.x a∆b ⍺⍺ ∇∇ ⍬");
    CHECK(t.items[0].kind == APL_TOK_QUAL_NAME && Eq(t.items[0].text, "#.ns.fn"));
    CHECK(t.items[1].kind == APL_TOK_SYS_NAME && Eq(t.items[1].text, "⎕IO"));
    CHECK(t.items[2].kind == APL_TOK_SYS_NAME && Eq(t.items[2].text, "⎕"));
    CHECK(t.items[3].kind == APL_TOK_QUAL_NAME && Eq(t.items[3].text, "##.x"));
    CHECK(t.items[4].kind == APL_TOK_NAME && Eq(t.items[4].text, "a∆b"));
    CHECK(t.items[5].kind == APL_TOK_SPECIAL && Eq(t.items[5].text, "⍺⍺"));
    CHECK(t.items[6].kind == APL_TOK_DEL_DEL);
    CHECK(t.items[7].kind == APL_TOK_ZILDE);
    t = Lex("  :If x ⋄ :EndIf");
    CHECK(t.items[0].kind == APL_TOK_KEYWORD && t.items[3].kind == APL_TOK_KEYWORD);
    t = Lex("{⍵:If}");
    CHECK(t.items[2].kind == APL_TOK_COLON && t.items[3].kind == APL_TOK_NAME);
    t = Lex(":For i :In ⍳3");
    CHECK(t.items[2].kind == APL_TOK_KEYWORD && Eq(t.items[2].text, ":In"));
    t = Lex(")LOAD ws");
    CHECK(t.len == 1 && t.items[0].kind == APL_TOK_SYS_COMMAND);
    t = Lex("+.×/1.5 .5");
    CHECK(t.items[1].kind == APL_TOK_OPERATOR && Eq(t.items[1].text, "."));
    CHECK(t.items[4].kind == APL_TOK_NUMBER && t.items[5].kind == APL_TOK_NUMBER && Eq(t.items[5].text, ".5"));
    t = Lex("'open");
    CHECK(t.items[0].kind == APL_TOK_BAD_STRING);
    t = Lex("\"a\\\"b\" $");
    CHECK(t.items[0].kind == APL_TOK_STRING && t.items[1].kind == APL_TOK_UNKNOWN);
}

static void TestVocab(void) {
    CHECK(apl_find_glyph(sv_from_cstr("⍴")) != NULL);
    CHECK(strcmp(apl_find_glyph(sv_from_cstr("⍴"))->monadic, "Shape") == 0);
    CHECK(strcmp(apl_find_glyph(sv_from_cstr("⍴"))->dyadic, "Reshape") == 0);
    CHECK(apl_find_system_name(sv_from_cstr("⎕na")) != NULL);
    CHECK(apl_find_system_name(sv_from_cstr("IO")) != NULL);
    CHECK(apl_find_system_name(sv_from_cstr("⎕FIO")) != NULL);   // GNU
    CHECK(apl_find_system_name(sv_from_cstr("⎕NGET")) != NULL);  // Dyalog
    CHECK(apl_find_system_name(sv_from_cstr("⎕NOPE")) == NULL);
    CHECK(Eq(apl_glyph_for_key('r'), "⍴"));
    CHECK(Eq(apl_glyph_for_key('i'), "⍳"));
    CHECK(Eq(apl_glyph_for_key('w'), "⍵"));
    CHECK(Eq(apl_glyph_for_key('['), "←"));
    CHECK(apl_find_control_word(sv_from_cstr(":endif")) != NULL);
    CHECK(apl_find_system_command(sv_from_cstr(")load")) != NULL);
    // Every glyph the lexer knows as a primitive or operator has documentation.
    const char *const glyph_names[] = {"+", "×", "⍴", "⍳", "⊂", "⊃", "⍋", "⌹", "/", "¨", "⍨", "⍣", ".", "∘", "⍤", "@", "⌸"};
    for (size_t i = 0; i < sizeof(glyph_names) / sizeof(*glyph_names); i++) {
        CHECK(apl_find_glyph(sv_from_cstr(glyph_names[i])) != NULL);
    }
    // No two glyphs share a backtick key.
    bool unique_keys = true;
    for (size_t a = 0; a < apl_glyph_count; a++) {
        for (size_t b = 0; b < apl_glyph_count; b++) {
            if (a != b && apl_glyphs[a].key[0] && strcmp(apl_glyphs[a].key, apl_glyphs[b].key) == 0) unique_keys = false;
        }
    }
    CHECK(unique_keys);
}

static void TestDefinitions(void) {
    const StrList lines = L(kBinding);
    AplAnalysis *const doc = Analyze(lines, "/w/datamunge.apln");
    const DefinitionList defs = Definitions(doc->definitions.items, doc->definitions.len);
    const AplAnalysisDefinition *add = NULL, *mean = NULL, *zeros = NULL, *ver = NULL, *ns = NULL, *tns = NULL;
    for (size_t i = 0; i < defs.len; i++) {
        const AplAnalysisDefinition *d = &defs.items[i];
        if (Eq(d->name, "Add")) add = d;
        if (Eq(d->name, "Mean")) mean = d;
        if (Eq(d->name, "zeros")) zeros = d;
        if (Eq(d->name, "Version")) ver = d;
        if (Eq(d->name, "datamunge")) ns = d;
        if (Eq(d->name, "Tensor")) tns = d;
    }
    CHECK(ns && ns->kind == APL_DEF_NAMESPACE && ns->range.end_line == 24);
    CHECK(Eq(ns->doc, "Bindings to the datamunge C++ library."));
    CHECK(add && add->kind == APL_DEF_TRADFN);
    CHECK(Eq(add->qualified, "datamunge.Add"));
    CHECK(Eq(add->result, "R") && Eq(add->left, "A") && Eq(add->right, "B"));
    CHECK(add->locals.len == 1 && Eq(add->locals.items[0], "T"));
    CHECK(Eq(add->header, "R←A Add B;T"));
    CHECK(Eq(add->doc, "Adds two arrays elementwise.\n\n**Parameters**\n- `A`: left array\n- `B`: right array"));
    CHECK(add->range.line == 3 && add->range.end_line == 11);
    CHECK(mean && mean->kind == APL_DEF_DFN && Eq(mean->doc, "The mean of a vector."));
    CHECK(Eq(mean->qualified, "datamunge.Mean"));
    CHECK(zeros && Eq(zeros->qualified, "datamunge.Tensor.zeros") && Eq(zeros->doc, "A tensor of zeros."));
    CHECK(tns && Eq(tns->qualified, "datamunge.Tensor"));
    CHECK(ver && ver->kind == APL_DEF_VARIABLE && Eq(ver->doc, "the library version"));
    CHECK(!Diagnostics(doc).len);
}

static void TestHeaders(void) {
    AplAnalysis *const doc = Analyze(L("∇ {R}←{L} Fn Y;a;⎕IO\nR←Y\n∇\n"
                                     "∇ R←(F Twice) Y\nR←F F Y\n∇\n"
                                     "∇ R←(F Over G) Y\nR←F G Y\n∇\n"
                                     "∇ Niladic\n∇\n"
                                     "∇Z←Mon Y\nZ←Y\n∇\n"
                                     "∇ (A B)←Pair Y\nA B←Y\n∇\n"), "");
    const DefinitionList d = Definitions(doc->definitions.items, doc->definitions.len);
    CHECK(d.len == 6);
    CHECK(Eq(d.items[0].name, "Fn") && Eq(d.items[0].left, "L") && d.items[0].left_optional && d.items[0].shy_result && d.items[0].locals.len == 2);
    CHECK(d.items[1].kind == APL_DEF_TRADOP && Eq(d.items[1].name, "Twice") && Eq(d.items[1].left_operand, "F") &&
          !d.items[1].right_operand.len);
    CHECK(d.items[2].kind == APL_DEF_TRADOP && Eq(d.items[2].name, "Over") && Eq(d.items[2].right_operand, "G"));
    CHECK(Eq(d.items[3].name, "Niladic") && !d.items[3].right.len);
    CHECK(Eq(d.items[4].name, "Mon") && Eq(d.items[4].right, "Y") && !d.items[4].left.len);
    CHECK(Eq(d.items[5].name, "Pair") && Eq(d.items[5].result, "(A B)"));
    CHECK(!Diagnostics(doc).len);
    // Malformed headers.
    AplAnalysis *const bad = Analyze(L("∇ R←1+2\n∇\n∇ a b c d\n∇"), "");
    CHECK(HasCode(Diagnostics(bad), "syntax-error", 0));
    CHECK(HasCode(Diagnostics(bad), "syntax-error", 2));
}

static void TestAplf(void) {
    // A Dyalog .aplf file: the first line is the header, no ∇.
    const StrList lines = L(" r←Foo y\n⍝ Doubles y.\n r←2×y\n :If r>3\n   r←3\n :EndIf\n");
    AplAnalysis *const doc = Analyze(lines, "/w/Foo.aplf");
    const DefinitionList d = Definitions(doc->definitions.items, doc->definitions.len);
    CHECK(d.len == 1 && Eq(d.items[0].name, "Foo") && Eq(d.items[0].doc, "Doubles y."));
    CHECK(d.items[0].range.end_line == 6);
    CHECK(!Diagnostics(doc).len);
    // The same text as a script: `r←Foo y` assigns a top-level variable.
    AplAnalysis *const script = Analyze(lines, "/w/foo.apl");
    CHECK(script->definitions.len == 1);
    CHECK(script->definitions.items[0].kind == APL_DEF_VARIABLE);
}

static void TestDiagnostics(void) {
    // Unbalanced brackets.
    AplAnalysis *doc = Analyze(L("x←(1 2\ny←1 2]\nz←{⍵+1\n"), "");
    DiagnosticList ds = Diagnostics(doc);
    CHECK(HasCode(ds, "unbalanced", 0));
    CHECK(HasCode(ds, "unbalanced", 1));
    CHECK(HasCode(ds, "unbalanced", 2));
    // Mismatched bracket.
    doc = Analyze(L("x←(1 2]"), "");
    ds = Diagnostics(doc);
    bool mismatch = false;
    for (size_t i = 0; i < ds.len; i++) mismatch |= Has(ds.items[i].message, "does not match");
    CHECK(mismatch);
    // Control structures.
    doc = Analyze(L("∇ F\n:If 1\n:EndFor\n∇\n∇ G\n:Else\n:For i :In 1\n∇\n:EndIf\n"), "");
    ds = Diagnostics(doc);
    CHECK(HasCode(ds, "control-structure", 2));  // :EndFor closes :If
    CHECK(HasCode(ds, "control-structure", 5));  // :Else outside
    CHECK(HasCode(ds, "control-structure", 6));  // :For not closed before ∇
    CHECK(HasCode(ds, "control-structure", 8));  // :EndIf without opener
    bool named = false;
    for (size_t i = 0; i < ds.len; i++) named |= Has(ds.items[i].message, "missing :EndFor");
    CHECK(named);
    // Keep the original diagnostic spelling for each misplaced keyword.
    ds = Diagnostics(Analyze(L(":else\n:caselist\n:until 1"), ""));
    CHECK(ds.len == 3);
    CHECK(Eq(ds.items[0].message, ":Else outside an :If, :Select or :Trap"));
    CHECK(Eq(ds.items[1].message, ":caselist outside a :Select or :Trap"));
    CHECK(Eq(ds.items[2].message, ":Until outside a :Repeat or :While"));
    // :Leave outside a loop, a control word inside a dfn, an unknown control word.
    doc = Analyze(L(":Leave\nf←{\n:If ⍵\n}\n:Frobnicate\n"), "");
    ds = Diagnostics(doc);
    CHECK(HasCode(ds, "control-structure", 0));
    CHECK(HasCode(ds, "control-structure", 2));
    CHECK(HasCode(ds, "unknown-keyword", 4));
    // Unclosed tradfn.
    doc = Analyze(L("∇ R←F Y\nR←Y\n"), "");
    CHECK(HasCode(Diagnostics(doc), "unbalanced", 0));
    // Unknown ⎕ names; known ones in any case; ⎕ alone.
    doc = Analyze(L("⎕IO←0 ⋄ ⎕io ⋄ ⎕←1 ⋄ ⎕FROB 3 ⋄ ⎕NA 'I4 lib|f I4'"), "");
    ds = Diagnostics(doc);
    CHECK(ds.len == 1 && Eq(ds.items[0].code, "unknown-system-name") && Has(ds.items[0].message, "⎕FROB"));
    CHECK(ds.items[0].severity == APL_DIAGNOSTIC_WARNING);
    // Parse errors: unterminated string, a stray character, a missing value, ⍵ and ∇ outside a dfn, a stray colon.
    doc = Analyze(L("x←'abc\ny←1 $ 2\nz←\n⍵+1\n1 ∇ 2\nx:3\n"), "");
    ds = Diagnostics(doc);
    CHECK(HasCode(ds, "syntax-error", 0));
    CHECK(HasCode(ds, "syntax-error", 1));
    CHECK(HasCode(ds, "syntax-error", 2));
    CHECK(HasCode(ds, "outside-dfn", 3));
    CHECK(HasCode(ds, "syntax-error", 4));
    // Valid code is quiet: dfns with guards, error guards, labels, dops, diamonds, control structures.
    doc = Analyze(L("fact←{⍵≤1:1 ⋄ ⍵×∇ ⍵-1}\n"
                          "safe←{0::'err' ⋄ ⍺⍺ ⍵}\n"
                          "∇ R←Loop N\nR←0\nL1:R←R+1\n→(R<N)/L1\n∇\n"
                          "∇ R←Sel x\n:Select x\n:Case 1 ⋄ R←'one'\n:CaseList 2 3\nR←'few'\n:Else\nR←'many'\n:EndSelect\n∇\n"
                          "∇ T\n:Repeat\n:Trap 11\n:Leave\n:EndTrap\n:Until 1\n:While 0\n:EndWhile\n∇\n"
                          ")LOAD ws\n]box on\n#!/usr/bin/apl --script\n"), "");
    ds = Diagnostics(doc);
    for (size_t i = 0; i < ds.len; i++) {
        const Str formatted = FormatDiagnostic("x", &ds.items[i]);
        fprintf(stderr, "unexpected: %s\n", str_cstr(&formatted));
    }
    CHECK(!ds.len);
    // Unknown )command.
    doc = Analyze(L(")FROB"), "");
    CHECK(HasCode(Diagnostics(doc), "unknown-command", 0));
    CHECK(Eq(FormatDiagnostic("f.apl", &Diagnostics(doc).items[0]),
          "f.apl:1:1: warning: unknown system command )FROB [unknown-command]"));
}

static void TestOutline(void) {
    AplAnalysis *const doc = Analyze(L(kBinding), "");
    const AplOutline syms = Outline(doc);
    // datamunge > Add, Mean, Tensor > zeros, Version
    CHECK(syms.len == 6);
    CHECK(Eq(syms.items[0].name, "datamunge") && syms.items[0].kind == APL_OUTLINE_NAMESPACE && syms.items[0].parent == -1);
    CHECK(Eq(syms.items[1].name, "Add") && syms.items[1].kind == APL_OUTLINE_FUNCTION && syms.items[1].parent == 0);
    CHECK(Eq(syms.items[2].name, "Mean") && syms.items[2].parent == 0);
    CHECK(Eq(syms.items[3].name, "Tensor") && syms.items[3].parent == 0);
    CHECK(Eq(syms.items[4].name, "zeros") && syms.items[4].parent == 3);
    CHECK(Eq(syms.items[5].name, "Version") && syms.items[5].kind == APL_OUTLINE_VARIABLE && syms.items[5].parent == 0);
    // Operators; a variable assigned twice is listed once.
    AplAnalysis *const ops = Analyze(L("twice←{⍺⍺ ⍺⍺ ⍵}\n∇ R←(F Each2) Y\nR←F¨Y\n∇\nx←3\nx←4\n"), "");
    const AplOutline s2 = Outline(ops);
    CHECK(s2.len == 3);
    CHECK(s2.items[0].kind == APL_OUTLINE_OPERATOR && s2.items[1].kind == APL_OUTLINE_OPERATOR);
    CHECK(Eq(s2.items[2].name, "x"));
    // Folds: the namespace, the tradfns, the inner namespace, the comment block.
    const FoldList folds = Folds(doc);
    bool ns = false, add = false, comment = false, inner = false;
    for (size_t i = 0; i < folds.len; i++) {
        const AplAnalysisFold f = folds.items[i];
        ns |= f.first == 0 && f.last == 24;
        add |= f.first == 3 && f.last == 11;
        comment |= f.first == 4 && f.last == 8 && f.comment;
        inner |= f.first == 16 && f.last == 21;
    }
    CHECK(ns && add && comment && inner);
}

static void TestHover(void) {
    const StrList lines = L(kBinding);
    AplAnalysis *const doc = Analyze(lines, "");
    // A glyph: both meanings and how to type it.
    P p = Find(lines, "⍴0", 0, 0);
    AplAnalysisHover h = Hover(doc, p.line, p.col, NULL);
    CHECK(h.found && Has(h.text, "Shape") && Has(h.text, "Reshape") && Has(h.text, "monadic") && Has(h.text, "`r"));
    p = Find(lines, "/⍵", 0, 0);
    h = Hover(doc, p.line, p.col, NULL);
    CHECK(h.found && Has(h.text, "Reduce") && Has(h.text, "Replicate"));
    p = Find(lines, "⍵)", 0, 0);
    h = Hover(doc, p.line, p.col, NULL);
    CHECK(h.found && Has(h.text, "right argument"));
    // A user function: header and docs as Markdown.
    p = Find(lines, "Add B", 0, 0);
    h = Hover(doc, p.line, p.col, NULL);
    CHECK(h.found && Has(h.text, "```apl\nR←A Add B;T\n```") && Has(h.text, "Adds two arrays elementwise."));
    CHECK(Has(h.text, "- `A`: left array"));
    // Locals and arguments: their role in the header.
    p = Find(lines, "T+B", 0, 0);
    h = Hover(doc, p.line, p.col, NULL);
    CHECK(h.found && Has(h.text, "local of **Add**"));
    p = Find(lines, "T+B", 0, 2);
    h = Hover(doc, p.line, p.col, NULL);
    CHECK(h.found && Has(h.text, "right argument of **Add**"));
    // ⎕ names, control words, )commands.
    const StrList other = L("⎕IO←0 ⋄ ⎕NA 'I4 lib|f'\n:If 1\n:EndIf\n)LOAD ws\nr←datamunge.Tensor.zeros 2 3\nm←datamunge.Mean 1 2");
    AplAnalysis *const od = Analyze(other, "");
    h = Hover(od, 0, 1, NULL);
    CHECK(h.found && Has(h.text, "Index origin"));
    p = Find(other, "⎕NA", 0, 0);
    h = Hover(od, p.line, p.col + 3, NULL);
    CHECK(h.found && Has(h.text, "Name association") && Has(h.text, "GNU APL and Dyalog"));
    h = Hover(od, 1, 1, NULL);
    CHECK(h.found && Has(h.text, "control word"));
    h = Hover(od, 3, 2, NULL);
    CHECK(h.found && Has(h.text, "Load a saved workspace"));
    // Cross-file: another file's namespace members, qualified.
    Workspace ws = {0};
    WorkspaceAdd(&ws, Analyze(lines, "/w/datamunge.apln"));
    p = Find(other, "zeros", 0, 0);
    h = Hover(od, p.line, p.col + 1, &ws);
    CHECK(h.found && Has(h.text, "A tensor of zeros.") && Has(h.text, "datamunge.apln:18"));
    p = Find(other, "Tensor", 0, 0);
    h = Hover(od, p.line, p.col + 1, &ws);
    CHECK(h.found && Has(h.text, "*namespace*"));
    p = Find(other, "Mean", 0, 0);
    h = Hover(od, p.line, p.col, &ws);
    CHECK(h.found && Has(h.text, "The mean of a vector."));
    // A dfn documented by ⍝ lines right after `name←{`.
    const StrList dl = L("norm←{\n    ⍝ Euclidean norm.\n    ⍝ Uses +.×.\n    (⍵+.×⍵)*0.5\n}\nnorm 3 4");
    AplAnalysis *const dd = Analyze(dl, "");
    h = Hover(dd, 5, 1, NULL);
    CHECK(h.found && Has(h.text, "Euclidean norm.\nUses +.×."));
    // Nothing on a number.
    CHECK(!Hover(dd, 5, 6, NULL).found);
    // --doc: a glyph by name, a ⎕name, a function.
    CHECK(Has(DocFor("rho", NULL, NULL), "Reshape"));
    CHECK(Has(DocFor("⍳", NULL, NULL), "Index Generator"));
    CHECK(Has(DocFor("⎕NA", NULL, NULL), "Name association"));
    CHECK(Has(DocFor("NA", NULL, NULL), "Name association"));
    CHECK(Has(DocFor("datamunge.Add", NULL, &ws), "Adds two arrays"));
    CHECK(Has(DocFor("Add", NULL, &ws), "Adds two arrays"));
    CHECK(Has(DocFor(":For", NULL, NULL), ":In"));
    CHECK(!DocFor("NoSuchThing", NULL, &ws).len);
}

static void TestCompletion(void) {
    // Backtick: the APL keyboard.
    StrList lines = L("x←`");
    AplAnalysis *doc = Analyze(lines, "");
    AplQueryCompletions items = Complete(doc, 0, (int)lines.items[0].len, NULL);
    CHECK(items.items.len > 40);
    CHECK(Item(items, "`r ⍴") && Eq(Item(items, "`r ⍴")->insert_text, "⍴"));
    lines = L("x←`r");
    doc = Analyze(lines, "");
    items = Complete(doc, 0, (int)lines.items[0].len, NULL);
    CHECK(items.items.len == 1 && Eq(items.items.items[0].insert_text, "⍴") &&
          items.start == (int)strlen("x←"));
    CHECK(Eq(items.items.items[0].filter_text, "`r"));
    // Glyph names.
    lines = L("x←rh");
    doc = Analyze(lines, "");
    items = Complete(doc, 0, (int)lines.items[0].len, NULL);
    CHECK(Item(items, "rho ⍴") && Eq(Item(items, "rho ⍴")->insert_text, "⍴"));
    lines = L("y←iot");
    doc = Analyze(lines, "");
    items = Complete(doc, 0, (int)lines.items[0].len, NULL);
    CHECK(Item(items, "iota ⍳"));
    // ⎕ names.
    lines = L("⎕n");
    doc = Analyze(lines, "");
    items = Complete(doc, 0, (int)lines.items[0].len, NULL);
    CHECK(Item(items, "⎕NA") && Item(items, "⎕NGET") && !Item(items, "⎕IO"));
    CHECK(items.start == 0);
    // Control words and )commands.
    lines = L("  :En");
    doc = Analyze(lines, "");
    items = Complete(doc, 0, 5, NULL);
    CHECK(Item(items, ":EndIf") && Item(items, ":EndFor") && items.start == 2);
    lines = L(")lo");
    doc = Analyze(lines, "");
    items = Complete(doc, 0, 3, NULL);
    CHECK(Item(items, ")LOAD"));
    // User functions here, locals, and across files with namespace members.
    const StrList bl = L(kBinding);
    Workspace ws = {0};
    WorkspaceAdd(&ws, Analyze(bl, "/w/datamunge.apln"));
    lines = L("∇ R←F Width;Wide\nR←Wi\n∇\nr←datamunge.\nr←datamunge.Tensor.ze\nr←datamunge.M\nq←Ad");
    doc = Analyze(lines, "/w/use.apl");
    items = Complete(doc, 1, (int)lines.items[1].len, &ws);
    CHECK(Item(items, "Width") && Item(items, "Wide"));
    items = Complete(doc, 3, (int)lines.items[3].len, &ws);
    CHECK(Item(items, "Add") && Item(items, "Mean") && Item(items, "Tensor") && Item(items, "Version"));
    CHECK(!Item(items, "zeros"));  // not a direct member
    CHECK(Has(Item(items, "Add")->documentation, "Adds two arrays"));
    items = Complete(doc, 4, (int)lines.items[4].len, &ws);
    CHECK(items.items.len == 1 && Eq(items.items.items[0].label, "zeros"));
    items = Complete(doc, 5, (int)lines.items[5].len, &ws);
    CHECK(items.items.len == 1 && Eq(items.items.items[0].label, "Mean"));
    items = Complete(doc, 6, (int)lines.items[6].len, &ws);
    CHECK(Item(items, "datamunge.Add") && Eq(Item(items, "datamunge.Add")->filter_text, "Add"));
    // Nothing inside strings or comments.
    lines = L("x←'rh' ⍝ rh");
    doc = Analyze(lines, "");
    CHECK(!Complete(doc, 0, 6, NULL).items.len);
    CHECK(!Complete(doc, 0, (int)lines.items[0].len, NULL).items.len);
}

static void TestSignature(void) {
    const StrList lines = L(kBinding);
    Workspace ws = {0};
    WorkspaceAdd(&ws, Analyze(lines, "/w/datamunge.apln"));
    const StrList use = L("r←1 2 datamunge.Add 3 4\nm←datamunge.Mean 1 2\nr←5 datamunge.Add");
    AplAnalysis *const doc = Analyze(use, "/w/use.apl");
    P p = Find(use, "3 4", 0, 0);
    AplQuerySignature sh = Signature(doc, p.line, p.col, &ws);
    CHECK(sh.found && Eq(sh.signature.label, "R←A Add B") && sh.signature.param_count == 2 && Eq(sh.signature.params[0], "A") && Eq(sh.signature.params[1], "B"));
    CHECK(sh.signature.active_param == 1);
    CHECK(Has(sh.documentation, "Adds two arrays"));
    p = Find(use, "1 2", 0, 0);
    sh = Signature(doc, p.line, p.col, &ws);  // in "1 2": the left argument
    CHECK(sh.found && sh.signature.active_param == 0);
    p = Find(use, "1 2", 1, 0);
    sh = Signature(doc, p.line, p.col, &ws);
    CHECK(sh.found && Eq(sh.signature.label, "Mean ⍵") && Has(sh.documentation, "mean"));
    sh = Signature(doc, 2, (int)use.items[2].len, &ws);
    CHECK(sh.found && sh.signature.active_param == 1);

    const StrList statements = L("datamunge.Add 1 ⋄ 2 datamunge.Mean 3 ⍝ note");
    AplAnalysis *const separated = Analyze(statements, "");
    p = Find(statements, "3", 0, 0);
    sh = Signature(separated, p.line, p.col, &ws);
    CHECK(sh.found && Eq(sh.signature.label, "Mean ⍵"));
    p = Find(statements, "note", 0, 0);
    CHECK(Eq(Signature(separated, p.line, p.col, &ws).signature.label, "Mean ⍵"));
    CHECK(!Signature(separated, 0, (int)statements.items[0].len, &ws).found);
}

static void TestDefinitionAndReferences(void) {
    const StrList lines = L(kBinding);
    Workspace ws = {0};
    WorkspaceAdd(&ws, Analyze(lines, "/w/datamunge.apln"));
    const StrList use = L("r←datamunge.Add 3\n∇ R←Loop N\nL1:R←N\n→L1\n∇\nLoop 3");
    AplAnalysis *const doc = Analyze(use, "/w/use.apl");
    AplQueryLocations locs = Definition(doc, 0, Find(use, "Add", 0, 0).col, &ws);
    CHECK(locs.len == 1 && Eq(locs.items[0].path, "/w/datamunge.apln") && locs.items[0].range.line == 3);
    locs = Definition(doc, 3, Find(use, "L1", 1, 0).col, &ws);  // →L1
    CHECK(locs.len == 1 && !locs.items[0].path.len && locs.items[0].range.line == 2);
    locs = Definition(doc, 2, Find(use, "N", 1, 0).col, &ws);  // N in L1:R←N: the header
    CHECK(locs.len == 1 && locs.items[0].range.line == 1);
    locs = Definition(doc, 5, 1, &ws);
    CHECK(locs.len == 1 && locs.items[0].range.line == 1);
    const AplQueryReferences refs = References(doc, 5, 1);
    CHECK(refs.len == 2);
    const AplQueryRename edits = Rename(doc, 5, 1, "Spin");
    CHECK(!edits.error.len && edits.ranges.len == 2);
    CHECK(Rename(doc, 5, 1, "1x").error.len);

    // An enclosing namespace wins over earlier definitions. Workspace copies
    // with identical headers count once, and workspace variables are excluded.
    AplAnalysis *const scoped = Analyze(L("∇ F Y\nY\n∇\n:Namespace N\n∇ F Y\nY\n∇\nF 1\n:EndNamespace"),
                                      "/w/scoped.apl");
    Workspace duplicates = {0};
    WorkspaceAdd(&duplicates, Analyze(L("F←1"), "/w/variable.apl"));
    WorkspaceAdd(&duplicates, Analyze(L("∇ F Y\nY\n∇"), "/w/first.apl"));
    WorkspaceAdd(&duplicates, Analyze(L("∇ F Y\nY\n∇"), "/w/copy.apl"));
    WorkspaceAdd(&duplicates, scoped);
    const AplQueryLocations scoped_locs = Definition(scoped, 7, 0, &duplicates);
    CHECK(scoped_locs.len == 3);
    CHECK(!scoped_locs.items[0].path.len && scoped_locs.items[0].range.line == 4);
    CHECK(!scoped_locs.items[1].path.len && scoped_locs.items[1].range.line == 0);
    CHECK(Eq(scoped_locs.items[2].path, "/w/first.apl"));

    // Repeated qualified segments are separate references, with UTF-8 byte ranges.
    AplAnalysis *const qualified = Analyze(L("∆x←1\nns.∆x.∆x ⍝ ∆x"), "/w/qualified.apl");
    const AplQueryReferences qualified_refs = References(qualified, 0, 0);
    CHECK(qualified_refs.len == 3);
    CHECK(qualified_refs.items[0].is_definition);
    CHECK(qualified_refs.items[1].range.col == 3 && qualified_refs.items[1].range.end_col == 7 && !qualified_refs.items[1].is_definition);
    CHECK(qualified_refs.items[2].range.col == 8 && qualified_refs.items[2].range.end_col == 12 && !qualified_refs.items[2].is_definition);
    const AplQueryRenameTarget target = PrepareRename(qualified, 1, 12);
    CHECK(target.found && Eq(target.placeholder, "∆x") && target.range.col == 8 && target.range.end_col == 12);
}

static void TestFormatting(void) {
    const StrList lines = L("∇ R←F Y\n:If Y>0\nR ← 1 ⋄ R+←1⍝note\n:Else\nR←{\n⍝doc\n⍵}0\n:EndIf\n∇");
    const AplLspFormatEdit edit = Format(lines);
    CHECK(!edit.error.len && edit.has_edit);
    CHECK(Eq(edit.new_text,
          "  :If Y>0\n      R←1 ⋄ R+←1 ⍝ note\n  :Else\n      R←{\n          ⍝ doc\n          ⍵}0\n  :EndIf\n"));
    CHECK(edit.line == 1 && edit.end_line == 8);
    // Refuses (with a reason) on an unterminated string.
    CHECK(Has(Format(L("x←'open")).error, "unterminated"));
    const AplLspFormatEdit unchanged = Format(L("x←1"));
    CHECK(!unchanged.has_edit && !unchanged.error.len);
}

int main(void) {
    TestLexer();
    Cleanup();
    TestVocab();
    Cleanup();
    TestDefinitions();
    Cleanup();
    TestHeaders();
    Cleanup();
    TestAplf();
    Cleanup();
    TestDiagnostics();
    Cleanup();
    TestOutline();
    Cleanup();
    TestHover();
    Cleanup();
    TestCompletion();
    Cleanup();
    TestSignature();
    Cleanup();
    TestDefinitionAndReferences();
    Cleanup();
    TestFormatting();
    Cleanup();
    printf("apl_lsp_test: %d checks passed\n", g_checks);
    return 0;
}
