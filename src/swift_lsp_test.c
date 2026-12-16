#include "indexed_lsp_test.h"
#include "test_workspace.h"
#include "indexed_lsp_scan.h"
#define FIXTURES MEP_SOURCE_DIR "/test/fixtures/swift"
#define EXAMPLE FIXTURES "/example.swift"
#define BINDING FIXTURES "/Sources/Datamunge/Datamunge.swift"
static size_t line_start(StrView text, int row) {
    size_t start = 0;
    for (int i = 0; i < row; i++)
        start = sv_find_char(text, '\n', start) + 1;
    return start;
}
static Position probe(StrView *text, const char *s) {
    Position p = find_position(*text, "print(top as Any", 0, 0);
    size_t at = line_start(*text, p.line);
    *text =
        indexed_concat(&arena, sv_sub(*text, 0, at), SV_LIT("    "), sv_from_cstr(s), SV_LIT("\n"), sv_tail(*text, at));
    return (Position){p.line, (int)strlen(s) + 4};
}
static StrView last_line(StrView text, StrView replacement) {
    size_t at = sv_rfind_char(text, '\n');
    return indexed_concat(&arena, sv_sub(text, 0, at == SV_NPOS ? 0 : at + 1), replacement);
}
static IndexedQuery at_end(IndexedDocument *doc, StrView text) {
    IndexedStrings lines = indexed_lines(&arena, text);
    return query(doc, (int)lines.len - 1, (int)lines.items[lines.len - 1].len);
}
static bool equivalent(StrView path, const char *file) {
    Str a = indexed_real(path.ptr), b = indexed_real(file);
    bool same = sv_eq(str_view(&a), str_view(&b));
    str_free(&a);
    str_free(&b);
    return same;
}
static void test_diagnostics(void) {
    IndexedDocument *clean = analyze(read_fixture(BINDING), BINDING);
    CHECK((!indexed_diagnostics(query(clean, 0, 0)).len));
    IndexedDocument *ex = analyze(read_fixture(EXAMPLE), EXAMPLE);
    CHECK((!indexed_diagnostics(query(ex, 0, 0)).len));
    // tree-sitter-swift's recovery on a closure returning `()` (datamunge's Rosetta.swift) is not an error.
    CHECK((!indexed_diagnostics(
                query(analyze(SV_LIT("let v = Codec<Void>(to: { _ in .null }, from: { _ in () })\n"), ""), 0, 0))
                .len));
    IndexedDocument *broken = analyze(SV_LIT("func f() {\n    let x = (1 + \n}\n"), "");
    IndexedDiagnostics ds = indexed_diagnostics(query(broken, 0, 0));
    CHECK(ds.len);
    CHECK(indexed_diagnostic_fails(ds.items[0]));
    CHECK(has(keep(indexed_format_diagnostic("a.swift", ds.items[0])), "a.swift:"));
}

static void test_symbols_and_folds(void) {
    IndexedDocument *doc = analyze(read_fixture(BINDING), BINDING);
    IndexedSymbols syms = indexed_symbols(query(doc, 0, 0));
    int df = -1, select = -1, data = -1, iris = -1, read_csv = -1, lex = -1;
    for (size_t i = 0; i < syms.len; i++) {
        if (sv_eq_cstr(syms.items[i].name, "DataFrame")) df = (int)(i);
        if (sv_eq_cstr(syms.items[i].name, "select")) select = (int)(i);
        if (sv_eq_cstr(syms.items[i].name, "Data")) data = (int)(i);
        if (sv_eq_cstr(syms.items[i].name, "iris")) iris = (int)(i);
        if (sv_eq_cstr(syms.items[i].name, "readCsv")) read_csv = (int)(i);
        if (sv_eq_cstr(syms.items[i].name, "lex")) lex = (int)(i);
    }
    CHECK(df >= 0 && select >= 0 && data >= 0 && iris >= 0 && read_csv >= 0 && lex >= 0);
    CHECK(syms.items[(size_t)(select)].parent == df);
    CHECK(syms.items[(size_t)(iris)].parent == data);
    CHECK(syms.items[(size_t)(read_csv)].parent == -1);
    CHECK(syms.items[(size_t)(df)].kind == 5);
    CHECK(syms.items[(size_t)(select)].kind == 6);
    CHECK(syms.items[(size_t)(lex)].kind == 7);
    CHECK(syms.items[(size_t)(df)].range.end_line > syms.items[(size_t)(df)].range.line + 10);

    IndexedOutline outline = indexed_outline(query(doc, 0, 0));
    bool saw = false;
    for (size_t i = 0; i < outline.len; i++) {
        IndexedOutlineRow r = outline.items[i];
        if (sv_eq_cstr(r.name, "select")) {
            saw = true;
            CHECK(sv_eq_cstr(r.kind, "func"));
            CHECK(r.depth == 1);
            CHECK(sv_eq_cstr(r.qualified, "DataFrame.select"));
            CHECK(sv_eq_cstr(r.signature, "public func select(_ selectedColumns: [String]) throws -> DataFrame?"));
            CHECK(sv_eq_cstr(r.summary, "Keeps only the named columns, in the order given."));
        }
    }
    CHECK(saw);

    IndexedFolds folds = indexed_folds(query(doc, 0, 0));
    Position at = find_position(read_fixture(BINDING), "open class DataFrame", 0, 0);
    bool class_fold = false;
    for (size_t i = 0; i < folds.len; i++) {
        IndexedFold f = folds.items[i];
        class_fold = class_fold || (f.start_line == at.line && f.end_line > at.line + 10);
    }
    CHECK(class_fold);
}

static void test_docs(void) {
    set_workspace(FIXTURES);
    CHECK(indexed_index_size(workspace) > 20);
    StrView sel = documentation("DataFrame.select", NULL);
    CHECK(has(sel, "public func select(_ selectedColumns: [String]) throws -> DataFrame?"));
    CHECK(has(sel, "Keeps only the named columns"));
    CHECK(has(sel, "- Parameters:"));
    CHECK(has(sel, "(in `DataFrame`)"));
    StrView df = documentation("DataFrame", NULL);
    CHECK(has(df, "open class DataFrame: NativeObject"));
    CHECK(has(df, "**Members**"));
    CHECK(has(df, "`public func sortBy(_ column: String, _ ascending: Bool = true) throws -> DataFrame?`"));
    CHECK(has(documentation("Data.iris", NULL), "Edgar Anderson"));
    CHECK(has(documentation("Datamunge.DataFrame", NULL), "SWIG-friendly facade"));
    CHECK(has(documentation("readCsv(_:)", NULL), "Reads a CSV file"));
    // ``Symbol`` links read as code.
    CHECK(has(documentation("Column", NULL), "A numeric column of a `DataFrame`."));
    CHECK((!documentation("noSuchThing", NULL).len));
    // A variable's member, through its declared type.
    IndexedDocument *ex = analyze(read_fixture(EXAMPLE), EXAMPLE);
    CHECK(has(documentation("df.nrows", ex), "public func nrows() throws -> Int"));
    CHECK(has(documentation("sales.select", ex), "Keeps only the named columns"));
}

static void test_completion(void) {
    set_workspace(FIXTURES);
    StrView lines = read_fixture(EXAMPLE);
    // After a DataFrame variable's `.`.
    Position top = find_position(lines, "let top = try sales.select", 0, (int)strlen("let top = try sales."));
    IndexedDocument *doc = analyze(lines, EXAMPLE);
    IndexedCompletions items = indexed_completions(query(doc, top.line, top.col));
    CHECK(has_label(items, "select(_:)"));
    CHECK(has_label(items, "sortBy(_:_:)"));
    CHECK(has_label(items, "nrows()"));
    CHECK(has_label(items, "description")); // inherited from NativeObject
    CHECK(!has_label(items, "empty()"));    // static: not on an instance
    CHECK(!has_label(items, "init"));
    for (size_t i = 0; i < items.len; i++) {
        IndexedCompletion it = items.items[i];
        if (sv_eq_cstr(it.label, "select(_:)")) {
            CHECK(sv_eq_cstr(it.insert_text, "select"));
            CHECK(has(it.documentation, "Keeps only the named columns"));
            CHECK(it.kind == 2);
        }
    }
    // A prefix filters, and replaces the typed word.
    {
        StrView l = lines;
        Position pos = probe(&l, "let n = try sales.nr");
        doc = analyze(l, EXAMPLE);
        items = indexed_completions(query(doc, pos.line, pos.col));
        CHECK(items.len == 1 && sv_eq_cstr(items.items[0].label, "nrows()"));
        CHECK(items.items[0].replace_start == pos.col - 2);
    }
    // A chain: select(...)! is a DataFrame.
    {
        StrView l = lines;
        Position pos = probe(&l, "let s2 = try sales.select([\"a\"])!.");
        doc = analyze(l, EXAMPLE);
        items = indexed_completions(query(doc, pos.line, pos.col));
        CHECK(has_label(items, "sortBy(_:_:)"));
    }
    // Static members of a type; enum-namespace functions.
    lines = indexed_concat(&arena, lines, SV_LIT("\n"), SV_LIT("let e = try DataFrame."));
    doc = analyze(lines, EXAMPLE);
    items = indexed_completions(at_end(doc, lines));
    CHECK(has_label(items, "empty()"));
    CHECK(!has_label(items, "select(_:)"));
    lines = last_line(lines, SV_LIT("let i = try Data."));
    doc = analyze(lines, EXAMPLE);
    items = indexed_completions(at_end(doc, lines));
    CHECK(has_label(items, "iris()"));
    lines = last_line(lines, SV_LIT("let o = MonomialOrder."));
    doc = analyze(lines, EXAMPLE);
    items = indexed_completions(at_end(doc, lines));
    CHECK(has_label(items, "lex"));
    CHECK(has_label(items, "init(rawValue:)"));
    lines = sv_sub(lines, 0, sv_rfind_char(lines, '\n'));
    // Loop variables over [Column], if-let bindings, a parameter.
    Position col_line = find_position(lines, "print(try col.mean())", 0, (int)strlen("print(try col."));
    doc = analyze(lines, EXAMPLE);
    items = indexed_completions(query(doc, col_line.line, col_line.col));
    CHECK(has_label(items, "mean()"));
    CHECK(has_label(items, "name()"));
    Position csv = find_position(lines, "summarize(csv", 0, (int)strlen("summarize("));
    StrView l2 = lines;
    size_t offset = line_start(l2, csv.line) + (size_t)csv.col;
    l2 = indexed_concat(&arena, sv_sub(l2, 0, offset), SV_LIT("csv."), sv_tail(l2, offset));
    doc = analyze(l2, EXAMPLE);
    items = indexed_completions(query(doc, csv.line, csv.col + 4));
    CHECK(has_label(items, "select(_:)"));
    Position df_param = find_position(lines, "try df.nrows()", 0, (int)strlen("try df."));
    doc = analyze(lines, EXAMPLE);
    items = indexed_completions(query(doc, df_param.line, df_param.col));
    CHECK(has_label(items, "nrows()"));
    // The model from an initializer.
    Position m = find_position(lines, "try model.printSummary", 0, (int)strlen("try model."));
    items = indexed_completions(query(doc, m.line, m.col));
    CHECK(has_label(items, "anova()"));
    // Plain words: locals, declarations of the document and the index, keywords.
    {
        StrView l = lines;
        Position pos = probe(&l, "let q = sa");
        doc = analyze(l, EXAMPLE);
        items = indexed_completions(query(doc, pos.line, pos.col));
        CHECK(has_label(items, "sales"));
        // Outside the do block, sales is out of scope.
        l = lines;
        l = indexed_concat(&arena, l, SV_LIT("\n"), SV_LIT("let q = sa"));
        doc = analyze(l, EXAMPLE);
        items = indexed_completions(at_end(doc, l));
        CHECK(!has_label(items, "sales"));
    }
    lines = indexed_concat(&arena, lines, SV_LIT("\n"), SV_LIT("let r = rea"));
    doc = analyze(lines, EXAMPLE);
    items = indexed_completions(at_end(doc, lines));
    CHECK(has_label(items, "readCsv(_:)"));
    lines = last_line(lines, SV_LIT("let r = summ"));
    doc = analyze(lines, EXAMPLE);
    items = indexed_completions(at_end(doc, lines));
    CHECK(has_label(items, "summarize(_:rows:)"));
    lines = last_line(lines, SV_LIT("gua"));
    doc = analyze(lines, EXAMPLE);
    items = indexed_completions(at_end(doc, lines));
    CHECK(has_label(items, "guard"));
    lines = sv_sub(lines, 0, sv_rfind_char(lines, '\n'));
    // Inside a string: nothing.
    Position str = find_position(lines, "\"region\", [", 0, 3);
    doc = analyze(lines, EXAMPLE);
    CHECK((!indexed_completions(query(doc, str.line, str.col)).len));
    // Built-in members of library types.
    lines = indexed_concat(&arena, lines, SV_LIT("\n"), SV_LIT("let w = \"abc\"."));
    doc = analyze(lines, EXAMPLE);
    items = indexed_completions(at_end(doc, lines));
    CHECK(has_label(items, "hasPrefix"));
}

static void test_hover(void) {
    set_workspace(FIXTURES);
    StrView lines = read_fixture(EXAMPLE);
    IndexedDocument *doc = analyze(lines, EXAMPLE);
    // select on a DataFrame: its signature and DocC comment.
    Position sel = find_position(lines, "select([\"region\"])", 0, 2);
    IndexedHover h = indexed_hover(query(doc, sel.line, sel.col));
    CHECK(h.found);
    CHECK(has(h.text, "```swift\npublic func select(_ selectedColumns: [String]) throws -> DataFrame?\n```"));
    CHECK(has(h.text, "Keeps only the named columns"));
    CHECK(has(h.text, "- Returns: A new frame owned by the caller."));
    CHECK(h.range.col == sel.col - 2);
    // sortBy after select(...)!
    Position sort = find_position(lines, "sortBy(\"region\")", 0, 1);
    CHECK(has(indexed_hover(query(doc, sort.line, sort.col)).text, "Sorts the rows by one column."));
    // A type, an initializer call, a local, a function of the document, a static function.
    Position ty = find_position(lines, "try DataFrame()", 0, 6);
    IndexedHover th = indexed_hover(query(doc, ty.line, ty.col));
    CHECK(has(th.text, "public init() throws"));
    CHECK(has(th.text, "SWIG-friendly facade") || has(th.text, "Calls the C++ constructor"));
    Position loc = find_position(lines, "sales.addStringColumn", 0, 1);
    IndexedHover lh = indexed_hover(query(doc, loc.line, loc.col));
    CHECK(has(lh.text, "let sales: DataFrame"));
    Position fn = find_position(lines, "try summarize(", 0, 5);
    CHECK(has(indexed_hover(query(doc, fn.line, fn.col)).text, "Describes a frame in one line."));
    Position iris = find_position(lines, "Data.iris()", 0, 6);
    CHECK(has(indexed_hover(query(doc, iris.line, iris.col)).text, "Edgar Anderson"));
    Position ie = find_position(lines, "let iris", 0, 5);
    CHECK(has(indexed_hover(query(doc, ie.line, ie.col)).text, "let iris: DataFrame"));
    Position col = find_position(lines, "col.mean", 0, 0);
    CHECK(has(indexed_hover(query(doc, col.line, col.col)).text, "let col: Column"));
    // A parameter.
    Position p = find_position(lines, "df.nrows", 0, 0);
    CHECK(has(indexed_hover(query(doc, p.line, p.col)).text, "(parameter) df: DataFrame"));
    // Nothing on a keyword or in a comment.
    Position kw = find_position(lines, "for col", 0, 1);
    CHECK(!indexed_hover(query(doc, kw.line, kw.col)).found);
}

static void test_signature_help(void) {
    set_workspace(FIXTURES);
    StrView lines = read_fixture(EXAMPLE);
    StrView l = lines;
    Position pos = probe(&l, "let s3 = try sales.sortBy(\"a\", ");
    IndexedDocument *doc = analyze(l, EXAMPLE);
    IndexedSignature sh = indexed_signature(query(doc, pos.line, pos.col));
    CHECK(sh.found);
    CHECK(sv_eq_cstr(sh.label, "sortBy(_ column: String, _ ascending: Bool = ...) -> DataFrame?"));
    CHECK(sh.params.len == 2);
    CHECK(sh.active_param == 1);
    CHECK(has(sh.documentation, "Sorts the rows"));
    // An initializer through the type name picks the overload by argument count.
    lines = last_line(lines, SV_LIT("let d2 = try DataFrame([1.0], "));
    IndexedDocument *d2 = analyze(lines, EXAMPLE);
    IndexedSignature ih = indexed_signature(at_end(d2, lines));
    CHECK(ih.found);
    CHECK(sv_eq_cstr(ih.label, "DataFrame(_ values: [Double], _ names: [String])"));
    CHECK(ih.active_param == 1);
    // A function of the document with a labelled parameter.
    lines = last_line(lines, SV_LIT("let s = try summarize(sales, "));
    IndexedDocument *d3 = analyze(lines, EXAMPLE);
    IndexedSignature fh = indexed_signature(at_end(d3, lines));
    CHECK(fh.found);
    CHECK(sv_eq_cstr(fh.label, "summarize(_ df: DataFrame, rows n: Int = ...) -> String"));
}

static void test_definition_references_rename(void) {
    set_workspace(FIXTURES);
    StrView lines = read_fixture(EXAMPLE);
    IndexedDocument *doc = analyze(lines, EXAMPLE);
    // Into the binding file.
    Position sel = find_position(lines, "select([\"region\"])", 0, 1);
    IndexedLocations defs = indexed_definition(query(doc, sel.line, sel.col));
    CHECK(defs.len);
    CHECK(equivalent(defs.items[0].path, BINDING));
    StrView bl = read_fixture(BINDING);
    CHECK(defs.items[0].range.line == find_position(bl, "public func select(", 0, 0).line);
    Position ty = find_position(lines, "try Lm(", 0, 4);
    IndexedLocations tdefs = indexed_definition(query(doc, ty.line, ty.col));
    CHECK(tdefs.len && equivalent(tdefs.items[0].path, BINDING));
    // A local: its binding in this document.
    Position use = find_position(lines, "summarize(csv", 0, 11);
    IndexedLocations ldefs = indexed_definition(query(doc, use.line, use.col));
    CHECK(ldefs.len == 1 && (!ldefs.items[0].path.len));
    CHECK(ldefs.items[0].range.line == find_position(lines, "if let csv", 0, 0).line);
    // References to `sales` within its scope, and a rename of them.
    Position s = find_position(lines, "let sales", 0, 4);
    IndexedReferences refs = indexed_references(query(doc, s.line, s.col));
    CHECK(refs.len == 4);
    int defs_n = 0;
    for (size_t i = 0; i < refs.len; i++) {
        IndexedReference r = refs.items[i];
        defs_n += r.is_definition ? 1 : 0;
    }
    CHECK(defs_n == 1);
    Str error = {0};
    IndexedEdits edits = indexed_rename(query(doc, s.line, s.col), SV_LIT("frame"), &error);
    CHECK((!error.len));
    CHECK(edits.len == 4);
    indexed_rename(query(doc, s.line, s.col), SV_LIT("9x"), &error);
    CHECK(error.len);
    str_clear(&error);
    IndexedEdits kw = indexed_rename(query(doc, s.line, s.col), SV_LIT("default"), &error);
    CHECK((!error.len) && kw.len && sv_eq_cstr(kw.items[0].new_text, "`default`"));
    str_free(&error);
}

static void test_formatting(void) {
    Str error = {0};
    IndexedEdits edits = indexed_formatter.edits(&arena, SV_LIT("if a{\nprint(1)\n}\n"), SV_LIT(""), 4, -1, -1, &error);
    CHECK((!error.len));
    CHECK(edits.len == 2);
    CHECK(sv_eq_cstr(edits.items[0].new_text, "if a {"));
    CHECK(sv_eq_cstr(edits.items[1].new_text, "    print(1)"));
    IndexedEdits range = indexed_formatter.edits(&arena, SV_LIT("if a{\nprint(1)\n}\n"), SV_LIT(""), 4, 1, 1, &error);
    CHECK(range.len == 1 && range.items[0].range.line == 1);
    indexed_formatter.edits(&arena, SV_LIT("let s = \"open\n"), SV_LIT(""), 4, -1, -1, &error);
    CHECK(error.len);
    str_free(&error);
}

static void test_large_file(void) {
    Str text = str_from_cstr("// generated\n\n");
    for (int c = 0; c < 600; c++) {
        str_appendf(&text, "/// Class %d.\nopen class C%d: NativeObject {\n", c, c);
        for (int m = 0; m < 12; m++) {
            str_appendf(&text,
                        "    /// Method %d.\n    ///\n    /// - Parameters:\n    ///   - x: `Double`\n"
                        "    public func m%d(_ x: Double) throws -> C%d? {\n"
                        "        var rc = Rosetta.Call(%d)\n        rc.object(self)\n"
                        "        return try rc.run().value(Rosetta.optional(Rosetta.object(C%d.self)))\n    }\n\n",
                        m, m, c, c * 12 + m, c);
        }
        str_append_cstr(&text, "}\n\n");
    }
    Str dir = test_workspace();
    test_write_file(dir, "Big.swift", str_cstr(&text));
    int64_t start = time_monotonic_ns();
    set_workspace(str_cstr(&dir));
    double ms = (double)(time_monotonic_ns() - start) / 1e6;
    printf("swift_lsp_test: indexed %zu declarations in %.0f ms\n", indexed_index_size(workspace), ms);
    CHECK(indexed_index_size(workspace) > 7000);
    CHECK(ms < 2000);
    CHECK(has(documentation("C599.m11", NULL), "Method 11."));
    Str file = path_join(str_view(&dir), SV_LIT("Big.swift"));
    start = time_monotonic_ns();
    IndexedDocument *doc = analyze(str_view(&text), str_cstr(&file));
    printf("swift_lsp_test: analysed the file in %.0f ms\n", (double)(time_monotonic_ns() - start) / 1e6);
    CHECK(!indexed_diagnostics(query(doc, 0, 0)).len);
    CHECK(indexed_symbols(query(doc, 0, 0)).len > 7000);
    str_free(&file);
    str_free(&text);
    test_workspace_free(&dir);
}
static void test_robustness(void) {
    static const char *const samples[] = {
        "",
        "func",
        "func f(",
        "class A: ",
        "let x = ",
        "x.",
        ".",
        "let s = \"\\(",
        "/* open",
        "#if X\n",
        "extension A.B where T: C {",
        "for (a, b) in zip(x, y) {",
        "if let x { x. }",
        "guard let y = z else {",
        "{ [weak self] (a: Int, b) in a. }",
        "let d: [String: [Int]] = [:]\nd[\"a\"]!.",
        "case .a(let x):",
        "@objc(foo:) public init?(x: Int) {}",
        "subscript(i: Int) -> Double { get { 0 } }",
        "var x: Int { didSet { } }",
        "let r = #/a+/#",
        "let s = \"\"\"\n  a\n  \"\"\"",
        "self.",
        "super.init(",
        "Data.iris()!.",
        "try? x?.y!.z(",
    };
    set_workspace(FIXTURES);
    for (size_t i = 0; i < sizeof(samples) / sizeof(*samples); i++) {
        StrView s = sv_from_cstr(samples[i]);
        IndexedDocument *doc = analyze(s, "");
        IndexedQuery q = query(doc, 0, 0);
        indexed_diagnostics(q);
        indexed_symbols(q);
        indexed_folds(q);
        indexed_outline(q);
        IndexedStrings lines = indexed_lines(&arena, s);
        for (size_t j = 0; j < lines.len; j++)
            for (size_t c = 0; c <= lines.items[j].len; c++) {
                q.line = (int)j;
                q.col = (int)c;
                indexed_completions(q);
                indexed_hover(q);
                indexed_signature(q);
                indexed_definition(q);
                indexed_references(q);
            }
        reset_documents();
    }
    CHECK(true);
}
int main(void) {
    workspace = indexed_workspace_new();
    void (*const tests[])(void) = {test_diagnostics,
                                   test_symbols_and_folds,
                                   test_docs,
                                   test_completion,
                                   test_hover,
                                   test_signature_help,
                                   test_definition_references_rename,
                                   test_formatting,
                                   test_large_file,
                                   test_robustness};
    for (size_t i = 0; i < sizeof(tests) / sizeof(*tests); i++) {
        tests[i]();
        reset_documents();
    }
    indexed_workspace_free(workspace);
    printf("swift_lsp_test: %d checks passed\n", checks);
    return 0;
}
