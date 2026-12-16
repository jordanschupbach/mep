// C# language server regression suite and Roslyn corpus driver.
#include "base/fs.h"
#include "csharp_parser.h"
#include "csharp_lsp_features.h"
#include "csharp_lsp_edits.h"
#include "csharp_lsp_flow.h"
#include "csharp_lsp_folds.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks;
#define CHECK(expr)                                                                                                    \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(expr)) {                                                                                                 \
            fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", #expr, __FILE__, __LINE__);                                 \
            abort();                                                                                                   \
        }                                                                                                              \
    } while (0)

static void sink(void *context, const char *s, size_t n) {
    fwrite(s, 1, n, context);
}
static void dump_file(const char *path) {
    Str text = STR_INIT;
    if (!fs_read_file(path, &text)) {
        printf("=== %s\nUNREADABLE FileNotFoundException\n", path);
        str_free(&text);
        return;
    }
    CsParsedTree tree = {0};
    size_t len = text.len;
    const char *source = cs_parse_without_bom(str_cstr(&text), &len);
    cs_parse_language_utf8(&tree, source, len);
    cs_tree_dump(tree.green_root, path, strlen(path), sink, stdout);
    for (size_t i = 0; i < tree.diagnostics.count; i++) {
        const CsTreeDiagnostic *d = (const CsTreeDiagnostic *)tree.diagnostics.data + i;
        cs_tree_dump_diagnostic(d->code, d->start, d->end, str_cstr(&d->message), d->message.len, sink, stdout);
    }
    cs_parsed_tree_free(&tree);
    str_free(&text);
}
static StrList split(StrView text) {
    StrList lines = STRLIST_INIT;
    strlist_split(&lines, text, '\n');
    return lines;
}
static size_t count(const CsLspCompletion *c) {
    return c ? cs_lsp_completion_count(c) : 0;
}
static size_t occurrences(const CsParsedTree *tree, int line, int col, bool *found) {
    int pos = cs_source_offset_of(&tree->source.index, line, col);
    const CsPositionedNode *token = cs_lsp_token_at(&cs_tree_token_reader, tree->tokens.data, tree->tokens.count, pos);
    CsLspOccurrences rows = {0};
    *found = cs_lsp_occurrences(tree, token, &rows);
    size_t n = rows.len;
    cs_lsp_occurrences_free(&rows);
    return n;
}
static size_t exercise(void *project, const char *path, StrView text) {
    if (text.len > 300000) text.len = 300000;
    StrList lines = split(text);
    CsParsedTree tree = {0};
    cs_parse_lines(&lines, &tree);
    cs_lsp_project_store_update(cs_lsp_project_storage(project), sv_from_cstr(path), &tree);
    CsLspDiagnosticRows ds = {0};
    cs_lsp_run_diagnostics(&tree, &ds);
    CsLspSymbolRows symbols = {0};
    cs_lsp_collect_symbols(&cs_lsp_symbol_ops, cs_source_text(&tree), tree.root, &symbols);
    CsLspFoldRecords folds = {0};
    cs_lsp_document_folds(&tree, &lines, lines.len, cs_stored_line, &folds);
    size_t n = ds.len + symbols.len + folds.len;
    cs_lsp_free_diagnostics(&ds);
    cs_lsp_free_symbols(&symbols);
    cs_lsp_free_folds(&folds);
    unsigned seed = (unsigned)text.len;
    for (int i = 0; i < 8; i++) {
        seed = seed * 1103515245u + 12345u;
        int line = (int)((seed >> 8) % lines.len);
        size_t len = lines.items[line].len;
        int col = (int)((seed >> 4) % (len + 1));
        CsLspCompletion *items = cs_lsp_feature_completion(project, &lines, line, col);
        n += count(items);
        cs_lsp_completion_free(items);
        CsSourceRange range = {0};
        Str out = STR_INIT;
        n += cs_lsp_feature_hover(project, &lines, line, col, &range, &out);
        str_free(&out);
        CsLspSignatureRows sig = {0};
        cs_lsp_feature_signatures(project, &lines, line, col, &sig);
        n += sig.len;
        cs_lsp_free_signatures(&sig);
        n += cs_lsp_feature_definition(project, &lines, line, col, &range, &out);
        str_free(&out);
        bool found;
        size_t refs = occurrences(&tree, line, col, &found);
        n += refs;
        if (found && cs_lsp_valid_rename(SV_LIT("renamed"))) n += refs;
    }
    cs_parsed_tree_free(&tree);
    strlist_free(&lines);
    return n;
}
static void file_list(bool run) {
    void *project = cs_lsp_project_create();
    Str path = STR_INIT;
    int c;
    do {
        c = getchar();
        if (c != EOF && c != '\n') {
            char ch = (char)c;
            str_append_n(&path, &ch, 1);
            continue;
        }
        if (!path.len) continue;
        if (run) {
            Str text = STR_INIT;
            fs_read_file(str_cstr(&path), &text);
            printf("%s %zu\n", str_cstr(&path), exercise(project, str_cstr(&path), str_view(&text)));
            fflush(stdout);
            str_free(&text);
        } else
            dump_file(str_cstr(&path));
        str_truncate(&path, 0);
    } while (c != EOF);
    str_free(&path);
    cs_lsp_project_free(project);
}
static void inspect(const char *path, int line, int col, bool complete) {
    Str text = STR_INIT;
    fs_read_file(path, &text);
    StrList lines = split(str_view(&text));
    str_free(&text);
    if (complete) {
        CsLspCompletion *items = cs_lsp_feature_completion(NULL, &lines, line, col);
        for (size_t i = 0; i < count(items); i++) {
            const CsLspCompletionRow *it = cs_lsp_completion_at(items, i);
            printf("%s\t%s\n", str_cstr(&it->label), str_cstr(&it->detail));
        }
        cs_lsp_completion_free(items);
    } else {
        CsSourceRange range = {0};
        Str out = STR_INIT;
        bool found = cs_lsp_feature_hover(NULL, &lines, line, col, &range, &out);
        puts(found ? str_cstr(&out) : "(nothing)");
        str_free(&out);
    }
    strlist_free(&lines);
}

static CsParsedTree parse(const char *src) {
    CsParsedTree tree = {0};
    cs_parse_language_utf8(&tree, src, strlen(src));
    return tree;
}
static bool first_error(const char *src, const char *expected) {
    CsParsedTree tree = parse(src);
    Str msg = STR_INIT;
    for (size_t i = 0; i < tree.diagnostics.count; i++) {
        const CsTreeDiagnostic *d = (const CsTreeDiagnostic *)tree.diagnostics.data + i;
        if (d->severity == CS_SYNTAX_Error) {
            msg = str_printf("CS%04u %s", (unsigned)d->code, str_cstr(&d->message));
            break;
        }
    }
    bool ok = sv_eq_cstr(str_view(&msg), expected);
    str_free(&msg);
    cs_parsed_tree_free(&tree);
    return ok;
}
static CsLspDiagnosticRows diagnostics(const char *text) {
    CsParsedTree tree = parse(text);
    CsLspDiagnosticRows rows = {0};
    cs_lsp_run_diagnostics(&tree, &rows);
    cs_parsed_tree_free(&tree);
    return rows;
}
static bool has_code(CsLspDiagnosticRows ds, const char *code, int line) {
    for (size_t i = 0; i < ds.len; i++)
        if (sv_eq_cstr(str_view(&ds.items[i].code), code) && (line < 0 || ds.items[i].range.start_line == line))
            return true;
    return false;
}
static Str diagnostic(const CsLspDiagnosticRow *d) {
    Str text = STR_INIT;
    cs_lsp_render_diagnostic(SV_LIT("a.cs"), d->range.start_line, d->range.start_col, d->severity,
                             str_view(&d->message), str_view(&d->code), &text);
    return text;
}
static void add_file(void *project, const char *path, const char *src) {
    CsParsedTree tree = parse(src);
    cs_lsp_project_store_update(cs_lsp_project_storage(project), sv_from_cstr(path), &tree);
    cs_parsed_tree_free(&tree);
}
static CsLspCompletion *complete(void *project, const char *src, int line, int col) {
    StrList lines = split(sv_from_cstr(src));
    CsLspCompletion *items = cs_lsp_feature_completion(project, &lines, line, col);
    strlist_free(&lines);
    return items;
}
static bool has_label(const CsLspCompletion *items, const char *label) {
    for (size_t i = 0; i < count(items); i++)
        if (sv_eq_cstr(str_view(&cs_lsp_completion_at(items, i)->label), label)) return true;
    return false;
}
typedef struct {
    bool found;
    Str text;
    CsSourceRange range;
} Result;
static Result query(void *project, const char *src, int line, int col, bool definition) {
    Result result = {0};
    StrList lines = split(sv_from_cstr(src));
    result.found = (definition ? cs_lsp_feature_definition : cs_lsp_feature_hover)(project, &lines, line, col,
                                                                                   &result.range, &result.text);
    strlist_free(&lines);
    return result;
}
static CsLspSignatureRows signatures(void *project, const char *src, int line, int col) {
    CsLspSignatureRows sig = {0};
    StrList lines = split(sv_from_cstr(src));
    cs_lsp_feature_signatures(project, &lines, line, col, &sig);
    strlist_free(&lines);
    return sig;
}
static CsLspFoldRecords folds(const char *src) {
    CsParsedTree tree = parse(src);
    StrList lines = split(sv_from_cstr(src));
    CsLspFoldRecords rows = {0};
    cs_lsp_document_folds(&tree, &lines, lines.len, cs_stored_line, &rows);
    strlist_free(&lines);
    cs_parsed_tree_free(&tree);
    return rows;
}
static bool format(const char *src, CsLspFormatEdit *edit) {
    StrList lines = split(sv_from_cstr(src));
    bool ok = cs_lsp_format_edit(&lines, lines.len, cs_stored_line, edit);
    strlist_free(&lines);
    return ok;
}
int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "--parse")) {
        if (argc == 3 && !strcmp(argv[2], "--stdin-list"))
            file_list(false);
        else
            for (int i = 2; i < argc; i++)
                dump_file(argv[i]);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "--exercise")) {
        file_list(true);
        return 0;
    }
    if (argc == 5 && (!strcmp(argv[1], "--complete") || !strcmp(argv[1], "--hover"))) {
        inspect(argv[2], atoi(argv[3]), atoi(argv[4]), argv[1][2] == 'c');
        return 0;
    }
    // --- the parser: Roslyn's own errors -------------------------------------------------
    CHECK(first_error("class A { }", ""));
    CHECK(first_error("class A { void M() { int x = 1 } }", "CS1002 ; expected"));
    CHECK(first_error("class A { void M() { M(; } }", "CS1026 ) expected"));
    CHECK(first_error("class A { void M() { var s = \"abc; } }", "CS1010 Newline in constant"));
    CHECK(first_error("class A { int x = 0x; }", "CS1013 Invalid number"));
    CHECK(first_error("class A { void M() { if (x) } }", "CS1525 Invalid expression term '}'"));
    CHECK(first_error("namespace N { class A { } ", "CS1513 } expected"));
    CHECK(first_error(
        "class A { void M() { var r = \"\"\"\nx\n  \"\"\"; } }",
        "CS8999 Line does not start with the same whitespace as the closing line of the raw string literal."));
    CHECK(first_error("#if X\nclass A {\n#endif\n", "")); // X is not defined: the line is disabled text
    CHECK(first_error("#if X\nclass A {\n#else\nclass B {\n#endif\n", "CS1513 } expected"));

    {
        CsParsedTree tree = parse("class A { void M() { int x = 1 } }");
        CHECK(tree.diagnostics.count == 1 && ((CsTreeDiagnostic *)tree.diagnostics.data)[0].start == 31);
        CHECK(cs_kind(tree.root) == CS_SYNTAX_KIND_CompilationUnit);
        cs_parsed_tree_free(&tree);
        tree = parse("/// <summary>é</summary>\nclass B { }\n");
        CHECK(!tree.diagnostics.count);
        const CsPositionedNode *cls = tree.root->children.items[0];
        CHECK(cs_kind(cls) == CS_SYNTAX_KIND_ClassDeclaration);
        const CsPositionedNode *token = cs_find_token(&tree, cs_span(cls).start, false);
        CHECK(token->leading.count == 1 && token->leading.items[0].structure);
        int line = 0, col = 0;
        cs_source_line_col(&tree.source.index, cs_span(cls).start, &line, &col);
        CHECK(line == 1 && col == 0);
        Str id = cs_text_utf8(cs_source_slice(&tree, cs_span(cs_field(cls, CS_FIELD_Identifier))));
        CHECK(sv_eq_cstr(str_view(&id), "B"));
        str_free(&id);
        cs_parsed_tree_free(&tree);
    }
    {
        CsLspDiagnosticRows ds =
            diagnostics("class C {\n  void M() {\n    int a = 1;\n    int b;\n    return;\n    M();\n  }\n}\n");
        CHECK(has_code(ds, "CS0219", 2)); // assigned a constant, never read
        CHECK(has_code(ds, "CS0168", 3));
        CHECK(has_code(ds, "CS0162", 5));
        Str rendered = diagnostic(&ds.items[0]);
        CHECK(sv_starts_with(str_view(&rendered), SV_LIT("a.cs:")));
        str_free(&rendered);
        cs_lsp_free_diagnostics(&ds);
    }
    {
        // Roslyn's own rules: a non-constant write is a use; `out` is a use; a throw is never "unreachable".
        CsLspDiagnosticRows ds = diagnostics("using System;\nclass C {\n  int F() => 1;\n  void M(out int q) {\n    q "
                                             "= 0; int x = F(); int y = 0; M(out y);\n"
                                             "    while (true) ;\n    throw new Exception();\n  }\n}\n");
        CHECK(!has_code(ds, "CS0219", -1));
        CHECK(!has_code(ds, "CS0642", -1)); // a loop's empty body is fine unless a block follows
        CHECK(!has_code(ds, "CS0162", -1));
        cs_lsp_free_diagnostics(&ds);
    }
    {
        CsLspDiagnosticRows ds = diagnostics(
            "class C {\n  void M(int x) {\n    if (x > 0) ;\n    x = x;\n  L: ;\n  }\n  private int f;\n}\n");
        CHECK(has_code(ds, "CS0642", 2));
        CHECK(has_code(ds, "CS1717", 3));
        CHECK(has_code(ds, "CS0164", 4));
        CHECK(has_code(ds, "CS0169", 6));
        // ... but `new T { X = X }` names the new object's member.
        CsLspDiagnosticRows init = diagnostics("class T { int X; T Make() => new T { X = X }; }");
        CHECK(!has_code(init, "CS1717", -1));
        cs_lsp_free_diagnostics(&init);
        cs_lsp_free_diagnostics(&ds);
    }
    {
        // #pragma warning disable, and code a false #if hides, silence the lints.
        CsLspDiagnosticRows ds = diagnostics(
            "class C {\n  void M() {\n#pragma warning disable CS0168\n    int a;\n#pragma warning restore CS0168\n"
            "    int b;\n#if DEBUG\n    b = 1;\n#endif\n  }\n}\n");
        CHECK(!has_code(ds, "CS0168", 3));
        CHECK(!has_code(ds, "CS0168", 5));
        cs_lsp_free_diagnostics(&ds);
    }
    {
        CsLspDiagnosticRows ds = diagnostics("using System;\nusing System.Text;\nusing System;\nclass C { void M(int "
                                             "unused) { Console.WriteLine(); } }\n");
        CHECK(has_code(ds, "CS8019", 1)); // System.Text: nothing from it
        CHECK(has_code(ds, "CS0105", 2));
        CHECK(has_code(ds, "IDE0060", 3));
        for (size_t i = 0; i < ds.len; i++) {
            const CsLspDiagnosticRow d = ds.items[i];
            if (sv_eq_cstr(str_view(&d.code), "CS8019") || sv_eq_cstr(str_view(&d.code), "IDE0060"))
                CHECK(!cs_lsp_diagnostic_fails(d.severity));
        }
        cs_lsp_free_diagnostics(&ds);
    }
    {
        CsLspDiagnosticRows ds = diagnostics("class C { void M() { int x = 1 } }");
        CHECK(ds.len == 1 && sv_eq_cstr(str_view(&ds.items[0].code), "CS1002") &&
              sv_eq_cstr(str_view(&ds.items[0].message), "; expected"));
        Str rendered = diagnostic(&ds.items[0]);
        CHECK(sv_eq_cstr(str_view(&rendered), "a.cs:1:32: error: ; expected [CS1002]"));
        str_free(&rendered);
        CHECK(cs_lsp_diagnostic_fails(ds.items[0].severity));
        cs_lsp_free_diagnostics(&ds);
    }
    {
        const char *lines = "class C {\n  void M() {\n    int count = 3;\n    string name = \"x\";\n    co\n  }\n}\n";
        CsLspCompletion *items = complete(NULL, lines, 4, 6);
        CHECK(has_label(items, "count"));
        CHECK(has_label(items, "Console")); // a BCL type through the implicit `using System`
        CHECK(!has_label(items, "name"));   // filtered by the prefix
        cs_lsp_completion_free(items);
    }
    {
        const char *lines = "class C {\n  void M() {\n    string s = \"hello\";\n    s.\n  }\n}\n";
        CsLspCompletion *items = complete(NULL, lines, 3, 6);
        CHECK(has_label(items, "ToUpper"));
        CHECK(has_label(items, "Length"));
        CHECK(has_label(items, "Select"));  // LINQ: string is IEnumerable<char>
        CHECK(!has_label(items, "Format")); // static
        cs_lsp_completion_free(items);
    }
    {
        const char *lines =
            "using System.Collections.Generic;\nclass C {\n  void M() {\n    var xs = new List<int>();\n"
            "    xs.\n  }\n}\n";
        {
            CsLspCompletion *list = complete(NULL, lines, 4, 7);
            CHECK(has_label(list, "Add"));
            cs_lsp_completion_free(list);
        }
        {
            CsLspCompletion *list = complete(NULL, lines, 4, 7);
            CHECK(has_label(list, "Count"));
            cs_lsp_completion_free(list);
        }
        {
            CsLspCompletion *list = complete(NULL, "class C { void M() {\n string.\n} }", 1, 8);
            CHECK(has_label(list, "Format"));
            cs_lsp_completion_free(list);
        }
        {
            CsLspCompletion *list = complete(NULL, "class C { void M() {\n System.IO.\n} }", 1, 11);
            CHECK(has_label(list, "File"));
            cs_lsp_completion_free(list);
        }
        {
            CsLspCompletion *list = complete(NULL, "using System.\n", 0, 13);
            CHECK(has_label(list, "Collections"));
            cs_lsp_completion_free(list);
        }
    }
    {
        // The file's own types and members, through `this` and inheritance.
        const char *lines = "class Base { public int Size { get; set; } }\nclass P : Base {\n  public void Go() { }\n"
                            "  void M() {\n    var p = new P();\n    p.\n  }\n}\n";
        CsLspCompletion *items = complete(NULL, lines, 5, 6);
        CHECK(has_label(items, "Go"));
        CHECK(has_label(items, "Size"));
        CHECK(has_label(items, "ToString")); // System.Object's
        cs_lsp_completion_free(items);
    }
    {
        // Across files: the workspace index.
        void *project = cs_lsp_project_create();
        add_file(project, "/w/Greeter.cs",
                 "namespace App;\npublic class Greeter {\n  /// <summary>Says hi.</summary>\n"
                 "  public string Hello(string name) => \"hi \" + name;\n}\n");
        const char *lines =
            "namespace App;\nclass Program {\n  static void Main() {\n    var g = new Greeter();\n    g.\n  }\n}\n";
        CsLspCompletion *items = complete(project, lines, 4, 6);
        CHECK(has_label(items, "Hello"));
        CHECK(has_label(items, "ToString"));
        CHECK(!has_label(items, "MemberwiseClone")); // protected
        CHECK(!has_label(items, "AsSpan"));          // an array's extension, not a Greeter's
        Result d = query(project, lines, 3, 17, true);
        CHECK(d.found && sv_eq_cstr(str_view(&d.text), "/w/Greeter.cs") && d.range.start_line == 1);
        Result h = query(project, "namespace App;\nclass P { void M(Greeter g) { g.Hello(\"x\"); } }", 1, 34, false);
        CHECK(h.found && strstr(str_cstr(&h.text), "Says hi.") != NULL);
        cs_lsp_completion_free(items);
        str_free(&d.text);
        str_free(&h.text);
        cs_lsp_project_free(project);
    }
    {
        // The whole doc comment as Markdown (generated bindings document remarks, parameters and exceptions).
        void *project = cs_lsp_project_create();
        add_file(project, "/w/Lm.cs",
                 "namespace App;\npublic class Lm {\n"
                 "  /// <summary>\n  /// Fits a <c>linear</c> model.\n  /// </summary>\n"
                 "  /// <remarks>\n  /// <para>First paragraph\n  /// continues.</para>\n"
                 "  /// <para><b>Example</b></para>\n  /// <code>\n  /// var m = new Lm();\n  ///   m.Fit(1);\n"
                 "  /// </code>\n  /// </remarks>\n"
                 "  /// <param name=\"level\">Coverage, in (0, 1).</param>\n  /// <param name=\"quiet\"></param>\n"
                 "  /// <returns>The fitted value.</returns>\n"
                 "  /// <exception cref=\"System.ArgumentException\">When <paramref name=\"level\"/> is out of "
                 "range.</exception>\n"
                 "  public double Fit(double level, bool quiet) => level;\n}\n");
        Result h = query(project, "namespace App;\nclass P { void M(Lm m) { m.Fit(0.5, true); } }", 1, 28, false);
        CHECK(h.found);
        CHECK(strstr(str_cstr(&h.text), "Fits a `linear` model.\n\nFirst paragraph "
                                        "continues.\n\n**Example**\n\n```\nvar m = new Lm();\n  m.Fit(1);\n```") !=
              NULL);
        CHECK(strstr(str_cstr(&h.text),
                     "**Parameters**\n- `level`: Coverage, in (0, 1).\n\n**Returns:** The fitted value.") != NULL);
        CHECK(strstr(str_cstr(&h.text), "`quiet`") == NULL); // undocumented
        CHECK(strstr(str_cstr(&h.text),
                     "**Exceptions**\n- `System.ArgumentException`: When `level` is out of range.") != NULL);
        str_free(&h.text);
        cs_lsp_project_free(project);
    }
    {
        // The same file twice in the workspace (a generated binding and its installed copy): overloads once.
        void *project = cs_lsp_project_create();
        const char *lib = "namespace App;\npublic class Calc {\n  public int Add(int a) => a;\n  public int Add(int a, "
                          "int b) => a + b;\n}\n";
        add_file(project, "/w/src/Calc.cs", lib);
        add_file(project, "/w/build/prefix/Calc.cs", lib);
        Result h = query(project, "namespace App;\nclass P { void M(Calc c) { c.Add(1); } }", 1, 30, false);
        CHECK(h.found);
        size_t n = 0;
        for (const char *at = str_cstr(&h.text); (at = strstr(at, "int Add(")); at++)
            n++;
        CHECK(n == 2);
        CsLspSignatureRows sh = signatures(project, "namespace App;\nclass P { void M(Calc c) { c.Add(1, ", 1, 36);
        CHECK(sh.len && sh.len == 2);
        str_free(&h.text);
        cs_lsp_free_signatures(&sh);
        cs_lsp_project_free(project);
    }
    {
        const char *lines =
            "class C {\n  /// <summary>Adds two numbers.</summary>\n  int Add(int a, int b) => a + b;\n"
            "  void M() {\n    var n = Add(1, 2);\n    n.ToString();\n    System.Console.WriteLine(n);\n  }\n}\n";
        Result h = query(NULL, lines, 4, 13, false);
        CHECK(h.found && strstr(str_cstr(&h.text), "int Add(int a, int b)") != NULL);
        CHECK(strstr(str_cstr(&h.text), "Adds two numbers.") != NULL);
        Result hv = query(NULL, lines, 5, 4, false);
        CHECK(hv.found && strstr(str_cstr(&hv.text), "(local variable) int n") != NULL);
        Result hb = query(NULL, lines, 6, 20, false);
        CHECK(hb.found && strstr(str_cstr(&hb.text), "WriteLine") != NULL);
        CsLspSignatureRows sh =
            signatures(NULL, "class C {\n  int Add(int a, int b) => a + b;\n  void M() { Add(1, ", 2, 20);
        CHECK(sh.len && sh.active_parameter == 1 && sh.items[0].parameters.len == 2);
        CsLspSignatureRows bcl = signatures(NULL, "class C { void M() { \"x\".Substring(1, ", 0, 37);
        CHECK(bcl.len && bcl.len >= 2);
        str_free(&h.text);
        str_free(&hv.text);
        str_free(&hb.text);
        cs_lsp_free_signatures(&sh);
        cs_lsp_free_signatures(&bcl);
    }
    {
        const char *src = "class C {\n  int Twice(int v) => v * 2;\n  void M() {\n    int x = 1;\n    int y = "
                          "Twice(x);\n    x = x + y;\n  }\n}\n";
        Result d = query(NULL, src, 4, 14, true), dl = query(NULL, src, 5, 8, true);
        CHECK(d.found && d.range.start_line == 1 && d.range.start_col == 6);
        CHECK(dl.found && dl.range.start_line == 3);
        str_free(&d.text);
        str_free(&dl.text);
        CsParsedTree tree = parse(src);
        bool found = false;
        CHECK(occurrences(&tree, 3, 8, &found) == 4);
        CHECK(cs_lsp_valid_rename(SV_LIT("count")) && occurrences(&tree, 3, 8, &found) == 4);
        CHECK(!cs_lsp_valid_rename(SV_LIT("class")));
        CHECK(occurrences(&tree, 1, 7, &found) == 2);
        occurrences(&tree, 3, 8, &found);
        CHECK(found);
        cs_parsed_tree_free(&tree);
    }
    {
        CsParsedTree tree = parse("class C {\n  void M() {\n    int a = 1;\n    System.Func<int, int> f = a => a + 1;\n"
                                  "    { int b = a; }\n    { int b = 2; b++; }\n  }\n}\n");
        bool found;
        CHECK(occurrences(&tree, 2, 8, &found) == 2);
        CHECK(occurrences(&tree, 5, 10, &found) == 2);
        cs_parsed_tree_free(&tree);
    }
    {
        const char *src =
            "namespace Geo {\n  class Point {\n    public int X { get; }\n    public Point(int x) { X = x; }\n"
            "    public static Point Origin() => new Point(0);\n  }\n  enum Color {\n    Red,\n    Green\n  }\n"
            "  static class K { public const int Max = 10; }\n}\n";
        CsParsedTree tree = parse(src);
        CsLspSymbolRows syms = {0};
        cs_lsp_collect_symbols(&cs_lsp_symbol_ops, cs_source_text(&tree), tree.root, &syms);
        CHECK(syms.len >= 8);
        CHECK(sv_eq_cstr(str_view(&syms.items[0].name), "Geo") && syms.items[0].kind == 3);
        CHECK(sv_eq_cstr(str_view(&syms.items[1].name), "Point") && syms.items[1].parent == 0);
        bool origin = false, red = false, max = false, prop = false, ctor = false;
        for (size_t i = 0; i < syms.len; i++) {
            const CsLspSymbolRow *s = &syms.items[i];
            StrView name = str_view(&s->name);
            if (sv_eq_cstr(name, "Origin()") && s->kind == 6) origin = true;
            if (sv_eq_cstr(name, "Red") && s->kind == 22) red = true;
            if (sv_eq_cstr(name, "Max") && s->kind == 14) max = true;
            if (sv_eq_cstr(name, "X") && s->kind == 7) prop = true;
            if (sv_eq_cstr(name, "Point(int x)") && s->kind == 9) ctor = true;
        }
        CHECK(origin && red && max && prop && ctor);
        cs_lsp_free_symbols(&syms);
        cs_parsed_tree_free(&tree);
        CsLspFoldRecords rows = folds(src);
        CHECK(rows.len && rows.items[0].start_line == 0);
        cs_lsp_free_folds(&rows);
        rows = folds("using System;\nusing System.IO;\n#region R\nclass A { }\n#endregion\n");
        bool region = false, imports = false;
        for (size_t i = 0; i < rows.len; i++) {
            const CsLspFoldRecord *f = &rows.items[i];
            if (!strcmp(f->kind, "region") && f->start_line == 2 && f->end_line == 4) region = true;
            if (!strcmp(f->kind, "imports") && f->start_line == 0 && f->end_line == 1) imports = true;
        }
        CHECK(region && imports);
        cs_lsp_free_folds(&rows);
    }
    {
        CsLspFormatEdit edit = {0};
        CHECK(format("class A\n{\n    int x=1;\n  void M( ){ }\n}\n", &edit));
        CHECK(edit.start_line == 2 && edit.end_line == 4);
        CHECK(sv_eq_cstr(str_view(&edit.text), "    int x = 1;\n    void M() { }\n"));
        str_free(&edit.text);
        CHECK(!format("class A\n{\n}\n", &edit));
        str_free(&edit.text);
        CHECK(format("class A{}", &edit) && sv_eq_cstr(str_view(&edit.text), "class A { }\n"));
        str_free(&edit.text);
    }
    printf("mep-csharp-lsp-test: %d checks passed\n", checks);
    return 0;
}
