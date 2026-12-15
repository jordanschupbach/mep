// Windowless tests for the native Java language server analysis.
#include "java_lsp.h"
#include "java_lsp_javadoc.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/thread.h"

typedef ARRAY(StrView) Lines;

static int checks;

static void check(bool ok, const char *expr, int line) {
    checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

static Lines split(StrView text) {
    Lines lines = {0};
    StrView line;
    while (sv_split_next(&text, '\n', &line)) array_push(&lines, line);
    return lines;
}

static JavaCoreDocument *analyze(StrView text) {
    Lines lines = split(text);
    JavaCoreDocument *doc = java_lsp_analyze(lines.items, lines.len);
    array_free(&lines);
    return doc;
}

static bool eq(Str value, const char *expected) { return sv_eq_cstr(str_view(&value), expected); }

static bool take_eq(Str value, const char *expected) {
    bool result = eq(value, expected);
    str_free(&value);
    return result;
}

static size_t find(Str value, const char *part) {
    return sv_find(str_view(&value), sv_from_cstr(part), 0);
}

static void test_completion(void) {
    JavaCoreDocument *doc = analyze(SV_LIT("alpha beta\nal"));
    JavaCoreCompletions items = java_lsp_complete(doc, 1, 2);
    CHECK(items.words.len == 1 && eq(items.words.items[0], "alpha"));
    CHECK(items.start == 0 && items.end == 2);
    strlist_free(&items.words);
    java_lsp_document_free(doc);
}

static void test_robustness(void) {
    StrView src = SV_LIT("replace with a realistic Java file\n");
    for (size_t n = 0; n <= src.len; n++) {
        Lines lines = split(sv_sub(src, 0, n));
        JavaCoreDocument *doc = java_lsp_analyze(lines.items, lines.len);
        int last = (int)lines.len - 1;
        int col = (int)lines.items[last].len;
        JavaCoreCompletions items = java_lsp_complete(doc, last, col);
        strlist_free(&items.words);
        JavaCoreHover hover = java_lsp_hover(doc, last, col);
        str_free(&hover.text);
        java_lsp_document_free(doc);
        array_free(&lines);
    }
}

static const char frame_source[] =
    "package org.datamunge;\n"
    "\n"
    "import java.util.List;\n"
    "\n"
    "/**\n"
    " * A table of named columns.\n"
    " *\n"
    " * <p>Rows are {@code long}-indexed; see {@link Column#size()}.\n"
    " * @since 1.2\n"
    " */\n"
    "public final class DataFrame implements AutoCloseable {\n"
    "    /** The default number of rows {@link #head} shows. */\n"
    "    public static final int DEFAULT_HEAD = 5, OTHER = 6;\n"
    "\n"
    "    private final java.util.Map<String, List<Integer>> cols = new java.util.HashMap<>();\n"
    "\n"
    "    /**\n"
    "     * Creates an empty frame.\n"
    "     */\n"
    "    public DataFrame() {\n"
    "        Runnable r = new Runnable() {\n"
    "            /** Not a member of DataFrame. */\n"
    "            public void run() {}\n"
    "        };\n"
    "    }\n"
    "\n"
    "    /**\n"
    "     * Keeps the rows where {@code column} is above {@code threshold}.\n"
    "     *\n"
    "     * @param column the column's name\n"
    "     * @param threshold rows at or below it are dropped\n"
    "     * @return a new frame\n"
    "     * @throws IllegalArgumentException when there is no such column\n"
    "     */\n"
    "    public DataFrame filter(String column, double threshold) {\n"
    "        String s = \"}{ not a brace\";\n"
    "        return this;\n"
    "    }\n"
    "\n"
    "    /** Overload: keeps rows matching a predicate. */\n"
    "    public <T> DataFrame filter(java.util.function.Predicate<T> p) { return this; }\n"
    "\n"
    "    /** The first rows.\n"
    "     * <pre>{@code\n"
    "     * frame.head(3);\n"
    "     * }</pre>\n"
    "     */\n"
    "    public DataFrame head(int n) { return this; }\n"
    "\n"
    "    @Override\n"
    "    public void close() {}\n"
    "\n"
    "    /** How rows are joined. */\n"
    "    public enum JoinKind {\n"
    "        /** Rows in both. */\n"
    "        INNER,\n"
    "        /** All left rows. */\n"
    "        LEFT(1) { },\n"
    "        OUTER;\n"
    "        JoinKind() {}\n"
    "        JoinKind(int x) {}\n"
    "        /** Whether rows can be dropped. */\n"
    "        public boolean drops() { return this == INNER; }\n"
    "    }\n"
    "\n"
    "    /** A cell position. @param row the row */\n"
    "    public record Cell(long row, String column) {}\n"
    "\n"
    "    /** Something to visit columns. */\n"
    "    public interface Visitor {\n"
    "        /** Called once per column. */\n"
    "        void visit(String name);\n"
    "        /** Default method. */\n"
    "        default int order() { return 0; }\n"
    "    }\n"
    "}\n"
    ;

static bool matches(const JavaDocDecl *d, const char *name) {
    return java_javadoc_matches(str_view(&d->package), str_view(&d->owner), str_view(&d->name), sv_from_cstr(name));
}

static const JavaDocDecl *find_decl(const JavaDocDecls *decls, const char *name, const char *kind) {
    for (size_t i = 0; i < decls->len; i++) {
        const JavaDocDecl *d = &decls->items[i];
        if (matches(d, name) && (!kind || strcmp(d->kind, kind) == 0)) return d;
    }
    return NULL;
}

static Str render_decl(const JavaDocDecl *d, bool with_location) {
    return java_javadoc_render_decl(str_view(&d->signature), sv_from_cstr(d->kind), str_view(&d->package),
                                    str_view(&d->owner), str_view(&d->doc),
                                    with_location ? str_view(&d->file) : (StrView){0}, d->line);
}

static void test_javadoc_index(void) {
    JavaDocDecls decls = java_javadoc_index(sv_from_cstr(frame_source), SV_LIT("DataFrame.java"));
    const JavaDocDecl *frame = find_decl(&decls, "DataFrame", "class");
    CHECK(frame && eq(frame->package, "org.datamunge") && frame->line == 11);
    CHECK(eq(frame->signature, "public final class DataFrame implements AutoCloseable"));
    CHECK(find(frame->doc, "A table of named columns.") == 0);
    const JavaDocDecl *ctor = find_decl(&decls, "DataFrame.DataFrame", "constructor");
    CHECK(ctor && eq(ctor->doc, "Creates an empty frame."));
    const JavaDocDecl *head_const = find_decl(&decls, "DEFAULT_HEAD", NULL);
    CHECK(head_const && !strcmp(head_const->kind, "field") && eq(head_const->signature, "public static final int DEFAULT_HEAD"));
    const JavaDocDecl *other = find_decl(&decls, "OTHER", NULL);
    CHECK(other && eq(other->signature, "public static final int OTHER"));
    const JavaDocDecl *cols = find_decl(&decls, "cols", NULL);
    CHECK(cols && eq(cols->signature, "private final java.util.Map<String, List<Integer>> cols"));
    CHECK(find_decl(&decls, "run", NULL) == NULL);
    int filters = 0;
    for (size_t i = 0; i < decls.len; i++) filters += matches(&decls.items[i], "DataFrame#filter(String, double)");
    CHECK(filters == 2);
    const JavaDocDecl *filter = find_decl(&decls, "org.datamunge.DataFrame.filter", NULL);
    CHECK(filter && !strcmp(filter->kind, "method") && eq(filter->owner, "DataFrame"));
    CHECK(eq(filter->signature, "public DataFrame filter(String column, double threshold)"));
    CHECK(find_decl(&decls, "head", NULL) && find_decl(&decls, "close", NULL));
    CHECK(find_decl(&decls, "DataFrame.JoinKind", "enum"));
    const JavaDocDecl *inner = find_decl(&decls, "JoinKind.INNER", NULL);
    CHECK(inner && !strcmp(inner->kind, "constant") && eq(inner->doc, "Rows in both.") && eq(inner->owner, "DataFrame.JoinKind"));
    const JavaDocDecl *left = find_decl(&decls, "LEFT", NULL);
    CHECK(left && eq(left->doc, "All left rows.") && eq(left->signature, "LEFT(1)"));
    const JavaDocDecl *outer = find_decl(&decls, "OUTER", NULL);
    CHECK(outer && !outer->doc.len);
    CHECK(find_decl(&decls, "JoinKind.drops", "method"));
    CHECK(find_decl(&decls, "JoinKind.JoinKind", "constructor"));
    const JavaDocDecl *cell = find_decl(&decls, "Cell", "record");
    CHECK(cell && eq(cell->signature, "public record Cell(long row, String column)"));
    CHECK(find_decl(&decls, "Visitor.visit", "method") && find_decl(&decls, "Visitor.order", "method"));
    CHECK(take_eq(java_javadoc_package(sv_from_cstr(frame_source)), "org.datamunge"));
    java_javadoc_decls_free(&decls);
}

static void test_javadoc_render(void) {
    JavaDocDecls decls = java_javadoc_index(sv_from_cstr(frame_source), SV_LIT("DataFrame.java"));
    Str frame = render_decl(find_decl(&decls, "DataFrame", "class"), true);
    CHECK(find(frame, "```java\npublic final class DataFrame implements AutoCloseable\n```") == 0);
    CHECK(find(frame, "class in `org.datamunge`") != SV_NPOS);
    CHECK(find(frame, "Rows are `long`-indexed; see `Column.size()`.") != SV_NPOS);
    CHECK(find(frame, "**Since:** 1.2") != SV_NPOS);
    CHECK(find(frame, "DataFrame.java:11") != SV_NPOS);
    Str filter = render_decl(find_decl(&decls, "filter", NULL), false);
    CHECK(find(filter, "method in `org.datamunge.DataFrame`") != SV_NPOS);
    CHECK(find(filter, "Keeps the rows where `column` is above `threshold`.") != SV_NPOS);
    CHECK(find(filter, "**Parameters:**\n- `column` -- the column's name\n- `threshold` -- rows at or below it are dropped") != SV_NPOS);
    CHECK(find(filter, "**Returns:** a new frame") != SV_NPOS);
    CHECK(find(filter, "**Throws:**\n- `IllegalArgumentException` -- when there is no such column") != SV_NPOS);
    CHECK(find(filter, "DataFrame.java") == SV_NPOS);
    Str head = java_javadoc_render(str_view(&find_decl(&decls, "head", NULL)->doc));
    CHECK(find(head, "The first rows.\n\n```java\nframe.head(3);\n```") == 0);
    CHECK(take_eq(java_javadoc_render(SV_LIT("A &lt;b&gt; <b>bold</b> <i>it</i>.<br>Next<ul><li>one</li></ul>")),
                  "A <b> **bold** *it*.  \nNext\n\n- one"));
    CHECK(take_eq(java_javadoc_render(SV_LIT("Old.\n@deprecated use {@link #other}")), "**Deprecated.** use `other`\n\nOld."));
    str_free(&head);
    str_free(&filter);
    str_free(&frame);
    java_javadoc_decls_free(&decls);
}

static void test_javadoc_find(void) {
    Str temp = {0};
    fs_temp_dir(&temp);
    uint64_t suffix = 0;
    if (!os_random_bytes(&suffix, sizeof(suffix))) suffix = (uint64_t)time_monotonic_ns();
    Str name = str_printf("mep-javadoc-test-%" PRIx64, suffix);
    Str root = path_join(str_view(&temp), str_view(&name));
    Str src_dir = path_join(str_view(&root), SV_LIT("src"));
    Str copy_dir = path_join(str_view(&root), SV_LIT("copy"));
    Str package = path_join(str_view(&src_dir), SV_LIT("org/datamunge"));
    Str copy_package = path_join(str_view(&copy_dir), SV_LIT("org/datamunge"));
    if (!fs_mkdir_p(str_cstr(&package)) || !fs_mkdir_p(str_cstr(&copy_package))) abort();
    Str frame_path = path_join(str_view(&package), SV_LIT("DataFrame.java"));
    Str copy_path = path_join(str_view(&copy_package), SV_LIT("DataFrame.java"));
    Str column_path = path_join(str_view(&package), SV_LIT("Column.java"));
    if (!fs_write_file(str_cstr(&frame_path), sv_from_cstr(frame_source)) ||
        !fs_write_file(str_cstr(&copy_path), sv_from_cstr(frame_source)) ||
        !fs_write_file(str_cstr(&column_path), SV_LIT("package org.datamunge;\n/** One column. */\npublic class Column {\n"
                                                     "  /** Its length. */\n  public long size() { return 0; }\n}\n"))) abort();
    StrView roots[] = {str_view(&src_dir), str_view(&copy_dir)};
    JavaDocSearchPath where = {.sourcepath = roots, .sourcepath_count = 2};
    JavaDocDecls hits = java_javadoc_find(SV_LIT("org.datamunge.DataFrame.filter"), where, 20);
    CHECK(hits.len == 2 && find(hits.items[0].doc, "Keeps the rows") == 0);
    java_javadoc_decls_free(&hits);
    hits = java_javadoc_find(SV_LIT("Column#size()"), where, 20);
    CHECK(hits.len == 1 && eq(hits.items[0].doc, "Its length.") && eq(hits.items[0].owner, "Column"));
    java_javadoc_decls_free(&hits);
    hits = java_javadoc_find(SV_LIT("DataFrame"), where, 20);
    CHECK(hits.len && !strcmp(hits.items[0].kind, "class"));
    java_javadoc_decls_free(&hits);
    hits = java_javadoc_find(SV_LIT("NoSuchThing"), where, 20);
    CHECK(!hits.len);
    java_javadoc_decls_free(&hits);
    CHECK(take_eq(java_javadoc_package_root(str_view(&frame_path), sv_from_cstr(frame_source)), str_cstr(&src_dir)));
    CHECK(take_eq(java_javadoc_package_root(SV_LIT("/x/y/Wrong.java"), sv_from_cstr(frame_source)), ""));
#ifdef _WIN32
    StrList paths = java_javadoc_split_path(SV_LIT("a;;b;c"));
#else
    StrList paths = java_javadoc_split_path(SV_LIT("a::b:c"));
#endif
    CHECK(paths.len == 3 && eq(paths.items[0], "a") && eq(paths.items[1], "b") && eq(paths.items[2], "c"));
    strlist_free(&paths);
    if (!fs_remove_all(str_cstr(&root))) abort();
    str_free(&column_path);
    str_free(&copy_path);
    str_free(&frame_path);
    str_free(&copy_package);
    str_free(&package);
    str_free(&copy_dir);
    str_free(&src_dir);
    str_free(&root);
    str_free(&name);
    str_free(&temp);
}

static Str variable(StrView text, StrView name) {
    Lines lines = split(text);
    Str type = java_lsp_variable_type(lines.items, lines.len, name);
    array_free(&lines);
    return type;
}

static void test_hover(void) {
    Str text = str_from_cstr(frame_source);
    str_append_cstr(&text, "\nclass Use {\n  void f(DataFrame df) {\n    df.filter(\"x\", 1);\n  }\n}\n");
    JavaCoreDocument *doc = analyze(str_view(&text));
    Lines lines = split(sv_from_cstr(frame_source));
    const int base = (int)lines.len;
    array_free(&lines);
    CHECK(take_eq(variable(SV_LIT("  void f(DataFrame df) {"), SV_LIT("df")), "DataFrame"));
    CHECK(take_eq(variable(SV_LIT("Map<String, List<Integer>> m = x;"), SV_LIT("m")), "Map"));
    CHECK(take_eq(variable(SV_LIT("int n = 3;"), SV_LIT("n")), ""));
    CHECK(take_eq(variable(SV_LIT("org.dm.Frame f = null;"), SV_LIT("f")), "org.dm.Frame"));
    JavaCoreQuery q = java_lsp_query(doc, base + 2, 8, NULL, NULL);
    CHECK(eq(q.name, "DataFrame.filter") && q.range.col == 7 && q.range.end_col == 13);
    str_free(&q.name);
    JavaCoreHover hover = java_lsp_hover(doc, base + 2, 8);
    CHECK(hover.text.len && find(hover.text, "Keeps the rows where") != SV_NPOS);
    CHECK(find(hover.text, "Overload: keeps rows matching a predicate.") != SV_NPOS);
    str_free(&hover.text);
    hover = java_lsp_hover(doc, 10, 22);
    CHECK(hover.text.len && find(hover.text, "A table of named columns.") != SV_NPOS);
    str_free(&hover.text);
    hover = java_lsp_hover(doc, 2, 0);
    CHECK(!hover.text.len);
    str_free(&hover.text);
    java_lsp_document_free(doc);
    str_free(&text);
}

static Str method_type(StrView type, StrView method, void *context) {
    (void)context;
    if (sv_eq_cstr(type, "DataFrame") && (sv_eq_cstr(method, "select") || sv_eq_cstr(method, "sortBy"))) return str_from_cstr("DataFrame");
    if (sv_eq_cstr(type, "DataFrame") && sv_eq_cstr(method, "nrows")) return str_from_cstr("long");
    if (sv_eq_cstr(type, "Data") && sv_eq_cstr(method, "iris")) return str_from_cstr("datamunge.DataFrame");
    if (sv_eq_cstr(type, "datamunge.DataFrame") && sv_eq_cstr(method, "select")) return str_from_cstr("DataFrame");
    if (sv_eq_cstr(type, "RPlot") && sv_eq_cstr(method, "create")) return str_from_cstr("RPlot");
    if (sv_eq_cstr(type, "RPlot") && sv_eq_cstr(method, "title")) return str_from_cstr("RPlot");
    if (sv_eq_cstr(type, "RPlot") && sv_eq_cstr(method, "points")) return str_from_cstr("RPlot");
    return (Str){0};
}

static void test_hover_expressions(void) {
    // Return types from declaration headers (as java_lsp_javadoc.h's Decl::signature holds them).
    CHECK(take_eq(java_lsp_return_type(SV_LIT("public DataFrame sortBy(String columnName)"), SV_LIT("sortBy")), "DataFrame"));
    CHECK(take_eq(java_lsp_return_type(SV_LIT("public static datamunge.DataFrame iris()"), SV_LIT("iris")), "datamunge.DataFrame"));
    CHECK(take_eq(java_lsp_return_type(SV_LIT("public List<String> columns()"), SV_LIT("columns")), "List"));
    CHECK(take_eq(java_lsp_return_type(SV_LIT("public static double[] seql(double from, double to, long n)"), SV_LIT("seql")), "double[]"));
    CHECK(take_eq(java_lsp_return_type(SV_LIT("public static <T> Map<String, T> index(T x)"), SV_LIT("index")), "Map"));
    CHECK(take_eq(java_lsp_return_type(SV_LIT("public DataFrame(double[] values)"), SV_LIT("DataFrame")), ""));  // a constructor
    CHECK(take_eq(java_lsp_return_type(SV_LIT("public long nrows()"), SV_LIT("sortBy")), ""));
    CHECK(take_eq(java_lsp_superclass(SV_LIT("public class RPlot extends Plot")), "Plot"));
    CHECK(take_eq(java_lsp_superclass(SV_LIT("public final class A extends org.x.B<T> implements C")), "org.x.B"));
    CHECK(take_eq(java_lsp_superclass(SV_LIT("public class DataFrame implements AutoCloseable")), ""));

    Lines lines = split(SV_LIT(
        "class Use {\n"
        "  void f() {\n"
        "    var sales = new DataFrame();\n"
        "    var picked = sales.select(List.of(\"a(\", \"b\")).sortBy(\"a\", false);\n"
        "    var iris = Data.iris();\n"
        "    try (var frame = new datamunge.DataFrame()) {\n"
        "      frame.nrows();\n"
        "    }\n"
        "    RPlot.create().title(\"t\") // a comment (with a paren\n"
        "        .points(x, y)\n"
        "        .save(\"p.svg\");\n"
        "  }\n"
        "}\n"));
    CHECK(take_eq(java_lsp_expression_type(lines.items, lines.len, SV_LIT("sales"), method_type, NULL), "DataFrame"));
    CHECK(take_eq(java_lsp_expression_type(lines.items, lines.len, SV_LIT("picked"), method_type, NULL), "DataFrame"));
    CHECK(take_eq(java_lsp_expression_type(lines.items, lines.len, SV_LIT("iris"), method_type, NULL), "datamunge.DataFrame"));
    CHECK(take_eq(java_lsp_expression_type(lines.items, lines.len, SV_LIT("frame"), method_type, NULL), "datamunge.DataFrame"));
    CHECK(take_eq(java_lsp_expression_type(lines.items, lines.len, SV_LIT("iris.select(x)"), method_type, NULL), "DataFrame"));
    CHECK(take_eq(java_lsp_expression_type(lines.items, lines.len, SV_LIT("new Box<String>(1)"), method_type, NULL), "Box"));
    CHECK(take_eq(java_lsp_expression_type(lines.items, lines.len, SV_LIT("sales.unknown()"), method_type, NULL), ""));
    CHECK(take_eq(java_lsp_expression_type(lines.items, lines.len, SV_LIT("helper(1)"), method_type, NULL), ""));
    CHECK(take_eq(java_lsp_expression_type(lines.items, lines.len, SV_LIT("sales"), NULL, NULL), "DataFrame"));  // `new T()` needs no lookup

    JavaCoreDocument *doc = java_lsp_analyze(lines.items, lines.len);
    // `sales.select`: sales from `var sales = new DataFrame()`.
    JavaCoreQuery q = java_lsp_query(doc, 3, 24, method_type, NULL);
    CHECK(eq(q.name, "DataFrame.select") && q.range.col == 23 && q.range.end_col == 29);
    // `.sortBy` after a call whose argument list holds a "(" in a string.
    const int sort_col = (int)sv_find(lines.items[3], SV_LIT("sortBy"), 0);
    str_free(&q.name);
    q = java_lsp_query(doc, 3, sort_col + 1, method_type, NULL);
    CHECK(eq(q.name, "DataFrame.sortBy") && q.range.col == sort_col);
    // `frame.nrows` with frame from try-with-resources, qualified.
    str_free(&q.name);
    q = java_lsp_query(doc, 6, 13, method_type, NULL);
    CHECK(eq(q.name, "datamunge.DataFrame.nrows"));
    // `Data.iris` stays as written.
    str_free(&q.name);
    q = java_lsp_query(doc, 4, 22, method_type, NULL);
    CHECK(eq(q.name, "Data.iris"));
    // A chain continued on the next lines, past a // comment.
    str_free(&q.name);
    q = java_lsp_query(doc, 9, 10, method_type, NULL);
    CHECK(eq(q.name, "RPlot.points"));
    str_free(&q.name);
    q = java_lsp_query(doc, 10, 10, method_type, NULL);
    CHECK(eq(q.name, "RPlot.save"));
    // Without a lookup only `new` receivers resolve; the rest keeps the old answer.
    str_free(&q.name);
    q = java_lsp_query(doc, 3, 24, NULL, NULL);
    CHECK(eq(q.name, "DataFrame.select"));
    str_free(&q.name);
    q = java_lsp_query(doc, 3, sort_col + 1, NULL, NULL);
    CHECK(eq(q.name, "sortBy"));
    str_free(&q.name);
    java_lsp_document_free(doc);
    array_free(&lines);
}

int main(void) {
    test_completion();
    test_robustness();
    test_javadoc_index();
    test_javadoc_render();
    test_javadoc_find();
    test_hover();
    test_hover_expressions();
    printf("java_lsp_test: %d checks passed\n", checks);
    return 0;
}
