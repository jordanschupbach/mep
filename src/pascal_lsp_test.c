// Windowless integration checks for the native Pascal language analysis.
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#else
#include <process.h>
#endif

#include "base/fs.h"
#include "base/thread.h"
#include "pascal_lsp_query.h"

#define FIXTURES MEP_SOURCE_DIR "/test/fixtures/pascal"
#define EXAMPLE FIXTURES "/example.pas"
#define BINDING FIXTURES "/binding/datamunge.pas"

static PascalWorkspace workspace;
static int checks;

static void check(bool ok, const char *expr, int line) {
    ++checks;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

typedef ARRAY(StrView) Lines;
typedef struct Position { int line, col; } Position;

static bool has(StrView hay, const char *needle) {
    return sv_find(hay, sv_from_cstr(needle), 0) != SV_NPOS;
}

static bool has_text(const Str *hay, const char *needle) { return has(str_view(hay), needle); }

static Lines split(StrView text) {
    Lines lines = {0};
    StrView line;
    while (sv_split_next(&text, '\n', &line)) array_push(&lines, line);
    return lines;
}

static Str read_file(const char *path) {
    Str result = STR_INIT;
    if (!fs_read_file(path, &result)) abort();
    return result;
}

static Position find(const StrView *lines, size_t count, const char *needle, int nth, int delta) {
    for (size_t row = 0; row < count; ++row) {
        size_t col = 0;
        while ((col = sv_find(lines[row], sv_from_cstr(needle), col)) != SV_NPOS) {
            if (!nth--) return (Position){(int)row, (int)col + delta};
            ++col;
        }
    }
    fprintf(stderr, "fixture has no %s\n", needle);
    abort();
}

static Position find_in(const PascalLspDocument *doc, const char *needle, int nth, int delta) {
    return find(doc->lines, doc->line_count, needle, nth, delta);
}

static PascalLspDocument *analyze(StrView text, const char *path) {
    Lines lines = split(text);
    const StrView name = sv_from_cstr(path);
    PascalLspDocument *doc = pascal_lsp_analyze(lines.items, lines.len, name, name);
    array_free(&lines);
    return doc;
}

static PascalLspDocument *fixture(const char *path) {
    Str text = read_file(path);
    PascalLspDocument *doc = analyze(str_view(&text), path);
    str_free(&text);
    return doc;
}

static void set_root(StrView root) {
    pascal_workspace_set_roots(&workspace, &root, 1);
}

static Str docs(const char *name, const PascalLspDocument *doc) {
    return pascal_lsp_documentation(&workspace, doc, sv_from_cstr(name));
}

static bool doc_has(const char *name, const PascalLspDocument *doc, const char *needle) {
    Str text = docs(name, doc);
    const bool result = has_text(&text, needle);
    str_free(&text);
    return result;
}

static bool doc_equals(const char *name, const PascalLspDocument *doc, StrView want) {
    Str text = docs(name, doc);
    const bool result = sv_eq(str_view(&text), want);
    str_free(&text);
    return result;
}

static PascalNativeCompletions complete(const PascalLspDocument *doc, Position pos, PascalCompletionCursor *cursor) {
    return pascal_lsp_completions(&workspace, doc, pos.line, pos.col, cursor);
}

static PascalNativeCompletions complete_after(const PascalLspDocument *doc, const char *needle) {
    PascalCompletionCursor cursor;
    return complete(doc, find_in(doc, needle, 0, (int)strlen(needle)), &cursor);
}

static const PascalNativeCompletion *label(const PascalNativeCompletions *items, const char *name) {
    for (size_t i = 0; i < items->len; ++i) {
        if (sv_eq_cstr(items->items[i].label, name)) return &items->items[i];
    }
    return NULL;
}

static bool completes_after(const PascalLspDocument *doc, const char *needle, const char *name) {
    PascalNativeCompletions items = complete_after(doc, needle);
    const bool found = label(&items, name) != NULL;
    pascal_resolve_completions_free(&items);
    return found;
}

static PascalLspDocument *replace_line(const PascalLspDocument *source, const char *needle, const char *text,
                                       bool insert, Position *cursor) {
    *cursor = find_in(source, needle, 0, 0);
    Lines lines = {0};
    for (size_t i = 0; i < source->line_count; ++i) {
        if (i == (size_t)cursor->line) {
            array_push(&lines, sv_from_cstr(text));
            if (!insert) continue;
        }
        array_push(&lines, source->lines[i]);
    }
    cursor->col = (int)strlen(text);
    PascalLspDocument *doc = pascal_lsp_analyze(lines.items, lines.len, str_view(&source->file->path),
                                               str_view(&source->file->real));
    array_free(&lines);
    return doc;
}

static PascalNativeHover hover(const PascalLspDocument *doc, Position p) {
    PascalNativeHover result;
    pascal_lsp_hover(&workspace, doc, p.line, p.col, &result);
    return result;
}

static bool hover_has(const PascalLspDocument *doc, const char *needle, int delta, const char *text) {
    PascalNativeHover result = hover(doc, find_in(doc, needle, 0, delta));
    const bool found = has_text(&result.text, text);
    str_free(&result.text);
    return found;
}

static PascalNavigationLocations definition(const PascalLspDocument *doc, Position p) {
    return pascal_lsp_definition(&workspace, doc, p.line, p.col);
}

static PascalSyntaxDiagnostics diagnostics(const PascalLspDocument *doc) {
    return pascal_lsp_syntax_diagnostics(doc->tree, doc->lines, doc->line_count);
}

static void test_diagnostics(void) {
    PascalLspDocument *ok = fixture(EXAMPLE);
    PascalSyntaxDiagnostics ds = diagnostics(ok);
    CHECK(ds.len == 0);
    pascal_lsp_syntax_diagnostics_free(&ds);
    pascal_lsp_document_free(ok);

    PascalLspDocument *bad = analyze(SV_LIT("program p;\nbegin\n  if then x := ;\nend.\n"), "");
    ds = diagnostics(bad);
    CHECK(ds.len != 0);
    CHECK(ds.items[0].range.line == 2);
    CHECK(pascal_lsp_diagnostic_fails(PASCAL_DIAGNOSTIC_ERROR));
    Str message = pascal_lsp_format_diagnostic(SV_LIT("p.pas"), &ds.items[0].range, PASCAL_DIAGNOSTIC_ERROR,
                                                str_view(&ds.items[0].message), sv_from_cstr(ds.items[0].code));
    CHECK(has_text(&message, "p.pas:3:"));
    str_free(&message);
    pascal_lsp_syntax_diagnostics_free(&ds);
    pascal_lsp_document_free(bad);

    ok = analyze(SV_LIT("PROGRAM p;\nVAR x: INTEGER;\nBEGIN\n  X := 1;\nEND.\n"), "");
    ds = diagnostics(ok);
    CHECK(ds.len == 0);
    pascal_lsp_syntax_diagnostics_free(&ds);
    pascal_lsp_document_free(ok);
}

static void test_symbols_folds(void) {
    PascalLspDocument *doc = fixture(BINDING);
    PascalNativeSymbols symbols = pascal_resolve_symbols(&doc->file->view, doc->lines, doc->line_count);
    int frame = -1, select = -1, body = -1;
    for (size_t i = 0; i < symbols.len; ++i) {
        const PascalNativeSymbol *s = &symbols.items[i];
        if (sv_eq_cstr(str_view(&s->name), "TDataFrame") && s->kind == PASCAL_SYMBOL_CLASS) frame = (int)i;
        if (sv_eq_cstr(str_view(&s->name), "Select") && s->kind == PASCAL_SYMBOL_METHOD) select = (int)i;
        if (sv_eq_cstr(str_view(&s->name), "TDataFrame.Select")) body = (int)i;
    }
    CHECK(frame >= 0 && select >= 0 && body >= 0);
    CHECK(symbols.items[select].parent == frame);
    CHECK(symbols.items[frame].range.end_line > symbols.items[frame].range.line);
    pascal_resolve_symbols_free(&symbols);
    PascalNativeOutline outline = pascal_resolve_outline(&doc->file->view);
    bool value = false, property = false;
    for (size_t i = 0; i < outline.len; ++i) {
        const PascalNativeOutlineRow *row = &outline.items[i];
        if (!strcmp(row->kind, "value") && sv_eq_cstr(str_view(&row->name), "oDescending")) value = true;
        if (!strcmp(row->kind, "property") && sv_eq_cstr(str_view(&row->name), "Columns")) property = row->depth == 1;
    }
    CHECK(value);
    CHECK(property);
    pascal_resolve_outline_free(&outline);
    PascalSyntaxFolds folds = pascal_lsp_syntax_folds(doc->tree, &doc->lex.tokens);
    const Position cls = find_in(doc, "TDataFrame = class(", 0, 0);
    bool class_fold = false, comment_fold = false;
    for (size_t i = 0; i < folds.len; ++i) {
        const PascalSyntaxFold *fold = &folds.items[i];
        if (fold->start_line == cls.line && fold->end_line > fold->start_line) class_fold = true;
        if (!strcmp(fold->kind, "comment")) comment_fold = true;
    }
    CHECK(class_fold);
    CHECK(comment_fold);
    array_free(&folds);
    pascal_lsp_document_free(doc);
}

static void test_docs(void) {
    set_root(SV_LIT(FIXTURES));
    CHECK(pascal_workspace_index_size(&workspace) > 20);
    Str select = docs("TDataFrame.Select", NULL);
    CHECK(has_text(&select, "function Select(const ASelectedColumns: TArrayOfString): TDataFrame"));
    CHECK(has_text(&select, "`datamunge::DataFrame::select`"));
    CHECK(has_text(&select, "`ASelectedColumns`"));
    CHECK(doc_equals("tdataframe.select", NULL, str_view(&select)));
    CHECK(doc_equals("DataFrame.select", NULL, str_view(&select)));
    Str cls = docs("TDataFrame", NULL);
    CHECK(has_text(&cls, "SWIG-friendly facade"));
    CHECK(has_text(&cls, "**Members**"));
    CHECK(has_text(&cls, "function SortBy("));
    str_free(&cls);
    CHECK(doc_has("SortBy", NULL, "Returns"));
    CHECK(doc_has("datamunge.Iris", NULL, "The iris data set."));
    CHECK(doc_has("writeln", NULL, "line end"));
    CHECK(doc_equals("NoSuchThing", NULL, SV_LIT("")));
    PascalLspDocument *doc = fixture(EXAMPLE);
    CHECK(doc_equals("Sales.Select", doc, str_view(&select)));
    str_free(&select);
    pascal_lsp_document_free(doc);
}

static void test_completion(void) {
    set_root(SV_LIT(FIXTURES));
    PascalLspDocument *source = fixture(EXAMPLE);
    Position pos;
    PascalCompletionCursor cursor;
    PascalLspDocument *doc = replace_line(source, "Sales.Select", "    Picked := Sales.", false, &pos);
    PascalNativeCompletions items = complete(doc, pos, &cursor);
    CHECK(label(&items, "Select"));
    CHECK(label(&items, "SortBy"));
    CHECK(label(&items, "IsValid"));
    CHECK(label(&items, "Free"));
    CHECK(label(&items, "Columns"));
    CHECK(!label(&items, "Create"));
    CHECK(!label(&items, "WriteLn"));
    for (size_t i = 0; i < items.len; ++i) {
        if (sv_eq_cstr(items.items[i].label, "Select")) {
            CHECK(has_text(&items.items[i].documentation, "datamunge::DataFrame::select"));
            CHECK(has(items.items[i].detail, "TArrayOfString"));
        }
    }
    pascal_resolve_completions_free(&items);
    pascal_lsp_document_free(doc);
    doc = replace_line(source, "Sales.Select", "    Picked := sales.so", false, &pos);
    items = complete(doc, pos, &cursor);
    CHECK(label(&items, "SortBy"));
    CHECK(!label(&items, "Select"));
    CHECK(items.len == 1);
    CHECK(cursor.replace_start == pos.col - 2);
    pascal_resolve_completions_free(&items);
    pascal_lsp_document_free(doc);
    items = complete_after(source, "TDataFrame.");
    CHECK(label(&items, "Create"));
    CHECK(!label(&items, "SortBy"));
    pascal_resolve_completions_free(&items);
    items = complete_after(source, "Sales.Column('sales').");
    CHECK(label(&items, "Count"));
    CHECK(label(&items, "Values"));
    CHECK(!label(&items, "SortBy"));
    pascal_resolve_completions_free(&items);
    CHECK(completes_after(source, "Sales['sales'].", "Count"));
    CHECK(completes_after(source, "Frames[0].", "RowCount"));
    doc = replace_line(source, "Frames := nil;", "    Iris.Select(['a']).", false, &pos);
    items = complete(doc, pos, &cursor);
    CHECK(label(&items, "SortBy"));
    pascal_resolve_completions_free(&items);
    pascal_lsp_document_free(doc);
    doc = replace_line(source, "Frames := nil;", "    datamunge.", false, &pos);
    items = complete(doc, pos, &cursor);
    CHECK(label(&items, "TDataFrame"));
    CHECK(label(&items, "Iris"));
    pascal_resolve_completions_free(&items);
    pascal_lsp_document_free(doc);
    CHECK(completes_after(source, "N := AFrame.", "RowCount"));
    doc = replace_line(source, "WriteLn(ATitle", "  a", true, &pos);
    items = complete(doc, pos, &cursor);
    CHECK(label(&items, "AFrame"));
    CHECK(label(&items, "ATitle"));
    CHECK(label(&items, "Assigned"));
    CHECK(label(&items, "and"));
    pascal_resolve_completions_free(&items);
    PascalLspDocument *main = replace_line(doc, "    Frames := nil;", "    n", false, &pos);
    items = complete(main, pos, &cursor);
    CHECK(!label(&items, "N"));
    CHECK(label(&items, "nil"));
    pascal_resolve_completions_free(&items);
    pascal_lsp_document_free(main);
    pascal_lsp_document_free(doc);
    doc = replace_line(source, "    Frames := nil;", "    TData", false, &pos);
    items = complete(doc, pos, &cursor);
    CHECK(label(&items, "TDataFrame"));
    pascal_resolve_completions_free(&items);
    pascal_lsp_document_free(doc);
    items = complete(source, find_in(source, "'sales.csv'", 0, 3), &cursor);
    CHECK(!items.len);
    pascal_resolve_completions_free(&items);
    items = complete(source, find_in(source, "// CMD", 0, 5), &cursor);
    CHECK(!items.len);
    pascal_resolve_completions_free(&items);
    pascal_lsp_document_free(source);
}

static void test_hover(void) {
    set_root(SV_LIT(FIXTURES));
    PascalLspDocument *doc = fixture(EXAMPLE);
    const Position select = find_in(doc, "Sales.Select", 0, 7);
    PascalNativeHover result = hover(doc, select);
    CHECK(result.found);
    CHECK(has_text(&result.text, "function Select(const ASelectedColumns: TArrayOfString): TDataFrame"));
    CHECK(has_text(&result.text, "`datamunge::DataFrame::select`"));
    CHECK(result.range.col == select.col - 1);
    str_free(&result.text);
    result = hover(doc, find_in(doc, "TDataFrame.Create(", 0, 12));
    CHECK(has_text(&result.text, "constructor Create(const APath: String)"));
    CHECK(has_text(&result.text, "more overload"));
    str_free(&result.text);
    CHECK(hover_has(doc, "sales.Free", 1, "Sales: TDataFrame"));
    CHECK(hover_has(doc, "N := AFrame", 6, "(parameter) AFrame: TDataFrame"));
    CHECK(hover_has(doc, "Picked: TDataFrame", 9, "SWIG-friendly facade"));
    CHECK(hover_has(doc, "Show(Picked", 1, "Prints the frame's size."));
    CHECK(hover_has(doc, "WriteLn(ATitle", 2, "procedure WriteLn"));
    CHECK(hover_has(doc, "Frames[0].RowCount", 12, "function RowCount: Integer"));
    PascalLspDocument *binding = fixture(BINDING);
    CHECK(hover_has(binding, "function TDataFrame.Select", 21, "datamunge::DataFrame::select"));
    CHECK(hover_has(binding, "Result := Self", 11, "Self: TDataFrame"));
    result = hover(doc, find_in(doc, "begin", 0, 1));
    CHECK(!result.found);
    str_free(&result.text);
    pascal_lsp_document_free(binding);
    pascal_lsp_document_free(doc);
}

static void test_signature(void) {
    set_root(SV_LIT(FIXTURES));
    PascalLspDocument *source = fixture(EXAMPLE);
    Position pos;
    PascalLspDocument *doc = replace_line(source, "    Frames := nil;", "    Sales.SortBy('x', ", false, &pos);
    PascalNativeSignature sig = pascal_lsp_signature(&workspace, doc, pos.line, pos.col);
    CHECK(sig.found);
    CHECK(sv_eq_cstr(str_view(&sig.label), "SortBy(const AColumn: String; AAscending: Boolean = True): TDataFrame"));
    CHECK(sig.active_param == 1);
    CHECK(sig.params.len == 2);
    CHECK(has_text(&sig.documentation, "Rows sorted by a column."));
    pascal_resolve_signature_free(&sig);
    pascal_lsp_document_free(doc);
    doc = replace_line(source, "    Frames := nil;", "    Show(", false, &pos);
    sig = pascal_lsp_signature(&workspace, doc, pos.line, 9);
    CHECK(sig.found && sig.active_param == 0 && has_text(&sig.label, "AFrame: TDataFrame"));
    pascal_resolve_signature_free(&sig);
    pascal_lsp_document_free(doc);
    doc = replace_line(source, "    Frames := nil;", "    x := 1;", false, &pos);
    sig = pascal_lsp_signature(&workspace, doc, pos.line, 10);
    CHECK(!sig.found);
    pascal_resolve_signature_free(&sig);
    pascal_lsp_document_free(doc);
    pascal_lsp_document_free(source);
}

static void test_navigation(void) {
    set_root(SV_LIT(FIXTURES));
    PascalLspDocument *doc = fixture(EXAMPLE), *binding = fixture(BINDING);
    const Position select = find_in(doc, "Sales.Select", 0, 7);
    PascalNavigationLocations defs = definition(doc, select);
    CHECK(defs.len);
    CHECK(sv_eq_cstr(path_basename(pascal_lsp_location_path(doc, &defs.items[0])), "datamunge.pas"));
    CHECK(defs.items[0].range.line == find_in(binding, "function Select(", 0, 0).line);
    array_free(&defs);
    defs = definition(doc, find_in(doc, "Picked: TDataFrame", 0, 9));
    CHECK(defs.len && defs.items[0].range.line == find_in(binding, "TDataFrame = class(", 0, 0).line);
    array_free(&defs);
    const Position value = find_in(doc, "sales.Free", 0, 1);
    defs = definition(doc, value);
    CHECK(defs.len == 1 && !pascal_lsp_location_path(doc, &defs.items[0]).len &&
          defs.items[0].range.line == find_in(doc, "Sales, Picked", 0, 0).line);
    array_free(&defs);
    const Position decl = find_in(binding, "function Select(", 0, 10);
    defs = definition(binding, decl);
    CHECK(defs.len == 1 && defs.items[0].range.line == find_in(binding, "function TDataFrame.Select", 0, 0).line);
    array_free(&defs);
    defs = definition(binding, find_in(binding, "function TDataFrame.Select", 0, 21));
    CHECK(defs.len == 1 && defs.items[0].range.line == decl.line);
    array_free(&defs);
    PascalNavigationReferences refs = pascal_lsp_references(&workspace, doc, value.line, value.col);
    CHECK(refs.len == 6);
    CHECK(refs.items[0].is_definition && !refs.items[1].is_definition);
    Str error = STR_INIT;
    PascalFormatEdits edits = pascal_lsp_rename(&workspace, doc, value.line, value.col, SV_LIT("Revenue"), &error);
    CHECK(!error.len && edits.len == refs.len);
    pascal_lsp_format_edits_free(&edits);
    array_free(&refs);
    edits = pascal_lsp_rename(&workspace, doc, value.line, value.col, SV_LIT("begin"), &error);
    CHECK(error.len);
    pascal_lsp_format_edits_free(&edits);
    str_free(&error);
    PascalRenameTarget target;
    pascal_lsp_prepare_rename(&workspace, doc, select.line, select.col, &target);
    CHECK(!target.found);
    pascal_lsp_document_free(doc);
    pascal_lsp_document_free(binding);
}

static PascalFormatEdits format(StrView text, int first, int last, Str *error) {
    Lines lines = split(text);
    PascalFormatEdits edits = pascal_lsp_format_edits(lines.items, lines.len, 2, first, last, error);
    array_free(&lines);
    return edits;
}

static void test_formatting(void) {
    Str error = STR_INIT;
    const StrView source = SV_LIT("program p;\nbegin\nif x then\ny:=1;\nend.\n");
    PascalFormatEdits edits = format(source, -1, -1, &error);
    CHECK(!error.len);
    CHECK(edits.len == 2);
    CHECK(sv_eq_cstr(str_view(&edits.items[0].text), "  if x then"));
    CHECK(sv_eq_cstr(str_view(&edits.items[1].text), "    y := 1;"));
    pascal_lsp_format_edits_free(&edits);
    edits = format(SV_LIT("program p;\nbegin\n  if x then\n    y := 1;\nend.\n"), -1, -1, &error);
    CHECK(!edits.len);
    pascal_lsp_format_edits_free(&edits);
    edits = format(source, 3, 3, &error);
    CHECK(edits.len == 1 && edits.items[0].range.line == 3);
    pascal_lsp_format_edits_free(&edits);
    edits = format(SV_LIT("program p;\nbegin\n  x := 'oops;\nend.\n"), -1, -1, &error);
    CHECK(error.len);
    pascal_lsp_format_edits_free(&edits);
    const char *const fixtures[] = {EXAMPLE, BINDING};
    for (size_t i = 0; i < sizeof(fixtures) / sizeof(fixtures[0]); ++i) {
        Str text = read_file(fixtures[i]);
        edits = format(str_view(&text), -1, -1, &error);
        CHECK(!edits.len && !error.len);
        pascal_lsp_format_edits_free(&edits);
        str_free(&text);
    }
    str_free(&error);
}

static void set_env(const char *key, const char *value) {
#ifdef _WIN32
    if (_putenv_s(key, value ? value : "")) abort();
#else
    if (value ? setenv(key, value, 1) : unsetenv(key)) abort();
#endif
}

static void write_unit(const Str *root, const char *file, const char *name) {
    Str path = path_join(str_view(root), sv_from_cstr(file));
    Str text = str_printf("unit %s;\ninterface\nprocedure %sProc;\nimplementation\n"
                          "procedure %sProc; begin end;\nend.\n", name, name, name);
    if (!fs_write_file(str_cstr(&path), str_view(&text))) abort();
    str_free(&text);
    str_free(&path);
}

static void test_workspace(void) {
    Str temp = STR_INIT;
    fs_temp_dir(&temp);
#ifdef _WIN32
    const int pid = _getpid();
#else
    const int pid = (int)getpid();
#endif
    Str name = str_printf("mep-pascal-lsp-test-%d", pid);
    Str root = path_join(str_view(&temp), str_view(&name));
    (void)fs_remove_all(str_cstr(&root));
    const char *const directories[] = {"src", "build", ".hidden"};
    for (size_t i = 0; i < sizeof(directories) / sizeof(directories[0]); ++i) {
        Str path = path_join(str_view(&root), sv_from_cstr(directories[i]));
        if (!fs_mkdir_p(str_cstr(&path))) abort();
        str_free(&path);
    }
    write_unit(&root, "src/kept.pas", "Kept");
    write_unit(&root, "build/skipped.pas", "Built");
    write_unit(&root, ".hidden/skipped.pp", "Hidden");
#ifndef _WIN32
    Str src = path_join(str_view(&root), SV_LIT("src"));
    Str link = path_join(str_view(&root), SV_LIT("link"));
    (void)symlink(str_cstr(&src), str_cstr(&link));
    str_free(&src);
    str_free(&link);
#endif
    set_root(str_view(&root));
    CHECK(!doc_equals("KeptProc", NULL, SV_LIT("")));
    CHECK(doc_equals("BuiltProc", NULL, SV_LIT("")));
    CHECK(doc_equals("HiddenProc", NULL, SV_LIT("")));
    CHECK(doc_has("keptproc", NULL, "procedure KeptProc"));
    const char *old = getenv("MEP_PASCAL_PATH");
    const bool had_old = old != NULL;
    Str saved = str_from_cstr(old);
    set_env("MEP_PASCAL_PATH", BINDING);
    set_root(str_view(&root));
    CHECK(!doc_equals("TDataFrame.Select", NULL, SV_LIT("")));
    CHECK(!doc_equals("KeptProc", NULL, SV_LIT("")));
    set_env("MEP_PASCAL_PATH", had_old ? str_cstr(&saved) : NULL);
    str_free(&saved);
    write_unit(&root, "src/later.pas", "Later");
    CHECK(doc_equals("LaterProc", NULL, SV_LIT("")));
    Str later = path_join(str_view(&root), SV_LIT("src/later.pas"));
    pascal_workspace_index_file(&workspace, str_view(&later));
    CHECK(!doc_equals("LaterProc", NULL, SV_LIT("")));
    (void)fs_remove_all(str_cstr(&root));
    str_free(&later);
    str_free(&root);
    str_free(&name);
    str_free(&temp);
}

static Str big_unit(int classes) {
    Str text = str_from_cstr("unit big;\n\n{$mode objfpc}{$H+}\n\ninterface\n\ntype\n");
    for (int c = 0; c < classes; ++c) {
        str_appendf(&text, "  /// <summary>Class %d.</summary>\n  TBig%d = class(TObject)\n  public\n", c, c);
        for (int m = 0; m < 20; ++m) {
            str_appendf(&text, "    /// <summary>Calls the C++ method <c>big::m%d</c>.</summary>\n", m);
            str_append_cstr(&text, "    /// <param name=\"AValue\">A <c>Double</c>.</param>\n");
            str_appendf(&text, "    function M%d(const AValue: Double): TBig%d; overload;\n", m, c);
        }
        str_append_cstr(&text, "  end;\n\n");
    }
    str_append_cstr(&text, "implementation\n\n");
    for (int c = 0; c < classes; ++c) {
        for (int m = 0; m < 20; ++m) {
            str_appendf(&text, "function TBig%d.M%d(const AValue: Double): TBig%d;\n"
                               "begin\n  Result := Self;\nend;\n\n", c, m, c);
        }
    }
    str_append_cstr(&text, "end.\n");
    return text;
}

static void test_large(void) {
    Str text = big_unit(600);
    Lines lines = split(str_view(&text));
    CHECK(lines.len > 90000);
    const int64_t start = time_monotonic_ns();
    PascalLspDocument *doc = pascal_lsp_analyze(lines.items, lines.len, SV_LIT(""), SV_LIT(""));
    const int64_t ms = (time_monotonic_ns() - start) / INT64_C(1000000);
    printf("pascal_lsp_test: analysed %zu lines in %" PRId64 " ms\n", lines.len, ms);
    CHECK(ms < 3000);
    PascalSyntaxDiagnostics ds = diagnostics(doc);
    CHECK(!ds.len);
    pascal_lsp_syntax_diagnostics_free(&ds);
    CHECK(doc_has("TBig599.M19", doc, "big::m19"));
    Position pos = find_in(doc, "Result := Self;", 11999, 15);
    const int64_t query_start = time_monotonic_ns();
    PascalNativeHover result = hover(doc, (Position){pos.line, pos.col - 1});
    PascalCompletionCursor cursor;
    PascalNativeCompletions completions = complete(doc, pos, &cursor);
    CHECK((time_monotonic_ns() - query_start) / INT64_C(1000000) < 500);
    str_free(&result.text);
    pascal_resolve_completions_free(&completions);
    pascal_lsp_document_free(doc);
    array_free(&lines);
    str_free(&text);
}

static void test_robustness(void) {
    static const char *const samples[] = {
        "", "unit", "program", "begin", "end.", "type T = class", "procedure P(", "function F: ", "x := a.",
        "var a: array of", "type TP = procedure(x: Integer) of object;", "{ unterminated", "'unterminated",
        "(* x", "uses ;", "type T = record case Integer of 1: (a: Integer); end;", "a[1].b(2)^.c.", "Self.",
        "inherited Create(", "x := (y as TFoo).", "TFoo(x).", "with a do b.", "asm mov eax, 1 end;",
        "type TH = class helper for TObject procedure X; end;", "property P[i: Integer]: Integer read F;",
        "{$IFDEF X} begin {$ELSE} begin {$ENDIF} end.", "label 1; begin goto 1; 1: end.", "&begin := 1;",
        "generic TList<T> = class end; specialize TList<Integer>.",
    };
    set_root(SV_LIT(FIXTURES));
    for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); ++i) {
        PascalLspDocument *doc = analyze(sv_from_cstr(samples[i]), "");
        PascalSyntaxDiagnostics ds = diagnostics(doc);
        pascal_lsp_syntax_diagnostics_free(&ds);
        PascalNativeSymbols symbols = pascal_resolve_symbols(&doc->file->view, doc->lines, doc->line_count);
        pascal_resolve_symbols_free(&symbols);
        PascalSyntaxFolds folds = pascal_lsp_syntax_folds(doc->tree, &doc->lex.tokens);
        array_free(&folds);
        PascalNativeOutline outline = pascal_resolve_outline(&doc->file->view);
        pascal_resolve_outline_free(&outline);
        for (size_t line = 0; line < doc->line_count; ++line) {
            for (int col = 0; col <= (int)doc->lines[line].len; ++col) {
                const Position pos = {(int)line, col};
                PascalCompletionCursor cursor;
                PascalNativeCompletions items = complete(doc, pos, &cursor);
                pascal_resolve_completions_free(&items);
                PascalNativeHover result = hover(doc, pos);
                str_free(&result.text);
                PascalNativeSignature sig = pascal_lsp_signature(&workspace, doc, pos.line, pos.col);
                pascal_resolve_signature_free(&sig);
                PascalNavigationLocations defs = definition(doc, pos);
                array_free(&defs);
                PascalNavigationReferences refs = pascal_lsp_references(&workspace, doc, pos.line, pos.col);
                array_free(&refs);
            }
        }
        pascal_lsp_document_free(doc);
    }
    CHECK(true);
}

static void test_run_command(void) {
    set_env("MEP_FPC", "/opt/fpc/bin/fpc");
    set_env("XDG_CACHE_HOME", "/tmp/cache");
    Str command = pascal_lsp_run_file_command(SV_LIT("/work/ex/hello.pas"));
    CHECK(has_text(&command, "mkdir -p '/tmp/cache/mep/pascal/hello-"));
    CHECK(has_text(&command, "'/opt/fpc/bin/fpc' "));
    CHECK(has_text(&command, "-Fu'/work/ex'"));
    CHECK(has_text(&command, "'/work/ex/hello.pas' && '/tmp/cache/mep/pascal/hello-"));
    str_free(&command);
}

int main(void) {
    pascal_workspace_init(&workspace);
    test_diagnostics();
    test_symbols_folds();
    test_docs();
    test_completion();
    test_hover();
    test_signature();
    test_navigation();
    test_formatting();
    test_workspace();
    test_large();
    test_robustness();
    test_run_command();
    pascal_workspace_free(&workspace);
    printf("pascal_lsp_test: %d checks passed\n", checks);
    return 0;
}
