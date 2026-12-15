// Windowless tests for the native Visual Basic language engine.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/thread.h"
#include "platform_compat.h"
#include "vb_lsp_complete.h"
#include "vb_lsp_edits.h"
#include "vb_lsp_native.h"
#include "vb_lsp_presentation.h"
#include "vb_lsp_project.h"
#include "vb_lsp_refs.h"
#include "vb_lsp_syntax.h"
#include "vb_lsp_xml.h"

#define FIXTURES MEP_SOURCE_DIR "/test/fixtures/vb"
#define PROGRAM FIXTURES "/app/Program.vb"
#define LIBRARY FIXTURES "/datamunge/Datamunge.vb"

static int checks;

static void check(bool ok, const char *expression, int line) {
    checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

static bool has(const Str *text, const char *needle) {
    return sv_find(str_view(text), sv_from_cstr(needle), 0) != SV_NPOS;
}

static bool equals(const Str *text, const char *expected) {
    return sv_eq_cstr(str_view(text), expected);
}

typedef ARRAY(StrView) Lines;

static Lines split(StrView text) {
    Lines lines = ARRAY_INIT;
    StrView line;
    while (sv_split_next(&text, '\n', &line)) array_push(&lines, line);
    return lines;
}

static Str read_file(const char *path) {
    Str text = STR_INIT;
    if (!fs_read_file(path, &text)) {
        fprintf(stderr, "cannot read %s\n", path);
        abort();
    }
    return text;
}

static VbNativeDocument *analyze(const Lines *lines, const char *path) {
    return vb_lsp_analyze(lines->items, lines->len, sv_from_cstr(path));
}

static VbNativeDocument *analyze_text(StrView text, const char *path) {
    Lines lines = split(text);
    VbNativeDocument *doc = analyze(&lines, path);
    array_free(&lines);
    return doc;
}

static void set_workspace(void) {
    StrView root = SV_LIT(FIXTURES);
    vb_lsp_set_workspace(&root, 1);
}

typedef struct Position { int line, col; } Position;

static Position find(const Lines *lines, const char *needle, int delta) {
    for (size_t row = 0; row < lines->len; row++) {
        size_t at = sv_find(lines->items[row], sv_from_cstr(needle), 0);
        if (at != SV_NPOS) return (Position){(int)row, (int)at + delta};
    }
    fprintf(stderr, "fixture has no %s\n", needle);
    abort();
}

static void insert_line(Lines *lines, int row, StrView line) {
    size_t at = (size_t)row;
    array_reserve(lines, lines->len + 1);
    memmove(lines->items + at + 1, lines->items + at, (lines->len - at) * sizeof(line));
    lines->items[at] = line;
    lines->len++;
}

typedef struct Query {
    VbNativeFiles files;
    VbResolveContext ctx;
} Query;

static Query query(const VbNativeDocument *doc) {
    VbNativeFiles files = vb_lsp_files(doc);
    return (Query){files, {doc ? doc->source : NULL, files.items, files.len}};
}

static Str doc_for(const VbNativeDocument *doc, const char *name) {
    Query q = query(doc);
    Str text = vb_lsp_doc_for(q.files.items, q.files.len, sv_from_cstr(name));
    array_free(&q.files);
    return text;
}

static void check_doc(const VbNativeDocument *doc, const char *name, const char *expected) {
    Str text = doc_for(doc, name);
    CHECK(expected ? has(&text, expected) : !text.len);
    str_free(&text);
}

static VbNativeHover hover(const VbNativeDocument *doc, Position pos) {
    Query q = query(doc);
    VbNativeHover result = vb_lsp_hover(&q.ctx, pos.line, pos.col);
    array_free(&q.files);
    return result;
}

static void check_hover(const VbNativeDocument *doc, Position pos, const char *expected) {
    VbNativeHover result = hover(doc, pos);
    CHECK(expected ? result.found && has(&result.text, expected) : !result.found);
    str_free(&result.text);
}

static void test_diagnostics(void) {
    Str library = read_file(LIBRARY);
    VbNativeDocument *doc = analyze_text(str_view(&library), LIBRARY);
    VbSyntaxDiagnostics diagnostics = vb_lsp_syntax_diagnostics(doc->source);
    CHECK(!diagnostics.len);
    vb_lsp_syntax_diagnostics_free(&diagnostics);
    vb_lsp_document_free(doc);
    str_free(&library);

    doc = analyze_text(SV_LIT("Module M\n    Sub S()\n        Dim x = (1 +\n    End Sub\nEnd Module\n"), NULL);
    diagnostics = vb_lsp_syntax_diagnostics(doc->source);
    CHECK(diagnostics.len > 0);
    CHECK(has(&diagnostics.items[0].message, "syntax error"));
    const VbSyntaxDiagnostic *first = &diagnostics.items[0];
    CHECK(vb_lsp_diagnostic_fails(1));
    Str formatted = vb_lsp_format_diagnostic(SV_LIT("m.vb"), first->line, first->col, 1,
                                             str_view(&first->message), sv_from_cstr(first->code));
    CHECK(has(&formatted, "m.vb:") && has(&formatted, ": error:"));
    str_free(&formatted);
    vb_lsp_syntax_diagnostics_free(&diagnostics);
    vb_lsp_document_free(doc);

    doc = analyze_text(SV_LIT("Module M\n    Function F(from As Integer, [to] As Integer) As Integer\n"
                              "        Return G(from, [to])\n    End Function\n    Sub S()\n"
                              "        Dim a = {New(X As Double, Y As Double)() {(1, 2)}}\n"
                              "        Dim q = From v In a Where v IsNot Nothing Select v\n    End Sub\nEnd Module\n"), NULL);
    diagnostics = vb_lsp_syntax_diagnostics(doc->source);
    CHECK(!diagnostics.len);
    vb_lsp_syntax_diagnostics_free(&diagnostics);
    vb_lsp_document_free(doc);
}

static VbNativeCompletions complete(const VbNativeDocument *doc, int row, int col) {
    Query q = query(doc);
    VbNativeCompletions out = vb_lsp_complete(&q.ctx, row, col);
    array_free(&q.files);
    return out;
}

static bool has_label(const VbNativeCompletions *items, const char *label, int kind) {
    for (size_t i = 0; i < items->len; i++) {
        if (equals(&items->items[i].label, label) && (!kind || items->items[i].kind == kind)) return true;
    }
    return false;
}

static void test_escaped_names(void) {
    VbNativeDocument *doc = analyze_text(SV_LIT(
        "Class Frame\n    ''' <summary>Picks columns.</summary>\n"
        "    Public Function [Select](names As String()) As Frame\n        Return Me\n"
        "    End Function\nEnd Class\nModule M\n    Sub S(f As Frame)\n        f.Se\n"
        "        f.Select({\"a\"}).Select({\"b\"})\n    End Sub\nEnd Module\n"), NULL);
    check_doc(doc, "Frame.Select", "Picks columns.");
    VbNativeCompletions items = complete(doc, 8, 12);
    CHECK(has_label(&items, "Select", 0));
    vb_lsp_completions_free(&items);
    check_hover(doc, (Position){9, 28}, "Picks columns.");
    vb_lsp_document_free(doc);
}

static void test_symbols_and_folds(void) {
    Str library = read_file(LIBRARY);
    VbNativeDocument *doc = analyze_text(str_view(&library), LIBRARY);
    const VbDeclarations *decls = &doc->file.declarations;
    bool frame = false, sort = false, iris = false, summary = false;
    for (size_t i = 0; i < decls->len; i++) {
        const VbDeclaration *d = &decls->items[i];
        const VbDeclaration *parent = d->parent >= 0 ? &decls->items[d->parent] : NULL;
        if (equals(&d->name, "DataFrame") && vb_lsp_symbol_kind(d->kind) == 5) frame = true;
        if (equals(&d->name, "SortBy") && vb_lsp_symbol_kind(d->kind) == 6 && parent &&
            equals(&parent->name, "DataFrame")) {
            sort = true;
            Str first = vb_lsp_doc_first_sentence(str_view(&d->doc));
            summary = equals(&first, "Sorts the rows by one column.");
            str_free(&first);
        }
        if (equals(&d->name, "Iris") && parent && equals(&parent->name, "Data")) iris = true;
    }
    CHECK(frame && sort && iris);
    VbSyntaxFolds folds = vb_lsp_syntax_folds(doc->source);
    CHECK(folds.len > 10);
    bool comment = false;
    for (size_t i = 0; i < folds.len; i++) comment = comment || strcmp(folds.items[i].kind, "comment") == 0;
    CHECK(comment);
    CHECK(decls->len && decls->items[0].kind == VB_DECL_NAMESPACE && equals(&decls->items[0].name, "Datamunge"));
    CHECK(summary);
    array_free(&folds);
    vb_lsp_document_free(doc);
    str_free(&library);
}

static void test_docs(void) {
    set_workspace();
    CHECK(vb_lsp_index_size() > 10);
    Str sort = doc_for(NULL, "DataFrame.SortBy");
    CHECK(has(&sort, "Public Function SortBy(column As String, Optional descending As Boolean = False) As DataFrame"));
    CHECK(has(&sort, "Sorts the rows by one column."));
    CHECK(has(&sort, "**Parameters**\n\n- `column`: The column's name.\n- `descending`: Largest first."));
    CHECK(has(&sort, "**Returns:** A new, sorted frame."));
    CHECK(has(&sort, "**Exceptions**\n\n- `System.ArgumentException`: When there is no such column."));
    CHECK(has(&sort, "```vb\nDim sorted = df.SortBy(\"sepal_length\", descending:=True)\n```"));
    Str frame = doc_for(NULL, "Datamunge.DataFrame");
    CHECK(has(&frame, "A table of named columns of numbers."));
    CHECK(has(&frame, "Rows are numbered from 0. `DataFrame.SortBy` returns a new frame."));
    CHECK(has(&frame, "**Members**"));
    CHECK(has(&frame, "Makes a frame of `rows` rows and no columns."));
    check_doc(NULL, "Iris", "`sepal_length`");
    check_doc(NULL, "NoSuchThing", NULL);
    Str mixed = doc_for(NULL, "datamunge.dataframe.sortby");
    CHECK(sv_eq(str_view(&mixed), str_view(&sort)));
    str_free(&mixed);
    str_free(&frame);
    str_free(&sort);

    Str tmp = STR_INIT;
    fs_temp_dir(&tmp);
    Str extra = path_join(str_view(&tmp), SV_LIT("mep-vb-lsp-test-path"));
    Str fixture = path_join(str_view(&extra), SV_LIT("Extra.vb"));
    if (!fs_mkdir_p(str_cstr(&extra)) || !fs_write_file(str_cstr(&fixture), SV_LIT(
        "''' <summary>From the path.</summary>\nPublic Module Extra\n"
        "    ''' <summary>Adds one.</summary>\n    Public Function Inc(x As Integer) As Integer\n        Return x + 1\n"
        "    End Function\nEnd Module\n"))) abort();
    Str search = str_from_cstr("/nonexistent:");
    str_append(&search, str_view(&extra));
    setenv("MEP_VB_PATH", str_cstr(&search), 1);
    set_workspace();
    check_doc(NULL, "Extra.Inc", "Adds one.");
    unsetenv("MEP_VB_PATH");
    fs_remove_all(str_cstr(&extra));
    set_workspace();
    check_doc(NULL, "Extra.Inc", NULL);
    str_free(&search);
    str_free(&fixture);
    str_free(&extra);
    str_free(&tmp);
}

static void test_hover(void) {
    set_workspace();
    Str source = read_file(PROGRAM);
    Lines lines = split(str_view(&source));
    VbNativeDocument *doc = analyze(&lines, PROGRAM);
    Position at = find(&lines, "Dim df", 4);
    VbNativeHover h = hover(doc, at);
    CHECK(h.found && has(&h.text, "Dim df As DataFrame"));
    CHECK(has(&h.text, "A table of named columns of numbers."));
    str_free(&h.text);
    h = hover(doc, find(&lines, "df.SortBy", 3));
    CHECK(h.found && has(&h.text, "Public Function SortBy(") && has(&h.text, "**Returns:** A new, sorted frame."));
    str_free(&h.text);
    check_hover(doc, find(&lines, "sorted.Head", 7), "Public Function Head(column As String, n As Integer) As Double()");
    check_hover(doc, find(&lines, "fresh.RowCount", 0), "Dim fresh As DataFrame");
    check_hover(doc, find(&lines, "typed.RowCount", 6), "Public ReadOnly Property RowCount As Integer");
    check_hover(doc, find(&lines, "made.RowCount", 1), "Dim made As DataFrame");
    check_hover(doc, find(&lines, "New DataFrame(3)", 5), "Public Sub New(rows As Integer)");
    check_hover(doc, find(&lines, "Data.Iris", 1), "Public Module Data");
    h = hover(doc, find(&lines, "Sub Main(args", 10));
    CHECK(h.found && has(&h.text, "(parameter) args As String()") && has(&h.text, "Ignored."));
    str_free(&h.text);
    check_hover(doc, find(&lines, "Dim df", 1), NULL);
    vb_lsp_document_free(doc);

    int row = find(&lines, "End Sub", 0).line;
    insert_line(&lines, row, SV_LIT("        Dim q = New Global.Datamunge.DataFrame(1)"));
    doc = analyze(&lines, PROGRAM);
    int col = (int)sv_find(lines.items[row], SV_LIT("DataFrame("), 0) + 2;
    check_hover(doc, (Position){row, col}, "Public Sub New(rows As Integer)");
    check_hover(doc, (Position){row, 13}, "Dim q As DataFrame");
    vb_lsp_document_free(doc);
    array_free(&lines);
    str_free(&source);
}

static VbNativeCompletions complete_insert(Lines *lines, int row, StrView text, int col) {
    lines->items[row] = text;
    VbNativeDocument *doc = analyze(lines, PROGRAM);
    VbNativeCompletions items = complete(doc, row, col);
    vb_lsp_document_free(doc);
    return items;
}

static void test_completion(void) {
    set_workspace();
    Str source = read_file(PROGRAM);
    Lines lines = split(str_view(&source));
    int row = find(&lines, "End Sub", 0).line;
    insert_line(&lines, row, SV_LIT(""));
    VbNativeCompletions items = complete_insert(&lines, row, SV_LIT("        df.So"), 13);
    CHECK(items.len == 1 && equals(&items.items[0].label, "SortBy"));
    CHECK(items.items[0].replace_start == 11 && items.items[0].replace_end == 13);
    CHECK(has(&items.items[0].documentation, "Sorts the rows"));
    vb_lsp_completions_free(&items);
    items = complete_insert(&lines, row, SV_LIT("        df."), 11);
    CHECK(has_label(&items, "SortBy", 0) && has_label(&items, "Head", 0) && !has_label(&items, "New", 0));
    vb_lsp_completions_free(&items);
    StrView chained = SV_LIT("        df.SortBy(\"a\").He");
    items = complete_insert(&lines, row, chained, (int)chained.len);
    CHECK(items.len == 1 && equals(&items.items[0].label, "Head"));
    vb_lsp_completions_free(&items);
    items = complete_insert(&lines, row, SV_LIT("        Data."), 13);
    CHECK(items.len == 1 && equals(&items.items[0].label, "Iris"));
    vb_lsp_completions_free(&items);
    items = complete_insert(&lines, row, SV_LIT("        Datamunge.Da"), 20);
    CHECK(items.len == 2);
    vb_lsp_completions_free(&items);
    items = complete_insert(&lines, row, SV_LIT("        so"), 10);
    CHECK(items.len && equals(&items.items[0].label, "sorted"));
    vb_lsp_completions_free(&items);
    items = complete_insert(&lines, row, SV_LIT("        Dat"), 11);
    CHECK(has_label(&items, "DataFrame", 7) && has_label(&items, "Date", 0));
    vb_lsp_completions_free(&items);
    items = complete_insert(&lines, row, SV_LIT("        ' df."), 13);
    CHECK(!items.len);
    vb_lsp_completions_free(&items);
    array_free(&lines);
    str_free(&source);
}

static VbNativeSignature signature_insert(Lines *lines, int row, StrView text, int col) {
    lines->items[row] = text;
    VbNativeDocument *doc = analyze(lines, PROGRAM);
    Query q = query(doc);
    VbNativeSignature result = vb_lsp_signature(&q.ctx, row, col);
    array_free(&q.files);
    vb_lsp_document_free(doc);
    return result;
}

static void test_signature(void) {
    set_workspace();
    Str source = read_file(PROGRAM);
    Lines lines = split(str_view(&source));
    int row = find(&lines, "End Sub", 0).line;
    insert_line(&lines, row, SV_LIT(""));
    StrView call = SV_LIT("        df.SortBy(\"x\", ");
    VbNativeSignature sig = signature_insert(&lines, row, call, (int)call.len);
    CHECK(sig.found);
    CHECK(equals(&sig.label, "SortBy(column As String, Optional descending As Boolean = False) As DataFrame"));
    CHECK(sig.params.len == 2 && sig.active_param == 1);
    CHECK(has(&sig.documentation, "`descending`: Largest first."));
    vb_lsp_signature_free(&sig);
    call = SV_LIT("        Dim q = New DataFrame(");
    sig = signature_insert(&lines, row, call, (int)call.len);
    CHECK(sig.found && equals(&sig.label, "New DataFrame(rows As Integer)") && sig.active_param == 0);
    vb_lsp_signature_free(&sig);
    sig = signature_insert(&lines, row, SV_LIT("        Dim q = (1 + 2)"), 20);
    CHECK(!sig.found);
    vb_lsp_signature_free(&sig);
    array_free(&lines);
    str_free(&source);
}

static void test_navigation(void) {
    set_workspace();
    Str source = read_file(PROGRAM), library = read_file(LIBRARY);
    Lines lines = split(str_view(&source)), lib = split(str_view(&library));
    VbNativeDocument *doc = analyze(&lines, PROGRAM);
    Query q = query(doc);
    Position at = find(&lines, "df.SortBy", 4);
    VbNativeDefinition def = vb_lsp_definition(&q.ctx, at.line, at.col);
    CHECK(def.found && def.file);
    CHECK(has(&q.files.items[def.file]->path, "Datamunge.vb"));
    CHECK(def.range.line == find(&lib, "Public Function SortBy", 0).line);
    at = find(&lines, "sorted.Head", 1);
    def = vb_lsp_definition(&q.ctx, at.line, at.col);
    CHECK(def.found && !def.file && def.range.line == find(&lines, "Dim sorted", 0).line);
    VbNativeReferences refs = vb_lsp_references(&q.ctx, at.line, at.col);
    CHECK(refs.len == 4);
    int defs_seen = 0;
    for (size_t i = 0; i < refs.len; i++) defs_seen += refs.items[i].is_definition;
    CHECK(defs_seen == 1);
    Str error = STR_INIT;
    CHECK(vb_lsp_validate_rename(SV_LIT("ordered"), &error) && !error.len);
    Str replacement = vb_lsp_rename_text(SV_LIT("ordered"), refs.items[0].escaped);
    CHECK(equals(&replacement, "ordered"));
    CHECK(!vb_lsp_validate_rename(SV_LIT("End"), &error) && error.len);
    VbNativeRenameTarget target = vb_lsp_prepare_rename(doc->source, at.line, at.col);
    CHECK(target.found && sv_eq_cstr(target.placeholder, "sorted"));
    str_free(&replacement);
    str_free(&error);
    array_free(&refs);
    array_free(&q.files);
    vb_lsp_document_free(doc);
    array_free(&lib);
    array_free(&lines);
    str_free(&library);
    str_free(&source);
}

static void test_formatting(void) {
    Str error = STR_INIT;
    Lines lines = split(SV_LIT("Module M\nsub s()\ndim x=1\nend sub\nEnd Module\n"));
    VbLspFormatEdits edits = ARRAY_INIT;
    CHECK(vb_lsp_format_edits(lines.items, lines.len, 4, -1, -1, &edits, &error) && !error.len);
    CHECK(edits.len == 3);
    CHECK(edits.items[0].line == 1 && equals(&edits.items[0].new_text, "    Sub s()"));
    CHECK(equals(&edits.items[1].new_text, "        Dim x = 1"));
    vb_lsp_format_edits_free(&edits);
    CHECK(vb_lsp_format_edits(lines.items, lines.len, 4, 2, 2, &edits, &error) &&
          edits.len == 1 && edits.items[0].line == 2);
    vb_lsp_format_edits_free(&edits);
    array_free(&lines);
    Str library = read_file(LIBRARY);
    lines = split(str_view(&library));
    CHECK(vb_lsp_format_edits(lines.items, lines.len, 4, -1, -1, &edits, &error) && !edits.len);
    array_free(&lines);
    str_free(&library);
    lines = split(SV_LIT("Dim d = <a>x</a>\n"));
    CHECK(!vb_lsp_format_edits(lines.items, lines.len, 4, -1, -1, &edits, &error) && error.len);
    vb_lsp_format_edits_free(&edits);
    array_free(&lines);
    str_free(&error);
}

static void test_project(void) {
    Str error = STR_INIT, tmp = STR_INIT;
    fs_temp_dir(&tmp);
    Str cache = path_join(str_view(&tmp), SV_LIT("mep-vb-lsp-test-run"));
    fs_remove_all(str_cstr(&cache));
    Str existing = vb_lsp_run_project(SV_LIT(PROGRAM), str_view(&cache), &error);
    CHECK(has(&existing, "App.vbproj"));
    Str generated = vb_lsp_run_project(SV_LIT(FIXTURES "/Kitchen.vb"), str_view(&cache), &error);
    if (!has(&generated, str_cstr(&cache))) {
        fprintf(stderr, "note: a .vbproj above test/fixtures/vb was used: %s\n", str_cstr(&generated));
    } else {
        Str xml = read_file(str_cstr(&generated));
        CHECK(has(&xml, "<OutputType>Exe</OutputType>"));
        CHECK(has(&xml, "Kitchen.vb\" />"));
        Str same = vb_lsp_run_project(SV_LIT(FIXTURES "/Kitchen.vb"), str_view(&cache), &error);
        CHECK(sv_eq(str_view(&same), str_view(&generated)));
        str_free(&same);
        str_free(&xml);
    }
    Str missing = vb_lsp_run_project(SV_LIT("/no/such/file.vb"), str_view(&cache), &error);
    CHECK(!missing.len && error.len);
    fs_remove_all(str_cstr(&cache));
    str_free(&missing);
    str_free(&generated);
    str_free(&existing);
    str_free(&cache);
    str_free(&tmp);
    str_free(&error);
}

static void test_large(void) {
    Str big = str_from_cstr("Namespace Big\n");
    for (int i = 0; i < 6000; i++)
        str_appendf(&big, "    ''' <summary>Class %d.</summary>\n    Public Class C%d\n"
                    "        ''' <summary>Doubles.</summary>\n        Public Function F(x As Integer) As C%d\n"
                    "            Dim y = New C%d()\n            If x > 0 Then\n                Return y\n"
                    "            End If\n            Return y.F(x - 1)\n        End Function\n    End Class\n",
                    i, i, i, i);
    str_append_cstr(&big, "End Namespace\n");
    Lines lines = split(str_view(&big));
    CHECK(lines.len > 60000);
    int64_t start = time_monotonic_ns();
    VbNativeDocument *doc = analyze(&lines, NULL);
    int64_t analyzed = time_monotonic_ns();
    int line = (int)lines.len - 5;
    int member = (int)sv_find(lines.items[line], SV_LIT(".F"), 0) + 1;
    int call = (int)sv_find(lines.items[line], SV_LIT("(x"), 0) + 1;
    Query q = query(doc);
    VbNativeHover h = vb_lsp_hover(&q.ctx, line, member);
    VbNativeCompletions items = vb_lsp_complete(&q.ctx, line, 20);
    VbNativeSignature sig = vb_lsp_signature(&q.ctx, line, call);
    vb_lsp_definition(&q.ctx, line, member);
    int64_t completed = time_monotonic_ns();
    CHECK(h.found && has(&h.text, "Doubles."));
    double analyse = (double)(analyzed - start) / 1e9, queries = (double)(completed - analyzed) / 1e9;
    printf("vb_lsp_test: %zu lines analysed in %.2fs, 4 queries in %.3fs\n", lines.len, analyse, queries);
    CHECK(analyse < 5.0);
    CHECK(queries < 1.0);
    VbSyntaxDiagnostics diagnostics = vb_lsp_syntax_diagnostics(doc->source);
    CHECK(!diagnostics.len);
    vb_lsp_syntax_diagnostics_free(&diagnostics);
    vb_lsp_signature_free(&sig);
    vb_lsp_completions_free(&items);
    str_free(&h.text);
    array_free(&q.files);
    vb_lsp_document_free(doc);
    array_free(&lines);
    str_free(&big);
}

static void test_robustness(void) {
    set_workspace();
    Str text = read_file(PROGRAM);
    for (size_t n = 0; n <= text.len; n += 3) {
        Lines lines = split(sv_sub(str_view(&text), 0, n));
        VbNativeDocument *doc = analyze(&lines, PROGRAM);
        int last = (int)lines.len - 1, col = (int)lines.items[last].len;
        Query q = query(doc);
        VbSyntaxDiagnostics diag = vb_lsp_syntax_diagnostics(doc->source);
        VbNativeCompletions items = vb_lsp_complete(&q.ctx, last, col);
        VbNativeHover hover_text = vb_lsp_hover(&q.ctx, last, col);
        VbNativeSignature sig = vb_lsp_signature(&q.ctx, last, col);
        vb_lsp_definition(&q.ctx, last, col);
        VbNativeReferences refs = vb_lsp_references(&q.ctx, last, col);
        for (size_t i = 0; i < doc->file.declarations.len; i++) vb_lsp_symbol_kind(doc->file.declarations.items[i].kind);
        VbSyntaxFolds folds = vb_lsp_syntax_folds(doc->source);
        VbNativeHover outside = vb_lsp_hover(&q.ctx, last + 5, col + 5);
        str_free(&outside.text);
        str_free(&hover_text.text);
        vb_lsp_signature_free(&sig);
        vb_lsp_completions_free(&items);
        vb_lsp_syntax_diagnostics_free(&diag);
        array_free(&refs);
        array_free(&folds);
        array_free(&q.files);
        vb_lsp_document_free(doc);
        array_free(&lines);
    }
    str_free(&text);
}

int main(void) {
    test_diagnostics();
    test_symbols_and_folds();
    test_escaped_names();
    test_docs();
    test_hover();
    test_completion();
    test_signature();
    test_navigation();
    test_formatting();
    test_project();
    test_large();
    test_robustness();
    printf("vb_lsp_test: %d checks passed\n", checks);
    return 0;
}
