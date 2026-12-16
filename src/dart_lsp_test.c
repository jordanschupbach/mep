#include "indexed_lsp_test.h"
#include "test_workspace.h"
#include "indexed_lsp_scan.h"
#define FIXTURES MEP_SOURCE_DIR "/test/fixtures/dart"
#define EXAMPLE FIXTURES "/example.dart"
#define LIBRARY FIXTURES "/lib/mini.dart"
static IndexedCompletions complete_after(const char *text) {
    StrView src = read_fixture(EXAMPLE);
    size_t end = sv_rfind_char(src, '}');
    StrView inserted =
        indexed_concat(&arena, sv_sub(src, 0, end), SV_LIT("  "), sv_from_cstr(text), SV_LIT("\n"), sv_tail(src, end));
    IndexedStrings lines = indexed_lines(&arena, inserted);
    size_t line = lines.len - 3;
    return indexed_completions(query(analyze(inserted, EXAMPLE), (int)line, (int)lines.items[line].len));
}
static void test_diagnostics(void) {
    const char *files[] = {EXAMPLE, LIBRARY, FIXTURES "/lib/src/native.dart"};
    for (int i = 0; i < 3; i++) {
        const char *f = files[i];
        IndexedDocument *doc = analyze(read_fixture(f), f);
        IndexedDiagnostics diags = indexed_diagnostics(query(doc, 0, 0));
        CHECK((!diags.len));
    }
    IndexedDocument *bad = analyze(SV_LIT("void main() {\n  final x = ;\n  print(x\n}\n"), "");
    IndexedDiagnostics diags = indexed_diagnostics(query(bad, 0, 0));
    CHECK(diags.len);
    CHECK(diags.items[0].severity == 1);
    CHECK(diags.items[0].range.line >= 1);
    CHECK(has(keep(indexed_format_diagnostic("x.dart", diags.items[0])), "x.dart:"));
    CHECK(indexed_diagnostic_fails(diags.items[0]));
    // Constructs the vendored grammar was patched for.
    CHECK((!indexed_diagnostics(
                query(analyze(SV_LIT("library;\nvoid f() {\n  outer:\n  for (;;) { break outer; }\n}\n"), ""), 0, 0))
                .len));
    CHECK(
        (!indexed_diagnostics(
              query(analyze(SV_LIT("bool f(Object o) => switch (o) { Function() => true, _ => false };\n"), ""), 0, 0))
              .len));
    // Strings with interpolation and nested quotes, raw and triple-quoted strings.
    CHECK((!indexed_diagnostics(
                query(analyze(SV_LIT("final a = 'x${\"y\"}z $a';\nfinal b = r'\\d';\nfinal c = '''\n'\n''';\n"), ""), 0,
                      0))
                .len));
}

static void test_symbols_and_folds(void) {
    StrView lines = read_fixture(LIBRARY);
    IndexedDocument *doc = analyze(lines, LIBRARY);
    IndexedSymbols syms = indexed_symbols(query(doc, 0, 0));
    const IndexedSymbol *df = find_symbol(syms, "DataFrame");
    CHECK(df && df->kind == 5 && df->parent < 0);
    const IndexedSymbol *sel = find_symbol(syms, "select");
    CHECK(sel && sel->kind == 6 && sel->parent >= 0 && sv_eq_cstr(syms.items[(size_t)(sel->parent)].name, "DataFrame"));
    CHECK(find_symbol(syms, "DataFrame._wrap") && find_symbol(syms, "DataFrame._wrap")->kind == 9);
    CHECK(find_symbol(syms, "readCsv") && find_symbol(syms, "names") && find_symbol(syms, "names")->kind == 7);
    CHECK(find_symbol(syms, "Summary") && find_symbol(syms, "Summary")->kind == 11);
    CHECK(find_symbol(syms, "Color") && find_symbol(syms, "red") && find_symbol(syms, "red")->kind == 22);
    CHECK(find_symbol(syms, "Order") && find_symbol(syms, "Order")->kind == 23 && find_symbol(syms, "lex"));
    CHECK(find_symbol(syms, "add") && find_symbol(syms, "add")->kind == 12);
    CHECK(find_symbol(syms, "version") && find_symbol(syms, "Callback") && find_symbol(syms, "DataFrameExtras") &&
          find_symbol(syms, "describe"));
    // The outline (`--outline`).
    bool select_row = false;
    IndexedOutline rows = indexed_outline(query(doc, 0, 0));
    for (size_t i = 0; i < rows.len; i++) {
        IndexedOutlineRow r = rows.items[i];
        if (sv_eq_cstr(r.qualified, "DataFrame.select")) {
            select_row = sv_eq_cstr(r.kind, "method") && r.depth == 1 &&
                         sv_eq_cstr(r.summary, "Keeps only the named columns.") &&
                         sv_eq_cstr(r.signature, "DataFrame? select(List<String> selectedColumns)");
        }
    }
    CHECK(select_row);
    // Folds: class bodies, the doc comment runs.
    IndexedFolds folds = indexed_folds(query(doc, 0, 0));
    const int class_line = find_position(lines, "class DataFrame extends", 0, 0).line;
    bool class_fold = false, comment_fold = false;
    for (size_t i = 0; i < folds.len; i++) {
        IndexedFold f = folds.items[i];
        if (f.start_line == class_line && f.end_line > class_line + 10) class_fold = true;
        if (sv_eq_cstr(f.kind, "comment") && f.end_line > f.start_line) comment_fold = true;
    }
    CHECK(class_fold && comment_fold);
}

static void test_docs(void) {
    set_workspace(FIXTURES);
    CHECK(indexed_index_size(workspace) > 20);
    StrView sel = documentation("DataFrame.select", NULL);
    CHECK(has(sel, "```dart\nDataFrame? select(List<String> selectedColumns)\n```"));
    CHECK(has(sel, "*method of `DataFrame`*"));
    CHECK(has(sel, "Calls the C++ method `mini::DataFrame::select`."));
    StrView cls = documentation("DataFrame", NULL);
    CHECK(has(cls, "class DataFrame extends NativeObject"));
    CHECK(has(cls, "see `DataFrame.select`")); // [DataFrame.select] reads as code
    CHECK(has(cls, "**Members**") && has(cls, "- `int nrows()` — The number of rows."));
    StrView add = documentation("add", NULL);
    CHECK(has(add, "int add(int a, int b)") && has(add, "```dart\nadd(1, 2); // 3\n```"));
    CHECK(has(documentation("Order.lex", NULL), "The lexicographic order."));
    CHECK(has(documentation("Color.red", NULL), "Red."));
    CHECK(has(documentation("close", NULL), "Releases the native object.")); // from the part file
    CHECK((!documentation("NoSuchThing", NULL).len));
    // `df.select` through the document's local `df`.
    IndexedDocument *doc = analyze(read_fixture(EXAMPLE), EXAMPLE);
    CHECK(has(documentation("df.select", doc), "Keeps only the named columns."));
    CHECK(has(documentation("select(", doc), "Keeps only the named columns."));
}

static void test_completion(void) {
    set_workspace(FIXTURES);
    IndexedCompletions items = complete_after("df.");
    CHECK(has_label(items, "select") && has_label(items, "nrows") && has_label(items, "names"));
    CHECK(has_label(items, "close"));    // the superclass's (from the part file)
    CHECK(has_label(items, "describe")); // the extension's
    CHECK(has_label(items, "toString"));
    CHECK(!has_label(items, "readCsv")); // static
    CHECK(!has_label(items, "add"));
    items = complete_after("df.se");
    CHECK(has_label(items, "select") && !has_label(items, "nrows"));
    for (size_t i = 0; i < items.len; i++) {
        IndexedCompletion it = items.items[i];
        if (sv_eq_cstr(it.label, "select")) CHECK(it.kind == 2 && has(it.documentation, "Keeps only"));
    }
    items = complete_after("DataFrame.");
    CHECK(has_label(items, "readCsv") && !has_label(items, "nrows") && !has_label(items, "select"));
    items = complete_after("picked."); // through `!`
    CHECK(has_label(items, "select"));
    items = complete_after("df.select(['x'])!.sel"); // a call's declared type
    CHECK(has_label(items, "select"));
    items = complete_after("csv?."); // a static method's return type, `?.`
    CHECK(has_label(items, "nrows"));
    items = complete_after("Color.");
    CHECK(has_label(items, "red") && has_label(items, "blue") && !has_label(items, "hex"));
    items = complete_after("Color.red.");
    CHECK(has_label(items, "hex"));
    items = complete_after("Order.");
    CHECK(has_label(items, "lex") && has_label(items, "grlex"));
    items = complete_after("final col = Column._wrap(null as dynamic); col.");
    CHECK(has_label(items, "mean") && has_label(items, "length")); // the mixin's, its own
    items = complete_after("df..");                                // a cascade
    CHECK(has_label(items, "addNumericColumn"));
    // Bare names: locals, top-level declarations of imported libraries, keywords.
    items = complete_after("to");
    CHECK(has_label(items, "total") && !has_label(items, "df"));
    items = complete_after("ad");
    CHECK(has_label(items, "add"));
    items = complete_after("tw");
    CHECK(has_label(items, "twice"));
    items = complete_after("ver");
    CHECK(has_label(items, "version"));
    items = complete_after("ret");
    CHECK(has_label(items, "return"));
    items = complete_after("Str");
    CHECK(has_label(items, "String"));
    // A loop variable is in scope only inside the loop; inside it, `name` is a String.
    if (indexed_formatter.available()) {
        StrView src = read_fixture(EXAMPLE);
        StrView lines = src;
        IndexedDocument *doc = analyze(lines, EXAMPLE);
        Position pos = find_position(lines, "name.length", 0, 5);
        items = indexed_completions(query(doc, pos.line, pos.col));
        CHECK(has_label(items, "length") && has_label(items, "substring") && has_label(items, "toUpperCase"));
        items = complete_after("'abc'.");
        CHECK(has_label(items, "padLeft"));
        items = complete_after("[1, 2].");
        CHECK(has_label(items, "add") && has_label(items, "where"));
    }
    // Nothing inside strings and comments.
    items = complete_after("// df.");
    CHECK((!items.len));
    items = complete_after("print('df.");
    CHECK((!items.len));
    // A replace range covering the typed prefix.
    items = complete_after("df.no");
    CHECK(items.len && items.items[0].replace_end - items.items[0].replace_start == 2);
}

static void test_hover(void) {
    set_workspace(FIXTURES);
    StrView lines = read_fixture(EXAMPLE);
    IndexedDocument *doc = analyze(lines, EXAMPLE);
    Position pos = find_position(lines, "df.select", 0, 4);
    IndexedHover h = indexed_hover(query(doc, pos.line, pos.col));
    CHECK(h.found && has(h.text, "DataFrame? select(List<String> selectedColumns)") &&
          has(h.text, "Keeps only the named columns."));
    CHECK(h.range.line == pos.line && h.range.end_col - h.range.col == 6);
    pos = find_position(lines, "DataFrame([", 0, 2);
    h = indexed_hover(query(doc, pos.line, pos.col));
    CHECK(h.found && has(h.text, "class DataFrame extends NativeObject") && has(h.text, "Copy a numeric vector"));
    pos = find_position(lines, "picked.nrows", 0, 1);
    h = indexed_hover(query(doc, pos.line, pos.col));
    CHECK(h.found && has(h.text, "(local) DataFrame picked"));
    pos = find_position(lines, "add(1", 0, 1);
    h = indexed_hover(query(doc, pos.line, pos.col));
    CHECK(h.found && has(h.text, "Adds two numbers."));
    pos = find_position(lines, "Color.red", 0, 7);
    h = indexed_hover(query(doc, pos.line, pos.col));
    CHECK(h.found && has(h.text, "*value of `Color`*"));
    pos = find_position(lines, "readCsv", 0, 2);
    h = indexed_hover(query(doc, pos.line, pos.col));
    CHECK(h.found && has(h.text, "static DataFrame? readCsv(String path, {String sep = ',', bool header = true})"));
    pos = find_position(lines, "twice('a')", 0, 1);
    h = indexed_hover(query(doc, pos.line, pos.col));
    CHECK(h.found && has(h.text, "String twice(String s)"));
    // A parameter inside its function.
    StrView lib = read_fixture(LIBRARY);
    IndexedDocument *ldoc = analyze(lib, LIBRARY);
    pos = find_position(lib, "math.sqrt(x)", 0, 10);
    h = indexed_hover(query(ldoc, pos.line, pos.col));
    CHECK(h.found && has(h.text, "(parameter) double x"));
    // Nothing on a keyword or punctuation.
    pos = find_position(lines, "void main", 0, 1);
    CHECK(!indexed_hover(query(doc, pos.line, pos.col)).found);
}

static void test_signature_help(void) {
    set_workspace(FIXTURES);
    StrView lines = read_fixture(EXAMPLE);
    IndexedDocument *doc = analyze(lines, EXAMPLE);
    Position pos = find_position(lines, "add(1, 2)", 0, 7);
    IndexedSignature sh = indexed_signature(query(doc, pos.line, pos.col));
    CHECK(sh.found && sv_eq_cstr(sh.label, "add(int a, int b) → int") && sh.active_param == 1);
    CHECK(sh.params.len == 2 && sv_eq_cstr(sh.params.items[0], "int a") && has(sh.documentation, "Adds two numbers."));
    pos = find_position(lines, "sep: ';'", 0, 5);
    sh = indexed_signature(query(doc, pos.line, pos.col));
    CHECK(sh.found && has(sh.label, "readCsv(String path, {String sep = ',', bool header = true})"));
    CHECK(sh.active_param == 1); // the named `sep`
    pos = find_position(lines, "df.select(['x'])", 0, 10);
    sh = indexed_signature(query(doc, pos.line, pos.col));
    CHECK(sh.found && sh.active_param == 0 && has(sh.label, "select(List<String> selectedColumns)"));
    pos = find_position(lines, "DataFrame([1.0", 0, 10);
    sh = indexed_signature(query(doc, pos.line, pos.col));
    CHECK(sh.found && has(sh.label, "DataFrame([List<double>? values, List<String>? names])"));
}

static void test_definition_references_rename(void) {
    set_workspace(FIXTURES);
    StrView lines = read_fixture(EXAMPLE);
    IndexedDocument *doc = analyze(lines, EXAMPLE);
    // Across files: the package's library.
    Position pos = find_position(lines, "df.select", 0, 4);
    IndexedLocations defs = indexed_definition(query(doc, pos.line, pos.col));
    CHECK(defs.len && has(defs.items[0].path, "lib/mini.dart"));
    StrView lib = read_fixture(LIBRARY);
    CHECK(defs.items[0].range.line == find_position(lib, "DataFrame? select(", 0, 0).line);
    pos = find_position(lines, "df.describe", 0, 4);
    defs = indexed_definition(query(doc, pos.line, pos.col));
    CHECK(defs.len && defs.items[0].range.line == find_position(lib, "String describe()", 0, 0).line);
    // The part file.
    IndexedDocument *ldoc = analyze(lib, LIBRARY);
    pos = find_position(lib, "extends NativeObject", 0, 9);
    defs = indexed_definition(query(ldoc, pos.line, pos.col));
    CHECK(defs.len && has(defs.items[0].path, "lib/src/native.dart"));
    // A local.
    pos = find_position(lines, "total += ", 0, 1);
    defs = indexed_definition(query(doc, pos.line, pos.col));
    CHECK(defs.len == 1 && (!defs.items[0].path.len) &&
          defs.items[0].range.line == find_position(lines, "var total", 0, 0).line);
    // A function in the document.
    pos = find_position(lines, "twice('a')", 0, 1);
    defs = indexed_definition(query(doc, pos.line, pos.col));
    CHECK(defs.len == 1 && (!defs.items[0].path.len) &&
          defs.items[0].range.line == find_position(lines, "String twice", 0, 0).line);
    // References and rename of a local.
    pos = find_position(lines, "var total", 0, 5);
    IndexedReferences refs = indexed_references(query(doc, pos.line, pos.col));
    CHECK(refs.len == 3);
    int defs_n = 0;
    for (size_t i = 0; i < refs.len; i++) {
        IndexedReference r = refs.items[i];
        defs_n += r.is_definition ? 1 : 0;
    }
    CHECK(defs_n == 1);
    Str error = {0};
    IndexedEdits edits = indexed_rename(query(doc, pos.line, pos.col), SV_LIT("sum"), &error);
    CHECK((!error.len) && edits.len == 3 && sv_eq_cstr(edits.items[0].new_text, "sum"));
    edits = indexed_rename(query(doc, pos.line, pos.col), SV_LIT("class"), &error);
    CHECK(error.len && (!edits.len));
    str_free(&error);
    IndexedRenameTarget prep = indexed_prepare_rename(query(doc, pos.line, pos.col));
    CHECK(prep.found && sv_eq_cstr(prep.placeholder, "total"));
    // A parameter with the same name as an outer local stays apart.
    StrView shadow = SV_LIT("void f(int x) {\n  print(x);\n}\nvoid g() {\n  final x = 1;\n  print(x);\n}\n");
    IndexedDocument *sdoc = analyze(shadow, "");
    IndexedReferences srefs = indexed_references(query(sdoc, 4, 8));
    CHECK(srefs.len == 2 && srefs.items[0].range.line == 4 && srefs.items[1].range.line == 5);
    // Interpolated names are references.
    pos = find_position(lines, "String twice(String s)", 0, 20);
    IndexedReferences irefs = indexed_references(query(doc, pos.line, pos.col));
    CHECK(irefs.len == 3);
}

static void test_formatting(void) {
    if (!indexed_formatter.available()) {
        printf("dart_lsp_test: no dart on PATH, dart format checks skipped\n");
        return;
    }
    Str error = {0};
    IndexedEdits edits =
        indexed_formatter.edits(&arena, SV_LIT("void main(){\nprint( 1 );\n}\n"), sv_from_cstr(""), 4, -1, -1, &error);
    CHECK((!error.len));
    CHECK(edits.len == 2);
    CHECK(sv_eq_cstr(edits.items[0].new_text, "void main() {") && sv_eq_cstr(edits.items[1].new_text, "  print(1);"));
    edits = indexed_formatter.edits(&arena, read_fixture(EXAMPLE), sv_from_cstr(EXAMPLE), 4, -1, -1, &error);
    CHECK((!error.len));
    edits =
        indexed_formatter.edits(&arena, SV_LIT("void main() {\n  print(1);\n}\n"), sv_from_cstr(""), 4, -1, -1, &error);
    CHECK((!error.len) && (!edits.len));
    edits = indexed_formatter.edits(&arena, SV_LIT("void main( {\n"), sv_from_cstr(""), 4, -1, -1, &error);
    CHECK(error.len && has(str_view(&error), "dart format: line ") && (!edits.len));
    str_free(&error);
    int line = 0;
    CHECK(
        sv_eq_cstr(keep(indexed_formatter.text(SV_LIT("int x=1;\n"), SV_LIT(""), 4, &line, &error)), "int x = 1;\n") &&
        !error.len);
    str_free(&error);
}
static void test_analyzer(void) {
    if (!indexed_formatter.available()) return;
    Str root = test_workspace();
    test_write_file(root, "bad.dart", "void main() {\n  undefinedFn();\n  var unused = 1;\n}\n");
    StrView path = keep(path_join(str_view(&root), SV_LIT("bad.dart")));
    bool ran = false;
    IndexedDiagnostics ds = indexed_lint(&arena, SV_LIT(""), path, &ran);
    CHECK(ran);
    bool undefined = false, unused = false;
    for (size_t i = 0; i < ds.len; i++) {
        IndexedDiagnostic d = ds.items[i];
        if (sv_eq_cstr(d.code, "undefined_function") && d.severity == 1 && d.range.line == 1 && d.range.col == 2 &&
            d.range.end_col == 13)
            undefined = true;
        if (sv_eq_cstr(d.code, "unused_local_variable") && d.unnecessary && d.range.line == 2) unused = true;
    }
    CHECK(undefined && unused);
    test_env("MEP_DART_LINT", "0");
    CHECK(!indexed_lint(&arena, SV_LIT(""), path, &ran).len && !ran);
    test_env("MEP_DART_LINT", NULL);
    test_workspace_free(&root);
}
static void test_large_file(void) {
    Str src = str_from_cstr("/// Generated.\nlibrary;\n\n");
    for (int i = 0; i < 2000; i++)
        str_appendf(&src,
                    "/// Class %d.\nclass C%d {\n  /// Method.\n  int m%d(int a, [String? b]) => a;\n  /// Getter.\n  "
                    "String get g%d => '';\n}\n\n",
                    i, i, i, i);
    int64_t start = time_monotonic_ns();
    IndexedDocument *doc = analyze(keep(src), "");
    double ms = (double)(time_monotonic_ns() - start) / 1e6;
    printf("Analysed 2,000 classes in %.0f ms\n", ms);
    CHECK(indexed_symbols(query(doc, 0, 0)).len == 6000);
    CHECK(ms < 3000);
}
static void test_real_datamunge(void) {
    const char *env = getenv("MEP_DART_DATAMUNGE");
    Str home = {0};
    fs_home_dir(&home);
    StrView dir = env ? indexed_keep(&arena, sv_from_cstr(env))
                      : keep(path_join(str_view(&home), SV_LIT("projects/datamunge/src/datamungedart/datamunge")));
    str_free(&home);
    StrView lib = keep(path_join(dir, SV_LIT("lib")));
    StrView binding = keep(path_join(lib, SV_LIT("datamunge.dart")));
    if (!fs_is_file(binding.ptr)) {
        printf("No binding at %s, skipped\n", binding.ptr);
        return;
    }
    test_env("MEP_DART_PATH", lib.ptr);
    int64_t start = time_monotonic_ns();
    set_workspace(NULL);
    double ms = (double)(time_monotonic_ns() - start) / 1e6;
    printf("Indexed %zu datamunge declarations in %.0f ms\n", indexed_index_size(workspace), ms);
    CHECK(indexed_index_size(workspace) > 4000);
    CHECK(ms < 3000);
    StrView sel = documentation("DataFrame.select", NULL);
    CHECK(has(sel, "DataFrame? select(List<String> selectedColumns)"));
    CHECK(has(sel, "Calls the C++ method `datamunge::DataFrame::select`."));
    CHECK(has(documentation("MonomialOrder", NULL), "grevlex"));
    CHECK(has(documentation("DataFrame", NULL), "SWIG-friendly facade for the C++ dataframe API"));
    CHECK(!indexed_diagnostics(query(analyze(read_fixture(binding.ptr), binding.ptr), 0, 0)).len);
    StrView rosetta = keep(path_join(lib, SV_LIT("src/rosetta.dart")));
    CHECK(!indexed_diagnostics(query(analyze(read_fixture(rosetta.ptr), rosetta.ptr), 0, 0)).len);
    test_env("MEP_DART_PATH", NULL);
    set_workspace(NULL);
    Str examples = path_join(path_dirname(path_dirname(path_dirname(dir))), SV_LIT("examples/dart"));
    StrList names = {0};
    fs_list_dir(str_cstr(&examples), &names);
    int files = 0;
    for (size_t i = 0; i < names.len; i++) {
        StrView name = str_view(&names.items[i]);
        if (!sv_ends_with(name, SV_LIT(".dart"))) continue;
        reset_documents();
        StrView file = keep(path_join(str_view(&examples), name));
        StrView lines = read_fixture(file.ptr);
        IndexedDocument *doc = analyze(lines, file.ptr);
        CHECK(!indexed_diagnostics(query(doc, 0, 0)).len);
        files++;
        if (sv_eq_cstr(name, "dataframe_ex.dart")) {
            Position pos = find_position(lines, "cleaned.select(", 0, 9);
            IndexedHover h = indexed_hover(query(doc, pos.line, pos.col));
            CHECK(h.found && has(h.text, "DataFrame? select(List<String> selectedColumns)"));
            IndexedSignature sh = indexed_signature(query(doc, pos.line, pos.col + 6));
            CHECK(sh.found && has(sh.label, "select(List<String> selectedColumns)"));
            IndexedCompletions items = indexed_completions(query(doc, pos.line, pos.col + 1));
            CHECK(has_label(items, "select") && has_label(items, "selectEncoded") && !has_label(items, "sortBy"));
            IndexedLocations defs = indexed_definition(query(doc, pos.line, pos.col));
            CHECK(defs.len && has(defs.items[0].path, "datamunge.dart"));
            CHECK(has(documentation("cleaned.select", doc), "datamunge::DataFrame::select"));
        }
    }
    strlist_free(&names);
    str_free(&examples);
    printf("%d datamunge examples parse cleanly\n", files);
    CHECK(files > 20);
}
static void test_robustness(void) {
    static const char *const samples[] = {
        "",
        "class",
        "class A",
        "class A {",
        "class A extends",
        "enum",
        "enum E {",
        "enum E { a, b; void f() {} }",
        "extension",
        "extension on",
        "extension type",
        "extension type X(",
        "typedef",
        "typedef F = ",
        "mixin M on",
        "import",
        "import 'a.dart' as",
        "part of",
        "void f(",
        "void f({required int",
        "void f([int a = 1",
        "int get",
        "set x(",
        "operator",
        "operator ==(",
        "factory",
        "x.",
        "x?.",
        "x..",
        "x!.",
        "'abc",
        "'${",
        "'${x.",
        "\"\"\"",
        "r'",
        "/*",
        "/* /* */",
        "///",
        "@",
        "@Deprecated(",
        "final (a, b) = r;",
        "for (final x in",
        "switch (x) { case A(:final b) => b }",
        "a ? b : c",
        "<int>[1].",
        "f<T>(",
        "() =>",
        "(x) {",
        "await x.",
        "late final int x;",
        "static const a = A(0);",
        "Function()",
        "x = y ?? z;",
        "#!/usr/bin/env dart\nmain() {}",
        "class A { A.named(this.x) : y = 1, super(); }",
        "var s = '$a ${b.c} ${{1: 2}[1]}';",
    };
    set_workspace(FIXTURES);
    for (size_t i = 0; i < sizeof(samples) / sizeof(*samples); i++) {
        reset_documents();
        StrView s = sv_from_cstr(samples[i]);
        IndexedStrings lines = indexed_lines(&arena, s);
        IndexedDocument *doc = analyze(s, "");
        IndexedQuery q = query(doc, 0, 0);
        indexed_diagnostics(q);
        indexed_symbols(q);
        indexed_folds(q);
        indexed_outline(q);
        for (size_t row = 0; row < lines.len; row++)
            for (int col = 0; col <= (int)lines.items[row].len + 1; col++) {
                q = query(doc, (int)row, col);
                indexed_completions(q);
                indexed_hover(q);
                indexed_signature(q);
                indexed_definition(q);
                indexed_references(q);
            }
    }
    CHECK(true);
}
int main(void) {
    workspace = indexed_workspace_new();
    void (*const tests[])(void) = {
        test_diagnostics, test_analyzer,   test_symbols_and_folds, test_docs,
        test_completion,  test_hover,      test_signature_help,    test_definition_references_rename,
        test_formatting,  test_large_file, test_real_datamunge,    test_robustness};
    for (size_t i = 0; i < sizeof(tests) / sizeof(*tests); i++) {
        tests[i]();
        reset_documents();
    }
    indexed_workspace_free(workspace);
    printf("dart_lsp_test: %d checks passed\n", checks);
    return 0;
}
