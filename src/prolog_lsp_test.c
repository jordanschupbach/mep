// Windowless test for the native Prolog analysis -- the analysis half of mep's own Prolog
// language server (`mep-prolog-lsp`). Drives the pure functions directly: no
// process, no JSON-RPC client. CHECK(), never assert(): the Release build
// strips assert(). The workspace is test/fixtures/prolog: a datamunge-shaped
// binding (binding/datamunge.pl: a module with PlDoc `%!` comments), a local
// library (lib/util.pl) and a program using both (example.pl). When
// datamunge's real generated binding is there (MEP_PROLOG_DATAMUNGE, default
// ~/projects/datamunge/src/datamungeprolog/prolog), it is indexed and timed
// too, and every example program of datamunge's examples/prolog must lint
// clean. SWI-Prolog's own syntax check is tested when swipl is on PATH.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "base/fs.h"
#include "base/thread.h"
#include "pl_dialect.h"
#include "prolog_lsp_completion.h"
#include "prolog_lsp_help.h"
#include "prolog_lsp_navigation.h"
#include "prolog_lsp_outline.h"
#include "prolog_lsp_signature.h"
#include "prolog_lsp_swipl.h"

#define FIXTURES MEP_SOURCE_DIR "/test/fixtures/prolog"
static const char kExample[] = FIXTURES "/example.pl";
static const char kBinding[] = FIXTURES "/binding/datamunge.pl";
static const char kUtil[] = FIXTURES "/lib/util.pl";
static int checks;

static void Check(bool ok, const char *expression, int line) {
    ++checks;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(c) Check((c), #c, __LINE__)

typedef struct { int line, col; } Position;
enum { LSP_SYMBOL_METHOD = 6 };

static bool Equal(Str text, const char *expected) {
    return sv_eq_cstr(str_view(&text), expected);
}

static bool Has(Str text, const char *needle) {
    return sv_find(str_view(&text), sv_from_cstr(needle), 0) != SV_NPOS;
}

static Str ReadFile(const char *path) {
    Str text = STR_INIT;
    if (!fs_read_file(path, &text)) {
        fprintf(stderr, "could not read %s\n", path);
        abort();
    }
    return text;
}

static bool DialectIs(const char *path, const char *expected) {
    Str text = ReadFile(path);
    bool matches = strcmp(pl_dialect(str_view(&text)), expected) == 0;
    str_free(&text);
    return matches;
}

static PrologLspDocument *Analyze(StrView text, const char *path) {
    return prolog_lsp_document_from_text(text, sv_from_cstr(path));
}

static PrologLspDocument *ReadDocument(const char *path) {
    Str text = ReadFile(path);
    PrologLspDocument *doc = Analyze(str_view(&text), path);
    str_free(&text);
    return doc;
}

static Position Find(const PrologLspDocument *doc, const char *needle, int nth, int delta) {
    for (size_t row = 0; row < doc->source.line_count; ++row) {
        StrView line = prolog_lsp_source_line(&doc->source, row);
        StrView match = sv_from_cstr(needle);
        for (size_t at = sv_find(line, match, 0); at != SV_NPOS; at = sv_find(line, match, at + 1)) {
            if (nth-- == 0) return (Position){(int)row, (int)at + delta};
        }
    }
    fprintf(stderr, "fixture has no %s\n", needle);
    abort();
}

static Str Documentation(const char *query, const PrologLspDocument *doc) {
    return prolog_lsp_documentation(doc, sv_from_cstr(query), prolog_lsp_swipl_module);
}

static bool DocHas(const char *query, const PrologLspDocument *doc, const char *needle) {
    Str text = Documentation(query, doc);
    bool found = Has(text, needle);
    str_free(&text);
    return found;
}

static Str Hover(const PrologLspDocument *doc, Position pos, int offset, PrologRange *range) {
    return prolog_lsp_hover(doc, pos.line, pos.col + offset, prolog_lsp_swipl_library, prolog_lsp_swipl_module, range);
}

static PrologLocations Definitions(const PrologLspDocument *doc, Position pos) {
    return prolog_lsp_definitions(doc, pos.line, pos.col, prolog_lsp_swipl_library, prolog_lsp_swipl_module);
}

static PrologReferences References(const PrologLspDocument *doc, Position pos) {
    return prolog_lsp_source_references(&doc->source, prolog_lsp_document_node(doc, pos.line, pos.col),
                                       str_view(&doc->decls->native.module));
}

static PrologCompletions Complete(const PrologLspDocument *doc, int line, int col) {
    return prolog_lsp_complete(doc, line, col, prolog_lsp_swipl_module, prolog_lsp_swipl_library_names);
}

static const PrologCompletion *Item(const PrologCompletions *items, const char *label) {
    for (size_t i = 0; i < items->len; ++i) {
        if (Equal(items->items[i].label, label)) return &items->items[i];
    }
    return NULL;
}

static bool HasCode(const PrologDiagnostics *items, const char *code) {
    for (size_t i = 0; i < items->len; ++i) {
        if (strcmp(items->items[i].code, code) == 0) return true;
    }
    return false;
}

static void CheckClean(const PrologLspDocument *doc) {
    PrologDiagnostics diagnostics = prolog_lsp_tree_diagnostics(&doc->source, &doc->decls->native);
    for (size_t i = 0; i < diagnostics.len; ++i) {
        const PrologDiagnostic *d = &diagnostics.items[i];
        Str message = prolog_lsp_format_diagnostic(str_view(&doc->decls->path), d->line, d->col, d->warning ? 2 : 1,
                                                   sv_from_cstr(d->code), str_view(&d->message));
        puts(str_cstr(&message));
        str_free(&message);
    }
    CHECK(!diagnostics.len);
    prolog_lsp_tree_diagnostics_free(&diagnostics);
}

static void TestDialect(void) {
    CHECK(DialectIs(kExample, "prolog"));
    CHECK(DialectIs(kBinding, "prolog"));
    CHECK(DialectIs(kUtil, "prolog"));
    CHECK(strcmp(pl_dialect(SV_LIT("use strict;\nmy $x = 1;\nprint \"$x\\n\";\n")), "perl") == 0);
}

static void TestBinding(void) {
    PrologLspDocument *doc = ReadDocument(kBinding);
    PrologOutline outline = prolog_lsp_outline(&doc->decls->native);
    bool module = false, lm3 = false, lm4 = false, member = false;
    for (size_t i = 0; i < outline.len; ++i) {
        const PrologOutlineRow *r = &outline.items[i];
        if (strcmp(r->kind, "module") == 0 && Equal(r->name, "datamunge")) module = true;
        if (Equal(r->name, "lm_new/3")) {
            lm3 = true;
            CHECK(Equal(r->signature, "lm_new(+Data:data_frame, +Formula:string, -Result:lm) is det"));
            CHECK(Equal(r->summary, "Fits a linear model."));
        }
        if (Equal(r->name, "lm_new/4")) lm4 = true;
        if (Equal(r->name, "'$rosetta_member'/2")) member = true;
    }
    CHECK(module && lm3 && lm4 && member);
    CheckClean(doc);

    // --doc forms.
    Str add = Documentation("data_frame_add_numeric_column", doc);
    CHECK(Has(add, "data_frame_add_numeric_column(+DataFrame, +Name:string, +Values:list(float)) is det"));
    CHECK(Has(add, "Adds a numeric column."));
    CHECK(Has(add, "**Arguments**"));
    CHECK(Has(add, "- `Name` — The column's name."));
    CHECK(Has(add, "**Throws**"));
    CHECK(Has(add, "*datamunge:data_frame_add_numeric_column/3*"));
    Str lm4doc = Documentation("datamunge:lm_new/4", doc);
    CHECK(Has(lm4doc, "lm_new(+Data:data_frame, +Formula:string, +Weights:list(float), -Result:lm) is det"));
    CHECK(!Has(lm4doc, "---"));  // just the one arity
    // ks_test/4: its doc block is two clauses up, past a meta_predicate directive.
    Str ks = Documentation("ks_test/4", doc);
    CHECK(Has(ks, "The Kolmogorov-Smirnov test."));
    CHECK(DocHas("datamunge", doc, "Prolog interface to the C++ library datamunge"));
    // The built-ins.
    Str app = Documentation("append/3", NULL);
    CHECK(Has(app, "append(?List1, ?List2, ?List1AndList2)"));
    CHECK(Has(app, "library(lists)"));
    CHECK(DocHas("format", NULL, "format(+Format, :Arguments)"));
    CHECK(DocHas("is/2", NULL, "SWI-Prolog built-in"));
    Str missing = Documentation("no_such_predicate_anywhere", NULL);
    CHECK(!missing.len);
    str_free(&missing);
    str_free(&app);
    str_free(&ks);
    str_free(&lm4doc);
    str_free(&add);
    prolog_lsp_outline_free(&outline);
    prolog_lsp_document_free(doc);
}

static void TestExample(void) {
    StrView root = SV_LIT(FIXTURES);
    prolog_lsp_set_workspace(&root, 1);
    CHECK(prolog_lsp_index_size() > 10);
    PrologLspDocument *doc = ReadDocument(kExample);
    CheckClean(doc);

    // Hover: a binding predicate, a local one, a built-in, a library one, a variable, a module.
    Position p = Find(doc, "data_frame_new(Cars)", 0, 3);
    PrologRange hover_range;
    Str hover = Hover(doc, p, 0, &hover_range);
    CHECK(Has(hover, "data_frame_new(-Result:data_frame) is det"));
    CHECK(Has(hover, "Calls the C++ constructor `datamunge::DataFrame::DataFrame`."));
    CHECK(hover_range.col == Find(doc, "data_frame_new(Cars)", 0, 0).col);
    p = Find(doc, "report(rows", 0, 2);
    str_free(&hover);
    hover = Hover(doc, p, 0, &hover_range);
    CHECK(Has(hover, "report(+Label, +Value) is det") && Has(hover, "Prints Label and Value."));
    p = Find(doc, "format(\"~w", 0, 0);
    str_free(&hover);
    hover = Hover(doc, p, 2, &hover_range);
    CHECK(Has(hover, "format(+Format, :Arguments)"));
    p = Find(doc, "sum_list(", 0, 0);
    str_free(&hover);
    hover = Hover(doc, p, 2, &hover_range);
    CHECK(Has(hover, "sum_list(") && Has(hover, "library(lists)"));
    p = Find(doc, "square(3", 0, 0);
    str_free(&hover);
    hover = Hover(doc, p, 1, &hover_range);
    CHECK(Has(hover, "Y is X squared.") && Has(hover, "util:square/2"));
    p = Find(doc, "T0 + X", 0, 0);
    str_free(&hover);
    hover = Hover(doc, p, 0, &hover_range);
    CHECK(Has(hover, "2 occurrences"));
    // In a grammar body digit(D) is digit//1, the predicate digit/3.
    p = Find(doc, "digit(D), digits(T)", 0, 1);
    str_free(&hover);
    hover = Hover(doc, p, 0, &hover_range);
    CHECK(Has(hover, "digit//1"));
    // maplist(double, ...) is a closure of double/2.
    p = Find(doc, "maplist(double", 0, 9);
    str_free(&hover);
    hover = Hover(doc, p, 0, &hover_range);
    CHECK(Has(hover, "double(X, Y)"));
    p = Find(doc, "library(datamunge)", 0, 10);
    str_free(&hover);
    hover = Hover(doc, p, 0, &hover_range);
    CHECK(Has(hover, "Prolog interface to the C++ library datamunge"));

    str_free(&hover);

    // Completion.
    PrologCompletions items = Complete(doc, Find(doc, "    data_frame_nrows", 0, 0).line, 11);  // "    data_fr|"
    const PrologCompletion *it = Item(&items, "data_frame_new/1");
    CHECK(it && Equal(it->insert_text, "data_frame_new") && Equal(it->detail, "data_frame_new(-Result:data_frame) is det"));
    CHECK(Has(it->documentation, "Creates an empty data frame."));
    CHECK(it->replace_start == 4 && it->replace_end == 11);
    CHECK(Item(&items, "data_frame_add_numeric_column/3") != NULL);
    {
        PrologLspDocument *d2 = Analyze(SV_LIT("t :- datamunge:lm\n"), FIXTURES "/scratch.pl");
        prolog_lsp_completions_free(&items);
        items = Complete(d2, 0, 17);
        prolog_lsp_document_free(d2);
        CHECK(Item(&items, "lm_new/3") && Item(&items, "lm_new/4") && Item(&items, "lm_print_summary/1"));
        CHECK(!Item(&items, "data_frame_new/1"));
        PrologLspDocument *d3 = Analyze(SV_LIT("t(Alpha, Beta) :- foo(Al"), "");
        prolog_lsp_completions_free(&items);
        items = Complete(d3, 0, 24);
        prolog_lsp_document_free(d3);
        CHECK(Item(&items, "Alpha") && !Item(&items, "Beta"));
        PrologLspDocument *d4 = Analyze(SV_LIT(":- use_module(library(li"), "");
        prolog_lsp_completions_free(&items);
        items = Complete(d4, 0, 24);
        prolog_lsp_document_free(d4);
        CHECK(Item(&items, "lists") != NULL);
        PrologLspDocument *d5 = Analyze(SV_LIT("t :- writel"), "");
        prolog_lsp_completions_free(&items);
        items = Complete(d5, 0, 11);
        prolog_lsp_document_free(d5);
        CHECK(Item(&items, "writeln/1") && Item(&items, "writeln/2"));
        PrologLspDocument *d6 = Analyze(SV_LIT("t :- lists:sum_l"), "");
        prolog_lsp_completions_free(&items);
        items = Complete(d6, 0, 16);
        prolog_lsp_document_free(d6);
        CHECK(Item(&items, "sum_list/2") != NULL);
    }

    prolog_lsp_completions_free(&items);

    // Signature help.
    p = Find(doc, "lm_new(Cars, ", 0, 13);
    PrologSignatures sh = prolog_lsp_signature_at(doc, p.line, p.col, prolog_lsp_swipl_module);
    CHECK(sh.signatures.len == 2 && sh.active_parameter == 1 && sh.active_signature == 0);
    CHECK(Equal(sh.signatures.items[0].label, "lm_new(+Data:data_frame, +Formula:string, -Result:lm) is det"));
    CHECK(sh.signatures.items[0].params.len == 3);
    PrologParameter param = sh.signatures.items[0].params.items[1];
    CHECK(sv_eq_cstr(sv_sub(str_view(&sh.signatures.items[0].label), (size_t)param.start,
                            (size_t)(param.end - param.start)), "+Formula:string"));
    CHECK(Equal(param.documentation, "An R-style formula such as \"y ~ x\"."));
    {
        PrologLspDocument *d2 = Analyze(SV_LIT("t :- lm_new(A, B, C, "), FIXTURES "/scratch.pl");
        prolog_lsp_signatures_free(&sh);
        sh = prolog_lsp_signature_at(d2, 0, 21, prolog_lsp_swipl_module);
        prolog_lsp_document_free(d2);
        CHECK(sh.signatures.len && sh.active_parameter == 3 && sh.active_signature == 1);
        PrologLspDocument *d3 = Analyze(SV_LIT("t :- atom_length(\"a,b\", "), "");
        prolog_lsp_signatures_free(&sh);
        sh = prolog_lsp_signature_at(d3, 0, 25, prolog_lsp_swipl_module);
        prolog_lsp_document_free(d3);
        CHECK(sh.signatures.len && sh.active_parameter == 1 && Has(sh.signatures.items[(size_t)sh.active_signature].label, "atom_length("));
    }

    prolog_lsp_signatures_free(&sh);

    // Definition: across files, through library(...) and a relative path; locals.
    p = Find(doc, "lm_print_summary(Model)", 0, 2);
    PrologLocations defs = Definitions(doc, p);
    CHECK(defs.len == 1 && Equal(defs.items[0].path, kBinding));
    PrologLspDocument *binding = ReadDocument(kBinding);
    CHECK(defs.items[0].range.line == Find(binding, "lm_print_summary(Lm) :-", 0, 0).line);
    p = Find(doc, "square(3", 0, 2);
    prolog_lsp_locations_free(&defs);
    defs = Definitions(doc, p);
    CHECK(defs.len == 1 && Equal(defs.items[0].path, kUtil));
    p = Find(doc, "total(Doubled", 0, 1);
    prolog_lsp_locations_free(&defs);
    defs = Definitions(doc, p);
    CHECK(defs.len == 1 && !defs.items[0].path.len && defs.items[0].range.line == Find(doc, "total([], 0).", 0, 0).line);
    p = Find(doc, "lib/util", 0, 2);
    prolog_lsp_locations_free(&defs);
    defs = Definitions(doc, p);
    CHECK(defs.len == 1 && Equal(defs.items[0].path, kUtil));
    p = Find(doc, "Doubled, Sum", 0, 0);
    prolog_lsp_locations_free(&defs);
    defs = Definitions(doc, p);
    CHECK(defs.len == 1 && defs.items[0].range.line == Find(doc, "Doubled),", 0, 0).line);

    prolog_lsp_locations_free(&defs);
    prolog_lsp_document_free(binding);

    // References / highlight: every clause head and call; a closure; a name/arity indicator.
    p = Find(doc, "total(Doubled", 0, 1);
    PrologReferences refs = References(doc, p);
    CHECK(refs.len == 4);  // two heads, the recursive call, main's call
    int heads = 0;
    for (size_t i = 0; i < refs.len; ++i) {
        const PrologReference *r = &refs.items[i];
        heads += r->definition ? 1 : 0;
    }
    CHECK(heads == 2);
    p = Find(doc, "double(X, Y) :-", 0, 1);
    prolog_lsp_references_free(&refs);
    refs = References(doc, p);
    CHECK(refs.len == 2);  // the head and maplist(double, ...)
    p = Find(doc, "seen/1", 0, 1);
    prolog_lsp_references_free(&refs);
    refs = References(doc, p);
    CHECK(refs.len == 2);  // the dynamic declaration and assertz(seen(X))... as a goal argument
    p = Find(doc, "digits(T)", 0, 1);
    prolog_lsp_references_free(&refs);
    refs = References(doc, p);
    CHECK(refs.len == 4);  // two heads, the recursive call, phrase(digits(Ds), ...)

    prolog_lsp_references_free(&refs);

    // Rename: a variable within its clause; a predicate document-wide.
    p = Find(doc, "T0 + X", 0, 0);
    Str err = STR_INIT;
    PrologTextEdits edits = prolog_lsp_rename(doc, p.line, p.col, SV_LIT("Partial"), &err);
    CHECK(!err.len && edits.len == 2);
    for (size_t i = 0; i < edits.len; ++i) {
        const PrologTextEdit *edit = &edits.items[i];
        CHECK(Equal(edit->text, "Partial") && edit->range.line >= Find(doc, "total([X|Xs]", 0, 0).line);
    }
    prolog_lsp_text_edits_free(&edits);
    edits = prolog_lsp_rename(doc, p.line, p.col, SV_LIT("lower"), &err);
    CHECK(err.len && !edits.len);
    str_free(&err);
    p = Find(doc, "report(sum,", 0, 1);
    prolog_lsp_text_edits_free(&edits);
    edits = prolog_lsp_rename(doc, p.line, p.col, SV_LIT("show"), &err);
    CHECK(!err.len && edits.len == 6);  // the head and five calls
    prolog_lsp_text_edits_free(&edits);
    edits = prolog_lsp_rename(doc, p.line, p.col, SV_LIT("Show it"), &err);
    CHECK(!err.len && edits.len == 6 && Equal(edits.items[0].text, "'Show it'"));
    p = Find(doc, "format(\"~w", 0, 0);
    PrologRenameTarget target = {0};
    prolog_lsp_prepare_rename(doc, p.line, p.col + 1, &target);
    CHECK(!target.found);
    str_free(&target.placeholder);
    str_free(&err);
    prolog_lsp_text_edits_free(&edits);  // a built-in

    // Outline and folds.
    PrologSymbols syms = prolog_lsp_symbols(&doc->decls->native, &doc->source);
    bool total = false, imports = false, total_clause = false;
    for (size_t i = 0; i < syms.len; ++i) {
        const PrologSymbol *sym = &syms.items[i];
        if (Equal(sym->name, "total/2")) {
            total = true;
            CHECK(sym->range.line == Find(doc, "total([], 0).", 0, 0).line && sym->range.end_line == Find(doc, "T is T0 + X.", 0, 0).line);
        }
        if (Equal(sym->name, "clause 2") && sym->parent >= 0 && Equal(syms.items[(size_t)sym->parent].name, "total/2")) total_clause = true;
        if (Equal(sym->name, "use_module(library(datamunge))")) imports = true;
        if (Equal(sym->name, "digits//1")) CHECK(sym->kind == LSP_SYMBOL_METHOD);
    }
    CHECK(total && imports && total_clause);
    PrologFolds folds = prolog_lsp_document_folds(doc);
    bool import_fold = false, main_fold = false;
    for (size_t i = 0; i < folds.len; ++i) {
        const PrologFold *fold = &folds.items[i];
        if (strcmp(fold->kind, "imports") == 0 && fold->start_line == Find(doc, ":- use_module(library(datamunge))", 0, 0).line) import_fold = true;
        if (fold->start_line == Find(doc, "main :-", 0, 0).line) main_fold = true;
    }
    CHECK(import_fold && main_fold);
    prolog_lsp_folds_free(&folds);
    prolog_lsp_symbols_free(&syms);
    prolog_lsp_document_free(doc);
}

static void TestDiagnostics(void) {
    PrologLspDocument *doc = Analyze(SV_LIT("foo(X, Y) :- bar(X).\n"
                                        "bar(_A) :- baz(_A, _A).\n"
                                        "baz(_, _).\n"
                                        "qux(1).\n"
                                        "bar(2).\n"
                                        "broken :- a b.\n"
                                        "fine(X) :- X = 0'a.\n"), "");
    PrologDiagnostics ds = prolog_lsp_tree_diagnostics(&doc->source, &doc->decls->native);
    CHECK(HasCode(&ds, "singleton") && HasCode(&ds, "multiton") && HasCode(&ds, "discontiguous") &&
          HasCode(&ds, "syntax-error"));
    for (size_t i = 0; i < ds.len; ++i) {
        const PrologDiagnostic *d = &ds.items[i];
        if (strcmp(d->code, "singleton") == 0) CHECK(d->line == 0 && d->col == 7 && Has(d->message, "`Y`"));
        if (strcmp(d->code, "discontiguous") == 0) CHECK(d->line == 4 && Has(d->message, "bar/1"));
        if (strcmp(d->code, "syntax-error") == 0) CHECK(d->line == 5);
    }
    prolog_lsp_tree_diagnostics_free(&ds);
    prolog_lsp_document_free(doc);
    // discontiguous/1 silences it.
    PrologLspDocument *ok = Analyze(SV_LIT(":- discontiguous a/1.\na(1).\nb(1).\na(2).\n"), "");
    CheckClean(ok);
    prolog_lsp_document_free(ok);
}

static bool HaveSwipl(void) {
    StrView path = sv_from_cstr(getenv("PATH"));
    StrView dir;
    while (sv_split_next(&path, ':', &dir)) {
        if (!dir.len) continue;
        Str executable = path_join(dir, SV_LIT("swipl"));
        bool found = access(str_cstr(&executable), X_OK) == 0;
        str_free(&executable);
        if (found) return true;
    }
    return false;
}

static void TestSwipl(void) {
    if (!HaveSwipl()) {
        puts("prolog_lsp_test: no swipl on PATH, its syntax check is not tested");
        return;
    }
    // User and library operators parse before the two errors. The halt
    // directive would end swipl if the checker executed it.
    StrView lines[] = {
        SV_LIT(":- halt(7)."),
        SV_LIT(":- op(700, xfx, ===>)."),
        SV_LIT("rule :- a ===> b."),
        SV_LIT(":- use_module(library(clpfd))."),
        SV_LIT("c(X) :- X #= 1 + 2."),
        SV_LIT("broken :- foo bar."),
        SV_LIT("name('caf\xc3\xa9', X) :- X = \"\xe2\x88\x9e\" y."),
        SV_LIT(""),
    };
    const size_t count = sizeof(lines) / sizeof(lines[0]);
    bool ran = false;
    PrologDiagnostics ds = prolog_lsp_swipl_lint(lines, count, &ran);
    CHECK(ran);
    CHECK(ds.len == 2);
    CHECK(ds.items[0].line == 5 && ds.items[0].col == 14 &&
          strcmp(ds.items[0].code, "swipl") == 0 && Has(ds.items[0].message, "perator"));
    CHECK(ds.items[1].line == 6 && ds.items[1].col == (int)sv_find(lines[6], SV_LIT(" y."), 0) + 1);
    prolog_lsp_tree_diagnostics_free(&ds);

    PrologLspDocument *doc = prolog_lsp_document_new(lines, count, SV_LIT(""));
    ds = prolog_lsp_tree_diagnostics(&doc->source, &doc->decls->native);
    CHECK(HasCode(&ds, "syntax-error"));
    prolog_lsp_tree_diagnostics_free(&ds);
    ds = prolog_lsp_all_diagnostics(doc);
    CHECK(!HasCode(&ds, "syntax-error") && HasCode(&ds, "swipl"));
    prolog_lsp_tree_diagnostics_free(&ds);
    prolog_lsp_document_free(doc);

    Str previous = str_from_cstr(getenv("MEP_PROLOG_LINT"));
    bool had_value = getenv("MEP_PROLOG_LINT") != NULL;
    setenv("MEP_PROLOG_LINT", "0", 1);
    ds = prolog_lsp_swipl_lint(lines, count, &ran);
    CHECK(!ran);
    prolog_lsp_tree_diagnostics_free(&ds);
    if (had_value) setenv("MEP_PROLOG_LINT", str_cstr(&previous), 1);
    else unsetenv("MEP_PROLOG_LINT");
    str_free(&previous);
}

static long long ElapsedMs(int64_t start) {
    return (long long)((time_monotonic_ns() - start) / 1000000);
}

// A generated binding the size of datamunge's (~45k lines).
static void TestLarge(void) {
    Str text = str_from_cstr(":- module(big, [");
    for (int i = 0; i < 4000; ++i) str_appendf(&text, "%sp%d/2", i ? ", " : "", i);
    str_append(&text, SV_LIT("]).\n\n"));
    for (int i = 0; i < 4000; ++i) {
        str_appendf(&text, "%%!  p%d(+In:list(float), -Out:float) is det.\n%%\n"
                    "%%   Predicate number %d.\n%%\n%%   Calls the C++ function `big::p%d`.\n"
                    "p%d(In, Out) :-\n    '$call'(%d, [In], Out).\n\n", i, i, i, i, i);
    }
    int64_t start = time_monotonic_ns();
    PrologLspDocument *doc = Analyze(str_view(&text), "");
    long long ms = ElapsedMs(start);
    printf("prolog_lsp_test: analysed a generated %zu-line module in %lld ms\n", doc->source.line_count, ms);
    CHECK(ms < 3000);
    PrologOutline outline = prolog_lsp_outline(&doc->decls->native);
    CHECK(outline.len == 4001);
    CHECK(DocHas("p3999/2", doc, "Predicate number 3999."));
    prolog_lsp_outline_free(&outline);
    prolog_lsp_document_free(doc);
    str_free(&text);
}

// datamunge's generated binding and examples, when present.
static void TestDatamunge(void) {
    const char *env = getenv("MEP_PROLOG_DATAMUNGE");
    Str dir = env ? str_from_cstr(env) :
        str_printf("%s/projects/datamunge/src/datamungeprolog/prolog", getenv("HOME") ? getenv("HOME") : "");
    Str binding = path_join(str_view(&dir), SV_LIT("datamunge.pl"));
    if (!fs_exists(str_cstr(&binding))) {
        printf("prolog_lsp_test: no datamunge binding at %s, skipped\n", str_cstr(&binding));
        str_free(&binding);
        str_free(&dir);
        return;
    }
    int64_t start = time_monotonic_ns();
    StrView root = str_view(&dir);
    prolog_lsp_set_workspace(&root, 1);
    printf("prolog_lsp_test: indexed datamunge's binding (%zu predicates) in %lld ms\n",
           prolog_lsp_index_size(), ElapsedMs(start));
    CHECK(prolog_lsp_index_size() > 4000);
    Str eval = Documentation("polynomial_evaluate", NULL);
    printf("--- datamunge --doc polynomial_evaluate ---\n%s\n", str_cstr(&eval));
    CHECK(Has(eval, "polynomial_evaluate(+Polynomial, +X:float, -Result:float) is det"));
    CHECK(Has(eval, "Evaluates the polynomial at x via Horner's method."));
    CHECK(Has(eval, "Calls the C++ method `datamunge::algebra::Polynomial::evaluate`."));
    str_free(&eval);
    Str source = ReadFile(str_cstr(&binding));
    start = time_monotonic_ns();
    PrologLspDocument *doc = Analyze(str_view(&source), str_cstr(&binding));
    printf("prolog_lsp_test: analysed datamunge.pl (%zu lines) in %lld ms\n", doc->source.line_count, ElapsedMs(start));
    CheckClean(doc);
    prolog_lsp_document_free(doc);
    str_free(&source);
    str_free(&binding);

    Str examples = path_join(str_view(&dir), SV_LIT("../../../examples/prolog"));
    StrList names = {0};
    fs_list_dir(str_cstr(&examples), &names);
    int files = 0;
    for (size_t i = 0; i < names.len; ++i) {
        StrView name = str_view(&names.items[i]);
        if (!sv_ends_with(name, SV_LIT(".pl"))) continue;
        Str path = path_join(str_view(&examples), name);
        doc = ReadDocument(str_cstr(&path));
        CheckClean(doc);
        ++files;
        for (size_t row = 0; row < doc->source.line_count; ++row) {
            size_t col = sv_find(prolog_lsp_source_line(&doc->source, row), SV_LIT("data_frame_new("), 0);
            if (col == SV_NPOS) continue;
            PrologRange range;
            Str hover = Hover(doc, (Position){(int)row, (int)col}, 3, &range);
            CHECK(Has(hover, "data_frame_new("));
            str_free(&hover);
            break;
        }
        prolog_lsp_document_free(doc);
        str_free(&path);
    }
    printf("prolog_lsp_test: %d datamunge examples lint clean\n", files);
    CHECK(files > 20);
    strlist_free(&names);
    str_free(&examples);
    str_free(&dir);
}

int main(void) {
    TestDialect();
    TestBinding();
    TestExample();
    TestDiagnostics();
    TestSwipl();
    TestLarge();
    TestDatamunge();
    prolog_lsp_set_workspace(NULL, 0);
    printf("prolog_lsp_test: %d checks passed\n", checks);
    return 0;
}
