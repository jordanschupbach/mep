// Windowless Objective-C language server regression suite.
#define _POSIX_C_SOURCE 200809L

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/thread.h"
#include "m_dialect.h"
#include "objc_lsp_document.h"
#include "objc_lsp_cli.h"
#include "objc_lsp_format_edits.h"
#include "objc_lsp_tools.h"

#define FIXTURES MEP_SOURCE_DIR "/test/fixtures/objc"

static int checks;

static void check(bool ok, const char *expr, int line) {
    ++checks;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

static bool contains(StrView haystack, StrView needle) {
    return sv_find(haystack, needle, 0) != SV_NPOS;
}

static void clear_env(const char *name) {
#ifdef _WIN32
    _putenv_s(name, "");
#else
    unsetenv(name);
#endif
}

static void set_env(const char *name, const char *value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

typedef ARRAY(StrView) TestLines;

// The original suite retains the final empty line after a newline.
static TestLines split_lines(StrView text) {
    TestLines lines = ARRAY_INIT;
    StrView remaining = text;
    for (;;) {
        size_t end = sv_find_char(remaining, '\n', 0);
        if (end == SV_NPOS) {
            array_push(&lines, remaining);
            return lines;
        }
        array_push(&lines, sv_sub(remaining, 0, end));
        remaining = sv_tail(remaining, end + 1);
    }
}

static ObjcLspDocument *analyze(StrView text, StrView path) {
    TestLines lines = split_lines(text);
    ObjcLspDocument *document = objc_document_analyze(lines.items, lines.len, path);
    array_free(&lines);
    return document;
}

static ObjcSyntaxDiagnostics diagnostics(const ObjcLspDocument *document) {
    ObjcQuery query = objc_document_query(document);
    return objc_syntax_diagnostics(query.source->tree, query.source->lines, query.source->line_count);
}

static void print_diagnostic(StrView path, const ObjcSyntaxDiagnostic *item) {
    Str text = objc_diagnostic_text(path, item->line, item->col, OBJC_ERROR,
                                    str_view(&item->message), sv_from_cstr(item->code));
    fprintf(stderr, "%s\n", str_cstr(&text));
    str_free(&text);
}

static bool clean_source(StrView text) {
    ObjcLspDocument *document = analyze(text, SV_LIT(""));
    ObjcSyntaxDiagnostics results = diagnostics(document);
    bool clean = !results.len;
    objc_syntax_diagnostics_free(&results);
    objc_document_free(document);
    return clean;
}

static bool doc_contains(StrView name, StrView needle) {
    const ObjcQuery query = objc_document_query(NULL);
    Str text = objc_query_documentation(&query, name);
    bool found = contains(str_view(&text), needle);
    str_free(&text);
    return found;
}

static bool doc_empty(StrView name) {
    const ObjcQuery query = objc_document_query(NULL);
    Str text = objc_query_documentation(&query, name);
    bool empty = !text.len;
    str_free(&text);
    return empty;
}

static void test_dialect(void) {
    // .m: Octave unless the text says Objective-C.
    CHECK(strcmp(m_dialect(SV_LIT("function y = f(x)\n  y = x + 1;\nend\n")), "octave") == 0);
    CHECK(strcmp(m_dialect(SV_LIT("% a script\n# comment\nx = [1 2 3];\ndisp(x)\n")), "octave") == 0);
    CHECK(strcmp(m_dialect(SV_LIT("x = 1;\n- (x)\n")), "octave") == 0);
    CHECK(strcmp(m_dialect(SV_LIT("#import <Foundation/Foundation.h>\nint main(void) { return 0; }\n")), "objc") == 0);
    CHECK(strcmp(m_dialect(SV_LIT("// header\n#include \"DM.h\"\n")), "objc") == 0);
    CHECK(strcmp(m_dialect(SV_LIT("@implementation Foo\n@end\n")), "objc") == 0);
    CHECK(strcmp(m_dialect(SV_LIT("- (void)run {\n}\n")), "objc") == 0);
    CHECK(strcmp(m_dialect(SV_LIT("/*\n@interface in a comment\n*/\nx = 1;\n")), "octave") == 0);
    // .h: an Objective-C header only on clear evidence.
    CHECK(m_dialect_objc_header(SV_LIT("#import <Foundation/Foundation.h>\n@interface A : NSObject\n@end\n")));
    CHECK(m_dialect_objc_header(SV_LIT("#pragma once\n@class B;\n")));
    CHECK(m_dialect_objc_header(SV_LIT("#ifndef X_H\n#define X_H\nNS_ASSUME_NONNULL_BEGIN\nNS_ASSUME_NONNULL_END\n#endif\n")));
    CHECK(m_dialect_objc_header(SV_LIT("#import \"Other.h\"\n")));
    CHECK(!m_dialect_objc_header(SV_LIT("#ifndef X_H\n#define X_H\n#include <stdio.h>\nint f(int x);\n#endif\n")));
    CHECK(!m_dialect_objc_header(SV_LIT("#pragma once\n#include <vector>\nnamespace a { class B { public: int x; }; }\n")));
    CHECK(!m_dialect_objc_header(SV_LIT("#import \"msxml6.tlb\" rename_namespace(\"x\")\nstruct S { int a; };\n")));
    CHECK(!m_dialect_objc_header(SV_LIT("// @interface in a comment\n/* @class X; */\nint g;\n")));
    CHECK(!m_dialect_objc_header(SV_LIT("#define AT(x) @x\nint at;\n")));
    CHECK(m_dialect_is_objc_source(SV_LIT("mm"), SV_LIT("int main() {}\n")));
    CHECK(m_dialect_is_objc_source(SV_LIT("M"), SV_LIT("@interface A\n@end\n")));
    CHECK(!m_dialect_is_objc_source(SV_LIT("m"), SV_LIT("disp(1)\n")));
    CHECK(!m_dialect_is_objc_source(SV_LIT("c"), SV_LIT("@interface A\n@end\n")));
}

static void test_diagnostics(void) {
    const char *fixtures[] = {FIXTURES "/main.m", FIXTURES "/Shapes.h", FIXTURES "/Shapes.m"};
    for (size_t i = 0; i < sizeof fixtures / sizeof *fixtures; ++i) {
        Str input = STR_INIT;
        if (!fs_read_file(fixtures[i], &input)) {
            fprintf(stderr, "cannot read fixture: %s\n", fixtures[i]);
            abort();
        }
        StrView path = sv_from_cstr(fixtures[i]);
        ObjcLspDocument *document = analyze(str_view(&input), path);
        ObjcSyntaxDiagnostics results = diagnostics(document);
        for (size_t j = 0; j < results.len; ++j) print_diagnostic(path, &results.items[j]);
        CHECK(!results.len);
        objc_syntax_diagnostics_free(&results);
        objc_document_free(document);
        str_free(&input);
    }
    ObjcLspDocument *bad = analyze(SV_LIT("int main(void) {\n    int x = ;\n    [foo bar\n}\n"), SV_LIT(""));
    ObjcSyntaxDiagnostics results = diagnostics(bad);
    CHECK(results.len);
    const ObjcSyntaxDiagnostic *first = &results.items[0];
    CHECK(strcmp(first->code, "syntax-error") == 0 || strcmp(first->code, "missing") == 0);
    CHECK(first->line >= 1);
    Str message = objc_diagnostic_text(SV_LIT("x.m"), first->line, first->col, OBJC_ERROR,
                                       str_view(&first->message), sv_from_cstr(first->code));
    CHECK(contains(str_view(&message), SV_LIT("x.m:")));
    CHECK(objc_diagnostic_fails(OBJC_ERROR));
    str_free(&message);
    objc_syntax_diagnostics_free(&results);
    objc_document_free(bad);
    // Constructs the vendored grammar was patched for, and literals, blocks, generics.
    CHECK(clean_source(SV_LIT("NS_ASSUME_NONNULL_BEGIN\n"
                                               "typedef NS_ENUM(NSInteger, K) { KA, KB };\n"
                                               "typedef NS_OPTIONS(NSUInteger, O) { OA = 1 << 0 };\n"
                                               "@interface A : NSObject <NSCopying>\n"
                                               "@property (nonatomic, copy, nullable) void (^cb)(int);\n"
                                               "- (NSArray<NSString *> *)names;\n"
                                               "@end\n"
                                               "NS_ASSUME_NONNULL_END\n")));
    CHECK(clean_source(SV_LIT("void f(void) {\n"
                                               "    NSDictionary *d = @{@\"a\": @1, @\"b\": @[@2.5, @YES]};\n"
                                               "    void (^blk)(id) = ^(id x) { NSLog(@\"%@\", x); };\n"
                                               "    @try { blk(d); } @catch (NSException *e) { } @finally { }\n"
                                               "}\n")));
    clear_env("MEP_OBJC_LINT");
    TestLines lines = split_lines(SV_LIT("int main(void) { return x; }\n"));
    ObjcLintResult lint = objc_lint_source(lines.items, lines.len, SV_LIT(""));
    CHECK(!lint.diagnostics.len);
    CHECK(!lint.ran);
    objc_lint_result_free(&lint);
    array_free(&lines);
}

static void test_clang_lint(void) {
    set_env("MEP_OBJC_LINT", "1");
    TestLines lines = split_lines(SV_LIT("int main(void) {\n    return undefined_name;\n}\n"));
    int64_t start = time_monotonic_ns();
    ObjcLintResult lint = objc_lint_source(lines.items, lines.len, SV_LIT(FIXTURES "/x.m"));
    int64_t ms = (time_monotonic_ns() - start) / INT64_C(1000000);
    clear_env("MEP_OBJC_LINT");
    array_free(&lines);
    if (lint.ran) {
        printf("objc_lsp_test: clang -fsyntax-only ran in %" PRId64 " ms\n", ms);
        CHECK(lint.diagnostics.len);
        const ObjcClangDiagnostic *first = &lint.diagnostics.items[0];
        CHECK(first->line == 1);
        CHECK(first->col == 11);
        CHECK(first->severity == OBJC_ERROR);
        CHECK(contains(first->message, SV_LIT("undefined_name")));
    } else {
        puts("objc_lsp_test: no clang on PATH, clang -fsyntax-only checks skipped");
    }
    objc_lint_result_free(&lint);
}

static void test_workspace(void) {
    clear_env("MEP_OBJC_PATH");
    const StrView root = SV_LIT(FIXTURES);
    objc_document_set_workspace(&root, 1);
    CHECK(objc_document_index_size() > 10);
    // --doc forms.
    CHECK(doc_contains(SV_LIT("Shape"), SV_LIT("A shape with an area.")));
    CHECK(doc_contains(SV_LIT("Shape"), SV_LIT("`- scaleBy:around:y:`")));
    CHECK(doc_contains(SV_LIT("Shape.area"), SV_LIT("- (double)area")));
    CHECK(doc_contains(SV_LIT("Shape.name"), SV_LIT("The shape's name.")));
    CHECK(doc_contains(SV_LIT("+[Shape unitSquare]"), SV_LIT("A unit square.")));
    CHECK(doc_empty(SV_LIT("-[Shape unitSquare]")));
    const ObjcQuery query = objc_document_query(NULL);
    Str init = objc_query_documentation(&query, SV_LIT("Shape initWithName:sides:"));
    CHECK(contains(str_view(&init), SV_LIT("**Parameters**")));
    CHECK(contains(str_view(&init), SV_LIT("- `sides` — The number of sides; 0 for a circle.")));
    CHECK(contains(str_view(&init), SV_LIT("**Returns** The shape.")));
    str_free(&init);
    CHECK(doc_contains(SV_LIT("scaleBy:around:y:"), SV_LIT("along both axes")));
    CHECK(doc_contains(SV_LIT("ShapeKindSquare"), SV_LIT("in `ShapeKind`")));
    CHECK(doc_contains(SV_LIT("ShapeKindCircle"), SV_LIT("round")));  // a trailing `///<`
    CHECK(doc_contains(SV_LIT("ShapePerimeter"), SV_LIT("double ShapePerimeter(Shape *shape, double scale)")));
    CHECK(doc_contains(SV_LIT("NSLog"), SV_LIT("Logs a message")));
    CHECK(doc_contains(SV_LIT("NSString.UTF8String"), SV_LIT("UTF-8")));
    CHECK(doc_empty(SV_LIT("NoSuchThing")));
    // A saved file is read again.
    objc_document_index_file(SV_LIT(FIXTURES "/Shapes.h"));
    CHECK(doc_contains(SV_LIT("Shape"), SV_LIT("A shape with an area.")));
}

typedef struct OutlineCheck {
    size_t count;
    bool found_init;
} OutlineCheck;

static void check_outline_row(const ObjcOutlineLine *row, void *context) {
    OutlineCheck *outline = context;
    ++outline->count;
    if (!sv_eq(str_view(&row->qualified), SV_LIT("-[Shape initWithName:sides:]"))) return;
    outline->found_init = true;
    CHECK(strcmp(row->kind, "method") == 0);
    CHECK(sv_eq(str_view(&row->summary), SV_LIT("Creates a shape.")));
    CHECK(row->depth == 1);
}

static int fixture_line(const ObjcQuery *query, StrView needle) {
    for (size_t i = 0; i < query->source->line_count; ++i) {
        if (contains(query->source->lines[i], needle)) return (int)i;
    }
    fprintf(stderr, "fixture has no %.*s\n", (int)needle.len, needle.ptr);
    abort();
}

static ObjcLspDocument *analyze_fixture(const char *name) {
    Str text = STR_INIT;
    if (!fs_read_file(name, &text)) {
        fprintf(stderr, "cannot read fixture: %s\n", name);
        abort();
    }
    ObjcLspDocument *document = analyze(str_view(&text), sv_from_cstr(name));
    str_free(&text);
    return document;
}

static void test_outline(void) {
    enum { LSP_CLASS = 5, LSP_METHOD = 6, LSP_PROPERTY = 7, LSP_ENUM_MEMBER = 22 };
    ObjcLspDocument *header = analyze_fixture(FIXTURES "/Shapes.h");
    const ObjcQuery header_query = objc_document_query(header);
    ObjcSymbols symbols = objc_query_symbols(&header_query);
    int cls = -1;
    for (size_t i = 0; i < symbols.items.len; ++i) {
        if (sv_eq(str_view(&symbols.items.items[i].name), SV_LIT("Shape"))) cls = (int)i;
    }
    CHECK(cls >= 0);
    CHECK(symbols.items.items[cls].kind == LSP_CLASS);

    int methods = 0, properties = 0;
    bool square = false;
    for (size_t i = 0; i < symbols.items.len; ++i) {
        const ObjcSymbol *symbol = &symbols.items.items[i];
        if (symbol->parent == cls && symbol->kind == LSP_METHOD) ++methods;
        if (symbol->parent == cls && symbol->kind == LSP_PROPERTY) ++properties;
        if (sv_eq(str_view(&symbol->name), SV_LIT("+unitSquare"))) square = true;
        if (sv_eq(str_view(&symbol->name), SV_LIT("ShapeKindSquare"))) {
            CHECK(symbol->kind == LSP_ENUM_MEMBER && symbol->parent >= 0);
        }
    }
    CHECK(methods == 4);
    CHECK(properties == 2);
    CHECK(square);
    objc_symbols_free(&symbols);

    OutlineCheck outline = {0};
    objc_query_outline(&header_query, check_outline_row, &outline);
    CHECK(outline.count);
    CHECK(outline.found_init);

    ObjcFoldRanges folds = objc_query_folds(&header_query);
    const int interface_line = fixture_line(&header_query, SV_LIT("@interface Shape"));
    bool found_interface = false, comment = false;
    for (size_t i = 0; i < folds.len; ++i) {
        if (folds.items[i].start_line == interface_line) found_interface = true;
        if (strcmp(folds.items[i].kind, "comment") == 0) comment = true;
    }
    CHECK(found_interface);
    CHECK(comment);
    objc_folds_free(&folds);
    objc_document_free(header);

    ObjcLspDocument *implementation = analyze_fixture(FIXTURES "/Shapes.m");
    const ObjcQuery implementation_query = objc_document_query(implementation);
    folds = objc_query_folds(&implementation_query);
    const int method_line = fixture_line(&implementation_query, SV_LIT("- (instancetype)initWithName"));
    bool body = false;
    for (size_t i = 0; i < folds.len; ++i) {
        if (folds.items[i].start_line == method_line) body = true;
    }
    CHECK(body);
    objc_folds_free(&folds);
    objc_document_free(implementation);
}

static void test_format(void) {
    if (!objc_can_format()) {
        puts("objc_lsp_test: no clang-format on PATH, formatting checks skipped");
        return;
    }

    Str error = STR_INIT;
    const StrView path = SV_LIT("a.m");
    Str formatted = objc_format_source(SV_LIT("@implementation A\n-(void)f{[self  g:1   h:2];}\n@end\n"),
                                       path, &error);
    CHECK(!error.len);
    CHECK(contains(str_view(&formatted), SV_LIT("- (void)f {")));
    CHECK(contains(str_view(&formatted), SV_LIT("[self g:1 h:2];")));
    str_free(&formatted);

    const StrView before[] = {SV_LIT("int  x;"), SV_LIT("")};
    ObjcFormatEdits edits = objc_format_document(before, 2, path, &error);
    CHECK(!error.len);
    CHECK(edits.len == 1);
    CHECK(sv_eq(str_view(&edits.items[0].text), SV_LIT("int x;")));
    objc_format_edits_free(&edits);

    const StrView after[] = {SV_LIT("int x;"), SV_LIT("")};
    edits = objc_format_document(after, 2, path, &error);
    CHECK(!edits.len);
    objc_format_edits_free(&edits);
    str_free(&error);
}

static void test_large_file(void) {
    Str source = str_from_cstr("#import <Foundation/Foundation.h>\n");
    for (int i = 0; i < 1500; ++i) {
        str_appendf(&source, "/// Class %d.\n@interface C%d : NSObject\n/// Method.\n- (int)m%d"
                             ":(int)a b:(NSString *)b;\n/// Property.\n@property (nonatomic) double p%d;\n@end\n\n",
                    i, i, i, i);
    }
    TestLines lines = split_lines(str_view(&source));
    int64_t start = time_monotonic_ns();
    ObjcLspDocument *document = objc_document_analyze(lines.items, lines.len, SV_LIT(""));
    int64_t ms = (time_monotonic_ns() - start) / INT64_C(1000000);
    printf("objc_lsp_test: analysed a %zu-line file in %" PRId64 " ms\n", lines.len, ms);

    const ObjcQuery query = objc_document_query(document);
    ObjcSymbols symbols = objc_query_symbols(&query);
    CHECK(symbols.items.len == 4500);
    objc_symbols_free(&symbols);

    ObjcSyntaxDiagnostics results = diagnostics(document);
    CHECK(!results.len);
    CHECK(ms < 3000);
    objc_syntax_diagnostics_free(&results);
    objc_document_free(document);
    array_free(&lines);
    str_free(&source);
}

typedef struct TestPosition {
    int line, col;
} TestPosition;

static TestPosition find_position(const ObjcQuery *query, StrView needle, int delta) {
    for (size_t line = 0; line < query->source->line_count; ++line) {
        size_t column = sv_find(query->source->lines[line], needle, 0);
        if (column != SV_NPOS) return (TestPosition){(int)line, (int)column + delta};
    }
    fprintf(stderr, "fixture has no %.*s\n", (int)needle.len, needle.ptr);
    abort();
}

static ObjcLspDocument *analyze_with_insertion(const char *path, StrView before, StrView insertion) {
    Str text = STR_INIT;
    if (!fs_read_file(path, &text)) {
        fprintf(stderr, "cannot read fixture: %s\n", path);
        abort();
    }
    size_t offset = sv_find(str_view(&text), before, 0);
    if (offset == SV_NPOS) {
        fprintf(stderr, "missing insertion point in %s: %.*s\n", path, (int)before.len, before.ptr);
        abort();
    }
    str_insert(&text, offset, insertion);
    ObjcLspDocument *document = analyze(str_view(&text), sv_from_cstr(path));
    str_free(&text);
    return document;
}

#define MAIN_FIXTURE FIXTURES "/main.m"
#define IMPL_FIXTURE FIXTURES "/Shapes.m"
#define HEADER_FIXTURE FIXTURES "/Shapes.h"
#define PRINT_ANCHOR SV_LIT("        printf(\"%f %ld")

typedef struct TestCompletion {
    Str label, insert, detail, documentation;
    int replace_start, replace_end;
} TestCompletion;
typedef ARRAY(TestCompletion) TestCompletions;

static void collect_completion(ObjcCompletionItem item, void *context) {
    TestCompletions *items = context;
    TestCompletion entry = {
        str_from(item.label), str_from(item.insert), str_from(item.detail), str_from(item.doc),
        item.replace_start, item.replace_end,
    };
    array_push(items, entry);
}

static void free_completions(TestCompletions *items) {
    for (size_t i = 0; i < items->len; ++i) {
        TestCompletion *item = &items->items[i];
        str_free(&item->label);
        str_free(&item->insert);
        str_free(&item->detail);
        str_free(&item->documentation);
    }
    array_free(items);
}

static bool has_label(const TestCompletions *items, StrView label) {
    for (size_t i = 0; i < items->len; ++i) {
        if (sv_eq(str_view(&items->items[i].label), label)) return true;
    }
    return false;
}

static void complete_at(TestCompletions *items, const ObjcQuery *query, TestPosition pos) {
    free_completions(items);
    objc_query_complete(query, pos.line, pos.col, collect_completion, items);
}

// Completion at the end of a statement inserted into main.m's @autoreleasepool.
static void complete_after(TestCompletions *items, StrView statement) {
    Str insertion = str_from_cstr("        ");
    str_append(&insertion, statement);
    const int column = (int)insertion.len;
    str_push(&insertion, '\n');
    ObjcLspDocument *document = analyze_with_insertion(MAIN_FIXTURE, PRINT_ANCHOR, str_view(&insertion));
    const ObjcQuery query = objc_document_query(document);
    const TestPosition pos = find_position(&query, sv_sub(str_view(&insertion), 0, (size_t)column), column);
    complete_at(items, &query, pos);
    objc_document_free(document);
    str_free(&insertion);
}

static bool completion_after_has(StrView statement, StrView label) {
    TestCompletions items = ARRAY_INIT;
    complete_after(&items, statement);
    bool found = has_label(&items, label);
    free_completions(&items);
    return found;
}

static void test_completion(void) {
    TestCompletions items = ARRAY_INIT;
    // `[Class ` -> class methods; `[instance ` -> instance methods.
    complete_after(&items, SV_LIT("[Shape "));
    CHECK(has_label(&items, SV_LIT("unitSquare")));
    CHECK(has_label(&items, SV_LIT("alloc")));
    CHECK(!has_label(&items, SV_LIT("area")));
    complete_after(&items, SV_LIT("[sq "));
    CHECK(has_label(&items, SV_LIT("area")));
    CHECK(has_label(&items, SV_LIT("scaleBy:around:y:")));
    CHECK(has_label(&items, SV_LIT("initWithName:sides:")));
    CHECK(has_label(&items, SV_LIT("isKindOfClass:")));  // NSObject's, through the superclass
    CHECK(!has_label(&items, SV_LIT("unitSquare")));
    for (size_t i = 0; i < items.len; ++i) {
        const TestCompletion *item = &items.items[i];
        if (sv_eq(str_view(&item->label), SV_LIT("scaleBy:around:y:"))) {
            CHECK(sv_eq(str_view(&item->insert), SV_LIT("scaleBy:")));
            CHECK(contains(str_view(&item->documentation), SV_LIT("along both axes")));
            CHECK(contains(str_view(&item->detail), SV_LIT("- (void)scaleBy:(double)factor")));
        }
    }
    complete_after(&items, SV_LIT("[sq sc"));
    CHECK(has_label(&items, SV_LIT("scaleBy:around:y:")));
    CHECK(!has_label(&items, SV_LIT("area")));
    CHECK(items.items[0].replace_end - items.items[0].replace_start == 2);
    // After a keyword argument: the selector's next part.
    complete_after(&items, SV_LIT("[sq scaleBy:2.0 "));
    if (!has_label(&items, SV_LIT("around:"))) {
        fputs("completions:", stderr);
        for (size_t i = 0; i < items.len; ++i) fprintf(stderr, " %s", str_cstr(&items.items[i].label));
        fputc('\n', stderr);
    }
    CHECK(has_label(&items, SV_LIT("around:")));
    CHECK(items.len == 1);
    complete_after(&items, SV_LIT("[sq scaleBy:2.0 around:1 "));
    CHECK(has_label(&items, SV_LIT("y:")));
    // Nested messages: alloc keeps the class, init returns instancetype.
    CHECK(completion_after_has(SV_LIT("[[Shape alloc] "), SV_LIT("initWithName:sides:")));
    CHECK(completion_after_has(SV_LIT("[[[Shape alloc] initWithName:@\"a\" sides:1] "), SV_LIT("area")));
    CHECK(completion_after_has(SV_LIT("[[Shape unitSquare] "), SV_LIT("area")));
    // `id` typed by its initializer.
    CHECK(completion_after_has(SV_LIT("[any "), SV_LIT("area")));
    // Dot syntax: properties (and getters).
    complete_after(&items, SV_LIT("sq."));
    CHECK(has_label(&items, SV_LIT("name")));
    CHECK(has_label(&items, SV_LIT("sides")));
    CHECK(has_label(&items, SV_LIT("area")));
    CHECK(has_label(&items, SV_LIT("description")));
    CHECK(!has_label(&items, SV_LIT("scaleBy:around:y:")));
    CHECK(completion_after_has(SV_LIT("sq.name."), SV_LIT("UTF8String")));
    CHECK(completion_after_has(SV_LIT("sq.name.len"), SV_LIT("length")));
    // Generics: the element type of NSArray<Shape *>.
    CHECK(completion_after_has(SV_LIT("all.firstObject."), SV_LIT("sides")));
    CHECK(completion_after_has(SV_LIT("all[0]."), SV_LIT("sides")));
    CHECK(completion_after_has(SV_LIT("[all[0] "), SV_LIT("area")));
    CHECK(completion_after_has(SV_LIT("[[all objectAtIndex:0] "), SV_LIT("area")));
    // Literals and Foundation.
    CHECK(completion_after_has(SV_LIT("[@\"x\" "), SV_LIT("stringByAppendingString:")));
    CHECK(completion_after_has(SV_LIT("[NSString "), SV_LIT("stringWithFormat:")));
    CHECK(completion_after_has(SV_LIT("[@[] "), SV_LIT("componentsJoinedByString:")));
    CHECK(completion_after_has(SV_LIT("@(1)."), SV_LIT("doubleValue")));
    // Casts.
    CHECK(completion_after_has(SV_LIT("[(Shape *)any "), SV_LIT("area")));
    CHECK(completion_after_has(SV_LIT("((Shape *)any)."), SV_LIT("sides")));
    // Plain identifiers: locals, declarations, keywords, Foundation.
    complete_after(&items, SV_LIT("s"));
    CHECK(has_label(&items, SV_LIT("sq")));
    CHECK(!has_label(&items, SV_LIT("s")));  // the loop variable is out of scope here
    CHECK(has_label(&items, SV_LIT("sizeof")));
    CHECK(completion_after_has(SV_LIT("Sha"), SV_LIT("ShapePerimeter")));
    CHECK(completion_after_has(SV_LIT("Sha"), SV_LIT("ShapeKindCircle")));
    CHECK(completion_after_has(SV_LIT("NSL"), SV_LIT("NSLog")));
    CHECK(completion_after_has(SV_LIT("NSMutableA"), SV_LIT("NSMutableArray")));
    CHECK(completion_after_has(SV_LIT("@auto"), SV_LIT("autoreleasepool")));
    // The receiver itself is being typed: identifiers.
    CHECK(completion_after_has(SV_LIT("[s"), SV_LIT("sq")));
    // Inside the implementation: self (instance and class side), ivars.
    ObjcLspDocument *document = analyze_with_insertion(IMPL_FIXTURE, SV_LIT("    return _scale * _scale;"),
                                                       SV_LIT("    [self \n"));
    ObjcQuery query = objc_document_query(document);
    TestPosition pos = find_position(&query, SV_LIT("    [self "), 10);
    complete_at(&items, &query, pos);
    CHECK(has_label(&items, SV_LIT("area")));
    CHECK(!has_label(&items, SV_LIT("unitSquare")));
    pos.col = 5;
    complete_at(&items, &query, pos);
    CHECK(has_label(&items, SV_LIT("self")));
    objc_document_free(document);

    document = analyze_with_insertion(IMPL_FIXTURE, SV_LIT("    return [[self alloc]"), SV_LIT("    [self \n"));
    query = objc_document_query(document);
    complete_at(&items, &query, find_position(&query, SV_LIT("    [self "), 10));
    CHECK(has_label(&items, SV_LIT("unitSquare")));
    CHECK(!has_label(&items, SV_LIT("area")));
    objc_document_free(document);

    document = analyze_with_insertion(IMPL_FIXTURE, SV_LIT("    return _scale * _scale;"), SV_LIT("    _sc\n"));
    query = objc_document_query(document);
    complete_at(&items, &query, find_position(&query, SV_LIT("    _sc"), 7));
    CHECK(has_label(&items, SV_LIT("_scale")));
    objc_document_free(document);
    free_completions(&items);
}

static Str hover_at(const ObjcQuery *query, StrView needle, int delta) {
    TestPosition pos = find_position(query, needle, delta);
    ObjcNavRange range = {0};
    return objc_query_hover(query, pos.line, pos.col, &range);
}

static bool hover_contains(const ObjcQuery *query, StrView needle, int delta, StrView expected) {
    Str text = hover_at(query, needle, delta);
    bool found = contains(str_view(&text), expected);
    str_free(&text);
    return found;
}

static ObjcSignature signature_at(const ObjcQuery *query, StrView needle, int delta) {
    TestPosition pos = find_position(query, needle, delta);
    return objc_query_signature(query, pos.line, pos.col);
}

static void test_hover_and_signature(void) {
    ObjcLspDocument *document = analyze_fixture(MAIN_FIXTURE);
    const ObjcQuery query = objc_document_query(document);
    Str hover = hover_at(&query, SV_LIT("[s area]"), 4);
    CHECK(hover.len);
    CHECK(contains(str_view(&hover), SV_LIT("- (double)area")));
    CHECK(contains(str_view(&hover), SV_LIT("The area.")));
    CHECK(contains(str_view(&hover), SV_LIT("Shapes.h:")));
    str_free(&hover);

    CHECK(hover_contains(&query, SV_LIT("Shape unitSquare"), 8, SV_LIT("+ (instancetype)unitSquare")));
    hover = hover_at(&query, SV_LIT("Shape *sq"), 1);
    CHECK(contains(str_view(&hover), SV_LIT("@interface Shape : NSObject")));
    CHECK(contains(str_view(&hover), SV_LIT("A shape with an area.")));
    CHECK(contains(str_view(&hover), SV_LIT("```\nShape *s =")));  // the @code block
    str_free(&hover);
    CHECK(hover_contains(&query, SV_LIT("around:0"), 2, SV_LIT("scaleBy:(double)factor around:(double)x y:(double)y")));
    CHECK(hover_contains(&query, SV_LIT("s.name"), 3, SV_LIT("The shape's name.")));
    CHECK(hover_contains(&query, SV_LIT("UTF8String"), 1, SV_LIT("NUL-terminated UTF-8")));
    CHECK(hover_contains(&query, SV_LIT("ShapePerimeter("), 2, SV_LIT("The perimeter of a shape.")));
    hover = hover_at(&query, SV_LIT("sq scaleBy"), 1);
    CHECK(contains(str_view(&hover), SV_LIT("Shape *sq")));
    CHECK(contains(str_view(&hover), SV_LIT("local variable")));
    str_free(&hover);
    CHECK(hover_contains(&query, SV_LIT("printf("), 2, SV_LIT("Writes formatted output to stdout.")));
    CHECK(hover_contains(&query, SV_LIT("[any sides]"), 6, SV_LIT("The number of sides.")));

    // Signature help for the keyword selector and its current part.
    ObjcLspDocument *inserted = analyze_with_insertion(MAIN_FIXTURE, PRINT_ANCHOR,
                                                      SV_LIT("        [sq scaleBy:2 around:\n"));
    ObjcQuery inserted_query = objc_document_query(inserted);
    const StrView selector = SV_LIT("        [sq scaleBy:2 around:");
    ObjcSignature signature = signature_at(&inserted_query, selector, 30);
    CHECK(signature.found);
    CHECK(sv_eq(str_view(&signature.label), SV_LIT("- (void)scaleBy:(double)factor around:(double)x y:(double)y")));
    CHECK(signature.params.len == 3);
    CHECK(sv_eq(str_view(&signature.params.items[1]), SV_LIT("around:(double)x")));
    CHECK(signature.active_param == 1);
    CHECK(contains(str_view(&signature.documentation), SV_LIT("along both axes")));
    objc_signature_free(&signature);
    signature = signature_at(&inserted_query, selector, 22);
    CHECK(signature.found);
    CHECK(signature.active_param == 0);
    objc_signature_free(&signature);
    objc_document_free(inserted);

    inserted = analyze_with_insertion(MAIN_FIXTURE, PRINT_ANCHOR,
                                      SV_LIT("        [[Shape alloc] initWithName:@\"x\" sides:\n"));
    inserted_query = objc_document_query(inserted);
    signature = signature_at(&inserted_query, SV_LIT("@\"x\" sides:"), 11);
    CHECK(signature.found);
    CHECK(signature.active_param == 1);
    CHECK(contains(str_view(&signature.documentation), SV_LIT("The number of sides")));
    objc_signature_free(&signature);
    objc_document_free(inserted);

    signature = signature_at(&query, SV_LIT("ShapePerimeter(sq, "), 19);
    CHECK(signature.found);
    CHECK(sv_eq(str_view(&signature.label), SV_LIT("double ShapePerimeter(Shape *shape, double scale)")));
    CHECK(signature.active_param == 1);
    objc_signature_free(&signature);

    signature = signature_at(&query, SV_LIT("printf(\"%f %ld"), 7);
    CHECK(signature.found);
    CHECK(contains(str_view(&signature.label), SV_LIT("printf(const char *format, ...)")));
    objc_signature_free(&signature);
    objc_document_free(document);
}

static int token_at(const ObjcQuery *query, StrView needle, int delta) {
    TestPosition pos = find_position(query, needle, delta);
    return objc_query_token_at(query, pos.line, pos.col);
}

static ObjcNavLocations definitions_at(const ObjcQuery *query, StrView needle, int delta) {
    return objc_nav_definitions(objc_query_expression(query), objc_query_navigation(query),
                                token_at(query, needle, delta));
}

static ObjcNavReferences references_at(const ObjcQuery *query, StrView needle, int delta) {
    return objc_nav_references(objc_query_expression(query), objc_query_navigation(query),
                               token_at(query, needle, delta));
}

static bool has_location(const ObjcNavLocations *locations, StrView filename) {
    for (size_t i = 0; i < locations->len; ++i) {
        if (sv_eq(path_basename(str_view(&locations->items[i].path)), filename)) return true;
    }
    return false;
}

static void test_navigation(void) {
    ObjcLspDocument *document = analyze_fixture(MAIN_FIXTURE);
    const ObjcQuery query = objc_document_query(document);
    ObjcNavLocations defs = definitions_at(&query, SV_LIT("Shape unitSquare"), 8);
    CHECK(has_location(&defs, SV_LIT("Shapes.h")));
    CHECK(has_location(&defs, SV_LIT("Shapes.m")));
    objc_nav_locations_free(&defs);
    defs = definitions_at(&query, SV_LIT("[s area]"), 4);
    CHECK(has_location(&defs, SV_LIT("Shapes.m")));
    objc_nav_locations_free(&defs);

    // A class resolves to its interface first.
    defs = definitions_at(&query, SV_LIT("Shape *sq"), 1);
    CHECK(defs.len);
    CHECK(sv_eq(path_basename(str_view(&defs.items[0].path)), SV_LIT("Shapes.h")));
    ObjcLspDocument *header = analyze_fixture(HEADER_FIXTURE);
    const ObjcQuery header_query = objc_document_query(header);
    CHECK(defs.items[0].range.line == fixture_line(&header_query, SV_LIT("@interface Shape")));
    objc_document_free(header);
    objc_nav_locations_free(&defs);

    defs = definitions_at(&query, SV_LIT("sq scaleBy"), 0);
    CHECK(defs.len == 1);
    CHECK(!defs.items[0].path.len);
    CHECK(defs.items[0].range.line == fixture_line(&query, SV_LIT("Shape *sq")));
    objc_nav_locations_free(&defs);
    defs = definitions_at(&query, SV_LIT("printf("), 1);
    CHECK(!defs.len);  // Built-in names have no file.
    objc_nav_locations_free(&defs);

    ObjcLspDocument *implementation = analyze_fixture(IMPL_FIXTURE);
    const ObjcQuery impl_query = objc_document_query(implementation);
    defs = definitions_at(&impl_query, SV_LIT("(double)area"), 9);
    CHECK(has_location(&defs, SV_LIT("Shapes.h")));
    objc_nav_locations_free(&defs);

    // References and rename of a local within its scope.
    ObjcNavReferences refs = references_at(&query, SV_LIT("Shape *sq"), 7);
    CHECK(refs.len == 4);
    CHECK(refs.items[0].declaration);
    Str error = STR_INIT;
    ObjcExpr expression = objc_query_expression(&query);
    ObjcNavLookup lookup = objc_query_navigation(&query);
    int local = token_at(&query, SV_LIT("Shape *sq"), 7);
    ObjcNavReferences edits = objc_nav_rename(expression, lookup, local, SV_LIT("square"), &error);
    CHECK(!error.len);
    CHECK(edits.len == 4);
    CHECK(edits.items[0].range.line == refs.items[0].range.line &&
          edits.items[0].range.col == refs.items[0].range.col);
    objc_nav_references_free(&edits);
    objc_nav_references_free(&refs);
    edits = objc_nav_rename(expression, lookup, local, SV_LIT("1bad"), &error);
    CHECK(error.len);
    objc_nav_references_free(&edits);
    str_free(&error);

    refs = references_at(&query, SV_LIT("(Shape *s in"), 8);
    CHECK(refs.len == 3);
    objc_nav_references_free(&refs);
    refs = references_at(&query, SV_LIT("[s area]"), 4);
    CHECK(refs.len == 1);
    objc_nav_references_free(&refs);

    ObjcNavRename target = objc_nav_prepare_rename(expression, lookup, token_at(&query, SV_LIT("[s area]"), 4));
    CHECK(target.found);
    CHECK(sv_eq(target.placeholder, SV_LIT("area")));
    CHECK(!objc_nav_prepare_rename(expression, lookup, token_at(&query, SV_LIT("printf("), 1)).found);
    CHECK(!objc_nav_prepare_rename(expression, lookup, token_at(&query, SV_LIT("return 0"), 1)).found);

    refs = references_at(&impl_query, SV_LIT("initWithName:(NSString"), 2);
    CHECK(refs.len == 2);  // The definition and the message.
    objc_nav_references_free(&refs);
    refs = references_at(&impl_query, SV_LIT("double _scale"), 8);
    CHECK(refs.len == 5);
    objc_nav_references_free(&refs);
    objc_document_free(implementation);
    objc_document_free(document);
}

#ifdef __EMSCRIPTEN__
static uint64_t test_cache_key(StrView source) {
    (void)source;
    return 0;
}
#endif

static void test_run_command(void) {
#ifdef __EMSCRIPTEN__
    Str command = objc_run_source(SV_LIT(MAIN_FIXTURE), test_cache_key);
#else
    Str command = objc_run_source(SV_LIT(MAIN_FIXTURE), objc_run_cache_key);
#endif
    StrView text = str_view(&command);
    CHECK(contains(text, SV_LIT("clang")));
    CHECK(contains(text, SV_LIT("'" MAIN_FIXTURE "'")));
    CHECK(contains(text, SV_LIT("/mep/objc/")));
    CHECK(contains(text, SV_LIT("-I'" FIXTURES "'")));
    str_free(&command);
}

static void test_datamunge_binding(const char *path) {
    Str text = STR_INIT;
    if (!fs_read_file(path, &text)) {
        fprintf(stderr, "cannot read binding: %s\n", path);
        abort();
    }
    TestLines lines = split_lines(str_view(&text));
    int64_t start = time_monotonic_ns();
    ObjcLspDocument *document = objc_document_analyze(lines.items, lines.len, sv_from_cstr(path));
    int64_t ms = (time_monotonic_ns() - start) / INT64_C(1000000);
    StrView filename = path_basename(sv_from_cstr(path));
    printf("objc_lsp_test: analysed datamunge's %.*s (%zu lines) in %" PRId64 " ms\n",
           (int)filename.len, filename.ptr, lines.len, ms);
    ObjcSyntaxDiagnostics results = diagnostics(document);
    CHECK(!results.len);
    objc_syntax_diagnostics_free(&results);
    objc_document_free(document);
    array_free(&lines);
    str_free(&text);
}

static void test_datamunge_examples(StrView directory) {
    StrList filenames = STRLIST_INIT;
    Str folder = str_from(directory);
    if (!fs_list_dir(str_cstr(&folder), &filenames)) {
        fprintf(stderr, "cannot list examples: %s\n", str_cstr(&folder));
        abort();
    }
    size_t files = 0;
    for (size_t i = 0; i < filenames.len; ++i) {
        StrView name = str_view(&filenames.items[i]);
        if (!sv_eq(path_extension(name), SV_LIT("m"))) continue;
        Str path = path_join(directory, name);
        ObjcLspDocument *document = analyze_fixture(str_cstr(&path));
        ObjcSyntaxDiagnostics results = diagnostics(document);
        for (size_t j = 0; j < results.len; ++j) print_diagnostic(str_view(&path), &results.items[j]);
        CHECK(!results.len);
        ++files;
        objc_syntax_diagnostics_free(&results);
        objc_document_free(document);
        str_free(&path);
    }
    CHECK(files >= 20);
    strlist_free(&filenames);
    str_free(&folder);

    Str path = path_join(directory, SV_LIT("dataframe_ex.m"));
    ObjcLspDocument *document = analyze_fixture(str_cstr(&path));
    const ObjcQuery query = objc_document_query(document);
    Str hover = hover_at(&query, SV_LIT("[sales addStringColumn:"), 8);
    printf("--- hover on addStringColumn in dataframe_ex.m ---\n%s\n", str_cstr(&hover));
    CHECK(contains(str_view(&hover), SV_LIT("- (void)addStringColumn:(NSString *)columnName values:(NSArray<NSString *> *)values")));
    CHECK(contains(str_view(&hover), SV_LIT("datamunge::DataFrame::add_string_column")));
    str_free(&hover);
    CHECK(hover_contains(&query, SV_LIT("DMDataFrame *sales"), 1, SV_LIT("@interface DMDataFrame : DMObject")));

    TestCompletions items = ARRAY_INIT;
    complete_at(&items, &query, find_position(&query, SV_LIT("[sales "), 7));
    CHECK(has_label(&items, SV_LIT("addNumericColumn:values:")));
    CHECK(has_label(&items, SV_LIT("addNumericColumn:values:validMask:")));
    CHECK(has_label(&items, SV_LIT("nrows")));
    printf("objc_lsp_test: %zu completions after `[sales `\n", items.len);
    free_completions(&items);
    objc_document_free(document);
    str_free(&path);
}

static void test_real_datamunge(void) {
    const char *configured = getenv("MEP_OBJC_DATAMUNGE");
    const char *home = getenv("HOME");
    Str root = configured ? str_from_cstr(configured) : str_printf("%s/projects/datamunge", home ? home : "");
    Str directory = path_join(str_view(&root), SV_LIT("src/datamungeobjc/objc"));
    Str binding = path_join(str_view(&directory), SV_LIT("DM.h"));
    if (fs_exists(str_cstr(&binding))) {
        set_env("MEP_OBJC_PATH", str_cstr(&directory));
        int64_t start = time_monotonic_ns();
        objc_document_set_workspace(NULL, 0);
        int64_t ms = (time_monotonic_ns() - start) / INT64_C(1000000);
        size_t declarations = objc_document_index_size();
        printf("objc_lsp_test: indexed datamunge's binding (DM.h + DM.m, %zu declarations) in %" PRId64 " ms\n",
               declarations, ms);
        CHECK(declarations > 6000);
        CHECK(ms < 3000);
        const ObjcQuery query = objc_document_query(NULL);
        Str selector = objc_query_documentation(&query, SV_LIT("DMDataFrame initWithValues:names:"));
        printf("--- datamunge --doc \"DMDataFrame initWithValues:names:\" ---\n%s\n", str_cstr(&selector));
        CHECK(contains(str_view(&selector), SV_LIT("- (instancetype)initWithValues:(NSArray<NSNumber *> *)values names:(NSArray<NSString *> *)names")));
        CHECK(contains(str_view(&selector), SV_LIT("Copy a numeric vector into a one-column DataFrame.")));
        CHECK(contains(str_view(&selector), SV_LIT("- `names` — Exactly one nonempty column name.")));
        str_free(&selector);
        CHECK(doc_contains(SV_LIT("DMDataFrame"), SV_LIT("`- addNumericColumn:values:`")));
        CHECK(doc_contains(SV_LIT("DMDataFrame.nrows"), SV_LIT("datamunge::DataFrame::nrows")));

        test_datamunge_binding(str_cstr(&binding));
        Str implementation = path_join(str_view(&directory), SV_LIT("DM.m"));
        test_datamunge_binding(str_cstr(&implementation));
        str_free(&implementation);
        Str examples = path_join(str_view(&root), SV_LIT("examples/objc"));
        test_datamunge_examples(str_view(&examples));
        str_free(&examples);
        clear_env("MEP_OBJC_PATH");
    } else {
        printf("objc_lsp_test: no datamunge binding at %s, skipped\n", str_cstr(&binding));
    }
    str_free(&binding);
    str_free(&directory);
    str_free(&root);
}

int main(void) {
    test_dialect();
    test_diagnostics();
    test_clang_lint();
    test_workspace();
    test_completion();
    test_hover_and_signature();
    test_navigation();
    test_outline();
    test_format();
    test_run_command();
    test_large_file();
    test_real_datamunge();
    printf("objc_lsp_test: %d checks passed\n", checks);
    return 0;
}
