// Windowless C language-server and parser checks. CHECK stays active in Release.
// Assert diagnostic codes so the prose can improve independently.
#include "base/fs.h"
#include "c_ast.h"
#include "c_lsp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void Check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) Check((condition), #condition, __LINE__)

typedef struct Lines {
    const StrView *items;
    size_t len;
} Lines;

#define LINES(...)                                                                                             \
    ((Lines){(const StrView[]){__VA_ARGS__}, sizeof((const StrView[]){__VA_ARGS__}) / sizeof(StrView)})

typedef struct CLspOptions {
    StrView directory, file_name;
    int max_line_length;
} CLspOptions;

static CLspOptions NoFiles(void) { return (CLspOptions){.file_name = SV_LIT("test.c")}; }

static CLspDiags CLspDiagnostics(Lines lines, CLspOptions options) {
    CLspDiags diags;
    c_lsp_analyze_diagnostics(lines.items, lines.len, options.directory, options.file_name,
                              options.max_line_length, &diags);
    return diags;
}

static CLspDiags Lint(Lines lines) { return CLspDiagnostics(lines, NoFiles()); }

static size_t CountCode(CLspDiags diags, const char *code) {
    size_t count = 0;
    for (size_t i = 0; i < diags.len; ++i)
        if (strcmp(diags.items[i].code, code) == 0) ++count;
    return count;
}

static bool ReportsWithOptions(Lines lines, CLspOptions options, const char *code) {
    CLspDiags diags = CLspDiagnostics(lines, options);
    bool found = CountCode(diags, code) > 0;
    c_lsp_diags_free(&diags);
    return found;
}

static bool Reports(Lines lines, const char *code) { return ReportsWithOptions(lines, NoFiles(), code); }

static CLspDiag FindCode(CLspDiags diags, const char *code) {
    for (size_t i = 0; i < diags.len; ++i)
        if (strcmp(diags.items[i].code, code) == 0) return diags.items[i];
    Check(false, code, __LINE__);
    abort();
}

static void PrintDiagnostics(CLspDiags diags) {
    for (size_t i = 0; i < diags.len; ++i) {
        const CLspDiag *diag = &diags.items[i];
        fprintf(stderr, "unexpected: %d:%d [%s] %s\n", diag->line + 1, diag->start + 1, diag->code,
                str_cstr(&diag->message));
    }
}

static CLspCandidates CLspCompletions(Lines lines, int line, int col, CLspOptions options) {
    CLspCandidates items;
    c_lsp_complete(lines.items, lines.len, (CPos){line, col}, options.directory, &items);
    return items;
}

static CLspCandidates Complete(Lines lines, int line, int col) {
    return CLspCompletions(lines, line, col, NoFiles());
}

static bool NoCompletion(Lines lines, int line, int col) {
    CLspCandidates items = Complete(lines, line, col);
    bool empty = items.entries.len == 0;
    c_lsp_candidates_free(&items);
    return empty;
}

static bool Offers(CLspCandidates items, const char *label) {
    for (size_t i = 0; i < items.entries.len; ++i)
        if (sv_eq_cstr(str_view(&items.entries.items[i].label), label)) return true;
    return false;
}

static CLspOutline CLspSymbols(Lines lines) { return c_lsp_outline(lines.items, lines.len); }

static bool HasSymbol(CLspOutline outline, const char *name) {
    for (size_t i = 0; i < outline.len; ++i)
        if (sv_eq_cstr(str_view(&outline.items[i].name), name)) return true;
    return false;
}

static bool SymbolsContain(Lines lines, const char *name) {
    CLspOutline outline = CLspSymbols(lines);
    bool found = HasSymbol(outline, name);
    c_lsp_outline_free(&outline);
    return found;
}

static const CLspOutlineSymbol *FindSymbol(CLspOutline outline, const char *name) {
    for (size_t i = 0; i < outline.len; ++i)
        if (sv_eq_cstr(str_view(&outline.items[i].name), name)) return &outline.items[i];
    Check(false, name, __LINE__);
    abort();
}

static CLspFoldRanges CLspFolds(Lines lines) { return c_lsp_folds(lines.items, lines.len); }

static CLspHoverResult CLspHover(Lines lines, int line, int col) {
    CLspHoverResult hover;
    c_lsp_hover(lines.items, lines.len, (CPos){line, col}, &hover);
    return hover;
}

static CLspDefinitionResult CLspDefinition(Lines lines, int line, int col, CLspOptions options) {
    CLspDefinitionResult definition;
    c_lsp_definition(lines.items, lines.len, (CPos){line, col}, options.directory, &definition);
    return definition;
}

static CLspOccurrences CLspReferences(Lines lines, int line, int col) {
    CLspOccurrences references;
    c_lsp_references(lines.items, lines.len, (CPos){line, col}, &references);
    return references;
}

static CLspSignatureResult CLspSignatureHelp(Lines lines, int line, int col) {
    CLspSignatureResult signature;
    c_lsp_signature_help(lines.items, lines.len, (CPos){line, col}, &signature);
    return signature;
}

static bool Contains(StrView text, const char *needle) {
    return sv_find(text, sv_from_cstr(needle), 0) != SV_NPOS;
}

typedef struct Parsed {
    CAstFrontend frontend;
    CNode *unit;
} Parsed;

static Parsed ParseC(Lines lines) {
    Parsed parsed;
    c_ast_frontend_read(&parsed.frontend, lines.items, lines.len);
    parsed.unit = c_ast_parse_unit(&parsed.frontend, NULL);
    return parsed;
}

static void FreeParse(Parsed *parsed) {
    c_ast_node_free(parsed->unit);
    c_ast_frontend_free(&parsed->frontend);
}

static bool Parses(Lines lines) {
    Parsed parsed = ParseC(lines);
    bool valid = parsed.frontend.errors.len == 0;
    FreeParse(&parsed);
    return valid;
}

static const CNode *FindFunction(const Parsed *parsed, const char *name) {
    for (size_t i = 0; i < parsed->unit->body.len; ++i) {
        const CNode *node = parsed->unit->body.items[i];
        if (node->kind == C_AST_NODE_FunctionDef && sv_eq_cstr(str_view(&node->name), name)) return node;
    }
    return NULL;
}

// --- Lexer ------------------------------------------------------------

static void TestTokenizerBasics(void) {
    const Lines lines = LINES(SV_LIT("int x = 0x1f; /* c */ // trailing"));
    CAstFrontend frontend;
    c_ast_frontend_read(&frontend, lines.items, lines.len);
    CHECK(frontend.errors.len == 0);
    CHECK(frontend.comments.len == 2);
    CHECK(frontend.comments.items[0].block);
    CHECK(!frontend.comments.items[1].block);
    // int x = 0x1f ; plus End
    CHECK(frontend.tokens.len == 6);
    CHECK(frontend.tokens.items[0].token.kind == C_AST_KEYWORD);
    CHECK(frontend.tokens.items[1].token.kind == C_AST_IDENT);
    CHECK(frontend.tokens.items[3].token.kind == C_AST_NUMBER);
    CHECK(sv_eq_cstr(frontend.tokens.items[3].token.text, "0x1f"));
    CHECK(frontend.tokens.items[5].token.kind == C_AST_END);
    c_ast_frontend_free(&frontend);
}

static void TestLineSplice(void) {
    // A splice makes one identifier out of two lines, and the token's
    // start and end land on the lines it really came from.
    const Lines lines = LINES(SV_LIT("int fo\\"), SV_LIT("o = 1;"));
    Parsed parse = ParseC(lines);
    CHECK(parse.frontend.errors.len == 0);
    bool found = false;
    for (size_t i = 0; i < parse.frontend.tokens.len; ++i) {
        CAstLexToken t = parse.frontend.tokens.items[i].token;
        if (t.kind != C_AST_IDENT || !sv_eq_cstr(t.text, "foo")) continue;
        found = true;
        CHECK(t.span.start.line == 0);
        CHECK(t.span.end.line == 1);
    }
    CHECK(found);
    FreeParse(&parse);
}

static void TestUnterminatedLiterals(void) {
    CHECK(Reports(LINES(SV_LIT("char *s = \"oops;")), "unterminated-string"));
    CHECK(Reports(LINES(SV_LIT("char c = 'a;")), "unterminated-char"));
    CHECK(Reports(LINES(SV_LIT("/* never closed"), SV_LIT("int x;")), "unterminated-comment"));
    // A `//` comment swallowing the next line through a splice is legal.
    CHECK(Parses(LINES(SV_LIT("// spliced \\"), SV_LIT("still a comment"), SV_LIT("int x;"))));
}

static void TestNumberValidation(void) {
    CHECK(Parses(LINES(SV_LIT("int a = 0x1p-3 + 1e5f + 0b1011 + 077 + 10ULL;"))));
    CHECK(Reports(LINES(SV_LIT("int a = 10xac0a;")), "invalid-number"));
    CHECK(Reports(LINES(SV_LIT("int a = 019;")), "invalid-number"));
    CHECK(Reports(LINES(SV_LIT("double d = 1e;")), "invalid-number"));
    // C23 digit separators and the sized suffixes stay silent.
    CHECK(!Reports(LINES(SV_LIT("int a = 100;"), SV_LIT("long b = 1L;"), SV_LIT("unsigned c = 1u;")),
                   "invalid-number"));
}

static void TestStrayCharacter(void) {
    CHECK(Reports(LINES(SV_LIT("int x = 1 ` 2;")), "stray-character"));
    // Not inside a directive: `#error don't` is ordinary English.
    CHECK(!Reports(LINES(SV_LIT("#error don't do this"), SV_LIT("int x;")), "unterminated-char"));
    CHECK(!Reports(LINES(SV_LIT("#warning `=` is not allowed"), SV_LIT("int x;")), "stray-character"));
}

// --- Preprocessor -----------------------------------------------------

static void TestConditionalArmSelection(void) {
    // `#if 0` is settled by the file itself, so the dead arm contributes
    // nothing at all.
    Parsed zero = ParseC(LINES(SV_LIT("#if 0"), SV_LIT("int dead(void);"), SV_LIT("#else"),
                               SV_LIT("int live(void);"), SV_LIT("#endif")));
    CHECK(zero.frontend.errors.len == 0);
    CLspOutline symbols = CLspSymbols(LINES(SV_LIT("#if 0"), SV_LIT("int dead(void);"), SV_LIT("#else"),
                                            SV_LIT("int live(void);"), SV_LIT("#endif")));
    CHECK(HasSymbol(symbols, "live"));
    CHECK(!HasSymbol(symbols, "dead"));
    c_lsp_outline_free(&symbols);
    FreeParse(&zero);
}

static void TestCplusplusGuardIsFalse(void) {
    // The `extern "C" {` prologue every public header opens with must
    // not unbalance the file: `__cplusplus` is false in a C server by
    // construction.
    const Lines lines =
        LINES(SV_LIT("#ifdef __cplusplus"), SV_LIT("extern \"C\" {"), SV_LIT("#endif"), SV_LIT("int f(void);"),
              SV_LIT("#ifdef __cplusplus"), SV_LIT("}"), SV_LIT("#endif"));
    CHECK(Parses(lines));
    CHECK(SymbolsContain(lines, "f"));
}

static void TestUnbalancedArmLosesToBalancedOne(void) {
    // Neither arm is settled, so shape decides: the one that leaves
    // every brace it opened closed wins.
    // With no `#else`, the arm that leaves the braces balanced is the
    // one a reader means: here the condition adds a whole function, and
    // the file around it is complete without one.
    CHECK(Parses(LINES(SV_LIT("#ifdef MAYBE"), SV_LIT("int extra(void) { return 1; }"), SV_LIT("#endif"),
                       SV_LIT("int f(void) { return 0; }"))));
    // An arm that opens a brace it never closes loses to the implicit
    // empty else, which is what keeps `extern \"C\" {` from unbalancing a
    // header.
    CHECK(Parses(LINES(SV_LIT("#ifdef MAYBE"), SV_LIT("struct wrapper {"), SV_LIT("#endif"),
                       SV_LIT("int f(void) { return 0; }"))));
    // With a written `#else` the first arm wins, because both spell the
    // same construct and the shape says nothing about which.
    const Lines either = LINES(SV_LIT("#if MAYBE"), SV_LIT("int f(void) {"), SV_LIT("#else"),
                               SV_LIT("int f(void) {"), SV_LIT("#endif"), SV_LIT("  return 1;"), SV_LIT("}"));
    CHECK(Parses(either));
}

static void TestHeaderGuardArmIsTaken(void) {
    const Lines lines =
        LINES(SV_LIT("#ifndef FOO_H"), SV_LIT("#define FOO_H"), SV_LIT("int f(void);"), SV_LIT("#endif"));
    CHECK(Parses(lines));
    CHECK(SymbolsContain(lines, "f"));
}

static void TestFileDefinedMacroSettlesCondition(void) {
    const Lines lines =
        LINES(SV_LIT("#define VERSION 3"), SV_LIT("#if VERSION > 2"), SV_LIT("int modern(void);"),
              SV_LIT("#else"), SV_LIT("int ancient(void);"), SV_LIT("#endif"));
    CLspOutline symbols = CLspSymbols(lines);
    CHECK(HasSymbol(symbols, "modern"));
    CHECK(!HasSymbol(symbols, "ancient"));
    c_lsp_outline_free(&symbols);
}

static void TestPreprocessorStructureErrors(void) {
    CHECK(Reports(LINES(SV_LIT("#endif")), "pp-stray-endif"));
    CHECK(Reports(LINES(SV_LIT("#else")), "pp-stray-else"));
    CHECK(Reports(LINES(SV_LIT("#ifdef A"), SV_LIT("int x;")), "pp-unterminated-if"));
    CHECK(Reports(LINES(SV_LIT("#ifdef A"), SV_LIT("#else"), SV_LIT("#else"), SV_LIT("#endif")),
                  "pp-duplicate-else"));
    CHECK(Reports(LINES(SV_LIT("#incldue <stdio.h>")), "unknown-directive"));
    CHECK(Reports(LINES(SV_LIT("#include stdio.h>")), "bad-include"));
    CHECK(Reports(LINES(SV_LIT("#define")), "directive-no-name"));
    CHECK(Reports(LINES(SV_LIT("#if"), SV_LIT("#endif")), "directive-no-condition"));
    // A `#` alone is the null directive, which is legal and means
    // nothing.
    CHECK(!Reports(LINES(SV_LIT("#"), SV_LIT("int x;")), "unknown-directive"));
}

static void TestMacroRedefinition(void) {
    CHECK(Reports(LINES(SV_LIT("#define N 1"), SV_LIT("#define N 2")), "macro-redefined"));
    // Identical text is how two headers guard the same constant.
    CHECK(!Reports(LINES(SV_LIT("#define N 1"), SV_LIT("#define N 1")), "macro-redefined"));
    // An `#undef` in between makes it deliberate.
    CHECK(!Reports(LINES(SV_LIT("#define N 1"), SV_LIT("#undef N"), SV_LIT("#define N 2")), "macro-redefined"));
    // Definitions in different arms of one conditional are not a
    // redefinition; a compiler only ever sees one of them.
    CHECK(!Reports(LINES(SV_LIT("#ifdef A"), SV_LIT("#define N 1"), SV_LIT("#else"), SV_LIT("#define N 2"),
                         SV_LIT("#endif")),
                   "macro-redefined"));
}

// --- Parser -----------------------------------------------------------

static void TestDeclarationShapes(void) {
    CHECK(Parses(LINES(SV_LIT("int a, *b, c[3], (*d)(void), **e;"))));
    CHECK(Parses(LINES(SV_LIT("static const unsigned long long x = 1ULL;"))));
    CHECK(Parses(LINES(SV_LIT("typedef struct node { struct node *next; int v; } node_t;"))));
    CHECK(Parses(LINES(SV_LIT("enum color { RED, GREEN = 4, BLUE };"))));
    CHECK(Parses(LINES(SV_LIT("union u { int i; float f; };"))));
    CHECK(Parses(LINES(SV_LIT("struct bits { unsigned a : 3; unsigned : 5; unsigned b : 1; };"))));
    CHECK(Parses(LINES(SV_LIT("extern int errno;"))));
    CHECK(Parses(LINES(SV_LIT("void (*signal(int, void (*)(int)))(int);"))));
    CHECK(Parses(LINES(SV_LIT("int arr[3][4] = {{1,2,3,4},{0},{0}};"))));
    CHECK(Parses(LINES(SV_LIT("struct p { int x, y; };"), SV_LIT("struct p q = { .y = 1, .x = 2 };"))));
}

static void TestFunctionShapes(void) {
    Parsed parse = ParseC(LINES(SV_LIT("int add(int a, int b) { return a + b; }")));
    CHECK(parse.frontend.errors.len == 0);
    const CNode *fn = FindFunction(&parse, "add");
    CHECK(fn != NULL);
    CHECK(fn->params.len == 2);
    CHECK(sv_eq_cstr(str_view(&fn->params.items[0]->name), "a"));
    CHECK(sv_eq_cstr(str_view(&fn->type.base), "int"));

    // A function returning a pointer is not a function returning void.
    Parsed ptr = ParseC(LINES(SV_LIT("void *alloc(unsigned n) { return 0; }")));
    const CNode *alloc = FindFunction(&ptr, "alloc");
    CHECK(alloc != NULL);
    CHECK(!c_ast_type_is_void(&alloc->type.fields, str_view(&alloc->type.base)));
    CHECK(alloc->type.fields.pointers == 1);

    // A function returning a function pointer keeps its own parameters.
    Parsed sig = ParseC(LINES(SV_LIT("void (*handler(int sig, int mode))(int) { return 0; }")));
    const CNode *handler = FindFunction(&sig, "handler");
    CHECK(handler != NULL);
    CHECK(handler->params.len == 2);
    CHECK(sv_eq_cstr(str_view(&handler->params.items[0]->name), "sig"));
    FreeParse(&sig);
    FreeParse(&ptr);
    FreeParse(&parse);
}

static void TestKandRDefinition(void) {
    Parsed parse = ParseC(LINES(SV_LIT("int old(a, b)"), SV_LIT("int a;"), SV_LIT("char *b;"), SV_LIT("{"),
                                SV_LIT("  return a;"), SV_LIT("}")));
    CHECK(parse.frontend.errors.len == 0);
    const CNode *fn = FindFunction(&parse, "old");
    CHECK(fn != NULL);
    CHECK(fn->params.len == 2);
    CHECK(sv_eq_cstr(str_view(&fn->params.items[0]->name), "a"));
    FreeParse(&parse);
}

static void TestGnuExtensions(void) {
    CHECK(Parses(LINES(SV_LIT("int f(void) __attribute__((unused));"))));
    CHECK(Parses(LINES(SV_LIT("__attribute__((packed)) struct s { int x; };"))));
    CHECK(Parses(LINES(SV_LIT("int f(void) { return ({ int t = 1; t + 1; }); }"))));
    CHECK(Parses(LINES(SV_LIT("int f(int x) { switch (x) { case 1 ... 5: return 1; } return 0; }"))));
    CHECK(Parses(LINES(SV_LIT("void f(void) { __asm__ volatile (\"nop\" : : : \"memory\"); }"))));
    CHECK(Parses(LINES(SV_LIT("typedef __typeof__(1) my_int;"))));
    CHECK(Parses(LINES(SV_LIT("int f(int x) { return _Generic(x, int: 1, default: 0); }"))));
    CHECK(Parses(LINES(SV_LIT("_Static_assert(sizeof(int) >= 2, \"int is too small\");"))));
    CHECK(Parses(LINES(SV_LIT("int f(void) { void *p = &&done; goto *p; done: return 0; }"))));
}

static void TestCastsAndCompoundLiterals(void) {
    // A cast to a type from a header this server never saw is still a
    // cast; refusing to read it would be a syntax error on every line.
    CHECK(Parses(LINES(SV_LIT("int f(void *p) { return *(NI *)p; }"))));
    CHECK(Parses(LINES(SV_LIT("long f(void) { return ((NI)8); }"))));
    CHECK(Parses(LINES(SV_LIT("struct s { int a; };"), SV_LIT("int f(void) { return (struct s){1}.a; }"))));
    CHECK(Parses(LINES(SV_LIT("int f(int i) { return (int[]){1, 2, 3}[i]; }"))));
    CHECK(Parses(LINES(SV_LIT("unsigned f(void *p) { return (unsigned)(long)p; }"))));
    // But a subtraction is still a subtraction.
    Parsed parse = ParseC(LINES(SV_LIT("int f(int a, int b) { return (a) - b; }")));
    CHECK(parse.frontend.errors.len == 0);
    CHECK(!Reports(LINES(SV_LIT("int f(int a, int b) { return (a) - b; }")), "undeclared-name"));
    FreeParse(&parse);
}

static void TestMacroShapedConstructs(void) {
    // A file-scope macro invocation, with and without a semicolon.
    CHECK(Parses(LINES(SV_LIT("MODULE_LICENSE(\"GPL\");"), SV_LIT("int f(void);"))));
    CHECK(Parses(LINES(SV_LIT("__BEGIN_DECLS"), SV_LIT("int f(void);"), SV_LIT("__END_DECLS"))));
    // A macro that produces the return type.
    Parsed parse = ParseC(LINES(SV_LIT("RTDECL(int) RTStrCmp(const char *a, const char *b) { return 0; }")));
    CHECK(parse.frontend.errors.len == 0);
    CHECK(FindFunction(&parse, "RTStrCmp") != NULL);
    // A trailing attribute macro before the `;`.
    CHECK(Parses(LINES(SV_LIT("int f(void) __THROW __nonnull((1));"))));
    // A macro that takes a block.
    CHECK(Parses(LINES(SV_LIT("void f(void *h) { list_for_each(p, h) { use(p); } }"))));
    // A macro that expands to struct members.
    CHECK(Parses(LINES(SV_LIT("struct o { PyObject_HEAD; int x; };"))));
    // A type produced by a macro with arguments.
    CHECK(Parses(LINES(SV_LIT("void f(void) { g_autoptr(GSettings) s = NULL; }"))));
    // A trailing comma in a variadic macro invocation.
    CHECK(Parses(LINES(SV_LIT("void f(void) { ADVANCE_MAP('a', 1, 'b', 2,); }"))));
    // A string literal split by a macro.
    CHECK(Parses(
        LINES(SV_LIT("#include <inttypes.h>"), SV_LIT("void f(long x) { printf(\"%\" PRId64 \"\\n\", x); }"))));
    FreeParse(&parse);
}

static void TestTypedefAmbiguity(void) {
    // With a typedef in scope, `A * b;` declares; without one, the
    // declaration reading still wins, because a statement whose whole
    // effect is to multiply and discard is not something anyone writes.
    Parsed parse = ParseC(LINES(SV_LIT("typedef int A;"), SV_LIT("void f(void) { A * b; b = 0; }")));
    CHECK(parse.frontend.errors.len == 0);
    CHECK(!Reports(LINES(SV_LIT("typedef int A;"), SV_LIT("void f(void) { A * b; b = 0; }")),
                   "statement-no-effect"));
    CHECK(!Reports(LINES(SV_LIT("void f(void) { size_t * b; b = 0; }")), "statement-no-effect"));
    FreeParse(&parse);
}

static void TestErrorRecovery(void) {
    // One error per line, and the rest of the file still parses into
    // something a reader can navigate.
    const Lines lines = LINES(SV_LIT("int f(void) {"), SV_LIT("  int x = 1"), SV_LIT("  return x;"),
                              SV_LIT("}"), SV_LIT("int g(void) { return 2; }"));
    Parsed parse = ParseC(lines);
    CHECK(parse.frontend.errors.len != 0);
    CHECK(FindFunction(&parse, "g") != NULL);
    CHECK(SymbolsContain(lines, "g"));

    // A half-typed call does not swallow the rest of the file.
    const Lines typing =
        LINES(SV_LIT("void f(void) {"), SV_LIT("  g(1,"), SV_LIT("}"), SV_LIT("int later(void) { return 0; }"));
    CHECK(SymbolsContain(typing, "later"));
    FreeParse(&parse);
}

static void TestRecursionCap(void) {
    // A wall of open parentheses is not a program, and the only
    // acceptable answer to it is a diagnostic rather than a crash.
    Str deep = str_from_cstr("int x = ");
    for (int i = 0; i < 400; i++) str_push(&deep, '(');
    str_push(&deep, '1');
    Parsed parse = ParseC(LINES(str_view(&deep)));
    str_free(&deep);
    CHECK(parse.frontend.errors.len != 0);
    CHECK(parse.frontend.errors.len <= 200);
    FreeParse(&parse);
}

static void TestSyntaxErrorMessages(void) {
    CHECK(Reports(LINES(SV_LIT("int f(void) { return 1 }")), "expected-semicolon"));
    CHECK(Reports(LINES(SV_LIT("int f(void) { g(1, 2; }")), "expected-token"));
    CHECK(Reports(LINES(SV_LIT("int f(void) {")), "expected-token"));
    CHECK(Reports(LINES(SV_LIT("}")), "unexpected-brace"));
    CHECK(Reports(LINES(SV_LIT("struct * p;")), "expected-tag"));
    CHECK(Reports(LINES(SV_LIT("struct s { int a; };"), SV_LIT("int f(struct s *p) { return p. == 3; }")),
                  "expected-member-name"));
    // But `p->` at the end of a line is someone mid-type, not a mistake.
    CHECK(!Reports(
        LINES(SV_LIT("struct s { int a; };"), SV_LIT("int f(struct s *p) { return p->"), SV_LIT("a; }")),
        "expected-member-name"));
}

// --- Scope diagnostics ------------------------------------------------

static void TestUndeclaredName(void) {
    CHECK(Reports(LINES(SV_LIT("int f(void) { return nope; }")), "undeclared-name"));
    CHECK(!Reports(LINES(SV_LIT("int f(void) { int ok = 1; return ok; }")), "undeclared-name"));
    // Standard library names are known without being declared here.
    CHECK(!Reports(
        LINES(SV_LIT("#include <string.h>"), SV_LIT("unsigned long f(const char *s) { return strlen(s); }")),
        "undeclared-name"));
    // A header this server has no table for switches the check off.
    CHECK(!Reports(LINES(SV_LIT("#include <mystery/thing.h>"), SV_LIT("int f(void) { return nope; }")),
                   "undeclared-name"));
    // So does a syntax error: mid-edit is exactly when an invented
    // "undeclared" is worst.
    CHECK(!Reports(LINES(SV_LIT("int f(void) { int x = ; return nope; }")), "undeclared-name"));
    // And so does a fileful of unplaceable names, which is what a
    // platform header this server has never heard of looks like from
    // inside.
    CHECK(!Reports(
        LINES(SV_LIT("int f(void) {"), SV_LIT("  return a1 + b2 + c3 + d4 + e5 + f6 + g7;"), SV_LIT("}")),
        "undeclared-name"));
    // Names in the implementation's own namespace were declared by the
    // implementation, wherever that is.
    CHECK(!Reports(LINES(SV_LIT("int f(void) { return __sync_fetch_and_add(0, 1); }")), "undeclared-name"));
    CHECK(!Reports(LINES(SV_LIT("int f(void) { return __builtin_expect(1, 1); }")), "undeclared-name"));
    // A macro this file defines is a declaration as far as a reader is
    // concerned.
    CHECK(!Reports(LINES(SV_LIT("#define LIMIT 10"), SV_LIT("int f(void) { return LIMIT; }")),
                   "undeclared-name"));
}

static void TestUnusedVariable(void) {
    CHECK(Reports(LINES(SV_LIT("int f(void) { int unused = 1; return 0; }")), "unused-variable"));
    CHECK(!Reports(LINES(SV_LIT("int f(void) { int used = 1; return used; }")), "unused-variable"));
    // A parameter is an interface, not a mistake.
    CHECK(!Reports(LINES(SV_LIT("int f(int ignored) { return 0; }")), "unused-variable"));
    // The author already said not to ask.
    CHECK(!Reports(LINES(SV_LIT("int f(void) { int x __attribute__((unused)) = 1; return 0; }")),
                   "unused-variable"));
    // A name mentioned inside a `#if` arm this server did not take is
    // used by code it cannot see.
    CHECK(!Reports(LINES(SV_LIT("int f(void) {"), SV_LIT("  int maybe = 1;"), SV_LIT("#ifdef DEBUG"),
                         SV_LIT("  return maybe;"), SV_LIT("#endif"), SV_LIT("  return 0;"), SV_LIT("}")),
                   "unused-variable"));
    // A local typedef is not an object, so "never read" says nothing.
    CHECK(!Reports(LINES(SV_LIT("int f(void) { typedef int local_t; local_t x = 1; return x; }")),
                   "unused-variable"));
}

static void TestUnusedStatic(void) {
    CHECK(
        Reports(LINES(SV_LIT("static int helper(void) { return 1; }"), SV_LIT("int main(void) { return 0; }")),
                "unused-static-function"));
    CHECK(!Reports(
        LINES(SV_LIT("static int helper(void) { return 1; }"), SV_LIT("int main(void) { return helper(); }")),
        "unused-static-function"));
    // External linkage means another file may call it.
    CHECK(!Reports(LINES(SV_LIT("int helper(void) { return 1; }")), "unused-static-function"));
    // A mention inside a macro invocation counts.
    CHECK(!Reports(LINES(SV_LIT("static int helper(void) { return 1; }"), SV_LIT("weak_alias(helper, other);")),
                   "unused-static-function"));
    CHECK(Reports(LINES(SV_LIT("static int counter = 0;"), SV_LIT("int main(void) { return 0; }")),
                  "unused-static-variable"));
    // A header declares things for other files to use.
    {
        CLspOptions opts = NoFiles();
        opts.file_name = SV_LIT("thing.h");
        const Lines lines = LINES(SV_LIT("static int helper(void) { return 1; }"));
        CHECK(!ReportsWithOptions(lines, opts, "unused-static-function"));
    }
}

static void TestRedefinition(void) {
    CHECK(Reports(LINES(SV_LIT("int f(void) { return 1; }"), SV_LIT("int f(void) { return 2; }")),
                  "redefinition"));
    // A prototype followed by its definition is the normal shape of a C
    // file.
    CHECK(!Reports(LINES(SV_LIT("int f(void);"), SV_LIT("int f(void) { return 1; }")), "redefinition"));
    // Tentative definitions: C allows any number of them.
    CHECK(!Reports(LINES(SV_LIT("static int x;"), SV_LIT("static int x;")), "redefinition"));
    CHECK(Reports(LINES(SV_LIT("static int x = 1;"), SV_LIT("static int x = 2;")), "redefinition"));
}

static void TestLabels(void) {
    CHECK(Reports(LINES(SV_LIT("int f(void) { goto nowhere; return 0; }")), "undefined-label"));
    CHECK(!Reports(LINES(SV_LIT("int f(void) { goto done; done: return 0; }")), "undefined-label"));
    CHECK(Reports(LINES(SV_LIT("int f(void) { unused: return 0; }")), "unused-label"));
    CHECK(!Reports(LINES(SV_LIT("int f(void) { goto done; done: return 0; }")), "unused-label"));
}

static void TestDuplicates(void) {
    CHECK(Reports(LINES(SV_LIT("struct s { int a; int a; };")), "duplicate-member"));
    CHECK(!Reports(LINES(SV_LIT("struct s { int a; };"), SV_LIT("struct t { int a; };")), "duplicate-member"));
    CHECK(Reports(LINES(SV_LIT("enum e { A, B, A };")), "duplicate-enumerator"));
    CHECK(Reports(LINES(SV_LIT("int f(int a, int a) { return a; }")), "duplicate-parameter"));
    CHECK(
        Reports(LINES(SV_LIT("int f(int x) { switch (x) { case 1: return 1; case 1: return 2; } return 0; }")),
                "duplicate-case"));
    CHECK(
        !Reports(LINES(SV_LIT("int f(int x) { switch (x) { case 1: return 1; case 2: return 2; } return 0; }")),
                 "duplicate-case"));
    CHECK(Reports(LINES(SV_LIT("int f(int x) { switch (x) { default: return 1; default: return 2; } }")),
                  "duplicate-default"));
    // A nested switch has its own labels.
    CHECK(!Reports(LINES(SV_LIT("int f(int x, int y) {"), SV_LIT("  switch (x) {"), SV_LIT("  case 1:"),
                         SV_LIT("    switch (y) { case 1: return 1; }"), SV_LIT("    return 0;"), SV_LIT("  }"),
                         SV_LIT("  return 0;"), SV_LIT("}")),
                   "duplicate-case"));
}

static void TestShadowing(void) {
    CHECK(Reports(LINES(SV_LIT("int f(void) { int x = 1; { int x = 2; return x; } }")), "shadowed-variable"));
    // Shadowing a file-scope name is how C is written.
    CHECK(
        !Reports(LINES(SV_LIT("int x;"), SV_LIT("int f(void) { int x = 1; return x; }")), "shadowed-variable"));
}

// --- Idiom diagnostics ------------------------------------------------

static void TestAssignInCondition(void) {
    CHECK(Reports(LINES(SV_LIT("int f(int x) { if (x = 0) return 1; return 0; }")), "assign-in-condition"));
    // The convention C programmers actually use.
    CHECK(!Reports(LINES(SV_LIT("int f(int x) { if ((x = 0)) return 1; return 0; }")), "assign-in-condition"));
    CHECK(!Reports(LINES(SV_LIT("int f(int x) { if (x == 0) return 1; return 0; }")), "assign-in-condition"));
    CHECK(Reports(LINES(SV_LIT("int f(int c) { while (c = 1) return 1; return 0; }")), "assign-in-condition"));
    CHECK(!Reports(LINES(SV_LIT("#include <stdio.h>"),
                         SV_LIT("int f(void) { int c; while ((c = getchar()) != EOF) return c; return 0; }")),
                   "assign-in-condition"));
}

static void TestBitwisePrecedence(void) {
    CHECK(Reports(LINES(SV_LIT("int f(int a, int b, int c) { return a & b == c; }")), "bitwise-precedence"));
    CHECK(Reports(LINES(SV_LIT("int f(int a, int b, int c) { return a | b < c; }")), "bitwise-precedence"));
    CHECK(!Reports(LINES(SV_LIT("int f(int a, int b, int c) { return (a & b) == c; }")), "bitwise-precedence"));
    CHECK(!Reports(LINES(SV_LIT("int f(int a, int b) { return a & b; }")), "bitwise-precedence"));
}

static void TestEmptyIfBody(void) {
    CHECK(Reports(LINES(SV_LIT("int f(int x) { if (x); return 0; }")), "empty-if-body"));
    // A `while (...) ;` is a real busy-wait idiom.
    CHECK(!Reports(LINES(SV_LIT("int f(volatile int *p) { while (*p) ; return 0; }")), "empty-if-body"));
    CHECK(!Reports(LINES(SV_LIT("int f(int x) { if (x) return 1; return 0; }")), "empty-if-body"));
}

static void TestStatementHasEffect(void) {
    CHECK(Reports(LINES(SV_LIT("int f(int a, int b) { a + b; return 0; }")), "statement-no-effect"));
    CHECK(!Reports(LINES(SV_LIT("int f(int a) { a++; return a; }")), "statement-no-effect"));
    // `(void)x;` is how C says "I know, and I mean it".
    CHECK(!Reports(LINES(SV_LIT("int f(int a) { (void)a; return 0; }")), "statement-no-effect"));
    // A bare name that resolves to nothing is a macro that expanded to
    // statements.
    CHECK(!Reports(LINES(SV_LIT("int f(void) { Py_BEGIN_ALLOW_THREADS; return 0; }")), "statement-no-effect"));
    CHECK(Reports(LINES(SV_LIT("int f(int a) { a; return 0; }")), "statement-no-effect"));
}

static void TestSelfAssignment(void) {
    CHECK(Reports(LINES(SV_LIT("int f(int a) { a = a; return a; }")), "self-assignment"));
    CHECK(Reports(LINES(SV_LIT("struct s { int x; };"), SV_LIT("void f(struct s *p) { p->x = p->x; }")),
                  "self-assignment"));
    CHECK(!Reports(LINES(SV_LIT("int f(int a, int b) { a = b; return a; }")), "self-assignment"));
}

static void TestUnreachableCode(void) {
    CHECK(Reports(LINES(SV_LIT("int f(void) { return 1; return 2; }")), "unreachable-code"));
    // A `switch` body is full of statements after a `break`, and every
    // one of them is reached through a label.
    CHECK(!Reports(LINES(SV_LIT("int f(int x) {"), SV_LIT("  switch (x) {"), SV_LIT("  case 1: x = 1; break;"),
                         SV_LIT("  case 2: x = 2; break;"), SV_LIT("  }"), SV_LIT("  return x;"), SV_LIT("}")),
                   "unreachable-code"));
    CHECK(!Reports(LINES(SV_LIT("int f(int x) { if (x) return 1; return 2; }")), "unreachable-code"));
    // A declaration after a `return` does nothing at all, and a label
    // after one is jumped to.
    CHECK(!Reports(LINES(SV_LIT("int f(void) { return 1; int x; }")), "unreachable-code"));
    CHECK(!Reports(LINES(SV_LIT("int f(int x) { if (x) goto done; return 0; done: return 1; }")),
                   "unreachable-code"));
}

static void TestReturnChecks(void) {
    CHECK(Reports(LINES(SV_LIT("void f(void) { return 1; }")), "return-value-in-void"));
    CHECK(!Reports(LINES(SV_LIT("void *f(void) { return 0; }")), "return-value-in-void"));
    CHECK(Reports(LINES(SV_LIT("int f(void) { return; }")), "return-no-value"));
    CHECK(Reports(LINES(SV_LIT("int f(int x) { if (x) x++; }")), "missing-return"));
    CHECK(!Reports(LINES(SV_LIT("int f(int x) { return x; }")), "missing-return"));
    CHECK(!Reports(LINES(SV_LIT("int main(void) { }")), "missing-return"));
    CHECK(!Reports(LINES(SV_LIT("#include <stdlib.h>"), SV_LIT("int f(void) { exit(1); }")), "missing-return"));
    CHECK(!Reports(LINES(SV_LIT("_Noreturn int f(void) { for (;;) ; }")), "missing-return"));
    // A return type that came out of a macro is not one this server can
    // read, so it says nothing about it.
    CHECK(!Reports(LINES(SV_LIT("RTDECL(int) f(void) { g(); }")), "missing-return"));
    CHECK(!Reports(LINES(SV_LIT("DECLINLINE(void) f(void) { return 1; }")), "return-value-in-void"));
}

static void TestCharacterConstants(void) {
    CHECK(Reports(LINES(SV_LIT("int c = 'ab';")), "multi-character-constant"));
    CHECK(!Reports(LINES(SV_LIT("int c = 'a';")), "multi-character-constant"));
    // One escape is one character, however long it is written.
    CHECK(!Reports(LINES(SV_LIT("int c = '\\n';")), "multi-character-constant"));
    CHECK(!Reports(LINES(SV_LIT("int c = '\\x20';")), "multi-character-constant"));
    CHECK(!Reports(LINES(SV_LIT("int c = '\\033';")), "multi-character-constant"));
    CHECK(!Reports(LINES(SV_LIT("int c = U'\\u2510';")), "multi-character-constant"));
}

static void TestFormatArgumentCount(void) {
    CHECK(Reports(LINES(SV_LIT("#include <stdio.h>"), SV_LIT("void f(int a) { printf(\"%d %d\\n\", a); }")),
                  "format-argument-count"));
    CHECK(!Reports(
        LINES(SV_LIT("#include <stdio.h>"), SV_LIT("void f(int a, int b) { printf(\"%d %d\\n\", a, b); }")),
        "format-argument-count"));
    CHECK(!Reports(LINES(SV_LIT("#include <stdio.h>"), SV_LIT("void f(void) { printf(\"100%%\\n\"); }")),
                   "format-argument-count"));
    // `*` asks for one more argument when printing.
    CHECK(
        !Reports(LINES(SV_LIT("#include <stdio.h>"), SV_LIT("void f(int w, int a) { printf(\"%*d\", w, a); }")),
                 "format-argument-count"));
    // ... and for one fewer when scanning, where it suppresses the
    // assignment instead.
    CHECK(!Reports(LINES(SV_LIT("#include <stdio.h>"), SV_LIT("void f(char *s) { sscanf(s, \"%*d %d\", s); }")),
                   "format-argument-count"));
    // A scanset is one conversion, not a handful.
    CHECK(!Reports(
        LINES(SV_LIT("#include <stdio.h>"), SV_LIT("void f(char *s, char *o) { sscanf(s, \"%[^\\n]\", o); }")),
        "format-argument-count"));
    // The format string's own position differs per function.
    CHECK(Reports(LINES(SV_LIT("#include <stdio.h>"),
                        SV_LIT("void f(char *b, int a) { snprintf(b, 10, \"%d %d\", a); }")),
                  "format-argument-count"));
    // A format built out of macros is not one this check can count.
    CHECK(!Reports(LINES(SV_LIT("#include <inttypes.h>"),
                         SV_LIT("void f(long a) { printf(\"%\" PRId64 \" %d\\n\", a); }")),
                   "format-argument-count"));
    // Positional conversions mean the count is not the conversion count.
    CHECK(
        !Reports(LINES(SV_LIT("#include <stdio.h>"), SV_LIT("void f(int a) { printf(\"%2$d %1$d\", a, a); }")),
                 "format-argument-count"));
    // Nothing is said about a `vprintf`-family call at all.
    CHECK(!Reports(LINES(SV_LIT("#include <stdarg.h>"), SV_LIT("#include <stdio.h>"),
                         SV_LIT("void f(const char *fmt, va_list ap) { vprintf(fmt, ap); }")),
                   "format-argument-count"));
}

static void TestNoSuchMember(void) {
    CHECK(Reports(LINES(SV_LIT("struct s { int a; };"), SV_LIT("int f(struct s *p) { return p->b; }")),
                  "no-such-member"));
    CHECK(!Reports(LINES(SV_LIT("struct s { int a; };"), SV_LIT("int f(struct s *p) { return p->a; }")),
                   "no-such-member"));
    CHECK(!Reports(LINES(SV_LIT("typedef struct { int a; } s_t;"), SV_LIT("int f(s_t *p) { return p->a; }")),
                   "no-such-member"));
    // An anonymous member lifts its own fields into the outer struct,
    // and this server does not follow that, so it stays quiet.
    CHECK(!Reports(
        LINES(SV_LIT("struct s { union { int a; }; };"), SV_LIT("int f(struct s *p) { return p->a; }")),
        "no-such-member"));
    // A struct this server never saw the definition of settles nothing.
    CHECK(!Reports(LINES(SV_LIT("int f(struct unknown *p) { return p->whatever; }")), "no-such-member"));
}

static void TestLineLength(void) {
    CLspOptions opts = NoFiles();
    opts.max_line_length = 20;
    const Lines lines =
        LINES(SV_LIT("int x;"), SV_LIT("int this_identifier_is_definitely_too_long_for_twenty_columns;"));
    CLspDiags diags = CLspDiagnostics(lines, opts);
    CHECK(CountCode(diags, "line-too-long") == 1);
    CHECK(FindCode(diags, "line-too-long").line == 1);
    // Off unless a caller asks for it.
    CHECK(!ReportsWithOptions(lines, NoFiles(), "line-too-long"));
    c_lsp_diags_free(&diags);
}

static void TestRealisticFileIsSilent(void) {
    // The bar every one of the checks above has to clear together: an
    // ordinary, correct C file produces nothing at all. A linter that
    // cries wolf on this gets switched off, and then its true reports go
    // unseen too.
    const Lines lines =
        LINES(SV_LIT("#include <stdio.h>"), SV_LIT("#include <stdlib.h>"), SV_LIT("#include <string.h>"),
              SV_LIT(""), SV_LIT("#define MAX_LINE 4096"), SV_LIT(""), SV_LIT("struct counter {"),
              SV_LIT("    char *name;"), SV_LIT("    unsigned long hits;"), SV_LIT("};"), SV_LIT(""),
              SV_LIT("static struct counter *counter_new(const char *name)"), SV_LIT("{"),
              SV_LIT("    struct counter *c = malloc(sizeof *c);"), SV_LIT("    if (c == NULL) {"),
              SV_LIT("        return NULL;"), SV_LIT("    }"), SV_LIT("    c->name = strdup(name);"),
              SV_LIT("    c->hits = 0;"), SV_LIT("    return c;"), SV_LIT("}"), SV_LIT(""),
              SV_LIT("static void counter_free(struct counter *c)"), SV_LIT("{"),
              SV_LIT("    if (c == NULL) {"), SV_LIT("        return;"), SV_LIT("    }"),
              SV_LIT("    free(c->name);"), SV_LIT("    free(c);"), SV_LIT("}"), SV_LIT(""),
              SV_LIT("int main(int argc, char **argv)"), SV_LIT("{"), SV_LIT("    char line[MAX_LINE];"),
              SV_LIT("    struct counter *c = counter_new(argc > 1 ? argv[1] : \"stdin\");"),
              SV_LIT("    if (c == NULL) {"), SV_LIT("        fprintf(stderr, \"out of memory\\n\");"),
              SV_LIT("        return EXIT_FAILURE;"), SV_LIT("    }"),
              SV_LIT("    while (fgets(line, (int)sizeof line, stdin) != NULL) {"),
              SV_LIT("        size_t len = strlen(line);"),
              SV_LIT("        if (len > 0 && line[len - 1] == '\\n') {"),
              SV_LIT("            line[len - 1] = '\\0';"), SV_LIT("        }"), SV_LIT("        c->hits++;"),
              SV_LIT("    }"), SV_LIT("    printf(\"%s: %lu\\n\", c->name, c->hits);"),
              SV_LIT("    counter_free(c);"), SV_LIT("    return EXIT_SUCCESS;"), SV_LIT("}"));
    CLspDiags diags = Lint(lines);
    PrintDiagnostics(diags);
    CHECK(diags.len == 0);
    c_lsp_diags_free(&diags);
}

static void TestRealisticHeaderIsSilent(void) {
    const Lines lines = LINES(
        SV_LIT("#ifndef COUNTER_H"), SV_LIT("#define COUNTER_H"), SV_LIT(""), SV_LIT("#include <stddef.h>"),
        SV_LIT(""), SV_LIT("#ifdef __cplusplus"), SV_LIT("extern \"C\" {"), SV_LIT("#endif"), SV_LIT(""),
        SV_LIT("struct counter;"), SV_LIT(""), SV_LIT("struct counter *counter_new(const char *name);"),
        SV_LIT("void counter_free(struct counter *c);"),
        SV_LIT("size_t counter_hits(const struct counter *c);"), SV_LIT(""), SV_LIT("#ifdef __cplusplus"),
        SV_LIT("}"), SV_LIT("#endif"), SV_LIT(""), SV_LIT("#endif  /* COUNTER_H */"));
    CLspOptions opts = NoFiles();
    opts.file_name = SV_LIT("counter.h");
    CLspDiags diags = CLspDiagnostics(lines, opts);
    PrintDiagnostics(diags);
    CHECK(diags.len == 0);
    c_lsp_diags_free(&diags);
}

// --- Included headers -------------------------------------------------

/**
 * @brief The one test that touches the filesystem, because the feature under it does.
 *
 * `#include "sibling.h"` is how a C project is held together, and a
 * server that cannot follow one calls every name in it undeclared. This
 * writes a real header into a temporary directory, points the options at
 * it, and checks the four things that follow from resolving it.
 */
static void TestResolvedInclude(void) {
    Str temp = {0};
    fs_temp_dir(&temp);
    unsigned char nonce[6];
    CHECK(os_random_bytes(nonce, sizeof nonce));
    Str leaf = str_from_cstr("mep-c-lsp-test-");
    for (size_t i = 0; i < sizeof nonce; ++i) str_appendf(&leaf, "%02x", (unsigned)nonce[i]);
    Str dir = path_join(str_view(&temp), str_view(&leaf));
    str_free(&temp);
    str_free(&leaf);
    CHECK(fs_mkdir_p(str_cstr(&dir)));
    Str path = path_join(str_view(&dir), SV_LIT("sibling.h"));
    CHECK(fs_write_file(str_cstr(&path), SV_LIT("#ifndef SIBLING_H\n#define SIBLING_H\n"
                                                "#define SIBLING_LIMIT 12\n"
                                                "typedef struct sibling { int depth; } sibling_t;\n"
                                                "int sibling_add(int a, int b);\n"
                                                "#endif\n")));
    CLspOptions opts = NoFiles();
    opts.directory = str_view(&dir);
    opts.file_name = SV_LIT("user.c");
    const Lines lines = LINES(SV_LIT("#include \"sibling.h\""), SV_LIT("int f(sibling_t *s) {"),
                              SV_LIT("    return sibling_add(s->depth, SIBLING_LIMIT);"), SV_LIT("}"));

    CLspDiags diags = CLspDiagnostics(lines, opts);
    PrintDiagnostics(diags);
    CHECK(diags.len == 0);

    // A header that is not there is a different matter, and is said so
    // -- but only when the search path is evidently right for this
    // project, which one resolving include is the evidence for.
    const Lines missing = LINES(SV_LIT("#include \"sibling.h\""), SV_LIT("#include \"nowhere.h\""),
                                SV_LIT("int f(void) { return 0; }"));
    CHECK(ReportsWithOptions(missing, opts, "include-not-found"));
    // With nothing at all resolving, the headers live somewhere a build
    // system knows about and this server does not; saying so once per
    // include would help nobody.
    const Lines all_missing = LINES(SV_LIT("#include \"nowhere.h\""), SV_LIT("#include \"elsewhere.h\""),
                                    SV_LIT("int f(void) { return 0; }"));
    CHECK(!ReportsWithOptions(all_missing, opts, "include-not-found"));

    // Go to definition crosses into the header.
    CLspDefinitionResult loc = CLspDefinition(lines, 2, 15, opts);
    CHECK(loc.found);
    Str canonical = {0};
    CHECK(fs_realpath(str_cstr(&path), &canonical));
    CHECK(sv_eq(str_view(&loc.path), str_view(&canonical)));
    str_free(&canonical);
    CHECK(loc.position.line == 4);

    // ... and so does completion, hover and member resolution.
    CLspCandidates items = CLspCompletions(lines, 2, 17, opts);
    CHECK(Offers(items, "sibling_add"));
    CLspCandidates members = CLspCompletions(lines, 2, 27, opts);
    CHECK(Offers(members, "depth"));

    // The `#include` line itself jumps to the file.
    CLspDefinitionResult header_jump = CLspDefinition(lines, 0, 12, opts);
    CHECK(header_jump.found);
    CHECK(header_jump.path.len != 0);

    CHECK(fs_remove_all(str_cstr(&dir)));
    str_free(&path);
    str_free(&dir);
    c_lsp_definition_free(&header_jump);
    c_lsp_candidates_free(&members);
    c_lsp_candidates_free(&items);
    c_lsp_definition_free(&loc);
    c_lsp_diags_free(&diags);
}

// --- Completion -------------------------------------------------------

static void TestCompletionScope(void) {
    const Lines lines = LINES(SV_LIT("static int global_thing = 1;"), SV_LIT("int f(int param) {"),
                              SV_LIT("  int local = 0;"), SV_LIT("  lo"), SV_LIT("}"));
    CLspCandidates items = Complete(lines, 3, 4);
    CHECK(Offers(items, "local"));
    CHECK(!Offers(items, "param")); // filtered by the typed prefix
    CLspCandidates all = Complete(lines, 3, 2);
    CHECK(Offers(all, "param"));
    CHECK(Offers(all, "global_thing"));
    CHECK(Offers(all, "f"));
    c_lsp_candidates_free(&all);
    c_lsp_candidates_free(&items);
}

static void TestCompletionKeywordsAndStandardNames(void) {
    CLspCandidates items = Complete(LINES(SV_LIT("int f(void) { ret"), SV_LIT("}")), 0, 17);
    CHECK(Offers(items, "return"));
    CLspCandidates std_names =
        Complete(LINES(SV_LIT("#include <string.h>"), SV_LIT("void f(void) { strl"), SV_LIT("}")), 1, 19);
    CHECK(Offers(std_names, "strlen"));
    c_lsp_candidates_free(&std_names);
    c_lsp_candidates_free(&items);
}

static void TestCompletionMembers(void) {
    const Lines lines = LINES(SV_LIT("struct point { int x; int y; };"), SV_LIT("int f(struct point *p) {"),
                              SV_LIT("  return p->"), SV_LIT("}"));
    CLspCandidates items = Complete(lines, 2, 12);
    CHECK(Offers(items, "x"));
    CHECK(Offers(items, "y"));
    CHECK(!Offers(items, "f")); // only members, once a `->` narrowed it

    const Lines dotted = LINES(SV_LIT("struct point { int x; int y; };"), SV_LIT("int f(struct point p) {"),
                               SV_LIT("  return p.y;"), SV_LIT("}"));
    CLspCandidates dot_items = Complete(dotted, 2, 11);
    CHECK(Offers(dot_items, "y"));

    // Through a typedef, and through a chain.
    const Lines chain = LINES(SV_LIT("struct inner { int deep; };"),
                              SV_LIT("typedef struct outer { struct inner *in; } outer_t;"),
                              SV_LIT("int f(outer_t *o) { return o->in->"), SV_LIT("; }"));
    CLspCandidates chain_items = Complete(chain, 2, 34);
    CHECK(Offers(chain_items, "deep"));
    c_lsp_candidates_free(&chain_items);
    c_lsp_candidates_free(&dot_items);
    c_lsp_candidates_free(&items);
}

static void TestCompletionDirectives(void) {
    CLspCandidates items = Complete(LINES(SV_LIT("#inc")), 0, 4);
    CHECK(Offers(items, "include"));
    CLspCandidates headers = Complete(LINES(SV_LIT("#include <std")), 0, 13);
    CHECK(Offers(headers, "stdio.h"));
    CHECK(Offers(headers, "stdlib.h"));
    CHECK(!Offers(headers, "string.h")); // filtered by the typed prefix
    c_lsp_candidates_free(&headers);
    c_lsp_candidates_free(&items);
}

static void TestCompletionTags(void) {
    const Lines lines =
        LINES(SV_LIT("struct point { int x; };"), SV_LIT("void f(void) { struct po"), SV_LIT("}"));
    CLspCandidates items = Complete(lines, 1, 24);
    CHECK(Offers(items, "point"));
    c_lsp_candidates_free(&items);
}

static void TestNoCompletionInStringsAndComments(void) {
    CHECK(NoCompletion(LINES(SV_LIT("const char *s = \"ret\";")), 0, 20));
    CHECK(NoCompletion(LINES(SV_LIT("// ret")), 0, 6));
    CHECK(NoCompletion(LINES(SV_LIT("")), 0, 4));
    CHECK(NoCompletion(LINES(SV_LIT("int value;")), 1, 4));
}

// --- Hover ------------------------------------------------------------

static void TestHover(void) {
    const Lines lines = LINES(SV_LIT("/** doc */"), SV_LIT("static int counter = 0;"),
                              SV_LIT("int f(void) { return counter; }"));
    CLspHoverResult info = CLspHover(lines, 2, 22);
    CHECK(info.found);
    CHECK(Contains(str_view(&info.text), "counter"));

    CLspHoverResult keyword = CLspHover(LINES(SV_LIT("static int x;")), 0, 2);
    CHECK(keyword.found);
    CHECK(Contains(str_view(&keyword.text), "storage class"));

    CLspHoverResult macro = CLspHover(LINES(SV_LIT("#define LIMIT 10"), SV_LIT("int x = LIMIT;")), 1, 9);
    CHECK(macro.found);
    CHECK(Contains(str_view(&macro.text), "#define LIMIT 10"));

    CLspHoverResult std_name =
        CLspHover(LINES(SV_LIT("#include <string.h>"), SV_LIT("void f(char *a) { strlen(a); }")), 1, 19);
    CHECK(std_name.found);
    CHECK(Contains(str_view(&std_name.text), "strlen"));
    CHECK(Contains(str_view(&std_name.text), "string.h"));

    CLspHoverResult member = CLspHover(
        LINES(SV_LIT("struct s { unsigned long hits; };"), SV_LIT("void f(struct s *p) { p->hits++; }")), 1,
        26);
    CHECK(member.found);
    CHECK(Contains(str_view(&member.text), "hits"));

    CLspHoverResult header = CLspHover(LINES(SV_LIT("#include <stdio.h>")), 0, 12);
    CHECK(header.found);
    CHECK(Contains(str_view(&header.text), "stdio.h"));

    // Nothing to say about a position that is not on a word at all.
    CLspHoverResult absent = CLspHover(LINES(SV_LIT("int x;")), 0, 6);
    CHECK(!absent.found);
    c_lsp_hover_free(&absent);
    c_lsp_hover_free(&header);
    c_lsp_hover_free(&member);
    c_lsp_hover_free(&std_name);
    c_lsp_hover_free(&macro);
    c_lsp_hover_free(&keyword);
    c_lsp_hover_free(&info);
}

// --- Symbols, folding, definition, references, signature --------------

static void TestSymbols(void) {
    const Lines lines =
        LINES(SV_LIT("#define LIMIT 10"), SV_LIT("typedef struct point { int x; int y; } point_t;"),
              SV_LIT("enum color { RED, GREEN };"), SV_LIT("static int counter;"),
              SV_LIT("int add(int a, int b) { return a + b; }"));
    CLspOutline symbols = CLspSymbols(lines);
    CHECK(HasSymbol(symbols, "LIMIT"));
    CHECK(HasSymbol(symbols, "point"));
    CHECK(HasSymbol(symbols, "x"));
    CHECK(HasSymbol(symbols, "color"));
    CHECK(HasSymbol(symbols, "RED"));
    CHECK(HasSymbol(symbols, "counter"));
    CHECK(HasSymbol(symbols, "add"));
    CHECK(FindSymbol(symbols, "add")->kind == 12);
    CHECK(FindSymbol(symbols, "x")->parent >= 0);
    CHECK(sv_eq_cstr(str_view(&symbols.items[FindSymbol(symbols, "x")->parent].name), "point"));
    CHECK(Contains(str_view(&FindSymbol(symbols, "add")->detail), "int add(int a, int b)"));

    // A typedef of an anonymous struct outlines under the typedef's own
    // name, which is the only name anyone will look for.
    CLspOutline anon = CLspSymbols(LINES(SV_LIT("typedef struct { int a; } thing_t;")));
    CHECK(HasSymbol(anon, "thing_t"));
    CHECK(HasSymbol(anon, "a"));
    c_lsp_outline_free(&anon);
    c_lsp_outline_free(&symbols);
}

static void TestFolds(void) {
    const Lines lines =
        LINES(SV_LIT("#include <stdio.h>"), SV_LIT("#include <stdlib.h>"), SV_LIT(""), SV_LIT("int f(void)"),
              SV_LIT("{"), SV_LIT("    if (1) {"), SV_LIT("        return 1;"), SV_LIT("    }"),
              SV_LIT("    return 0;"), SV_LIT("}"));
    CLspFoldRanges folds = CLspFolds(lines);
    bool imports = false;
    bool body = false;
    for (size_t i = 0; i < folds.len; ++i) {
        CLspFoldRange f = folds.items[i];
        if (f.kind == C_LSP_FOLD_IMPORTS && f.start == 0 && f.end == 1) imports = true;
        if (f.kind == C_LSP_FOLD_REGION && f.start == 4) body = true;
    }
    CHECK(imports);
    CHECK(body);

    CLspFoldRanges conditional = CLspFolds(LINES(SV_LIT("#ifdef A"), SV_LIT("int x;"), SV_LIT("#endif")));
    bool group = false;
    for (size_t i = 0; i < conditional.len; ++i) {
        CLspFoldRange f = conditional.items[i];
        if (f.start == 0 && f.end == 1) group = true;
    }
    CHECK(group);

    CLspFoldRanges comments = CLspFolds(LINES(SV_LIT("/* one"), SV_LIT("   two */"), SV_LIT("int x;")));
    bool comment = false;
    for (size_t i = 0; i < comments.len; ++i) {
        CLspFoldRange f = comments.items[i];
        if (f.kind == C_LSP_FOLD_COMMENT && f.start == 0 && f.end == 1) comment = true;
    }
    CHECK(comment);
    c_lsp_fold_ranges_free(&comments);
    c_lsp_fold_ranges_free(&conditional);
    c_lsp_fold_ranges_free(&folds);
}

static void TestDefinition(void) {
    const Lines lines =
        LINES(SV_LIT("static int helper(int a) { return a; }"), SV_LIT("int f(void) { return helper(1); }"));
    CLspDefinitionResult loc = CLspDefinition(lines, 1, 21, NoFiles());
    CHECK(loc.found);
    CHECK(loc.position.line == 0);
    CHECK(loc.path.len == 0);

    CLspDefinitionResult macro =
        CLspDefinition(LINES(SV_LIT("#define LIMIT 10"), SV_LIT("int x = LIMIT;")), 1, 9, NoFiles());
    CHECK(macro.found);
    CHECK(macro.position.line == 0);

    CLspDefinitionResult member =
        CLspDefinition(LINES(SV_LIT("struct s { int hits; };"), SV_LIT("void f(struct s *p) { p->hits++; }")),
                       1, 26, NoFiles());
    CHECK(member.found);
    CHECK(member.position.line == 0);

    CLspDefinitionResult absent = CLspDefinition(LINES(SV_LIT("int x;")), 0, 6, NoFiles());
    CHECK(!absent.found);
    c_lsp_definition_free(&absent);
    c_lsp_definition_free(&member);
    c_lsp_definition_free(&macro);
    c_lsp_definition_free(&loc);
}

static void TestReferences(void) {
    const Lines lines =
        LINES(SV_LIT("int f(void) {"), SV_LIT("  int count = 0;"), SV_LIT("  count++;"),
              SV_LIT("  return count;"), SV_LIT("}"), SV_LIT("int g(void) { int count = 1; return count; }"));
    CLspOccurrences refs = CLspReferences(lines, 1, 7);
    CHECK(refs.name.len != 0);
    CHECK(sv_eq_cstr(refs.name, "count"));
    // A local is renamed only inside its own function, so `g`'s own
    // `count` must not be in the list.
    CHECK(refs.spans.len == 3);
    CHECK(refs.spans.items[0].line == 1);
    CHECK(refs.spans.items[0].write);
    CHECK(refs.rename_blocked.len == 0);

    CLspOccurrences keyword = CLspReferences(LINES(SV_LIT("static int x;")), 0, 2);
    CHECK(keyword.rename_blocked.len != 0);

    CLspOccurrences std_name =
        CLspReferences(LINES(SV_LIT("#include <string.h>"), SV_LIT("void f(char *a) { strlen(a); }")), 1, 20);
    CHECK(std_name.rename_blocked.len != 0);
    c_lsp_occurrences_free(&std_name);
    c_lsp_occurrences_free(&keyword);
    c_lsp_occurrences_free(&refs);
}

static void TestSignatureHelp(void) {
    const Lines lines =
        LINES(SV_LIT("int add(int a, int b);"), SV_LIT("int f(void) { return add(1, "), SV_LIT("}"));
    CLspSignatureResult sig = CLspSignatureHelp(lines, 1, 28);
    CHECK(sig.found);
    CHECK(Contains(str_view(&sig.label), "add"));
    CHECK(sig.parameters.len == 2);
    CHECK(sig.active_parameter == 1);

    const Lines std_call =
        LINES(SV_LIT("#include <string.h>"), SV_LIT("void f(void *d, const void *s) { memcpy(d, s, "));
    CLspSignatureResult std_sig = CLspSignatureHelp(std_call, 1, 45);
    CHECK(std_sig.found);
    CHECK(Contains(str_view(&std_sig.label), "memcpy"));
    CHECK(std_sig.parameters.len == 3);
    CHECK(std_sig.active_parameter == 2);

    const Lines macro =
        LINES(SV_LIT("#define MIN(a, b) ((a) < (b) ? (a) : (b))"), SV_LIT("int f(void) { return MIN(1, "));
    CLspSignatureResult macro_sig = CLspSignatureHelp(macro, 1, 28);
    CHECK(macro_sig.found);
    CHECK(macro_sig.parameters.len == 2);

    CLspSignatureResult absent = CLspSignatureHelp(LINES(SV_LIT("int x = 1;")), 0, 9);
    CHECK(!absent.found);
    c_lsp_signature_result_free(&absent);
    c_lsp_signature_result_free(&macro_sig);
    c_lsp_signature_result_free(&std_sig);
    c_lsp_signature_result_free(&sig);
}

// --- Vocabulary -------------------------------------------------------

static void TestVocabulary(void) {
    CHECK(c_lsp_keyword_vocab().count != 0);
    CHECK(c_lsp_directive_vocab().count != 0);
    CHECK(kCStdHeaderCount != 0);
    CHECK(c_lsp_knows_header(SV_LIT("stdio.h")));
    CHECK(c_lsp_knows_header(SV_LIT("sys/socket.h")));
    CHECK(!c_lsp_knows_header(SV_LIT("mystery/thing.h")));
    CHECK(sv_eq_cstr(c_lsp_header_of(SV_LIT("printf")), "stdio.h"));
    CHECK(sv_eq_cstr(c_lsp_header_of(SV_LIT("malloc")), "stdlib.h"));
    CHECK(sv_eq_cstr(c_lsp_header_of(SV_LIT("size_t")), "stddef.h"));
    CHECK(c_lsp_header_of(SV_LIT("not_a_standard_name_at_all")).len == 0);
    CLspVocabEntry printf_entry;
    CHECK(c_lsp_lookup_standard_name(SV_LIT("printf"), &printf_entry));
    // The generated signature has the real parameters from the header.
    CHECK(strstr(printf_entry.detail, "const char *format") != NULL);
    CHECK(strstr(printf_entry.doc, "stdout") != NULL);
    CHECK(c_lsp_header_member_count(SV_LIT("stdio.h")) > 20);
    CHECK(c_lsp_header_member_count(SV_LIT("mystery/thing.h")) == 0);
}

static void TestKeywordPredicates(void) {
    CHECK(c_ast_keyword(SV_LIT("int")));
    CHECK(c_ast_keyword(SV_LIT("_Static_assert")));
    CHECK(c_ast_keyword(SV_LIT("__attribute__")));
    // These spellings must remain available for defines and enum constants.
    CHECK(!c_ast_keyword(SV_LIT("bool")));
    CHECK(!c_ast_keyword(SV_LIT("true")));
    CHECK(!c_ast_keyword(SV_LIT("static_assert")));
    CHECK(Parses(LINES(SV_LIT("typedef enum { false, true } bool;"), SV_LIT("bool b = true;"))));
    CHECK(c_ast_type_keyword(SV_LIT("unsigned")));
    CHECK(!c_ast_type_keyword(SV_LIT("return")));
    CHECK(c_ast_ident_start('_'));
    CHECK(!c_ast_ident_start('1'));
    CHECK(c_ast_ident_char('1'));
}

/**
 * @brief Runs every C language server check, aborting on the first failure.
 * @return 0 when every check passed
 */
int main(void) {
    TestTokenizerBasics();
    TestLineSplice();
    TestUnterminatedLiterals();
    TestNumberValidation();
    TestStrayCharacter();

    TestConditionalArmSelection();
    TestCplusplusGuardIsFalse();
    TestUnbalancedArmLosesToBalancedOne();
    TestHeaderGuardArmIsTaken();
    TestFileDefinedMacroSettlesCondition();
    TestPreprocessorStructureErrors();
    TestMacroRedefinition();

    TestDeclarationShapes();
    TestFunctionShapes();
    TestKandRDefinition();
    TestGnuExtensions();
    TestCastsAndCompoundLiterals();
    TestMacroShapedConstructs();
    TestTypedefAmbiguity();
    TestErrorRecovery();
    TestRecursionCap();
    TestSyntaxErrorMessages();

    TestUndeclaredName();
    TestUnusedVariable();
    TestUnusedStatic();
    TestRedefinition();
    TestLabels();
    TestDuplicates();
    TestShadowing();

    TestAssignInCondition();
    TestBitwisePrecedence();
    TestEmptyIfBody();
    TestStatementHasEffect();
    TestSelfAssignment();
    TestUnreachableCode();
    TestReturnChecks();
    TestCharacterConstants();
    TestFormatArgumentCount();
    TestNoSuchMember();
    TestLineLength();
    TestRealisticFileIsSilent();
    TestRealisticHeaderIsSilent();

    TestResolvedInclude();
    TestCompletionScope();
    TestCompletionKeywordsAndStandardNames();
    TestCompletionMembers();
    TestCompletionDirectives();
    TestCompletionTags();
    TestNoCompletionInStringsAndComments();
    TestHover();
    TestSymbols();
    TestFolds();
    TestDefinition();
    TestReferences();
    TestSignatureHelp();
    TestVocabulary();
    TestKeywordPredicates();

    printf("c_lsp_test: all checks passed\n");
    return 0;
}
