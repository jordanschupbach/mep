// Exercise the same callbacks used by the wire server. Result text is borrowed
// during callbacks, so copy anything the fixture inspects after a request.
#include "crystal_lsp.h"
#include "crystal_lsp_test_driver.h"
#include "crystal_syntax.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks;
#define CHECK(expr)                                                                                                    \
    do {                                                                                                               \
        ++checks;                                                                                                      \
        if (!(expr)) {                                                                                                 \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr);                                                 \
            abort();                                                                                                   \
        }                                                                                                              \
    } while (0)
typedef ARRAY(CrystalDiagnostic) Diagnostics;
typedef ARRAY(CrystalOutlineSymbol) Symbols;
static Arena arena;
static StrList lines;
static const StrList *document(const char *source) {
    strlist_free(&lines);
    strlist_split(&lines, sv_from_cstr(source), '\n');
    return &lines;
}
static void diagnostic(void *data, CrystalDiagnostic d) {
    Diagnostics *list = data;
    d.code = cr_keep(&arena, d.code);
    d.message = cr_keep(&arena, d.message);
    arena_push(&arena, list, d);
}
static Diagnostics diagnostics(const char *source, const char *path) {
    Diagnostics ds = {0};
    crystal_lsp_document_diagnostics(document(source), sv_from_cstr(path), diagnostic, &ds);
    return ds;
}
static bool has_code(Diagnostics ds, const char *code, int line) {
    for (size_t i = 0; i < ds.len; i++)
        if (sv_eq_cstr(ds.items[i].code, code) && (line < 0 || ds.items[i].range.start_line == line))
            return true;
    return false;
}
static StrView read_line(const void *data, size_t index) { return str_view(&((const StrList *)data)->items[index]); }
static bool format(const char *source, CrLspFormatEdit *edit) {
    document(source);
    return crystal_lsp_format(lines.len, read_line, &lines, edit);
}
static void completion(void *data, CrystalCompletionCandidate c, StrView sort, int start, int end) {
    (void)sort;
    (void)start;
    (void)end;
    CrStrings *labels = data;
    arena_push(&arena, labels, cr_keep(&arena, c.label));
}
static CrStrings complete(int line, int col) {
    CrStrings labels = {0};
    crystal_lsp_document_completion(&lines, line, col, NULL, completion, &labels);
    return labels;
}
static bool label(CrStrings labels, const char *name) {
    for (size_t i = 0; i < labels.len; i++)
        if (sv_eq_cstr(labels.items[i], name))
            return true;
    return false;
}
typedef struct {
    CrystalDiagRange range;
    StrView text;
} Location;
static void location(void *data, CrystalDiagRange range, StrView text) {
    *(Location *)data = (Location){range, cr_keep(&arena, text)};
}
static StrView hover(int line, int col) {
    Location loc = {0};
    CHECK(crystal_lsp_document_hover(&lines, line, col, NULL, location, &loc));
    return loc.text;
}
typedef struct {
    int count, params;
} Signatures;
static void signature(void *data, StrView text, StrView doc) {
    (void)text;
    (void)doc;
    ((Signatures *)data)->count++;
}
static void parameter(void *data, StrView text) {
    (void)text;
    Signatures *s = data;
    if (s->count == 1)
        s->params++;
}
static void reference(void *data, CrystalReference r) {
    (void)r;
    (*(int *)data)++;
}
static int references(int line, int col) {
    int n = 0;
    crystal_lsp_document_references(&lines, line, col, reference, &n);
    return n;
}
static void rename_edit(void *data, CrystalDiagRange range, StrView value) {
    (void)range;
    CHECK(sv_eq_cstr(value, "count"));
    (*(int *)data)++;
}
static void symbol(void *data, CrystalOutlineSymbol s) {
    Symbols *symbols = data;
    s.name = cr_keep(&arena, s.name);
    arena_push(&arena, symbols, s);
}
static void fold(void *data, int start, int end, bool comment) {
    (void)end;
    (void)comment;
    int *first = data;
    if (*first < 0)
        *first = start;
}
int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--parse") == 0)
        return crystal_parse_files(argc, argv);
    Diagnostics ds = diagnostics("def foo(a, b)\n  x = 1\n  return a\n  puts b\nend\n", "");
    CHECK(has_code(ds, "unused-variable", 1));
    CHECK(has_code(ds, "unreachable-code", 3));
    CHECK(!has_code(ds, "unused-argument", -1));
    ds = diagnostics("def foo(a, _b)\n  1\nend\n[1].each { |x| }\n", "");
    CHECK(has_code(ds, "unused-argument", 0));
    CHECK(has_code(ds, "unused-block-parameter", 3));
    for (size_t i = 0; i < ds.len; i++)
        CHECK(!crystal_lsp_diagnostic_fails(ds.items[i].severity));
    ds = diagnostics("class A\n  getter? closed = false\n  property x : Int32 = 0\nend\nrecord P, a : Int32 = 1\n"
                     "def m(s)\n  $~ = s.match(/x/)\nend\n",
                     "");
    CHECK(!has_code(ds, "unused-variable", -1));
    CHECK(has_code(diagnostics("x = 1\n[1].each { |x| p x }\np x\n", ""), "shadowed-variable", 1));
    ds = diagnostics("def foo\n  1\n", "");
    CHECK(ds.len == 1 && sv_eq_cstr(ds.items[0].code, "syntax") &&
          sv_eq_cstr(ds.items[0].message, "expecting identifier 'end', not 'EOF'"));
    ds = diagnostics("require \"./no_such_file\"\n", "/nonexistent-dir/main.cr");
    CHECK(has_code(ds, "require-not-found", 0));
    CHECK(sv_eq_cstr(array_last(&ds).message, "can't find file './no_such_file' relative to '/nonexistent-dir'"));
    Str msg = {0};
    ds = diagnostics("x = 1\n", "");
    CHECK(ds.len);
    crystal_lsp_format_diagnostic(&msg, SV_LIT("a.cr"), ds.items[0]);
    CHECK(sv_eq_cstr(str_view(&msg), "a.cr:1:1: warning: Useless assignment to variable 'x' [unused-variable]"));
    str_free(&msg);
    CrLspFormatEdit edit = {0};
    CHECK(format("x = 1\ndef f( a )\na\nend\n", &edit));
    CHECK(edit.start_line == 1 && edit.end_line == 3);
    CHECK(sv_eq_cstr(str_view(&edit.replacement), "\ndef f(a)\n  a\n"));
    str_free(&edit.replacement);
    CHECK(!format("x = 1\n", &edit));
    CHECK(!format("def f\n  1 +\n", &edit));
    document("count = 3\nname = \"x\"\nco\n");
    CrStrings results = complete(2, 2);
    CHECK(label(results, "count"));
    CHECK(!label(results, "name"));
    document("s = \"hello\"\ns.up\n");
    results = complete(1, 4);
    CHECK(label(results, "upcase"));
    CHECK(!label(results, "count"));
    document("class Point\n  def initialize(@x : Int32)\n  end\n  def dist\n    @x\n  end\nend\n"
             "pt = Point.new(1)\npt.\nPoint.\n");
    results = complete(8, 3);
    CHECK(label(results, "dist"));
    CHECK(label(results, "to_s"));
    CHECK(!label(results, "new"));
    CHECK(label(complete(9, 6), "new"));
    document("class A\n  @count = 0\n  def f\n    @c\n  end\nend\n");
    CHECK(label(complete(3, 6), "@count"));
    document("total = 0\ndef go\n  x = [1, 2]\n  x.\nend\n");
    CHECK(label(complete(3, 4), "each"));
    document("# Adds.\ndef add(a : Int32, b : Int32) : Int32\n  a + b\nend\nadd(1, 2)\nn = 5\nn\n");
    StrView h = hover(4, 1);
    CHECK(sv_find(h, SV_LIT("def add(a : Int32, b : Int32) : Int32"), 0) != SV_NPOS);
    CHECK(sv_find(h, SV_LIT("Adds."), 0) != SV_NPOS);
    CHECK(sv_find(hover(6, 0), SV_LIT("n : Int32"), 0) != SV_NPOS);
    int active = 0, param = -1;
    Signatures sig = {0};
    document("def add(a : Int32, b : Int32)\nend\nadd(1, ");
    CHECK(crystal_lsp_document_signatures(&lines, 2, 7, NULL, signature, parameter, &sig, &active, &param));
    CHECK(param == 1 && sig.params == 2);
    document("\"a b\".split(");
    CHECK(crystal_lsp_document_signatures(&lines, 0, 12, NULL, signature, parameter, &sig, &active, &param));
    document("puts 1\n");
    CHECK(sv_find(hover(0, 1), SV_LIT("def puts"), 0) != SV_NPOS);
    document("def helper(v)\n  v * 2\nend\nx = 1\ny = helper(x)\nx = x + y\n");
    Location loc = {0};
    CHECK(crystal_lsp_document_definition(&lines, 4, 5, NULL, location, &loc));
    CHECK(loc.range.start_line == 0 && loc.range.start_col == 4);
    CHECK(crystal_lsp_document_definition(&lines, 5, 4, NULL, location, &loc) && loc.range.start_line == 3);
    CHECK(references(3, 0) == 4);
    int count = 0;
    CHECK(crystal_lsp_document_rename(&lines, 3, 0, SV_LIT("count"), rename_edit, &count) == CRYSTAL_RENAME_OK &&
          count == 4);
    count = 0;
    CHECK(crystal_lsp_document_rename(&lines, 3, 0, SV_LIT("Count"), rename_edit, &count) ==
              CRYSTAL_RENAME_INVALID_NAME &&
          !count);
    CHECK(references(0, 5) == 2);
    document("a = 1\n[1].each do |i|\n  b = i\n  a = b\nend\n");
    CHECK(references(0, 0) == 2);
    CHECK(references(2, 2) == 2);
    document("module Geo\n  class Point\n    getter x : Int32\n    def initialize(@x)\n    end\n"
             "    def self.origin\n      new(0)\n    end\n  end\n  enum Color\n    Red\n    Green\n"
             "  end\n  MAX = 10\nend\n");
    Symbols syms = {0};
    crystal_lsp_document_outline(&lines, symbol, &syms);
    CHECK(syms.len >= 8);
    CHECK(sv_eq_cstr(syms.items[0].name, "Geo") && syms.items[0].kind == 2);
    CHECK(sv_eq_cstr(syms.items[1].name, "Point") && syms.items[1].parent == 0);
    bool origin = false, red = false, max = false, getter = false;
    for (size_t i = 0; i < syms.len; i++) {
        CrystalOutlineSymbol s = syms.items[i];
        if (sv_eq_cstr(s.name, "self.origin"))
            origin = true;
        if (sv_eq_cstr(s.name, "Red") && s.kind == 22)
            red = true;
        if (sv_eq_cstr(s.name, "MAX") && s.kind == 14)
            max = true;
        if (sv_eq_cstr(s.name, "x") && s.kind == 7)
            getter = true;
    }
    CHECK(origin && red && max && getter);
    int first = -1;
    crystal_lsp_document_folds(&lines, fold, &first);
    CHECK(first == 0);
    strlist_free(&lines);
    arena_free(&arena);
    printf("crystal_lsp_test: all %d checks passed\n", checks);
    return 0;
}
