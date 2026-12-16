// Direct tests of the Go language server's C analysis and package index.
#include "go_lsp.h"
#include "go_lsp_pkgdoc.h"
#include "go_parse.h"
#include "test_workspace.h"
#include <string.h>

static int g_checks;
static void check(bool ok, const char *expr, int line) {
    g_checks++;
    if (!ok) {
        fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
        abort();
    }
}
#define CHECK(c) check((c), #c, __LINE__)
#define EQ(s, t) sv_eq_cstr(str_view(&(s)), t)
#define HAS(s, t) (sv_find(str_view(&(s)), SV_LIT(t), 0) != SV_NPOS)

static void analyze(GoLspAnalysis *doc, StrView src) {
    ARRAY(StrView) lines = {0};
    StrView line;
    while (sv_split_next(&src, '\n', &line))
        array_push(&lines, line);
    go_lsp_analysis_init(doc, lines.items, lines.len, SV_LIT(""));
    array_free(&lines);
}
static GoLspDiagArray diags(const char *src) {
    GoLspAnalysis doc;
    analyze(&doc, sv_from_cstr(src));
    GoLspDiagArray result = doc.diagnostics;
    doc.diagnostics = (GoLspDiagArray){0};
    go_lsp_analysis_free(&doc);
    return result;
}
static bool has(GoLspDiagArray ds, const char *code, const char *message, int line) {
    for (size_t i = 0; i < ds.len; i++) {
        const GoLspDiag *d = &ds.items[i];
        if (EQ(d->code, code) && EQ(d->message, message) && (line < 0 || d->range.line == line)) return true;
    }
    return false;
}
static const char kClean[] = "// Package demo shows things.\n"
                             "package demo\n"
                             "\n"
                             "import (\n"
                             "\t\"errors\"\n"
                             "\t\"fmt\"\n"
                             "\t\"strings\"\n"
                             "\tstr \"strconv\"\n"
                             ")\n"
                             "\n"
                             "// Point is a point.\n"
                             "type Point struct {\n"
                             "\tX, Y int\n"
                             "\tname string\n"
                             "}\n"
                             "\n"
                             "type Shape interface {\n"
                             "\tArea() float64\n"
                             "}\n"
                             "\n"
                             "// Dist returns the squared distance.\n"
                             "func (p *Point) Dist(q Point) int {\n"
                             "\tdx, dy := p.X-q.X, p.Y-q.Y\n"
                             "\treturn dx*dx + dy*dy\n"
                             "}\n"
                             "\n"
                             "var ErrBad = errors.New(\"bad\")\n"
                             "\n"
                             "func Parse(s string) (Point, error) {\n"
                             "\tparts := strings.Split(s, \",\")\n"
                             "\tif len(parts) != 2 {\n"
                             "\t\treturn Point{}, fmt.Errorf(\"want 2 parts: %w\", ErrBad)\n"
                             "\t}\n"
                             "\tx, err := str.Atoi(parts[0])\n"
                             "\tif err != nil {\n"
                             "\t\treturn Point{}, err\n"
                             "\t}\n"
                             "\ty, err := str.Atoi(parts[1])\n"
                             "\tif err != nil {\n"
                             "\t\treturn Point{}, err\n"
                             "\t}\n"
                             "\treturn Point{X: x, Y: y}, nil\n"
                             "}\n"
                             "\n"
                             "func Sum(xs ...int) (total int) {\n"
                             "outer:\n"
                             "\tfor i, x := range xs {\n"
                             "\t\tswitch {\n"
                             "\t\tcase x < 0:\n"
                             "\t\t\tcontinue outer\n"
                             "\t\tcase x == 0:\n"
                             "\t\t\tfallthrough\n"
                             "\t\tcase i > 100:\n"
                             "\t\t\tbreak outer\n"
                             "\t\tdefault:\n"
                             "\t\t\ttotal += x\n"
                             "\t\t}\n"
                             "\t}\n"
                             "\tfor {\n"
                             "\t\tselect {\n"
                             "\t\tdefault:\n"
                             "\t\t\treturn\n"
                             "\t\t}\n"
                             "\t}\n"
                             "}\n"
                             "\n"
                             "func Kind(v any) string {\n"
                             "\tswitch t := v.(type) {\n"
                             "\tcase int:\n"
                             "\t\treturn fmt.Sprint(t + 1)\n"
                             "\tdefault:\n"
                             "\t\tpanic(\"unknown\")\n"
                             "\t}\n"
                             "}\n"
                             "\n"
                             "func Loop() int {\n"
                             "\tfor {\n"
                             "\t}\n"
                             "}\n"
                             "\n"
                             "func Apply(f func(int) int, n int) int {\n"
                             "\tg := func(x int) int { return f(x) * 2 }\n"
                             "\tm := map[string]Point{\"a\": {X: 1}}\n"
                             "\t_ = m\n"
                             "\tvar arr [3]int\n"
                             "\tarr[0] = n\n"
                             "\treturn g(arr[0])\n"
                             "}\n";
static void TestSyntaxErrors(void) {
    GoLspDiagArray ds = diags("package main\nfunc main() { x := 1 +; }\n");
    CHECK(ds.len);
    CHECK(EQ(ds.items[0].code, "syntax-error") && EQ(ds.items[0].message, "expected operand, found ';'"));
    CHECK(ds.items[0].range.line == 1 && ds.items[0].range.col == 22);
    // a file with syntax errors gets no use-based checks
    GoLspDiagArray ds2 = diags("package main\nimport \"fmt\"\nfunc main() { x := 1; )\n");
    for (size_t i = 0; i < ds2.len; i++)
        CHECK(EQ(ds2.items[i].code, "syntax-error"));
    go_lsp_diags_free(&ds);
    go_lsp_diags_free(&ds2);
}

static void TestClean(void) {
    GoLspDiagArray ds = diags(kClean);

    CHECK(!ds.len);
    go_lsp_diags_free(&ds);
}

static void TestUnused(void) {
    GoLspDiagArray ds =
        diags("package p\nimport (\n\t\"fmt\"\n\tos2 \"os\"\n\t_ \"embed\"\n)\nfunc f() {\n\ta := 1\n\tb := 2\n\tb++\n"
              "\tc := 0\n\tc = 3\n\tfor i := range 3 {\n\t}\n\tswitch t := any(1).(type) {\n\tcase int:\n\t}\n"
              "\tg := 1\n\tgo func() { g = 2 }()\n}\n");
    CHECK(has(ds, "unused-import", "\"fmt\" imported and not used", 2));
    CHECK(has(ds, "unused-import", "\"os\" imported as os2 and not used", 3));
    CHECK(has(ds, "unused-variable", "declared and not used: a", 7));
    CHECK(!has(ds, "unused-variable", "declared and not used: b", -1));
    CHECK(has(ds, "unused-variable", "declared and not used: c", 10));
    CHECK(has(ds, "unused-variable", "declared and not used: i", 12));
    CHECK(has(ds, "unused-variable", "t declared and not used", 14));
    CHECK(has(ds, "unused-variable", "declared and not used: g", 17));
    for (size_t i = 0; i < ds.len; i++) {
        const GoLspDiag d = ds.items[i];
        if (EQ(d.code, "unused-variable")) CHECK(d.unnecessary);
    }
    // a non-standard import whose name we can only guess is not reported while
    // the file uses an unresolved package-like name
    GoLspDiagArray ds2 = diags("package p\nimport \"example.com/go-thing\"\nfunc f() { thingy.Do() }\n");
    CHECK(!has(ds2, "unused-import", "\"example.com/go-thing\" imported and not used", -1));
    GoLspDiagArray ds3 = diags("package p\nimport \"example.com/go-thing/v2\"\nfunc f() { thing.Do() }\n");
    CHECK(!ds3.len);
    go_lsp_diags_free(&ds);
    go_lsp_diags_free(&ds2);
    go_lsp_diags_free(&ds3);
}

static void TestControlFlow(void) {
    GoLspDiagArray ds = diags("package p\nfunc f() int {\n\tif true {\n\t\treturn 1\n\t}\n}\n");
    CHECK(has(ds, "missing-return", "missing return", 5));
    GoLspDiagArray ds2 =
        diags("package p\nfunc f() {\n\tbreak\n\tfor {\n\t\tcontinue\n\t}\n\tcontinue\nL:\n\tgoto M\n}\n");
    CHECK(has(ds2, "misplaced-branch", "break is not in a loop, switch, or select", 2));
    CHECK(has(ds2, "misplaced-branch", "continue is not in a loop", 6));
    CHECK(has(ds2, "undefined-label", "label M not defined", 8));
    CHECK(has(ds2, "unused-label", "label L defined and not used", 7));
    GoLspDiagArray ds3 =
        diags("package p\nfunc f(x int) {\n\tswitch x {\n\tcase 1:\n\t\tfallthrough\n\t}\n\tfallthrough\n}\n");
    CHECK(has(ds3, "misplaced-branch", "cannot fallthrough final case in switch", 4));
    CHECK(has(ds3, "misplaced-branch", "fallthrough statement out of place", 6));
    GoLspDiagArray ds4 = diags("package p\nfunc f() int {\n\treturn 1\n\tprintln()\n}\n");
    CHECK(has(ds4, "unreachable", "unreachable code", 3));
    GoLspDiagArray ds5 = diags("package p\nfunc f() {\n\tx := 1\n\tx := 2\n\t_ = x\n\ty := 1\n\ty = y\n}\n");
    CHECK(has(ds5, "no-new-variables", "no new variables on left side of :=", 3));
    CHECK(has(ds5, "self-assignment", "self-assignment of y to y", 6));
    go_lsp_diags_free(&ds);
    go_lsp_diags_free(&ds2);
    go_lsp_diags_free(&ds3);
    go_lsp_diags_free(&ds4);
    go_lsp_diags_free(&ds5);
}

static void TestStdlibChecks(void) {
    GoLspDiagArray ds = diags("package p\nimport (\n\t\"fmt\"\n\t\"io/ioutil\"\n)\nfunc f() {\n\tfmt.Printlnx(1)\n\t_, "
                              "_ = ioutil.ReadAll(nil)\n}\n");
    CHECK(has(ds, "undefined", "undefined: fmt.Printlnx", 6));
    bool dep = false;
    for (size_t i = 0; i < ds.len; i++) {
        const GoLspDiag d = ds.items[i];
        if (EQ(d.code, "deprecated") && sv_starts_with(str_view(&d.message), SV_LIT("ioutil.ReadAll is deprecated")))
            dep = d.deprecated;
    }
    CHECK(dep);
    go_lsp_diags_free(&ds);
}

static int line_of(const GoLspAnalysis *doc, const char *needle, int *col) {
    for (size_t i = 0; i < doc->source.count; i++) {
        size_t c = sv_find(go_lsp_source_line(&doc->source, i), sv_from_cstr(needle), 0);
        if (c != SV_NPOS) {
            *col = (int)c;
            return (int)i;
        }
    }
    abort();
    return -1;
}
static void TestHoverAndNavigation(void) {
    GoLspAnalysis doc;
    analyze(&doc, sv_from_cstr(kClean));
    GoLspHoverResult h = {0};
    GoLspSourceRange def;
    GoLspReferenceRanges refs = {0};
    int col = 0;
    int line = line_of(&doc, "strings.Split(s", &col);
    go_lsp_hover(&doc, line, col + 9, &h);
    CHECK(h.found && HAS(h.text, "func Split(s, sep string) []string"));
    CHECK(HAS(h.text, "pkg.go.dev/strings#Split"));
    line = line_of(&doc, "x, err := str.Atoi", &col);
    go_lsp_hover(&doc, line, col, &h);
    CHECK(h.found && HAS(h.text, "var x int")); // typed through strconv.Atoi
    line = line_of(&doc, "return Point{X: x", &col);
    go_lsp_hover(&doc, line, col + 8, &h);
    CHECK(h.found && HAS(h.text, "type Point struct") && HAS(h.text, "Point is a point."));
    // definition of Point from its use
    CHECK(go_lsp_definition(&doc, line, col + 8, &def) && def.line == 11);
    // references of `parts`
    line = line_of(&doc, "parts := strings", &col);
    go_lsp_references(&doc, line, col, &refs);
    CHECK(refs.len == 4);
    // field access through a method receiver
    line = line_of(&doc, "dx, dy := p.X", &col);
    go_lsp_hover(&doc, line, col + 12, &h);
    CHECK(h.found && HAS(h.text, "field X int"));
    CHECK(go_lsp_definition(&doc, line, col + 12, &def) && def.line == 12);
    // rename a local; refuse a package-level name

    Str err = {0};
    GoLspRenameRanges edits = {0};
    line = line_of(&doc, "parts := strings", &col);
    CHECK(go_lsp_rename(&doc, line, col, SV_LIT("fields"), &edits, &err) && edits.len == 4 &&
          edits.items[0].line == line && edits.items[0].col == col);
    line = line_of(&doc, "func Parse", &col);
    CHECK(!go_lsp_rename(&doc, line, col + 5, SV_LIT("Parse2"), &edits, &err) && !edits.len && err.len);
    CHECK(!go_lsp_prepare_rename(&doc, line, col + 5));
    str_free(&err);
    go_lsp_rename_ranges_free(&edits);
    go_lsp_reference_ranges_free(&refs);
    go_lsp_hover_free(&h);
    go_lsp_analysis_free(&doc);
}
static bool HasItem(GoLspCompletionArray items, const char *label) {
    for (size_t i = 0; i < items.len; i++)
        if (EQ(items.items[i].label, label)) return true;
    return false;
}
static void TestCompletion(void) {
    GoLspAnalysis doc;
    analyze(&doc, SV_LIT("package p\nimport \"strings\"\nfunc f() {\n\tstrings.Spl\n}\n"));
    GoLspCompletionArray items = {0};
    go_lsp_complete(&doc, 3, 12, &items);
    CHECK(HasItem(items, "Split") && HasItem(items, "SplitN") && !HasItem(items, "Join"));
    CHECK(items.items[0].replace_start == 9 && items.items[0].replace_end == 12);
    // members of a local struct value, and of a standard-library type
    go_lsp_analysis_free(&doc);
    analyze(&doc, SV_LIT("package p\nimport \"strings\"\ntype T struct{ Alpha, Beta int }\nfunc (T) Gamma() {}\n"
                         "func f() {\n\tt := T{}\n\tvar b strings.Builder\n\tb.Wr\n\tt.\n}\n"));
    go_lsp_complete(&doc, 8, 3, &items);
    CHECK(HasItem(items, "Alpha") && HasItem(items, "Beta") && HasItem(items, "Gamma"));
    go_lsp_complete(&doc, 7, 5, &items);
    CHECK(HasItem(items, "WriteString") && HasItem(items, "WriteByte"));
    // names in scope, builtins, keywords
    go_lsp_analysis_free(&doc);
    analyze(&doc, SV_LIT("package p\nfunc f(count int) {\n\tcounter := 1\n\t_ = counter\n\tco\n}\n"));
    go_lsp_complete(&doc, 4, 3, &items);
    CHECK(HasItem(items, "count") && HasItem(items, "counter") && HasItem(items, "copy") && HasItem(items, "continue"));
    // import paths
    go_lsp_analysis_free(&doc);
    analyze(&doc, SV_LIT("package p\nimport (\n\t\"net/ht\"\n)\n"));
    go_lsp_complete(&doc, 2, 8, &items);
    CHECK(HasItem(items, "net/http") && HasItem(items, "net/http/httptest"));
    go_lsp_completions_free(&items);
    go_lsp_analysis_free(&doc);
}

static void TestSignature(void) {
    GoLspAnalysis doc;
    analyze(&doc, SV_LIT("package p\nimport \"strings\"\nfunc g(a int, b string) {}\nfunc f() {\n"
                         "\tstrings.Replace(\"x\", \n\tg(1, \n}\n"));
    GoLspSignature sh = {0};
    go_lsp_signature(&doc, 4, 22, &sh);
    CHECK(sh.found && sv_starts_with(str_view(&sh.label), SV_LIT("Replace(")) && sh.params.len == 4 &&
          sh.active_param == 1);
    CHECK(sv_starts_with(str_view(&sh.params.items[0]), SV_LIT("s")));
    go_lsp_signature(&doc, 5, 6, &sh);
    CHECK(sh.found && sh.params.len == 2 && EQ(sh.params.items[1], "b string") && sh.active_param == 1);
    go_lsp_signature_free(&sh);
    go_lsp_analysis_free(&doc);
}

static void TestOutline(void) {
    GoLspAnalysis doc;
    analyze(&doc, sv_from_cstr(kClean));
    GoLspOutline syms = {0};
    go_lsp_outline(&doc, &syms);
    bool point = false, dist = false, field = false;
    for (size_t i = 0; i < syms.len; i++) {
        const GoLspOutlineEntry *v = &syms.items[i];
        if (EQ(v->name, "Point") && v->kind == GO_LSP_OUTLINE_STRUCT) point = true;
        if (EQ(v->name, "(*Point).Dist") && v->kind == GO_LSP_OUTLINE_METHOD) dist = true;
        if (EQ(v->name, "name") && v->parent >= 0 && EQ(syms.items[v->parent].name, "Point")) field = true;
    }
    CHECK(point && dist && field);
    GoLspFoldRanges folds = {0};
    go_lsp_folds(&doc, &folds);
    bool imports = false;
    for (size_t i = 0; i < folds.len; i++) {
        GoLspFoldRange f = folds.items[i];
        if (f.kind && !strcmp(f.kind, "imports") && f.start_line == 3) imports = true;
    }
    CHECK(imports && folds.len > 8);
    go_lsp_fold_ranges_free(&folds);
    go_lsp_outline_free(&syms);
    go_lsp_analysis_free(&doc);
}
static void TestParserLimits(void) {
    Str deep = str_from_cstr("package p\nvar x = ");
    for (int i = 0; i < 20000; i++)
        str_push(&deep, '(');
    str_push(&deep, '1');
    for (int i = 0; i < 20000; i++)
        str_push(&deep, ')');
    str_push(&deep, '\n');
    GoParseResult r;
    GoParseOptions opts = {true, true, GO_PARSE_DEFAULT_MAX_NEST};
    go_parse_file(str_view(&deep), opts, &r);
    CHECK(r.errors.len && EQ(r.errors.items[0].message, "exceeded max nesting depth"));
    go_parse_result_free(&r);
    GoLspAnalysis doc;
    analyze(&doc, str_view(&deep));
    CHECK(doc.diagnostics.len);
    go_lsp_analysis_free(&doc);
    str_free(&deep);
    go_parse_file(SV_LIT("package p\nvar é = 1 +\n"), opts, &r);
    CHECK(r.errors.len == 2 && r.errors.items[0].line == 2 && r.errors.items[0].column == 14);
    go_parse_result_free(&r);
    Str out = {0}, newline = {0}, quote = {0};
    CHECK(go_unquote(SV_LIT("\"a\\tb\\u00e9\""), &out) && EQ(out, "a\tb\xc3\xa9"));
    go_quote_rune(&newline, '\n');
    go_quote_rune(&quote, 0x201C);
    CHECK(EQ(newline, "'\\n'") && EQ(quote, "'\xe2\x80\x9c'"));
    str_free(&out);
    str_free(&newline);
    str_free(&quote);
}
static void TestRobustness(void) {
    for (size_t n = 0; n < sizeof kClean; n += 7) {
        GoLspAnalysis doc;
        analyze(&doc, sv_make(kClean, n));
        int last = (int)doc.source.count - 1;
        int col = (int)go_lsp_source_line(&doc.source, (size_t)last).len;
        GoLspCompletionArray items = {0};
        GoLspHoverResult h = {0};
        GoLspSignature sh = {0};
        GoLspSourceRange def;
        GoLspReferenceRanges refs = {0};
        GoLspOutline syms = {0};
        GoLspFoldRanges folds = {0};
        go_lsp_complete(&doc, last, col, &items);
        go_lsp_hover(&doc, last, col, &h);
        go_lsp_signature(&doc, last, col, &sh);
        go_lsp_definition(&doc, last, col, &def);
        go_lsp_references(&doc, last, col, &refs);
        go_lsp_outline(&doc, &syms);
        go_lsp_folds(&doc, &folds);
        go_lsp_fold_ranges_free(&folds);
        go_lsp_outline_free(&syms);
        go_lsp_reference_ranges_free(&refs);
        go_lsp_signature_free(&sh);
        go_lsp_hover_free(&h);
        go_lsp_completions_free(&items);
        go_lsp_analysis_free(&doc);
    }
}

static bool matches(Str owned, const char *part) {
    bool ok = part ? strstr(str_cstr(&owned), part) != NULL : !owned.len;
    str_free(&owned);
    return ok;
}
static void TestPackageDocs(void) {
    GoModule m = go_module_parse(SV_LIT(
        "module example.com/app // the app\n\ngo 1.22\n\nrequire (\n\texample.com/datamunge v0.0.0\n"
        "\t\"example.com/Ext\" v1.2.0 // indirect\n)\nrequire golang.org/x/text v0.3.0\n"
        "replace example.com/datamunge => ../datamunge\nreplace (\n\told.com/a v1.0.0 => new.com/a v1.1.0\n)\n"));

    CHECK(m.ok && sv_eq_cstr(m.path, "example.com/app"));
    CHECK(m.requirements.len == 3 && sv_eq_cstr(m.requirements.items[1].path, "example.com/Ext") &&
          sv_eq_cstr(m.requirements.items[2].version, "v0.3.0"));
    CHECK(m.replacements.len == 2 && sv_eq_cstr(m.replacements.items[0].new_path, "../datamunge") &&
          sv_eq_cstr(m.replacements.items[1].old_version, "v1.0.0") &&
          sv_eq_cstr(m.replacements.items[1].new_path, "new.com/a") &&
          sv_eq_cstr(m.replacements.items[1].new_version, "v1.1.0"));
    go_module_free(&m);
    Str escaped = {0};
    go_module_escape_path(SV_LIT("github.com/BurntSushi/toml"), &escaped);
    CHECK(EQ(escaped, "github.com/!burnt!sushi/toml"));
    str_free(&escaped);
    Str root = test_workspace();
    test_write_file(root, "app/go.mod",
                    "module example.com/app\n\nrequire (\n\texample.com/datamunge v0.0.0\n\texample.com/Ext v1.2.0\n)\n"
                    "replace example.com/datamunge => ../datamunge\n");
    const char *main_go =
        "package main\n\nimport (\n\t\"fmt\"\n\n\tdm \"example.com/datamunge\"\n\t\"example.com/Ext/sub\"\n"
        "\t\"example.com/app/internal/util\"\n)\n\n// helper doubles x.\nfunc helper(x int) int { return 2 * x }\n\n"
        "func main() {\n\tf := dm.NewFrame(3)\n\tfmt.Println(f.Rows(), helper(2), sub.Answer, util.Twice(1))\n}\n";
    test_write_file(root, "app/main.go", main_go);
    test_write_file(root, "app/main_test.go",
                    "package main\n\n// TestOnly is not documentation.\nfunc TestOnly() {}\n");
    test_write_file(
        root, "app/internal/util/util.go",
        "// Package util helps.\npackage util\n\n// Twice is 2x.\nfunc Twice(x int) int { return 2 * x }\n");
    test_write_file(root, "datamunge/go.mod", "module example.com/datamunge\n");
    test_write_file(
        root, "datamunge/frame.go",
        "// Package datamunge wraps the datamunge C++ library.\npackage datamunge\n\n"
        "// Frame is a table of columns.\n//\n// Example:\n//\n//\tf := NewFrame(3)\ntype Frame struct {\n"
        "\t// Name labels the frame.\n\tName string\n\trows int\n}\n\n"
        "// NewFrame makes a frame of n rows.\nfunc NewFrame(n int) *Frame { return &Frame{rows: n} }\n\n"
        "// Rows returns the number of rows.\nfunc (f *Frame) Rows() int { return f.rows }\n\n"
        "// Kinds of join.\nconst (\n\tInner = iota // rows in both\n\t// Outer keeps all rows.\n\tOuter\n)\n\n"
        "func internal() {}\n");
    test_write_file(root, "gopath/pkg/mod/example.com/!ext@v1.2.0/sub/sub.go",
                    "// Package sub is a dependency.\npackage sub\n\n// Answer is the answer.\nvar Answer = 42\n");

    Str appdir = path_join(str_view(&root), SV_LIT("app"));
    StrView app = str_view(&appdir);
    Str dm_dir = path_join(str_view(&root), SV_LIT("datamunge"));
    Str filename = path_join(app, SV_LIT("main.go"));
    GoLspDocSource ctx = {str_view(&filename), sv_from_cstr(main_go)};

    Str cache = path_join(str_view(&root), SV_LIT("gopath/pkg/mod"));
#ifdef _WIN32
    _putenv_s("GOMODCACHE", str_cstr(&cache));
    _putenv_s("GOFLAGS", "");
#else
    setenv("GOMODCACHE", str_cstr(&cache), 1);
    unsetenv("GOFLAGS");
#endif
    str_free(&cache);
    Str why = {0};
    Str util = go_pkg_resolve_import(SV_LIT("example.com/app/internal/util"), app, &why);
    Str expect = path_join(app, SV_LIT("internal/util"));
    CHECK(sv_eq(str_view(&util), str_view(&expect)) && EQ(why, "main module"));
    str_free(&expect);
    str_free(&util);
    CHECK(matches(go_pkg_resolve_import(SV_LIT("example.com/datamunge"), app, &why), "datamunge") &&
          HAS(why, "replace"));
    CHECK(matches(go_pkg_resolve_import(SV_LIT("example.com/Ext/sub"), app, &why), "!ext@v1.2.0/sub") &&
          EQ(why, "module cache"));
    CHECK(matches(go_pkg_resolve_import(SV_LIT("example.com/nowhere"), app, NULL), NULL));
    str_free(&why);
    GoPkgIndex dm;
    go_pkg_index_directory(&dm, str_view(&dm_dir), false);
    CHECK(dm.ok && EQ(dm.name, "datamunge") && EQ(dm.doc, "Package datamunge wraps the datamunge C++ library.\n"));
    Str table = {0};
    go_pkg_exports_table(&dm, &table);
    go_pkg_index_free(&dm);
    CHECK(HAS(table, "type\tFrame\ttype Frame struct { ... }\t"));
    CHECK(HAS(table, "field\tFrame.Name\tName string\t"));
    CHECK(HAS(table, "func\tNewFrame\tfunc NewFrame(n int) *Frame\t") && HAS(table, "frame.go:16\n"));
    CHECK(HAS(table, "method\tFrame.Rows\tfunc (f *Frame) Rows() int\t"));
    CHECK(HAS(table, "const\tInner\tconst Inner = iota\t") && HAS(table, "const\tOuter\tconst Outer\t"));
    CHECK(!HAS(table, "internal") && !HAS(table, "rows"));

    str_free(&table);
    go_pkg_index_directory(&dm, app, false);
    go_pkg_exports_table(&dm, &table);
    CHECK(!HAS(table, "TestOnly"));
    str_free(&table);
    go_pkg_index_free(&dm);
    Str d = go_pkg_doc_query(SV_LIT("dm.NewFrame"), app, &ctx, 1);
    CHECK(sv_starts_with(str_view(&d), SV_LIT("```go\nfunc NewFrame(n int) *Frame\n```\n\nfunc in package "
                                              "`example.com/datamunge`\n\nNewFrame makes a frame of n rows.")));
    str_free(&d);
    d = go_pkg_doc_query(SV_LIT("dm.Frame"), app, NULL, 0);
    CHECK(HAS(d, "Frame is a table of columns.") && HAS(d, "```go\nf := NewFrame(3)\n```"));
    CHECK(HAS(d, "```go\nfunc NewFrame(n int) *Frame\nfunc (f *Frame) Rows() int\n```"));
    CHECK(matches(go_pkg_doc_query(SV_LIT("dm.Frame.Rows"), app, NULL, 0), "Rows returns the number of rows."));
    CHECK(matches(go_pkg_doc_query(SV_LIT("dm.frame.rows"), app, NULL, 0),
                  "Rows returns the number of rows.")); // case-insensitive
    CHECK(matches(go_pkg_doc_query(SV_LIT("dm.Outer"), app, NULL, 0), "Outer keeps all rows."));
    CHECK(matches(go_pkg_doc_query(SV_LIT("dm.Inner"), app, NULL, 0), "rows in both"));
    CHECK(matches(go_pkg_doc_query(SV_LIT("dm.Frame.Name"), app, NULL, 0), "Name labels the frame."));
    CHECK(matches(go_pkg_doc_query(SV_LIT("sub.Answer"), app, NULL, 0), "Answer is the answer."));
    CHECK(matches(go_pkg_doc_query(SV_LIT("util.Twice"), app, NULL, 0), "Twice is 2x."));
    CHECK(matches(go_pkg_doc_query(SV_LIT("helper"), app, NULL, 0), "helper doubles x.") &&
          matches(go_pkg_doc_query(SV_LIT("helper"), app, NULL, 0), "package `example.com/app`"));
    CHECK(matches(go_pkg_doc_query(SV_LIT("example.com/datamunge.Frame.Rows"), app, NULL, 0), "Rows returns"));
    str_free(&d);
    d = go_pkg_doc_query(SV_LIT("dm"), app, NULL, 0);
    CHECK(HAS(d, "package datamunge // import \"example.com/datamunge\"") && HAS(d, "const Outer\n"));
    CHECK(matches(go_pkg_doc_query(SV_LIT("dm.Nothing"), app, NULL, 0), NULL) &&
          matches(go_pkg_doc_query(SV_LIT("nothing_at_all"), app, NULL, 0), NULL));
    str_free(&d);
    str_free(&filename);
    str_free(&dm_dir);
    str_free(&appdir);
    test_workspace_free(&root);
}

static bool member(GoLspDocSource ctx, StrView app, const char *expr, const char *name, const char *want) {
    return matches(go_pkg_member_doc(sv_from_cstr(expr), sv_from_cstr(name), app, &ctx, 1, ctx.text), want);
}
static void TestMemberDocs(void) {
    Str root = test_workspace();
    test_write_file(root, "app/go.mod",
                    "module app\n\ngo 1.24\n\nrequire datamunge v0.0.0\n\nreplace datamunge => ../datamunge\n");
    test_write_file(root, "datamunge/go.mod", "module datamunge\n\ngo 1.24\n");
    test_write_file(
        root, "datamunge/datamunge.go",
        "// Package datamunge is generated.\npackage datamunge\n\n"
        "// Must panics on the error.\nfunc Must[T any](v T, err error) T { return v }\n\n"
        "// Frame is a table.\ntype Frame struct {\n\tref int\n}\n\n"
        "// NewFrame makes a frame.\nfunc NewFrame() (*Frame, error) { return &Frame{}, nil }\n\n"
        "// Select keeps the named columns.\nfunc (f *Frame) Select(columns []string) (*Frame, error) { return f, nil "
        "}\n\n"
        "// Nrows counts the rows.\nfunc (f *Frame) Nrows() (int, error) { return 0, nil }\n\n"
        "// Plot is a figure.\ntype Plot struct {\n\tref int\n}\n\n"
        "// SaveSvg writes the figure.\nfunc (p *Plot) SaveSvg(path string) error { return nil }\n\n"
        "// RPlot is an R-style plot.\ntype RPlot struct {\n\tPlot\n}\n\n"
        "// RPlotCreate starts a plot.\nfunc RPlotCreate() (*RPlot, error) { return &RPlot{}, nil }\n\n"
        "// Title sets the title.\nfunc (r *RPlot) Title(value string) (*RPlot, error) { return r, nil }\n");
    test_write_file(root, "datamunge/data/data.go",
                    "// Package data holds datasets.\npackage data\n\nimport (\n\tdatamunge \"datamunge\"\n)\n\n"
                    "// Iris is the iris data.\nfunc Iris() (*datamunge.Frame, error) { return nil, nil }\n");
    const char *main_go = "package main\n\nimport (\n\t\"datamunge\"\n\t\"datamunge/data\"\n)\n\n"
                          "func show(p *datamunge.RPlot) {}\n\n"
                          "func main() {\n"
                          "\tdf, err := datamunge.NewFrame()\n"
                          "\tif err != nil {\n\t\tpanic(err)\n\t}\n"
                          "\tm := datamunge.Must(datamunge.NewFrame())\n"
                          "\tiris, _ := data.Iris()\n"
                          "\tplot := datamunge.Must(datamunge.RPlotCreate(\n\t))\n"
                          "\tvar q *datamunge.RPlot\n"
                          "\tsel := datamunge.Must(m.Select([]string{\"a)\"}))\n"
                          "}\n";
    test_write_file(root, "app/main.go", main_go);

    Str appdir = path_join(str_view(&root), SV_LIT("app"));
    StrView app = str_view(&appdir);
    Str dm_dir = path_join(str_view(&root), SV_LIT("datamunge"));
    Str filename = path_join(app, SV_LIT("main.go"));
    GoLspDocSource ctx = {str_view(&filename), sv_from_cstr(main_go)};
    CHECK(member(ctx, app, "df", "Select",
                 "func (f *Frame) Select(columns []string) (*Frame, error)")); // x, err := pkg.F()
    CHECK(member(ctx, app, "df", "Select", "Select keeps the named columns."));
    CHECK(member(ctx, app, "m", "Nrows", "Nrows counts the rows."));          // x := pkg.Must(pkg.F())
    CHECK(member(ctx, app, "iris", "Nrows", "Nrows counts the rows."));       // a subpackage's qualified result
    CHECK(member(ctx, app, "plot", "Title", "Title sets the title."));        // a call over two lines
    CHECK(member(ctx, app, "plot", "SaveSvg", "SaveSvg writes the figure.")); // promoted from the embedded Plot
    CHECK(member(ctx, app, "q", "SaveSvg", "SaveSvg writes the figure."));    // var q *pkg.T
    CHECK(member(ctx, app, "p", "Title", "Title sets the title."));           // a parameter
    CHECK(member(ctx, app, "sel", "Nrows", "Nrows counts the rows."));        // Must(x.M(...)) with ")" in a string
    CHECK(member(ctx, app, "datamunge.Must(m.Select([]string{\"x\"}))", "Nrows", "Nrows")); // a call chain
    CHECK(member(ctx, app, "datamunge.Must(plot.Title(\"t\"))", "SaveSvg", "SaveSvg"));
    CHECK(member(ctx, app, "m.Select(nil)", "Select", "Select keeps")); // (T, error) without Must

    CHECK(member(ctx, app, "df", "Nothing", NULL) && member(ctx, app, "unknown", "Select", NULL) &&
          member(ctx, app, "err", "Select", NULL));
    GoPkgIndex first, second;
    go_pkg_index_directory(&first, str_view(&dm_dir), false);
    go_pkg_index_directory(&second, str_view(&dm_dir), false);
    CHECK(first.entries.len == second.entries.len);
    go_pkg_index_free(&first);
    go_pkg_index_free(&second);
    test_write_file(root, "datamunge/extra.go", "package datamunge\n\n// Extra is new.\nfunc Extra() {}\n");
    CHECK(matches(go_pkg_doc_query(SV_LIT("datamunge.Extra"), app, NULL, 0), "Extra is new."));

    str_free(&filename);
    str_free(&dm_dir);
    str_free(&appdir);
    test_workspace_free(&root);
}
int main(void) {
    TestSyntaxErrors();
    TestClean();
    TestUnused();
    TestControlFlow();
    TestStdlibChecks();
    TestHoverAndNavigation();
    TestCompletion();
    TestSignature();
    TestOutline();
    TestParserLimits();
    TestRobustness();
    TestPackageDocs();
    TestMemberDocs();
    printf("go_lsp_test: %d checks passed\n", g_checks);
    return 0;
}
