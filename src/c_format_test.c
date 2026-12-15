// Coverage for c_format.h: mep's own C formatter, a port of clang-format
// in its LLVM style. Every expected layout below is clang-format's own
// (`clang-format --style="{BasedOnStyle: LLVM, SortIncludes: Never}"`,
// with the matching UseTab/ColumnLimit/IndentCaseLabels keys for the
// option cases), and each one is fed back through Format() to prove it is
// a fixed point.
//
// `mep-c-format-test --format FILE...` prints each file formatted instead
// (the reason a file was left alone on stderr), which is how the formatter
// is compared with clang-format on a corpus.

#include "c_format.h"

#include "base/fs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void Check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) Check((condition), #condition, __LINE__)

static int checks;

static void SameWithOptions(const char *src, const char *want, const CFmtOptions *options) {
    checks++;
    CFmtResult first;
    CHECK(cfmt_format(sv_from_cstr(src), options, &first));
    if (!first.ok) {
        fprintf(stderr, "FORMAT FAILED (line %d): %s\nsource:\n%s\n", first.error_line, str_cstr(&first.error), src);
        abort();
    }
    if (!sv_eq_cstr(str_view(&first.text), want)) {
        fprintf(stderr, "MISMATCH\n--- input ---\n%s--- want ---\n%s--- got ---\n%s", src, want, str_cstr(&first.text));
        abort();
    }
    CFmtResult again;
    CHECK(cfmt_format(str_view(&first.text), options, &again));
    if (!again.ok || !sv_eq(str_view(&again.text), str_view(&first.text))) {
        fprintf(stderr, "NOT IDEMPOTENT\n--- first ---\n%s--- second ---\n%s",
                str_cstr(&first.text), str_cstr(&again.text));
        abort();
    }
    cfmt_result_free(&again);
    cfmt_result_free(&first);
}

static void Same(const char *src, const char *want) { SameWithOptions(src, want, NULL); }

static int FormatFiles(int argc, char **argv) {
    int status = 0;
    for (int k = 2; k < argc; k++) {
        Str source = {0};
        fs_read_file(argv[k], &source);
        CFmtResult result;
        CHECK(cfmt_format(str_view(&source), NULL, &result));
        if (!result.ok) {
            fprintf(stderr, "%s:%d: %s\n", argv[k], result.error_line, str_cstr(&result.error));
            status = 1;
        }
        fwrite(str_cstr(&result.text), 1, result.text.len, stdout);
        cfmt_result_free(&result);
        str_free(&source);
    }
    return status;
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--format") == 0) return FormatFiles(argc, argv);

    // --- layouts, checked against clang-format ---------------------------------------
    // Indentation and braces.
    Same("int main(void){\n"
         "int x=1;\n"
         "if(x){\n"
         "return x;}\n"
         "else return 0;\n"
         "}\n",
         "int main(void) {\n"
         "  int x = 1;\n"
         "  if (x) {\n"
         "    return x;\n"
         "  } else\n"
         "    return 0;\n"
         "}\n");
    // Pointers bind to the name.
    Same("int* p;\n"
         "char *const* q;\n"
         "void f(int*a,char * b);\n",
         "int *p;\n"
         "char *const *q;\n"
         "void f(int *a, char *b);\n");
    // A short function stays on one line.
    Same("int one(void)\n"
         "{\n"
         "  return 1;\n"
         "}\n",
         "int one(void) { return 1; }\n");
    // Case labels at the switch's indent.
    Same("void f(int x){switch(x){case 1: g(); break;\n"
         "case 2:{h();}\n"
         "default: break;}}\n",
         "void f(int x) {\n"
         "  switch (x) {\n"
         "  case 1:\n"
         "    g();\n"
         "    break;\n"
         "  case 2: {\n"
         "    h();\n"
         "  }\n"
         "  default:\n"
         "    break;\n"
         "  }\n"
         "}\n");
    // A long call aligns after the open paren.
    Same("void f(void){ result = some_function_name(first_argument_value, second_argument_value, third_argument_value); }\n",
         "void f(void) {\n"
         "  result = some_function_name(first_argument_value, second_argument_value,\n"
         "                              third_argument_value);\n"
         "}\n");
    // Trailing comments line up.
    Same("int a; // first\n"
         "int bbbbbbbb; // second\n"
         "int cc;  // third\n",
         "int a;        // first\n"
         "int bbbbbbbb; // second\n"
         "int cc;       // third\n");
    // A #define's backslashes line up at the limit.
    Same("#define SWAP(a, b) do { \\\n"
         "  int t = a; \\\n"
         "  a = b; \\\n"
         "  b = t; \\\n"
         "} while (0)\n",
         "#define SWAP(a, b)                                                             \\\n"
         "  do {                                                                         \\\n"
         "    int t = a;                                                                 \\\n"
         "    a = b;                                                                     \\\n"
         "    b = t;                                                                     \\\n"
         "  } while (0)\n");
    // A comment past the limit is reflowed.
    Same("// This is a very long comment that goes on and on past the eighty column limit for sure.\n"
         "int x;\n",
         "// This is a very long comment that goes on and on past the eighty column limit\n"
         "// for sure.\n"
         "int x;\n");
    // A long string is split.
    Same("const char *s = \"this string literal is far too long to fit within the eighty column limit\";\n",
         "const char *s =\n"
         "    \"this string literal is far too long to fit within the eighty column limit\";\n");
    // Every #if branch is laid out.
    Same("#if A\n"
         "int f(void){return 1;}\n"
         "#else\n"
         "int f(void){\n"
         "return 2;\n"
         "}\n"
         "#endif\n",
         "#if A\n"
         "int f(void) { return 1; }\n"
         "#else\n"
         "int f(void) { return 2; }\n"
         "#endif\n");
    // Struct and array initializers.
    Same("struct point p = {1,2};\n"
         "int a[] = {1, 2, 3,};\n"
         "static struct S s = {.name = \"x\", .value = 42, .next = NULL, .flags = FLAG_ONE | FLAG_TWO};\n",
         "struct point p = {1, 2};\n"
         "int a[] = {\n"
         "    1,\n"
         "    2,\n"
         "    3,\n"
         "};\n"
         "static struct S s = {\n"
         "    .name = \"x\", .value = 42, .next = NULL, .flags = FLAG_ONE | FLAG_TWO};\n");
    // Enums.
    Same("enum color {RED, GREEN,\n"
         "BLUE};\n"
         "enum { A = 1, B = 2 };\n",
         "enum color { RED, GREEN, BLUE };\n"
         "enum { A = 1, B = 2 };\n");
    // Includes keep their order.
    Same("#include <stdlib.h>\n"
         "#include <stdio.h>\n"
         "#include \"b.h\"\n"
         "#include \"a.h\"\n",
         "#include <stdlib.h>\n"
         "#include <stdio.h>\n"
         "#include \"b.h\"\n"
         "#include \"a.h\"\n");
    // Clang-format off regions are left alone.
    Same("// clang-format off\n"
         "int   x   =   1;\n"
         "// clang-format on\n"
         "int   y   =   2;\n",
         "// clang-format off\n"
         "int   x   =   1;\n"
         "// clang-format on\n"
         "int y = 2;\n");
    // << in a macro breaks before the operator.
    Same("#define MI_HINT_MAX ((uintptr_t)30 << 40) // wrap after 30TiB (area after 32TiB is used for huge OS pag\n",
         "#define MI_HINT_MAX                                                            \\\n"
         "  ((uintptr_t)30                                                               \\\n"
         "   << 40) // wrap after 30TiB (area after 32TiB is used for huge OS pag\n");
    // A reflowed comment may start a line with *.
    Same("/* int PyObject_GetOptionalAttr(PyObject *obj, PyObject *attr_name, PyObject **result); */\n"
         "int x;\n",
         "/* int PyObject_GetOptionalAttr(PyObject *obj, PyObject *attr_name, PyObject\n"
         " * **result); */\n"
         "int x;\n");
    // Blank lines collapse to one.
    Same("int a;\n"
         "\n"
         "\n"
         "\n"
         "int b;\n",
         "int a;\n"
         "\n"
         "int b;\n");
    // A for loop and a do-while.
    Same("void f(void){for(int i=0;i<n;i++){g(i);}\n"
         "do{h();}while(x);}\n",
         "void f(void) {\n"
         "  for (int i = 0; i < n; i++) {\n"
         "    g(i);\n"
         "  }\n"
         "  do {\n"
         "    h();\n"
         "  } while (x);\n"
         "}\n");
    // Function pointers and casts.
    Same("int (*fp)(int, char *);\n"
         "void f(void){ x = (int)y; p = (char *)malloc(n * sizeof(*p)); }\n",
         "int (*fp)(int, char *);\n"
         "void f(void) {\n"
         "  x = (int)y;\n"
         "  p = (char *)malloc(n * sizeof(*p));\n"
         "}\n");
    // K&R-style long declarations break.
    Same("static PyObject *builtin_function_with_a_long_name(PyObject *module, PyObject *const *args, Py_ssize_t nargs);\n",
         "static PyObject *builtin_function_with_a_long_name(PyObject *module,\n"
         "                                                   PyObject *const *args,\n"
         "                                                   Py_ssize_t nargs);\n");

    // Already formatted, and nothing at all.
    Same("int x;\n", "int x;\n");
    Same("", "");

    // --- options ----------------------------------------------------------------------
    const char *opt_src = "void f(int x){switch(x){case 1: if(x){g(x, aaaaaaaaaaaaaaaaaaaaaaaa, bbbbbbbbbbbbbbbbbbbbbbbbbbbbbb, cccccccccccccccccccc);}}}\n";
    {
        CFmtOptions tabs;  // UseTab: ForIndentation, IndentWidth 8, TabWidth 8
        cfmt_options_default(&tabs);
        tabs.use_tabs = true;
        tabs.indent_width = 8;
        tabs.tab_width = 8;
        SameWithOptions(opt_src,
             "void f(int x) {\n"
             "\tswitch (x) {\n"
             "\tcase 1:\n"
             "\t\tif (x) {\n"
             "\t\t\tg(x, aaaaaaaaaaaaaaaaaaaaaaaa,\n"
             "\t\t\t  bbbbbbbbbbbbbbbbbbbbbbbbbbbbbb, cccccccccccccccccccc);\n"
             "\t\t}\n"
             "\t}\n"
             "}\n",
             &tabs);
    }
    {
        CFmtOptions wide;  // ColumnLimit: 100
        cfmt_options_default(&wide);
        wide.column_limit = 100;
        SameWithOptions(opt_src,
             "void f(int x) {\n"
             "  switch (x) {\n"
             "  case 1:\n"
             "    if (x) {\n"
             "      g(x, aaaaaaaaaaaaaaaaaaaaaaaa, bbbbbbbbbbbbbbbbbbbbbbbbbbbbbb, cccccccccccccccccccc);\n"
             "    }\n"
             "  }\n"
             "}\n",
             &wide);
    }
    {
        CFmtOptions cases;  // IndentCaseLabels: true, IndentWidth: 4
        cfmt_options_default(&cases);
        cases.indent_case_labels = true;
        cases.indent_width = 4;
        SameWithOptions(opt_src,
             "void f(int x) {\n"
             "    switch (x) {\n"
             "        case 1:\n"
             "            if (x) {\n"
             "                g(x, aaaaaaaaaaaaaaaaaaaaaaaa, bbbbbbbbbbbbbbbbbbbbbbbbbbbbbb,\n"
             "                  cccccccccccccccccccc);\n"
             "            }\n"
             "    }\n"
             "}\n",
             &cases);
    }
    // CRLF input keeps CRLF line ends.
    Same("int main(void){\r\n"
             "return 0;\r\n"
             "}\r\n", "int main(void) { return 0; }\r\n");

    // --- refusing ---------------------------------------------------------------------
    {
        // Each #if combination is a pass over the whole file; past the
        // budget the file is refused up front and returned unchanged.
        const char *src = "#if A\nint  a;\n#if B\nint  b;\n#else\nint  c;\n#endif\n#endif\n";
        CFmtOptions tight;
        cfmt_options_default(&tight);
        tight.max_work = 10;
        CFmtResult r;
        CHECK(cfmt_format(sv_from_cstr(src), &tight, &r));
        CHECK(!r.ok);
        CHECK(sv_eq_cstr(str_view(&r.text), src));
        CHECK(sv_find(str_view(&r.error), SV_LIT("#if branch combinations"), 0) != SV_NPOS);
        cfmt_result_free(&r);
        checks++;
        CFmtResult fine;
        CHECK(cfmt_format(sv_from_cstr(src), NULL, &fine));
        CHECK(fine.ok);
        CHECK(sv_eq_cstr(str_view(&fine.text), "#if A\nint a;\n#if B\nint b;\n#else\nint c;\n#endif\n#endif\n"));
        cfmt_result_free(&fine);
        checks++;
    }

    {
        // The estimated run count exceeds the range of a 32-bit size_t.
        Str source = {0};
        for (unsigned i = 0; i < 33; ++i) str_append(&source, SV_LIT("#if A\n"));
        str_append(&source, SV_LIT("int  a;\n"));
        for (unsigned i = 0; i < 33; ++i) str_append(&source, SV_LIT("#else\nint  b;\n#endif\n"));
        CFmtResult result;
        CHECK(cfmt_format(str_view(&source), NULL, &result));
        CHECK(!result.ok);
        CHECK(sv_eq(str_view(&result.text), str_view(&source)));
        CHECK(sv_find(str_view(&result.error), SV_LIT("#if branch combinations"), 0) != SV_NPOS);
        cfmt_result_free(&result);
        str_free(&source);
        checks++;
    }

    printf("c_format_test: %d checks passed\n", checks);
    return 0;
}
