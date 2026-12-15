// Windowless tests for the Haskell analysis API, including the generated
// Datamunge binding and its examples when available.
#include "haskell_lsp.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/thread.h"
#include "haskell_haddock.h"

#define FIXTURES MEP_SOURCE_DIR "/test/fixtures/haskell"
#define EXAMPLE FIXTURES "/example.hs"
#define BINDING FIXTURES "/binding/Datamunge.hs"

static int checks;
static HaskellLspCore *core;

static void check(bool ok, const char *expr, int line) {
    checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

static bool has(Str text, const char *needle) {
    return sv_find(str_view(&text), sv_from_cstr(needle), 0) != SV_NPOS;
}

static bool eq(Str text, const char *expected) { return sv_eq_cstr(str_view(&text), expected); }

static HaskellNames split(StrView text) {
    HaskellNames lines = {0};
    StrView line;
    while (sv_split_next(&text, '\n', &line)) array_push(&lines, line);
    return lines;
}

static Str read_file(const char *path) {
    Str out = {0};
    if (!fs_read_file(path, &out)) {
        fprintf(stderr, "Could not read %s\n", path);
        abort();
    }
    return out;
}

static HaskellCoreDocument *analyze(const HaskellNames *lines, const char *path) {
    return haskell_core_analyze(lines->items, lines->len, sv_from_cstr(path));
}

static HaskellCoreDocument *analyze_text(StrView text, const char *path) {
    HaskellNames lines = split(text);
    HaskellCoreDocument *doc = analyze(&lines, path);
    haskell_names_free(&lines);
    return doc;
}

static HaskellCoreDocument *analyze_file(const char *path) {
    Str text = read_file(path);
    HaskellCoreDocument *doc = analyze_text(str_view(&text), path);
    str_free(&text);
    return doc;
}

static void fixture_workspace(void) {
    const StrView roots[] = {SV_LIT(FIXTURES)};
    haskell_core_set_workspace(core, sv_from_cstr(getenv("MEP_HASKELL_PATH")), roots, 1);
}

typedef struct Pos { int line, col; } Pos;

static Pos find(const HaskellNames *lines, const char *needle, int nth, int delta) {
    StrView search = sv_from_cstr(needle);
    for (size_t i = 0; i < lines->len; i++) {
        StrView line = lines->items[i];
        for (size_t at = sv_find(line, search, 0); at != SV_NPOS; at = sv_find(line, search, at + 1)) {
            if (nth-- == 0) return (Pos){(int)i, (int)at + delta};
        }
    }
    fprintf(stderr, "fixture has no %s\n", needle);
    abort();
}

static const HaskellCompletion *item(const HaskellCompletions *items, const char *label) {
    for (size_t i = 0; i < items->len; i++) {
        if (eq(items->items[i].label, label)) return &items->items[i];
    }
    return NULL;
}

static bool has_label(const HaskellCompletions *items, const char *label) { return item(items, label) != NULL; }

static bool doc_contains(const HaskellCoreDocument *doc, const char *name, const char *needle) {
    Str text = haskell_core_doc_for(core, doc, sv_from_cstr(name));
    bool ok = has(text, needle);
    str_free(&text);
    return ok;
}

static bool no_doc(const char *name) {
    Str text = haskell_core_doc_for(core, NULL, sv_from_cstr(name));
    bool empty = !text.len;
    str_free(&text);
    return empty;
}

static bool clean(const HaskellCoreDocument *doc) {
    HaskellSyntaxDiags diags = haskell_core_diagnostics(doc);
    bool empty = !diags.len;
    haskell_syntax_diagnostics_free(&diags);
    return empty;
}

static void test_diagnostics(void) {
    HaskellCoreDocument *ex = analyze_file(EXAMPLE);
    CHECK(clean(ex));
    haskell_core_document_free(ex);
    HaskellCoreDocument *bind = analyze_file(BINDING);
    CHECK(clean(bind));
    haskell_core_document_free(bind);
    HaskellCoreDocument *bad = analyze_text(SV_LIT("module M where\n\nf :: Int -> Int\nf x = (x + \n\ng = 1\n"), "");
    HaskellSyntaxDiags diags = haskell_core_diagnostics(bad);
    CHECK(diags.len > 0);
    const HaskellSyntaxDiag *first = &diags.items[0];
    CHECK(strcmp(first->code, "syntax-error") == 0 || strcmp(first->code, "missing") == 0);
    Str formatted = haskell_core_format_diagnostic(SV_LIT("m.hs"), first->line, first->col, 1,
                                                   sv_from_cstr(first->code), str_view(&first->message));
    CHECK(has(formatted, "m.hs:"));
    CHECK(haskell_core_diagnostic_fails(1));
    str_free(&formatted);
    haskell_syntax_diagnostics_free(&diags);
    haskell_core_document_free(bad);
}

static void test_symbols_and_folds(void) {
    HaskellCoreDocument *doc = analyze_file(BINDING);
    Str outline = {0};
    HaskellOutline rows = haskell_core_outline(doc);
    for (size_t i = 0; i < rows.len; i++) {
        const HaskellOutlineEntry *row = &rows.items[i];
        str_appendf(&outline, "%d:%s:%s@%d\n", row->depth, row->kind, str_cstr(&row->decl->name), row->decl->line);
    }
    printf("--- outline ---\n%s", str_cstr(&outline));
    CHECK(has(outline, "0:module:Datamunge@5\n"));
    CHECK(has(outline, "1:data:MonomialOrder@26\n2:constructor:MonomialOrderLex@27\n2:constructor:MonomialOrderGrlex@28\n"));
    CHECK(has(outline, "1:newtype:DataFrame@32\n2:constructor:DataFrame'@32\n"));
    CHECK(has(outline, "1:class:IsDataFrame@35\n2:method:toDataFrame@37\n1:instance:IsDataFrame DataFrame@39\n"));
    CHECK(has(outline, "1:data:Point@43\n2:constructor:Point@43\n3:field:pointX@44\n3:field:pointY@45\n"));
    CHECK(has(outline, "1:function:newDataFrame@51\n1:function:dataFrameSelect@57\n1:function:dataFrameShape@65\n"));
    HaskellSymbols syms = haskell_core_symbols(doc);
    CHECK(syms.len && syms.items[0].kind == 2);  // Module
    int lex = -1, order = -1, field = -1, point_con = -1;
    for (size_t i = 0; i < syms.len; i++) {
        const HaskellSymbolEntry *symbol = &syms.items[i];
        Str name = symbol->decl->name;
        if (eq(name, "MonomialOrderLex")) lex = (int)i;
        if (eq(name, "MonomialOrder")) order = (int)i;
        if (eq(name, "pointX")) field = (int)i;
        if (eq(name, "Point") && symbol->kind == 22) point_con = (int)i;  // EnumMember
    }
    CHECK(lex >= 0 && syms.items[lex].parent == order);
    CHECK(field >= 0 && syms.items[field].parent == point_con);
    bool export_fold = false, sig_fold = false, comment_fold = false;
    HaskellSyntaxFolds folds = haskell_core_folds(doc);
    for (size_t i = 0; i < folds.len; i++) {
        const HaskellSyntaxFold *fold = &folds.items[i];
        export_fold = export_fold || (fold->start_line == 6 && fold->end_line == 18);
        sig_fold = sig_fold || (fold->start_line == 57 && fold->end_line == 61);
        comment_fold = comment_fold || (strcmp(fold->kind, "comment") == 0 && fold->start_line == 54 && fold->end_line == 56);
    }
    CHECK(export_fold);
    CHECK(sig_fold);
    CHECK(comment_fold);
    haskell_syntax_folds_free(&folds);
    haskell_symbols_free(&syms);
    haskell_outline_free(&rows);
    str_free(&outline);
    haskell_core_document_free(doc);
}

static void test_haddock(void) {
    Str md = haskell_haddock_markdown(SV_LIT(
        "Keeps 'P.IO' actions, @x \\* y@ and /emphasis/ or __bold__; see \"Data.Map\".\n\n"
        ">>> f 1\n2\n\n> code line\n\n* item one\n* item two\n\nC++: @std::vector\\<std::string\\> & selected\\_columns@"));
    printf("--- haddock ---\n%s\n", str_cstr(&md));
    CHECK(has(md, "Keeps `P.IO` actions, `x * y` and *emphasis* or **bold**; see `Data.Map`."));
    CHECK(has(md, "```haskell\n>>> f 1\n2\n```"));
    CHECK(has(md, "```haskell\ncode line\n```"));
    CHECK(has(md, "- item one\n- item two"));
    CHECK(has(md, "`std::vector<std::string> & selected_columns`"));
    str_free(&md);
}

static void test_docs(void) {
    fixture_workspace();
    CHECK(haskell_core_index_size(core) > 20);
    Str sel = haskell_core_doc_for(core, NULL, SV_LIT("dataFrameSelect"));
    printf("--- doc dataFrameSelect ---\n%s\n", str_cstr(&sel));
    CHECK(has(sel, "```haskell\ndataFrameSelect :: IsDataFrame a => a -> [P.String] -> P.IO DataFrame\n```"));
    CHECK(has(sel, "Keeps the named columns."));
    CHECK(has(sel, "`DataFrame * datamunge::DataFrame::select(const std::vector<std::string> & selected_columns) const`"));
    CHECK(has(sel, "- `a` — the object\n- `[P.String]` — the columns to keep"));
    CHECK(has(sel, "*Datamunge*"));
    Str qualified = haskell_core_doc_for(core, NULL, SV_LIT("Datamunge.dataFrameSelect"));
    CHECK(sv_eq(str_view(&qualified), str_view(&sel)));
    Str order = haskell_core_doc_for(core, NULL, SV_LIT("MonomialOrder"));
    CHECK(has(order, "data MonomialOrder"));
    CHECK(has(order, "- `MonomialOrderLex` — C++ `Lex` (0)."));
    CHECK(doc_contains(NULL, "pointX", "the x coordinate"));
    CHECK(doc_contains(NULL, "Datamunge", "Haskell bindings to the C++ library datamunge"));
    CHECK(doc_contains(NULL, "Datamunge.closeObject", "Releases the C++ object now"));
    CHECK(doc_contains(NULL, "foldr", "foldr :: "));
    CHECK(doc_contains(NULL, "Data.Map.Strict.insertWith", "Insert with a function"));
    CHECK(doc_contains(NULL, "putStrLn", "adds a newline character"));
    CHECK(no_doc("noSuchThing"));
    HaskellCoreDocument *block = analyze_text(SV_LIT("module B where\n{-| Block doc.\n\n    Second paragraph.\n-}\nfoo :: Int\nfoo = 1\n"), "");
    CHECK(doc_contains(block, "foo", "Block doc.\n\nSecond paragraph."));
    HaskellCoreDocument *sub = analyze_text(SV_LIT("import qualified Data.Map.Strict as M\nx = Data."), "");
    HaskellCompletions items = haskell_core_complete(core, sub, 1, 9);
    CHECK(has_label(&items, "Map"));
    haskell_completions_free(&items);
    haskell_core_document_free(sub);
    haskell_core_document_free(block);
    str_free(&order);
    str_free(&qualified);
    str_free(&sel);
}

static void test_completion(void) {
    fixture_workspace();
    Str text = read_file(EXAMPLE);
    HaskellNames lines = split(str_view(&text));
    HaskellCoreDocument *doc = analyze(&lines, EXAMPLE);
    // `DM.`: the module's names, re-exports included.
    Pos pos = find(&lines, "DM.dataFrameShape", 0, 3);
    HaskellCompletions items = haskell_core_complete(core, doc, pos.line, pos.col);
    CHECK(has_label(&items, "dataFrameShape") && has_label(&items, "newDataFrame") && has_label(&items, "MonomialOrderLex"));
    CHECK(has_label(&items, "closeObject"));
    CHECK(!has_label(&items, "main") && !has_label(&items, "twice"));
    const HaskellCompletion *it = item(&items, "dataFrameSelect");
    CHECK(it && has(it->detail, "dataFrameSelect :: IsDataFrame a") && has(it->documentation, "Keeps the named columns."));
    CHECK(it && it->start == pos.col && it->end == pos.col);
    // With a prefix: `DM.data|`.
    haskell_completions_free(&items);
    items = haskell_core_complete(core, doc, pos.line, pos.col + 4);
    CHECK(has_label(&items, "dataFrameShape") && !has_label(&items, "newDataFrame"));
    // `M.`: the library module.
    pos = find(&lines, "M.fromList", 0, 2);
    haskell_completions_free(&items);
    items = haskell_core_complete(core, doc, pos.line, pos.col + 4);
    CHECK(has_label(&items, "fromList") && has_label(&items, "fromListWith") && !has_label(&items, "foldr"));
    it = item(&items, "fromList");
    CHECK(it && has(it->detail, "fromList :: Ord k => [(k, a)] -> Map k a"));
    // Unqualified: locals, the document, the unqualified import, the Prelude, keywords.
    pos = find(&lines, "print (twice", 0, 7);
    haskell_completions_free(&items);
    items = haskell_core_complete(core, doc, pos.line, pos.col);
    CHECK(has_label(&items, "frame") && has_label(&items, "selected") && has_label(&items, "total") && has_label(&items, "counts"));
    CHECK(has_label(&items, "twice") && has_label(&items, "newDataFrame") && has_label(&items, "putStrLn"));
    CHECK(has_label(&items, "where") && has_label(&items, "DM"));
    haskell_completions_free(&items);
    items = haskell_core_complete(core, doc, pos.line, pos.col + 2);  // `tw`
    CHECK(has_label(&items, "twice") && !has_label(&items, "frame"));
    // A record field after `value.` (OverloadedRecordDot).
    HaskellCoreDocument *doc2 = analyze_text(SV_LIT("import Datamunge\nf p = p.po"), "");
    haskell_completions_free(&items);
    items = haskell_core_complete(core, doc2, 1, 10);
    CHECK(has_label(&items, "pointX") && has_label(&items, "pointY"));
    // An import: module names.
    HaskellCoreDocument *doc3 = analyze_text(SV_LIT("import Data.Ma"), "");
    haskell_completions_free(&items);
    items = haskell_core_complete(core, doc3, 0, 14);
    CHECK(has_label(&items, "Data.Map.Strict") && !has_label(&items, "Data.List"));
    HaskellCoreDocument *doc4 = analyze_text(SV_LIT("import qualified Datam"), "");
    haskell_completions_free(&items);
    items = haskell_core_complete(core, doc4, 0, 22);
    CHECK(has_label(&items, "Datamunge") && has_label(&items, "Datamunge.Rosetta"));
    // In a string or comment: nothing.
    pos = find(&lines, "\"region\"", 0, 3);
    haskell_completions_free(&items);
    items = haskell_core_complete(core, doc, pos.line, pos.col);
    CHECK(!items.len);
    haskell_completions_free(&items);
    haskell_core_document_free(doc4);
    haskell_core_document_free(doc3);
    haskell_core_document_free(doc2);
    haskell_core_document_free(doc);
    haskell_names_free(&lines);
    str_free(&text);
}

static void test_hover(void) {
    fixture_workspace();
    Str text = read_file(EXAMPLE);
    HaskellNames lines = split(str_view(&text));
    HaskellCoreDocument *doc = analyze(&lines, EXAMPLE);
    Pos pos = find(&lines, "dataFrameSelect frame", 0, 3);
    HaskellCoreHover h = haskell_core_hover(core, doc, pos.line, pos.col);
    printf("--- hover dataFrameSelect ---\n%s\n", str_cstr(&h.text));
    CHECK(h.text.len && h.range.col == pos.col - 3);
    CHECK(has(h.text, "dataFrameSelect :: IsDataFrame a => a -> [P.String] -> P.IO DataFrame"));
    CHECK(has(h.text, "Keeps the named columns.") && has(h.text, "the object"));
    // Qualified through an alias.
    pos = find(&lines, "DM.dataFrameShape", 0, 5);
    str_free(&h.text);
    h = haskell_core_hover(core, doc, pos.line, pos.col);
    CHECK(h.text.len && has(h.text, "dataFrameShape :: IsDataFrame a => a -> P.IO [P.Int]") && has(h.text, "rows and columns"));
    // On the qualifier: the module.
    pos = find(&lines, "DM.dataFrameShape", 0, 1);
    str_free(&h.text);
    h = haskell_core_hover(core, doc, pos.line, pos.col);
    CHECK(h.text.len && has(h.text, "module Datamunge") && h.range.end_col - h.range.col == 2);
    // The library.
    pos = find(&lines, "M.fromList", 0, 4);
    str_free(&h.text);
    h = haskell_core_hover(core, doc, pos.line, pos.col);
    CHECK(h.text.len && has(h.text, "fromList :: Ord k => [(k, a)] -> Map k a") && has(h.text, "*Data.Map.Strict*"));
    pos = find(&lines, "putStrLn", 0, 2);
    str_free(&h.text);
    h = haskell_core_hover(core, doc, pos.line, pos.col);
    CHECK(h.text.len && has(h.text, "putStrLn :: String -> IO ()") && has(h.text, "*Prelude*"));
    // A local and a local function.
    pos = find(&lines, "dataFrameSelect frame", 0, 17);
    str_free(&h.text);
    h = haskell_core_hover(core, doc, pos.line, pos.col);
    CHECK(h.text.len && has(h.text, "```haskell\nframe\n```") && has(h.text, "Local binding (line 14)"));
    // The import's module.
    pos = find(&lines, "import Datamunge", 0, 8);
    str_free(&h.text);
    h = haskell_core_hover(core, doc, pos.line, pos.col);
    CHECK(h.text.len && has(h.text, "Every function is an `P.IO` action calling C++."));
    // A document declaration and its Haddock.
    pos = find(&lines, "twice total", 0, 1);
    str_free(&h.text);
    h = haskell_core_hover(core, doc, pos.line, pos.col);
    CHECK(h.text.len && has(h.text, "twice :: Int -> Int") && has(h.text, "Twice the input."));
    // Keywords and literals: nothing.
    pos = find(&lines, "case shape", 0, 1);
    str_free(&h.text);
    h = haskell_core_hover(core, doc, pos.line, pos.col);
    CHECK(!h.text.len);
    str_free(&h.text);
    haskell_core_document_free(doc);
    haskell_names_free(&lines);
    str_free(&text);
}

static void test_signature_help(void) {
    fixture_workspace();
    HaskellNames lines = split(SV_LIT("import Datamunge\nimport qualified Data.Map.Strict as M\nmain = do\n  f <- newDataFrame\n"
                   "  s <- dataFrameSelect f \n  print (M.insertWith (+) 1 \n  x <- dataFrameSelect"));
    HaskellCoreDocument *doc = analyze(&lines, "");
    HaskellSignatureHelp sh = haskell_core_signature(core, doc, 4, (int)lines.items[4].len);
    CHECK(sh.params.len);
    CHECK(eq(sh.label, "dataFrameSelect :: IsDataFrame a => a -> [P.String] -> P.IO DataFrame"));
    CHECK(sh.params.len == 2 && sh.active_param == 1);
    CHECK(sv_eq_cstr(sv_sub(str_view(&sh.label), (size_t)sh.params.items[1].start,
                        (size_t)(sh.params.items[1].end - sh.params.items[1].start)), "[P.String]"));
    CHECK(eq(sh.params.items[0].doc, "the object") && eq(sh.params.items[1].doc, "the columns to keep"));
    CHECK(has(sh.documentation, "Keeps the named columns."));
    // Touching the argument still being typed: that argument.
    haskell_signature_help_free(&sh);
    sh = haskell_core_signature(core, doc, 4, (int)lines.items[4].len - 1);
    CHECK(sh.params.len && sh.active_param == 0);
    // A library function inside parentheses.
    haskell_signature_help_free(&sh);
    sh = haskell_core_signature(core, doc, 5, (int)lines.items[5].len);
    CHECK(sh.params.len && has(sh.label, "insertWith :: Ord k => (a -> a -> a) -> k -> a -> Map k a -> Map k a"));
    CHECK(sh.active_param == 2 && sh.params.len == 4);
    CHECK(sv_eq_cstr(sv_sub(str_view(&sh.label), (size_t)sh.params.items[2].start, 1), "a"));
    // Still typing the name: none.
    haskell_signature_help_free(&sh);
    sh = haskell_core_signature(core, doc, 6, (int)lines.items[6].len);
    CHECK(!sh.params.len);
    haskell_signature_help_free(&sh);
    haskell_core_document_free(doc);
    haskell_names_free(&lines);
}

static void test_definition_references_rename(void) {
    fixture_workspace();
    Str text = read_file(EXAMPLE);
    HaskellNames lines = split(str_view(&text));
    HaskellCoreDocument *doc = analyze(&lines, EXAMPLE);
    Pos pos = find(&lines, "dataFrameSelect frame", 0, 2);
    HaskellDefinitions defs = haskell_core_definitions(core, doc, pos.line, pos.col);
    CHECK(defs.len == 1 && sv_eq_cstr(path_basename(defs.items[0].path), "Datamunge.hs"));
    CHECK(defs.items[0].range.line == 57);
    // Into Datamunge.Rosetta through the alias in the binding... and the module of an import.
    pos = find(&lines, "import qualified Datamunge as DM", 0, 18);
    haskell_definitions_free(&defs);
    defs = haskell_core_definitions(core, doc, pos.line, pos.col);
    CHECK(defs.len == 1 && sv_eq_cstr(path_basename(defs.items[0].path), "Datamunge.hs") && defs.items[0].range.line == 5);
    // A local.
    pos = find(&lines, "sum shape", 0, 5);
    haskell_definitions_free(&defs);
    defs = haskell_core_definitions(core, doc, pos.line, pos.col);
    CHECK(defs.len == 1 && !defs.items[0].path.len && defs.items[0].range.line == 15 && defs.items[0].range.col == 2);
    // The signature -> the equation; a use -> the signature.
    pos = find(&lines, "twice ::", 0, 1);
    haskell_definitions_free(&defs);
    defs = haskell_core_definitions(core, doc, pos.line, pos.col);
    CHECK(defs.len == 1 && defs.items[0].range.line == 9);
    pos = find(&lines, "twice total", 0, 1);
    haskell_definitions_free(&defs);
    defs = haskell_core_definitions(core, doc, pos.line, pos.col);
    CHECK(defs.len == 1 && defs.items[0].range.line == 8);
    // References: the signature, the equation and the use.
    HaskellReferences refs = haskell_core_references(core, doc, pos.line, pos.col);
    CHECK(refs.len == 3);
    int defs_n = 0;
    for (size_t i = 0; i < refs.len; i++) defs_n += refs.items[i].is_definition ? 1 : 0;
    CHECK(defs_n == 2);
    // A local's references stay in its declaration.
    pos = find(&lines, "shape <-", 0, 1);
    haskell_references_free(&refs);
    refs = haskell_core_references(core, doc, pos.line, pos.col);
    CHECK(refs.len == 4);
    // Rename.
    Str error = {0};
    HaskellReferences edits = haskell_core_rename(core, doc, pos.line, pos.col, SV_LIT("dims"), &error);
    CHECK(!error.len && edits.len == 4);
    haskell_references_free(&edits);
    edits = haskell_core_rename(core, doc, pos.line, pos.col, SV_LIT("Dims"), &error);
    CHECK(error.len && !edits.len);
    pos = find(&lines, "dataFrameSelect frame", 0, 2);
    CHECK(!haskell_core_rename_site(core, doc, pos.line, pos.col).name.len);  // the binding's
    pos = find(&lines, "twice n", 0, 1);
    CHECK(haskell_core_rename_site(core, doc, pos.line, pos.col).name.len);
    haskell_references_free(&edits);
    edits = haskell_core_rename(core, doc, pos.line, pos.col, SV_LIT("double"), &error);
    CHECK(!error.len && edits.len == 3);
    haskell_references_free(&edits);
    haskell_references_free(&refs);
    haskell_definitions_free(&defs);
    str_free(&error);
    haskell_core_document_free(doc);
    haskell_names_free(&lines);
    str_free(&text);
}

static void test_workspace_scan(void) {
    Str temp_base = {0};
    fs_temp_dir(&temp_base);
    uint64_t suffix = 0;
    if (!os_random_bytes(&suffix, sizeof(suffix))) suffix = (uint64_t)time_monotonic_ns();
    Str name = str_printf("mep-haskell-lsp-test-%" PRIx64, suffix);
    Str tmp = path_join(str_view(&temp_base), str_view(&name));
    const char *const folders[] = {"src", "dist-newstyle", ".stack-work"};
    for (size_t i = 0; i < sizeof(folders) / sizeof(folders[0]); i++) {
        Str dir = path_join(str_view(&tmp), sv_from_cstr(folders[i]));
        if (!fs_mkdir_p(str_cstr(&dir))) abort();
        str_free(&dir);
    }
    Str lib = path_join(str_view(&tmp), SV_LIT("src/Lib.hs"));
    Str hidden1 = path_join(str_view(&tmp), SV_LIT("dist-newstyle/Gen.hs"));
    Str hidden2 = path_join(str_view(&tmp), SV_LIT(".stack-work/Gen2.hs"));
    if (!fs_write_file(str_cstr(&lib), SV_LIT("module Lib where\n-- | Adds one.\naddOne :: Int -> Int\naddOne = (+ 1)\n")) ||
        !fs_write_file(str_cstr(&hidden1), SV_LIT("module Gen where\nhidden1 = 1\n")) ||
        !fs_write_file(str_cstr(&hidden2), SV_LIT("module Gen2 where\nhidden2 = 1\n"))) abort();
    haskell_core_set_workspace(core, str_view(&tmp), NULL, 0);
    CHECK(doc_contains(NULL, "addOne", "Adds one."));
    CHECK(no_doc("hidden1") && no_doc("hidden2"));
    if (!fs_write_file(str_cstr(&lib), SV_LIT("module Lib where\n-- | Adds two.\naddTwo :: Int -> Int\naddTwo = (+ 2)\n"))) abort();
    haskell_core_index_file(core, str_view(&lib));
    CHECK(doc_contains(NULL, "addTwo", "Adds two.") && no_doc("addOne"));
    if (!fs_remove_all(str_cstr(&tmp))) abort();
    str_free(&hidden2);
    str_free(&hidden1);
    str_free(&lib);
    str_free(&tmp);
    str_free(&name);
    str_free(&temp_base);
}

static Str big_module(int classes) {
    Str text = str_from_cstr("{-# LANGUAGE NoImplicitPrelude #-}\n-- | A big generated module.\n"
                             "module Big where\n\nimport qualified Prelude as P\n\n");
    for (int c = 0; c < classes; c++) {
        str_appendf(&text, "-- | The class Big%d.\nnewtype Big%d = Big%d' P.Int\n\n", c, c, c);
        for (int m = 0; m < 20; m++) {
            str_appendf(&text, "-- | Calls C++ @big::m%d@.\n--\n-- C++: @Big%d big::m%d(double)@\n"
                        "big%dM%d\n  :: Big%d  -- ^ the object\n  -> P.Double\n  -> P.IO Big%d\n"
                        "big%dM%d _self _x1 = P.return _self\n\n", m, c, m, c, m, c, c, c, m);
        }
    }
    return text;
}

static void test_large_file(void) {
    Str text = big_module(400);
    HaskellNames lines = split(str_view(&text));
    CHECK(lines.len > 60000);
    int64_t start = time_monotonic_ns();
    HaskellCoreDocument *doc = analyze(&lines, "");
    int64_t elapsed = (time_monotonic_ns() - start) / 1000000;
    printf("haskell_lsp_test: analysed %zu synthetic lines in %" PRId64 " ms\n", lines.len, elapsed);
    CHECK(elapsed < 4000);
    CHECK(clean(doc));
    CHECK(doc_contains(doc, "big399M19", "big::m19"));
    Pos pos = find(&lines, "P.return _self", 7999, 9);
    start = time_monotonic_ns();
    HaskellCoreHover hover = haskell_core_hover(core, doc, pos.line, pos.col);
    HaskellCompletions completions = haskell_core_complete(core, doc, pos.line, pos.col);
    HaskellSignatureHelp signature = haskell_core_signature(core, doc, pos.line, pos.col);
    elapsed = (time_monotonic_ns() - start) / 1000000;
    printf("haskell_lsp_test: hover+completion+signature help in it: %" PRId64 " ms\n", elapsed);
    CHECK(elapsed < 800);
    haskell_signature_help_free(&signature);
    haskell_completions_free(&completions);
    str_free(&hover.text);
    haskell_core_document_free(doc);
    haskell_names_free(&lines);
    str_free(&text);
}

static void test_datamunge_example(StrView path) {
    Str path_cstr = str_from(path);
    Str text = read_file(str_cstr(&path_cstr));
    HaskellNames lines = split(str_view(&text));
    HaskellCoreDocument *doc = analyze(&lines, str_cstr(&path_cstr));
    HaskellSyntaxDiags diags = haskell_core_diagnostics(doc);
    for (size_t i = 0; i < diags.len; i++) {
        const HaskellSyntaxDiag *d = &diags.items[i];
        Str formatted = haskell_core_format_diagnostic(path, d->line, d->col, 1, sv_from_cstr(d->code), str_view(&d->message));
        fprintf(stderr, "%s\n", str_cstr(&formatted));
        str_free(&formatted);
    }
    CHECK(!diags.len);
    if (sv_eq_cstr(path_basename(path), "dataframe_ex.hs")) {
        Pos pos = find(&lines, "dataFrameSelect cleaned", 0, 3);
        HaskellCoreHover hover = haskell_core_hover(core, doc, pos.line, pos.col);
        CHECK(hover.text.len && has(hover.text, "Calls C++ `datamunge::DataFrame::select`"));
        HaskellSignatureHelp signature = haskell_core_signature(core, doc, pos.line, pos.col + 21);
        CHECK(signature.params.len && signature.active_param == 1);
        HaskellCompletions items = haskell_core_complete(core, doc, pos.line, pos.col + 3);
        CHECK(has_label(&items, "dataFrameSelect") && has_label(&items, "dataFrameSelectEncoded"));
        haskell_completions_free(&items);
        haskell_signature_help_free(&signature);
        str_free(&hover.text);
    }
    haskell_syntax_diagnostics_free(&diags);
    haskell_core_document_free(doc);
    haskell_names_free(&lines);
    str_free(&text);
    str_free(&path_cstr);
}

static void test_real_datamunge(void) {
    const char *env = getenv("MEP_HASKELL_DATAMUNGE");
    const char *home = getenv("HOME");
    Str dir = env ? str_from_cstr(env) : str_printf("%s/projects/datamunge/src/datamungehaskell/haskell", home ? home : "");
    Str binding = path_join(str_view(&dir), SV_LIT("Datamunge.hs"));
    if (!fs_exists(str_cstr(&binding))) {
        printf("haskell_lsp_test: no datamunge binding at %s, skipped\n", str_cstr(&binding));
        str_free(&binding);
        str_free(&dir);
        return;
    }
    int64_t start = time_monotonic_ns();
    haskell_core_set_workspace(core, str_view(&dir), NULL, 0);
    int64_t elapsed = (time_monotonic_ns() - start) / 1000000;
    printf("haskell_lsp_test: indexed datamunge's binding (%zu declarations) in %" PRId64 " ms\n",
           haskell_core_index_size(core), elapsed);
    CHECK(haskell_core_index_size(core) > 5000);
    CHECK(elapsed < 3000);
    Str sel = haskell_core_doc_for(core, NULL, SV_LIT("dataFrameSelect"));
    printf("--- datamunge --doc dataFrameSelect ---\n%s\n", str_cstr(&sel));
    CHECK(has(sel, "dataFrameSelect :: IsDataFrame a => a -> [P.String] -> P.IO DataFrame"));
    CHECK(has(sel, "`DataFrame * datamunge::DataFrame::select(const std::vector<std::string> & selected_columns) const`"));
    CHECK(doc_contains(NULL, "MonomialOrder", "MonomialOrderGrevlex"));
    CHECK(doc_contains(NULL, "Datamunge.closeObject", "closeObject"));
    Str text = read_file(str_cstr(&binding));
    HaskellNames lines = split(str_view(&text));
    start = time_monotonic_ns();
    HaskellCoreDocument *doc = analyze(&lines, str_cstr(&binding));
    elapsed = (time_monotonic_ns() - start) / 1000000;
    printf("haskell_lsp_test: analysed datamunge's Datamunge.hs (%zu lines) in %" PRId64 " ms\n", lines.len, elapsed);
    CHECK(clean(doc));
    StrView parent = path_dirname(path_dirname(path_dirname(str_view(&dir))));
    Str examples = path_join(parent, SV_LIT("examples/haskell"));
    StrList names = {0};
    fs_list_dir(str_cstr(&examples), &names);
    int files = 0;
    for (size_t i = 0; i < names.len; i++) {
        StrView name = str_view(&names.items[i]);
        if (!sv_eq_cstr(path_extension(name), "hs")) continue;
        Str path = path_join(str_view(&examples), name);
        test_datamunge_example(str_view(&path));
        str_free(&path);
        files++;
    }
    printf("haskell_lsp_test: %d datamunge examples lint clean\n", files);
    strlist_free(&names);
    str_free(&examples);
    haskell_core_document_free(doc);
    haskell_names_free(&lines);
    str_free(&text);
    str_free(&sel);
    str_free(&binding);
    str_free(&dir);
}

static void test_robustness(void) {
    static const char *const samples[] = {
        "", "module", "import", "import qualified", "data", "data T =", "data T = A |", "class", "instance X where",
        "f ::", "f x =", "f x | ", "where", "let", "\\x ->", "case x of", "M.", "x.", "{-", "{- {- -}", "\"abc",
        "'a", "(", ")", "[x | x <-", "f = do\n  x <-\n", "type family F a where", "data G where\n  C :: Int -> G",
        "pattern P :: Int", "foreign import ccall \"x\" x :: Int", "#if 1\nx = 1\n#endif", "f `op` g = 1",
        "(<+>) :: a", "x <+> y = x", "data R = R { a :: Int, b :: Int }", "newtype N = N { unN :: Int }",
        "{-# LANGUAGE GADTs #-}", "main = print $ map (\\x -> x) [1..]", "f = \\case\n  Just x -> x",
    };
    fixture_workspace();
    for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); i++) {
        HaskellNames lines = split(sv_from_cstr(samples[i]));
        HaskellCoreDocument *doc = analyze(&lines, "");
        HaskellSyntaxDiags diagnostics = haskell_core_diagnostics(doc);
        haskell_syntax_diagnostics_free(&diagnostics);
        HaskellSymbols symbols = haskell_core_symbols(doc);
        haskell_symbols_free(&symbols);
        HaskellSyntaxFolds folds = haskell_core_folds(doc);
        haskell_syntax_folds_free(&folds);
        HaskellOutline outline = haskell_core_outline(doc);
        haskell_outline_free(&outline);
        for (size_t l = 0; l < lines.len; l++) {
            for (int c = 0; c <= (int)lines.items[l].len + 1; c++) {
                HaskellCompletions completions = haskell_core_complete(core, doc, (int)l, c);
                haskell_completions_free(&completions);
                HaskellCoreHover hover = haskell_core_hover(core, doc, (int)l, c);
                str_free(&hover.text);
                HaskellSignatureHelp signature = haskell_core_signature(core, doc, (int)l, c);
                haskell_signature_help_free(&signature);
                HaskellDefinitions definitions = haskell_core_definitions(core, doc, (int)l, c);
                haskell_definitions_free(&definitions);
                HaskellReferences references = haskell_core_references(core, doc, (int)l, c);
                haskell_references_free(&references);
                haskell_core_rename_site(core, doc, (int)l, c);
            }
        }
        haskell_core_document_free(doc);
        haskell_names_free(&lines);
    }
    CHECK(true);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    core = haskell_core_new();
    test_diagnostics();
    test_symbols_and_folds();
    test_haddock();
    test_docs();
    test_completion();
    test_hover();
    test_signature_help();
    test_definition_references_rename();
    test_workspace_scan();
    test_large_file();
    test_real_datamunge();
    test_robustness();
    haskell_core_free(core);
    printf("haskell_lsp_test: %d checks passed\n", checks);
    return 0;
}
