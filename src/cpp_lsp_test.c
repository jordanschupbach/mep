#include "base/fs.h"
#include "cpp_lsp_file_diagnostics.h"
#include "cpp_lsp_lookup.h"
#include "cpp_lsp_symbols.h"
#include "cpp_lsp_fold.h"
#include "cpp_lsp_navigation.h"
#include "cpp_lsp_signature.h"
#include "cpp_lsp_completion.h"
#include "cpp_lsp_hover.h"
#include "cpp_lsp_vocab.h"

#include <stdio.h>
#include <stdlib.h>

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}

#define CHECK(condition) check((condition), #condition, __LINE__)
#define COUNT(items) (sizeof(items) / sizeof((items)[0]))

static bool clean(const CppFrontendResult *front) {
    const CppLexError *error = front->lex.errors.len ? front->lex.errors.items :
                               front->preprocessed.errors.len ? front->preprocessed.errors.items :
                               front->parsed.errors.len ? front->parsed.errors.items : NULL;
    if (error) {
        fprintf(stderr, "  unexpected: %s at line %d: %s\n", error->code, error->start.line + 1,
                str_cstr(&error->message));
    }
    return !error;
}

static bool parses_cleanly(const StrView *lines, size_t count) {
    CppFrontendResult front = {0};
    cpp_frontend_parse(&front, lines, count, NULL);
    const bool result = clean(&front);
    cpp_frontend_free(&front);
    return result;
}

#define CHECK_PARSE(...) do { \
    const StrView lines[] = {__VA_ARGS__}; \
    CHECK(parses_cleanly(lines, COUNT(lines))); \
} while (0)

static CppDiagnosticRecords lint(const StrView *lines, size_t count, StrView file_name, int max_line_length) {
    const CppIndexOptions options = {.file_name = file_name};
    CppIndexData index = {0};
    cpp_index_build(&index, lines, count, &options);
    CppDiagnosticRecords records = cpp_lsp_collect_index_diagnostics(&index, lines, count, max_line_length, false, false);
    cpp_index_free(&index);
    return records;
}

static size_t count_code(const CppDiagnosticRecords *records, const char *code) {
    size_t count = 0;
    for (size_t i = 0; i < records->len; ++i) {
        if (sv_eq_cstr(str_view(&records->items[i].code), code)) ++count;
    }
    return count;
}

static size_t count_lint(const StrView *lines, size_t count, StrView file, int max_line_length, const char *code) {
    CppDiagnosticRecords records = lint(lines, count, file, max_line_length);
    const size_t matches = count_code(&records, code);
    cpp_lsp_free_diagnostics(&records);
    return matches;
}

static bool reports(const StrView *lines, size_t count, const char *code) {
    return count_lint(lines, count, SV_LIT("test.cpp"), 0, code) != 0;
}

#define CHECK_REPORTS(expected, code, ...) do { \
    const StrView lines[] = {__VA_ARGS__}; \
    CHECK(reports(lines, COUNT(lines), code) == (expected)); \
} while (0)

static void test_tokenizer(void) {
    {
        const StrView lines[] = {SV_LIT("const char *sql = R\"sql(SELECT \"x\" FROM t WHERE a > 1)sql\";"),
                                 SV_LIT("const char *json = R\"({\"a\": 1})\";")};
        CHECK(parses_cleanly(lines, COUNT(lines)));
        CppLexResult lex = cpp_lex(lines, COUNT(lines), true, false);
        CHECK(!lex.errors.len);
        bool found_raw = false;
        for (size_t i = 0; i < lex.tokens.len; ++i) {
            const CppLexToken *token = &lex.tokens.items[i];
            if (token->kind == CPP_LEX_STRING && sv_find(token->text, SV_LIT("SELECT"), 0) != SV_NPOS) found_raw = true;
        }
        CHECK(found_raw);
        cpp_lex_free(&lex);
    }
    {
        const StrView lines[] = {SV_LIT("const char *s = R\"(line one"), SV_LIT("// not a comment"),
                                 SV_LIT(")\";"), SV_LIT("int after = 1;")};
        CHECK(parses_cleanly(lines, COUNT(lines)));
        CppLexResult lex = cpp_lex(lines, COUNT(lines), false, true);
        CHECK(!lex.comments.len);
        cpp_lex_free(&lex);
    }
    CHECK_PARSE(SV_LIT("int a = 1'000'000;"), SV_LIT("double b = 1.5e-3;"), SV_LIT("auto c = 0xFFu;"),
                SV_LIT("auto d = 0b1010'1010;"), SV_LIT("char e = '\\'';"), SV_LIT("auto f = 42ms;"),
                SV_LIT("auto g = \"text\"sv;"));
    {
        const StrView lines[] = {SV_LIT("const char *s = \"one\\"), SV_LIT("two\";"),
                                 SV_LIT("// a comment continued \\"), SV_LIT("still comment"), SV_LIT("int after = 1;")};
        CppFrontendResult front = {0};
        cpp_frontend_parse(&front, lines, COUNT(lines), NULL);
        CHECK(clean(&front));
        CHECK(front.lex.comments.len == 1);
        cpp_frontend_free(&front);
    }
    {
        const StrView lines[] = {SV_LIT("const char *s = \"never closed;")};
        CppLexResult lex = cpp_lex(lines, COUNT(lines), true, false);
        CHECK(lex.errors.len == 1);
        CHECK(sv_eq_cstr(sv_from_cstr(lex.errors.items[0].code), "unterminated-string"));
        cpp_lex_free(&lex);
    }
    {
        const StrView lines[] = {SV_LIT("/* never closed"), SV_LIT("more text")};
        CppLexResult lex = cpp_lex(lines, COUNT(lines), true, false);
        CHECK(lex.errors.len == 1);
        CHECK(sv_eq_cstr(sv_from_cstr(lex.errors.items[0].code), "unterminated-comment"));
        cpp_lex_free(&lex);
    }
    CHECK_PARSE(SV_LIT("bool f(bool a, bool b) { return a and b or not a; }"));
}

static void test_preprocessor(void) {
    {
        const StrView lines[] = {SV_LIT("#if __cplusplus >= 201703L"), SV_LIT("int modern = 1;"), SV_LIT("#else"),
                                 SV_LIT("this line is not even C++"), SV_LIT("#endif")};
        CppFrontendResult front = {0};
        cpp_frontend_parse(&front, lines, COUNT(lines), NULL);
        CHECK(clean(&front));
        CHECK(front.line_count == COUNT(lines));
        CHECK(front.preprocessed.line_active[1]);
        CHECK(!front.preprocessed.line_active[3]);
        cpp_frontend_free(&front);
    }
    {
        const StrView lines[] = {SV_LIT("#ifdef MEP_FEATURE_X"), SV_LIT("int only_with_x = 1;"),
                                 SV_LIT("#endif"), SV_LIT("int always = 2;")};
        CppFrontendResult front = {0};
        cpp_frontend_parse(&front, lines, COUNT(lines), NULL);
        CHECK(clean(&front));
        CHECK(!front.preprocessed.line_active[1]);
        cpp_frontend_free(&front);
    }
    {
        const StrView lines[] = {SV_LIT("#define SIZE 8"), SV_LIT("#define JOIN(a, b) a##b"),
                                 SV_LIT("#define NAME(x) #x"), SV_LIT("int buffer[SIZE];"),
                                 SV_LIT("int JOIN(pre, fix) = 1;"), SV_LIT("const char *n = NAME(hello);")};
        CppFrontendResult front = {0};
        cpp_frontend_parse(&front, lines, COUNT(lines), NULL);
        CHECK(clean(&front));
        bool found_joined = false, found_string = false;
        for (size_t i = 0; i < front.preprocessed.tokens.len; ++i) {
            const CppLexToken *token = &front.preprocessed.tokens.items[i].lex;
            if (token->kind == CPP_LEX_IDENT && sv_eq_cstr(token->text, "prefix")) found_joined = true;
            if (token->kind == CPP_LEX_STRING && sv_eq_cstr(token->text, "\"hello\"")) found_string = true;
        }
        CHECK(found_joined);
        CHECK(found_string);
        cpp_frontend_free(&front);
    }
    CHECK_PARSE(SV_LIT("#define LOG(fmt, ...) Print(fmt, ##__VA_ARGS__)"), SV_LIT("void f() { LOG(\"x\"); }"));
    {
        const StrView lines[] = {SV_LIT("#define PICK(first, rest...) \\"), SV_LIT("first"),
                                 SV_LIT("#include <folder/a b.h>"), SV_LIT("#include \"other.h\""),
                                 SV_LIT("#"), SV_LIT("#pragma once")};
        CppFrontendResult front = {0};
        cpp_frontend_parse(&front, lines, COUNT(lines), NULL);
        CHECK(front.preprocessed.directives.len == 5);
        const CppPpDirective *dirs = front.preprocessed.directives.items;
        CHECK(dirs[0].function_like && dirs[0].variadic);
        CHECK(dirs[0].params.len == 2);
        CHECK(sv_eq_cstr(dirs[0].params.items[0], "first") && sv_eq_cstr(dirs[0].params.items[1], "rest"));
        CHECK(dirs[0].end_line == 1 && dirs[0].end.line == 1 && dirs[0].end.col == 5);
        CHECK(dirs[0].next - dirs[0].body_start == 1);
        CHECK(sv_eq_cstr(front.lex.tokens.items[dirs[0].body_start].text, "first"));
        CHECK(dirs[1].angled && sv_eq_cstr(str_view(&dirs[1].header), "folder/a b.h"));
        CHECK(!dirs[2].angled && sv_eq_cstr(str_view(&dirs[2].header), "other.h"));
        CHECK(dirs[3].kind == CPP_PP_NONE);
        CHECK(sv_eq_cstr(dirs[4].name, "once"));
        cpp_frontend_free(&front);
    }
    CHECK_PARSE(SV_LIT("#define BEGIN_NS namespace mep {"), SV_LIT("#define END_NS }"),
                SV_LIT("BEGIN_NS"), SV_LIT("int x = 1;"), SV_LIT("END_NS"));
    {
        const StrView lines[] = {SV_LIT("#define FEATURE 1"), SV_LIT("#if defined(FEATURE)"), SV_LIT("int live;"),
                                 SV_LIT("#elif defined(UNKNOWN)"), SV_LIT("int dead;"), SV_LIT("#else"),
                                 SV_LIT("int also_dead;"), SV_LIT("#endif")};
        CppFrontendResult front = {0};
        cpp_frontend_parse(&front, lines, COUNT(lines), NULL);
        CHECK(front.line_count == COUNT(lines));
        const bool *active = front.preprocessed.line_active;
        CHECK(active[2] && !active[4] && !active[6]);
        CHECK(front.preprocessed.directives.len == 5);
        const CppPpDirective *dirs = front.preprocessed.directives.items;
        CHECK(dirs[1].active && dirs[1].certain);
        CHECK(dirs[1].end_directive_line == 7);
        CHECK(!dirs[2].active && !dirs[2].certain);
        cpp_frontend_free(&front);
    }
    {
        const StrView open[] = {SV_LIT("#if 1"), SV_LIT("int x = 1;")};
        const StrView stray[] = {SV_LIT("#endif")};
        const StrView changed[] = {SV_LIT("#define X 1"), SV_LIT("#define X 2"), SV_LIT("int y = X;")};
        CHECK(reports(open, COUNT(open), "pp-unterminated-conditional"));
        CHECK(reports(stray, COUNT(stray), "pp-stray-conditional"));
        CHECK(reports(changed, COUNT(changed), "pp-macro-redefined"));
    }
    {
        const StrView defines[] = {SV_LIT("FEATURE=0"), SV_LIT("FEATURE=1"), SV_LIT("EMPTY="), SV_LIT("FLAG")};
        const CppFrontendOptions options = {.defines = defines, .define_count = COUNT(defines)};
        const StrView lines[] = {SV_LIT("#if FEATURE && defined(EMPTY) && FLAG"), SV_LIT("int before = FEATURE;"),
                                 SV_LIT("#undef FEATURE"), SV_LIT("#define FEATURE 2"), SV_LIT("int after = FEATURE;"),
                                 SV_LIT("#undef FEATURE"), SV_LIT("int final_value = FEATURE;"), SV_LIT("#endif")};
        CppFrontendResult front = {0};
        cpp_frontend_parse(&front, lines, COUNT(lines), &options);
        const StrView expected[] = {SV_LIT("1"), SV_LIT("2"), SV_LIT("FEATURE")};
        size_t count = 0;
        for (size_t i = 0; i < front.preprocessed.tokens.len; ++i) {
            const CppLexToken *token = &front.preprocessed.tokens.items[i].lex;
            if (token->kind != CPP_LEX_NUMBER && !sv_eq_cstr(token->text, "FEATURE")) continue;
            CHECK(count < COUNT(expected) && sv_eq(token->text, expected[count]));
            ++count;
        }
        CHECK(count == COUNT(expected));
        const StrMap *macros = &front.preprocessed.macros.entries;
        for (size_t i = 0; i < strmap_len(macros); ++i) {
            const CppPpMacro *macro = strmap_value_at(macros, i);
            CHECK(macro->predefined);
        }
        cpp_frontend_free(&front);
    }
    {
        const StrView same[] = {SV_LIT("#define X 1"), SV_LIT("#define X 1"), SV_LIT("int y = X;")};
        CHECK(!reports(same, COUNT(same), "pp-macro-redefined"));
        const StrView uncertain[] = {SV_LIT("#ifndef HAVE_ZLIB"), SV_LIT("#error needs zlib"), SV_LIT("#endif")};
        const StrView certain[] = {SV_LIT("#define A 1"), SV_LIT("#if A"), SV_LIT("#error must not be set"), SV_LIT("#endif")};
        CHECK(!reports(uncertain, COUNT(uncertain), "pp-error"));
        CHECK(reports(certain, COUNT(certain), "pp-error"));
    }
}

static void test_cyclic_base_lookup(void) {
    CppIndexData index = {0};
    cpp_index_append_scope(&index, CPP_SCOPE_FILE, -1, (StrView){0}, (CppPos){0}, (CppPos){0}, false, false);
    cpp_index_append_scope(&index, CPP_SCOPE_CLASS, -1, (StrView){0}, (CppPos){0}, (CppPos){0}, false, false);
    cpp_index_append_scope_id(&index.scopes.items[0].lists.bases, 1);
    cpp_index_append_scope_id(&index.scopes.items[1].lists.bases, 0);
    const CppSymbol inherited = {
        .name = str_from_cstr("inherited"), .scope = 1, .kind = CPP_SYMBOL_Variable, .child_scope = -1,
    };
    cpp_index_append_symbol(&index, inherited);
    CHECK(cpp_index_lookup_member(&index, 0, SV_LIT("inherited")) == 0);
    CHECK(cpp_index_lookup_member(&index, 0, SV_LIT("missing")) == -1);
    cpp_index_free(&index);
}

static void test_parser(void) {
    // Every one of these is real C++ that a person writes, and every one
    // of them is a shape an earlier version of this parser got wrong.
    CHECK_PARSE(SV_LIT("template <class T, class U = std::pair<T, T>>"), SV_LIT("struct Holder { T value; };"));
    CHECK_PARSE(SV_LIT("template <class... Args>"), SV_LIT("void call(Args &&...args) { f(std::forward<Args>(args)...); }"));
    CHECK_PARSE(SV_LIT("auto lambda = [&, x = 1](int n) mutable noexcept -> int { return n + x; };"));
    CHECK_PARSE(SV_LIT("void f() { for (const auto &[key, value] : map) { use(key, value); } }"));
    CHECK_PARSE(SV_LIT("void f() { if (auto it = m.find(k); it != m.end()) { use(it); } }"));
    CHECK_PARSE(SV_LIT("class A { public: virtual ~A() = default; A(const A &) = delete; };"));
    CHECK_PARSE(SV_LIT("struct P { int x = 0; P() : x(1) {} P(int v) : x(v) {} };"));
    CHECK_PARSE(SV_LIT("void (*callback)(int, const char *) = nullptr;"));
    CHECK_PARSE(SV_LIT("int Class::*member_pointer = &Class::field;"));
    CHECK_PARSE(SV_LIT("size_t const count = other;"));
    CHECK_PARSE(SV_LIT("std::vector<int> v(static_cast<size_t>(n) * 2, 0);"));
    CHECK_PARSE(SV_LIT("void f() { auto *p = new Node(next, &value); delete p; }"));
    CHECK_PARSE(SV_LIT("void f() { ::new (buffer) Widget(std::move(other)); }"));
    CHECK_PARSE(SV_LIT("template <class T> concept Addable = requires (T a, T b) { a + b; };"));
    CHECK_PARSE(SV_LIT("template <class T> requires Addable<T> T twice(T v) { return v + v; }"));
    CHECK_PARSE(SV_LIT("struct S { int a : 3; unsigned b : 5; };"));
    CHECK_PARSE(SV_LIT("enum class Color : unsigned char { Red = 1, Green, Blue };"));
    CHECK_PARSE(SV_LIT("extern \"C\" { int c_function(const char *name); }"));
    CHECK_PARSE(SV_LIT("namespace a::b::c { int x = 1; }"));
    CHECK_PARSE(SV_LIT("inline namespace v1 { int x = 1; }"));
    CHECK_PARSE(SV_LIT("using Callback = int (*)(const char *, void *);"));
    CHECK_PARSE(SV_LIT("void f() { switch (k) { case 1: [[fallthrough]]; case 2: g(); break; default: break; } }"));
    CHECK_PARSE(SV_LIT("[[nodiscard]] static inline constexpr int Answer() noexcept { return 42; }"));
    CHECK_PARSE(SV_LIT("void f() try { g(); } catch (const std::exception &e) { h(e); }"));
    CHECK_PARSE(SV_LIT("struct Base { virtual int f() const = 0; };"),
                         SV_LIT("struct Derived final : public Base { int f() const override { return 1; } };"));
    CHECK_PARSE(SV_LIT("auto f() -> decltype(auto) { return x; }"));
    CHECK_PARSE(SV_LIT("void f() { co_await task(); co_return; }"));
    CHECK_PARSE(SV_LIT("int x = a < b && c > d;"));
    CHECK_PARSE(SV_LIT("void f() { if (month < 1 || month > 12) return; }"));
    CHECK_PARSE(SV_LIT("std::map<std::string, std::vector<int>> table;"));
    CHECK_PARSE(SV_LIT("void f(const std::map<std::string, std::string> &macros, int depth = 0);"));
    CHECK_PARSE(SV_LIT("struct A { A &operator=(A &&other) noexcept; bool operator==(const A &) const; };"));
    CHECK_PARSE(SV_LIT("A::operator bool() const { return valid_; }"));
    CHECK_PARSE(SV_LIT("void f() { x = (Type *)ptr; y = (unsigned char)value; z = (T)~mask; }"));
    CHECK_PARSE(SV_LIT("struct timeval tv { 0, 20000 };"));
    CHECK_PARSE(SV_LIT("void f() { auto n = size_t{8} * 1024; }"));
    CHECK_PARSE(SV_LIT("template <class T> auto sum(T... values) { return (values + ...); }"));
    CHECK_PARSE(SV_LIT("void f() { std::sort(v.begin(), v.end(), [](int a, int b) { return a < b; }); }"));
    CHECK_PARSE(SV_LIT("MEP_EXPORT void api_function(int x);"));
    CHECK_PARSE(SV_LIT("class MEP_API Widget { public: Widget(); };"));
    CHECK_PARSE(SV_LIT("namespace std GLIBCXX_VISIBILITY(default) { int x; }"));
    CHECK_PARSE(SV_LIT("void f(const Locale &loc UNUSED_PARAM) { }"));
    CHECK_PARSE(SV_LIT("TEST_F(FixtureName, DoesTheThing) { EXPECT_EQ(1, 2); }"));
    CHECK_PARSE(SV_LIT("void f() { Q_UNUSED(x) return; }"));
    CHECK_PARSE(SV_LIT("struct S { int values[4] = {1, 2, 3, 4}; };"));
    CHECK_PARSE(SV_LIT("Point p = {.x = 1, .y = 2};"));
    CHECK_PARSE(SV_LIT("void f() { label: goto label; }"));
    CHECK_PARSE(SV_LIT("int f(int (*compare)(const void *, const void *));"));
    CHECK_PARSE(SV_LIT("void swap(int (&a)[4], int (&b)[4]);"));
    CHECK_PARSE(SV_LIT("template <class T> class Outer { class Inner { void f(); }; };"));
    CHECK_PARSE(SV_LIT("static_assert(sizeof(int) == 4, \"unexpected int size\");"),
                         SV_LIT("void f() { static_assert(true); }"));
}

// --- Syntax diagnostics -----------------------------------------------

static void test_syntax_diagnostics(void) {
    CHECK_REPORTS(true, "expected-semicolon", SV_LIT("int f() { return 1 }"));
    CHECK_REPORTS(true, "expected-paren", SV_LIT("void f( { }"));
    CHECK_REPORTS(true, "expected-brace", SV_LIT("class C { int x; "));
    CHECK_REPORTS(true, "stray-character", SV_LIT("int x = `backtick`;"));
    {
        // One syntax error per line, not a pile: a single missing
        // semicolon must not light up the whole file.
        const StrView lines[] = {SV_LIT("int a = 1"), SV_LIT("int b = 2;"), SV_LIT("int c = 3;"), SV_LIT("int d = 4;")};
        CppDiagnosticRecords diags = lint(lines, COUNT(lines), SV_LIT("test.cpp"), 0);
        CHECK(count_code(&diags, "expected-semicolon") == 1);
        cpp_lsp_free_diagnostics(&diags);
    }
    {
        // A file still being typed into keeps its symbols: the `if` above
        // the unfinished line is still in the outline.
        const StrView lines[] = {SV_LIT("void ready() { }"), SV_LIT("void typing() { auto x = compute("), SV_LIT("void after() { }")};
        CppOutlineSymbols symbols = {0};
        cpp_lsp_collect_symbols(lines, COUNT(lines), &symbols);
        bool found_ready = false;
        for (size_t i = 0; i < symbols.len; ++i) {
            if (sv_eq_cstr(str_view(&symbols.items[i].name), "ready")) found_ready = true;
        }
        CHECK(found_ready);
        cpp_lsp_outline_free(&symbols);
    }
}

// --- Binding hygiene --------------------------------------------------

static void test_unused_bindings(void) {
    CHECK_REPORTS(true, "unused-variable", SV_LIT("void f() { int unused_local = 3; }"));
    CHECK_REPORTS(false, "unused-variable", SV_LIT("void f() { int used = 3; g(used); }"));
    CHECK_REPORTS(false, "unused-variable",
                  SV_LIT("void f() { int counter = 0; counter++; use(counter); }"));
    // A read-modify-write is a read: a loop guard must not look unread.
    CHECK_REPORTS(false, "unused-variable",
                  SV_LIT("void f() { int guard = 0; while (guard++ < 10) { } }"));
    // The index of a subscript is read even when the subscript is
    // assigned to.
    CHECK_REPORTS(false, "unused-variable", SV_LIT("void f(int *out) { int idx = 2; out[idx] = 1; }"));
    // A class-typed local may be doing its work in its destructor.
    CHECK_REPORTS(false, "unused-variable",
                  SV_LIT("void f() { std::lock_guard<std::mutex> lock(mutex_); use(); }"));
    // Taking its address is a use.
    CHECK_REPORTS(false, "unused-variable", SV_LIT("void f() { int value = 0; g(&value); }"));
    CHECK_REPORTS(false, "unused-variable", SV_LIT("void f() { [[maybe_unused]] int value = 0; }"));
    // A parameter nobody reads is an interface, not a mistake.
    CHECK_REPORTS(false, "unused-variable", SV_LIT("void f(int unused_parameter) { }"));
    // A caught exception nobody reads is idiomatic.
    CHECK_REPORTS(false, "unused-variable",
                  SV_LIT("void f() { try { g(); } catch (const Error &e) { } }"));

    CHECK_REPORTS(true, "unused-function",
                  SV_LIT("namespace {"), SV_LIT("int Helper() { return 1; }"), SV_LIT("}"), SV_LIT("int main() { return 0; }"));
    CHECK_REPORTS(false, "unused-function",
                  SV_LIT("namespace {"), SV_LIT("int Helper() { return 1; }"), SV_LIT("}"), SV_LIT("int main() { return Helper(); }"));
    // A function used only by another function defined *above* it: the
    // second resolution pass is what makes this quiet.
    CHECK_REPORTS(false, "unused-function",
                  SV_LIT("namespace {"), SV_LIT("int Caller() { return Helper(); }"), SV_LIT("int Helper() { return 1; }"), SV_LIT("}"),
                    SV_LIT("int main() { return Caller(); }"));
    // An overload set: the check steps aside rather than guessing which
    // overload the call resolved to.
    CHECK_REPORTS(false, "unused-function",
                  SV_LIT("namespace {"), SV_LIT("int Convert(int v) { return v; }"), SV_LIT("int Convert(double v) { return 1; }"), SV_LIT("}"),
                    SV_LIT("int main() { return Convert(1); }"));
    // Not static: another translation unit may call it.
    CHECK_REPORTS(false, "unused-function",
                  SV_LIT("int Exported() { return 1; }"), SV_LIT("int main() { return 0; }"));
    CHECK_REPORTS(false, "unused-function", SV_LIT("int main() { return 0; }"));
}

static void test_shadowing(void) {
    CHECK_REPORTS(true, "shadowed-declaration",
                  SV_LIT("void f() { int value = 1; { int value = 2; use(value); } use(value); }"));
    // Sequential blocks are not nested: the same name twice is fine.
    CHECK_REPORTS(false, "shadowed-declaration",
                  SV_LIT("void f() { { int v = 1; use(v); } { int v = 2; use(v); } }"));
    // A local with the same name as a member or a global is a house style.
    CHECK_REPORTS(false, "shadowed-declaration",
                  SV_LIT("int value = 0;"), SV_LIT("void f() { int value = 1; use(value); }"));
    // A declaration further down the function does not shadow anything
    // above it -- a lambda parameter is not shadowed by what comes after.
    CHECK_REPORTS(false, "shadowed-declaration",
                  SV_LIT("void f() { auto cb = [](int v) { return v; }; int v = 1; use(cb, v); }"));
}

// --- Local idioms -----------------------------------------------------

static void test_idiom_diagnostics(void) {
    CHECK_REPORTS(true, "assignment-in-condition", SV_LIT("void f() { if (x = compute()) { g(); } }"));
    // The extra parentheses are how a person says they meant it.
    CHECK_REPORTS(false, "assignment-in-condition", SV_LIT("void f() { if ((x = compute())) { g(); } }"));
    CHECK_REPORTS(false, "assignment-in-condition", SV_LIT("void f() { if (x == compute()) { g(); } }"));

    CHECK_REPORTS(true, "empty-body", SV_LIT("void f() { if (ready); { g(); } }"));
    CHECK_REPORTS(false, "empty-body", SV_LIT("void f() { if (ready) { } }"));
    CHECK_REPORTS(false, "empty-body", SV_LIT("void f() { for (; done();); }"));

    CHECK_REPORTS(true, "self-assignment", SV_LIT("void f() { count = count; }"));
    CHECK_REPORTS(false, "self-assignment", SV_LIT("void f() { count = other.count; }"));

    CHECK_REPORTS(true, "duplicate-condition",
                  SV_LIT("void f() { if (a == 1) { g(); } else if (a == 1) { h(); } }"));
    CHECK_REPORTS(false, "duplicate-condition",
                  SV_LIT("void f() { if (a == 1) { g(); } else if (a == 2) { h(); } }"));
    // Two calls are not known to be the same thing twice.
    CHECK_REPORTS(false, "duplicate-condition",
                  SV_LIT("void f() { if (next()) { g(); } else if (next()) { h(); } }"));

    CHECK_REPORTS(true, "unreachable-code", SV_LIT("int f() { return 1; g(); }"));
    CHECK_REPORTS(false, "unreachable-code", SV_LIT("int f() { return 1; }"));
    // A label or a case after a `return` is reachable from elsewhere.
    CHECK_REPORTS(false, "unreachable-code",
                  SV_LIT("int f() { switch (k) { case 1: return 1; case 2: return 2; } return 0; }"));

    CHECK_REPORTS(true, "expression-has-no-effect", SV_LIT("void f() { a == b; }"));
    CHECK_REPORTS(false, "expression-has-no-effect", SV_LIT("void f() { a = b; }"));
    CHECK_REPORTS(false, "expression-has-no-effect", SV_LIT("void f() { compute() == expected; }"));
    CHECK_REPORTS(false, "expression-has-no-effect", SV_LIT("void f() { out << a << b; }"));
}

// --- Class-shaped mistakes --------------------------------------------

static void test_class_diagnostics(void) {
    CHECK_REPORTS(true, "non-virtual-destructor",
                  SV_LIT("class Base { public: virtual void f(); void g(); };"));
    CHECK_REPORTS(false, "non-virtual-destructor",
                  SV_LIT("class Base { public: virtual ~Base(); virtual void f(); };"));
    CHECK_REPORTS(false, "non-virtual-destructor",
                  SV_LIT("class Base { public: virtual ~Base() = default; virtual void f() = 0; };"));
    // A class with no virtual functions needs no virtual destructor.
    CHECK_REPORTS(false, "non-virtual-destructor", SV_LIT("class Value { public: void f(); };"));
    // A derived class inherits its base's destructor, which this server
    // cannot see -- so it says nothing.
    CHECK_REPORTS(false, "non-virtual-destructor", SV_LIT("class D : public B { public: virtual void f(); };"));
    // A protected destructor is the other correct answer.
    CHECK_REPORTS(false, "non-virtual-destructor",
                  SV_LIT("class Base { public: virtual void f(); protected: ~Base(); };"));

    CHECK_REPORTS(true, "member-init-order",
                  SV_LIT("struct S {"), SV_LIT("  int a = 0;"), SV_LIT("  int b = 0;"), SV_LIT("  S() : b(1), a(2) {}"), SV_LIT("};"));
    CHECK_REPORTS(false, "member-init-order",
                  SV_LIT("struct S {"), SV_LIT("  int a = 0;"), SV_LIT("  int b = 0;"), SV_LIT("  S() : a(1), b(2) {}"), SV_LIT("};"));
    // A base class initializer comes first and is not a field.
    CHECK_REPORTS(false, "member-init-order",
                  SV_LIT("struct S : Base {"), SV_LIT("  int a = 0;"), SV_LIT("  S() : Base(), a(1) {}"), SV_LIT("};"));
}

// --- Name checks ------------------------------------------------------

static void test_name_diagnostics(void) {
    {
        // A self-contained file: the check is on, and the typo is caught.
        const StrView lines[] = {SV_LIT("int Helper(int x) { return x; }"), SV_LIT("int main() { return Helpr(1); }")};
        CHECK(reports(lines, COUNT(lines), "undefined-name"));
        CppDiagnosticRecords diags = lint(lines, COUNT(lines), SV_LIT("test.cpp"), 0);
        bool suggested = false;
        for (size_t i = 0; i < diags.len; ++i) {
            const CppDiagnosticRecord *entry = &diags.items[i];
            if (sv_eq_cstr(str_view(&entry->code), "undefined-name") &&
                sv_find(str_view(&entry->message), SV_LIT("Helper"), 0) != SV_NPOS) suggested = true;
        }
        CHECK(suggested);
        cpp_lsp_free_diagnostics(&diags);
    }
    // Standard names are known without reading a header.
    CHECK_REPORTS(false, "undefined-name",
                  SV_LIT("#include <vector>"), SV_LIT("std::vector<int> make() { return std::vector<int>(); }"));
    // A header this server could not read switches the check off: every
    // name in the file could have come from it.
    CHECK_REPORTS(false, "undefined-name",
                  SV_LIT("#include \"somewhere/unknown.h\""), SV_LIT("int main() { return Mystery(1); }"));
    // So does `using namespace` of a namespace this file does not define.
    CHECK_REPORTS(false, "undefined-name",
                  SV_LIT("using namespace elsewhere;"), SV_LIT("int main() { return Mystery(1); }"));
    // And so does a file that does not parse cleanly: mid-edit is exactly
    // when an invented "undefined name" is worst.
    CHECK_REPORTS(false, "undefined-name", SV_LIT("int main() { auto x = Mystery("), SV_LIT("}"));
    // Six unplaceable names is what a file built on something invisible
    // looks like from the inside; the check stands down rather than
    // reporting them one by one.
    CHECK_REPORTS(false, "undefined-name",
                  SV_LIT("int main() { return A1() + A2() + A3() + A4() + A5() + A6() + A7(); }"));
    // A macro is a name too.
    CHECK_REPORTS(false, "undefined-name",
                  SV_LIT("#define VALUE 3"), SV_LIT("int main() { return VALUE; }"));
    // A member function's body sees members declared below it.
    CHECK_REPORTS(false, "undefined-name",
                  SV_LIT("struct S { int f() { return field_; } int field_ = 0; };"), SV_LIT("int main() { S s; return s.f(); }"));

    {
        const StrView lines[] = {SV_LIT("struct Point { int x = 0; int y = 0; };"),
                             SV_LIT("int main() { Point p; return p.z; }")};
        CHECK(reports(lines, COUNT(lines), "no-such-member"));
    }
    CHECK_REPORTS(false, "no-such-member",
                  SV_LIT("struct Point { int x = 0; int y = 0; };"), SV_LIT("int main() { Point p; return p.x; }"));
    // A class with a base this server cannot see may have the member.
    CHECK_REPORTS(false, "no-such-member",
                  SV_LIT("struct Point : Unknown { int x = 0; };"), SV_LIT("int main() { Point p; return p.z; }"));
    // A type from outside this file: nothing is known about its members.
    CHECK_REPORTS(false, "no-such-member", SV_LIT("int main() { Mystery m; return m.anything; }"));

    CHECK_REPORTS(true, "wrong-argument-count",
                  SV_LIT("int add(int a, int b) { return a + b; }"), SV_LIT("int main() { return add(1); }"));
    CHECK_REPORTS(false, "wrong-argument-count",
                  SV_LIT("int add(int a, int b) { return a + b; }"), SV_LIT("int main() { return add(1, 2); }"));
    CHECK_REPORTS(false, "wrong-argument-count",
                  SV_LIT("int add(int a, int b = 2) { return a + b; }"), SV_LIT("int main() { return add(1); }"));
    CHECK_REPORTS(false, "wrong-argument-count",
                  SV_LIT("int now(void);"), SV_LIT("int main() { return now(); }"));
    CHECK_REPORTS(false, "wrong-argument-count",
                  SV_LIT("int sum(int count, ...);"), SV_LIT("int main() { return sum(2, 1, 1); }"));
    // An overload set: say nothing.
    CHECK_REPORTS(false, "wrong-argument-count",
                  SV_LIT("int f(int a) { return a; }"), SV_LIT("int f(int a, int b) { return a + b; }"),
                    SV_LIT("int main() { return f(1, 2); }"));
    // A template's parameter list is not something to count against.
    CHECK_REPORTS(false, "wrong-argument-count",
                  SV_LIT("template <class... T> int f(T... v) { return 0; }"), SV_LIT("int main() { return f(1, 2, 3); }"));
}

// --- Header-shaped checks ---------------------------------------------

static void test_header_checks(void) {
    const StrView header = SV_LIT("widget.h");
    {
        const StrView lines[] = {SV_LIT("class Widget { public: void f(); };")};
        CHECK(count_lint(lines, COUNT(lines), header, 0, "missing-include-guard") != 0);
    }
    {
        const StrView lines[] = {SV_LIT("#pragma once"), SV_LIT("class Widget { public: void f(); };")};
        CHECK(count_lint(lines, COUNT(lines), header, 0, "missing-include-guard") == 0);
    }
    {
        const StrView lines[] = {SV_LIT("#ifndef WIDGET_H"), SV_LIT("#define WIDGET_H"), SV_LIT("class Widget { public: void f(); };"),
                             SV_LIT("#endif")};
        CHECK(count_lint(lines, COUNT(lines), header, 0, "missing-include-guard") == 0);
    }
    {
        const StrView lines[] = {SV_LIT("#pragma once"), SV_LIT("using namespace std;"), SV_LIT("class Widget { };")};
        CHECK(count_lint(lines, COUNT(lines), header, 0, "using-namespace-in-header") != 0);
    }
    {
        // In a .cpp file, `using namespace` is the author's own business.
        const StrView lines[] = {SV_LIT("using namespace std;"), SV_LIT("class Widget { };")};
        CHECK(count_lint(lines, COUNT(lines), SV_LIT("test.cpp"), 0, "using-namespace-in-header") == 0);
    }
    {
        const StrView lines[] = {SV_LIT("int x = 1;"), SV_LIT("int this_line_is_far_too_long_for_the_limit = 2;")};
        CHECK(count_lint(lines, COUNT(lines), SV_LIT("test.cpp"), 20, "line-too-long") == 1);
        CHECK(count_lint(lines, COUNT(lines), SV_LIT("test.cpp"), 0, "line-too-long") == 0);
    }
    {
        // Calibrated to the document: `NULL` is only worth mentioning in
        // a file that uses `nullptr` elsewhere.
        const StrView mixed[] = {SV_LIT("void *a = nullptr;"), SV_LIT("void *b = NULL;")};
        CHECK(count_lint(mixed, COUNT(mixed), SV_LIT("test.cpp"), 0, "prefer-nullptr") != 0);
        const StrView old_style[] = {SV_LIT("void *a = NULL;"), SV_LIT("void *b = NULL;")};
        CHECK(count_lint(old_style, COUNT(old_style), SV_LIT("test.cpp"), 0, "prefer-nullptr") == 0);
    }
}

static void test_realistic_file_is_quiet(void) {
    // The whole point, in one test: ordinary, well-written C++ produces
    // nothing at all. Every line here is a shape that made an earlier
    // version of this server speak up when it should not have.
    const StrView lines[] = {
        SV_LIT("#include <algorithm>"),
        SV_LIT("#include <string>"),
        SV_LIT("#include <vector>"),
        SV_LIT(""),
        SV_LIT("namespace mep {"),
        SV_LIT("namespace {"),
        SV_LIT(""),
        SV_LIT("/// Returns the index of the widest entry, or -1 when there is none."),
        SV_LIT("int WidestIndex(const std::vector<std::string> &entries) {"),
        SV_LIT("    int best = -1;"),
        SV_LIT("    size_t best_width = 0;"),
        SV_LIT("    for (size_t i = 0; i < entries.size(); i++) {"),
        SV_LIT("        if (entries[i].size() > best_width) {"),
        SV_LIT("            best_width = entries[i].size();"),
        SV_LIT("            best = static_cast<int>(i);"),
        SV_LIT("        }"),
        SV_LIT("    }"),
        SV_LIT("    return best;"),
        SV_LIT("}"),
        SV_LIT(""),
        SV_LIT("}  // namespace"),
        SV_LIT(""),
        SV_LIT("class Table {"),
        SV_LIT("public:"),
        SV_LIT("    explicit Table(std::vector<std::string> rows) : rows_(std::move(rows)) {}"),
        SV_LIT("    virtual ~Table() = default;"),
        SV_LIT(""),
        SV_LIT("    /// The widest row, or an empty string."),
        SV_LIT("    std::string Widest() const {"),
        SV_LIT("        const int index = WidestIndex(rows_);"),
        SV_LIT("        if (index < 0) return std::string();"),
        SV_LIT("        return rows_[static_cast<size_t>(index)];"),
        SV_LIT("    }"),
        SV_LIT(""),
        SV_LIT("    void Sort() { std::sort(rows_.begin(), rows_.end()); }"),
        SV_LIT("    size_t Count() const { return rows_.size(); }"),
        SV_LIT(""),
        SV_LIT("private:"),
        SV_LIT("    std::vector<std::string> rows_;"),
        SV_LIT("};"),
        SV_LIT(""),
        SV_LIT("int Run(const std::vector<std::string> &input) {"),
        SV_LIT("    Table table(input);"),
        SV_LIT("    table.Sort();"),
        SV_LIT("    const std::string widest = table.Widest();"),
        SV_LIT("    return widest.empty() ? 0 : static_cast<int>(table.Count());"),
        SV_LIT("}"),
        SV_LIT(""),
        SV_LIT("}  // namespace mep"),
    };
    CHECK(parses_cleanly(lines, COUNT(lines)));
    CppDiagnosticRecords records = lint(lines, COUNT(lines), SV_LIT("test.cpp"), 0);
    for (size_t i = 0; i < records.len; ++i) {
        const CppDiagnosticRecord *record = &records.items[i];
        fprintf(stderr, "  unexpected diagnostic: %s at %d:%d %s\n", str_cstr(&record->code),
                record->pos.line + 1, record->pos.col + 1, str_cstr(&record->message));
    }
    CHECK(!records.len);
    cpp_lsp_free_diagnostics(&records);
}

static CppLspRefResult references_at(const StrView *lines, size_t count, int line, int col) {
    CppIndexData index = {0};
    cpp_index_build(&index, lines, count, NULL);
    CppLspRefResult result = cpp_index_references_at(&index, lines[line], line, col, NULL);
    cpp_index_free(&index);
    return result;
}

static CppIndexSignature signature_at(const StrView *lines, size_t count, int line, int col) {
    CppIndexData index = {0};
    cpp_index_build(&index, lines, count, NULL);
    CppIndexSignature result = cpp_index_signature_at(&index, lines, count, line, col);
    cpp_index_free(&index);
    return result;
}

static void test_symbols(void) {
    const StrView lines[] = {SV_LIT("#define LIMIT 4"),
                         SV_LIT("namespace mep {"),
                         SV_LIT("enum class Mode { Read, Write };"),
                         SV_LIT("struct Pane {"),
                         SV_LIT("  int width = 0;"),
                         SV_LIT("  void Draw(int index);"),
                         SV_LIT("};"),
                         SV_LIT("void Pane::Draw(int index) { }"),
                         SV_LIT("int global_count = 0;"),
                         SV_LIT("}")};
    CppOutlineSymbols symbols = {0};
    cpp_lsp_collect_symbols(lines, COUNT(lines), &symbols);
    bool has_namespace = false;
    bool has_enum = false;
    bool has_enumerator = false;
    bool has_struct = false;
    bool has_field = false;
    bool has_method = false;
    bool has_macro = false;
    int pane_index = -1;
    for (size_t i = 0; i < symbols.len; i++) {
        const CppOutlineSymbol *symbol = &symbols.items[i];
        if (sv_eq_cstr(str_view(&symbol->name), "mep") && symbol->kind == 3) has_namespace = true;
        if (sv_eq_cstr(str_view(&symbol->name), "Mode") && symbol->kind == 10) has_enum = true;
        if (sv_eq_cstr(str_view(&symbol->name), "Read") && symbol->kind == 22) has_enumerator = true;
        if (sv_eq_cstr(str_view(&symbol->name), "Pane") && symbol->kind == 23) {
            has_struct = true;
            pane_index = (int)i;
        }
        if (sv_eq_cstr(str_view(&symbol->name), "width") && symbol->kind == 8) has_field = true;
        if (sv_eq_cstr(str_view(&symbol->name), "Draw")) has_method = true;
        if (sv_eq_cstr(str_view(&symbol->name), "LIMIT")) has_macro = true;
    }
    CHECK(has_namespace);
    CHECK(has_enum);
    CHECK(has_enumerator);
    CHECK(has_struct);
    CHECK(has_field);
    CHECK(has_method);
    CHECK(has_macro);
    // The field is nested under the struct, not left at the top level.
    bool field_nested = false;
    for (size_t i = 0; i < symbols.len; ++i) {
        const CppOutlineSymbol *symbol = &symbols.items[i];
        if (sv_eq_cstr(str_view(&symbol->name), "width") && symbol->parent == pane_index) field_nested = true;
    }
    CHECK(field_nested);
    cpp_lsp_outline_free(&symbols);
    const StrView ordered_lines[] = {SV_LIT("#define ZIP 1"), SV_LIT("namespace outer {"),
                                        SV_LIT("struct Inner { int field; };"), SV_LIT("}"), SV_LIT("#define ALPHA 2"),
                                        SV_LIT("int first, second;")};
    CppOutlineSymbols ordered = {0};
    cpp_lsp_collect_symbols(ordered_lines, COUNT(ordered_lines), &ordered);
    CHECK(ordered.len == 7);
    CHECK(sv_eq_cstr(str_view(&ordered.items[0].name), "ZIP") && ordered.items[0].parent == -1);
    CHECK(sv_eq_cstr(str_view(&ordered.items[1].name), "outer") && ordered.items[1].parent == -1);
    CHECK(sv_eq_cstr(str_view(&ordered.items[2].name), "Inner") && ordered.items[2].parent == 1);
    CHECK(sv_eq_cstr(str_view(&ordered.items[3].name), "field") && ordered.items[3].parent == 2);
    CHECK(sv_eq_cstr(str_view(&ordered.items[4].name), "ALPHA") && ordered.items[4].parent == -1);
    CHECK(sv_eq_cstr(str_view(&ordered.items[5].name), "first") && ordered.items[5].parent == -1);
    CHECK(sv_eq_cstr(str_view(&ordered.items[6].name), "second") && ordered.items[6].parent == -1);
    cpp_lsp_outline_free(&ordered);
    const StrView empty[] = {SV_LIT("")};
    cpp_lsp_collect_symbols(empty, COUNT(empty), &ordered);
    CHECK(!ordered.len);
    cpp_lsp_outline_free(&ordered);
}

// --- Folding ----------------------------------------------------------

static void test_folding(void) {
    {
        const StrView lines[] = {SV_LIT("void f() {"), SV_LIT("  int x = 1;"), SV_LIT("  if (x) {"), SV_LIT("    g();"), SV_LIT("  }"), SV_LIT("}")};
        CppFoldRanges folds = {0};
        cpp_lsp_folds(lines, COUNT(lines), &folds);
        bool has_function = false;
        bool has_if = false;
        for (size_t i = 0; i < folds.len; ++i) {
            const CppFoldRange *fold = &folds.items[i];
            if (fold->start_line == 0 && fold->end_line == 5) has_function = true;
            if (fold->start_line == 2 && fold->end_line == 4) has_if = true;
        }
        CHECK(has_function);
        CHECK(has_if);
        cpp_lsp_folds_free(&folds);
    }
    {
        const StrView lines[] = {SV_LIT("// one"), SV_LIT("// two"), SV_LIT("// three"), SV_LIT("int x = 1;")};
        CppFoldRanges folds = {0};
        cpp_lsp_folds(lines, COUNT(lines), &folds);
        bool has_comment = false;
        for (size_t i = 0; i < folds.len; ++i) {
            const CppFoldRange *fold = &folds.items[i];
            if (sv_eq_cstr(sv_from_cstr(fold->kind), "comment") && fold->start_line == 0 && fold->end_line == 2) has_comment = true;
        }
        CHECK(has_comment);
        cpp_lsp_folds_free(&folds);
    }
    {
        const StrView lines[] = {SV_LIT("#include <a>"), SV_LIT("#include <b>"), SV_LIT("#include <c>"), SV_LIT("int x = 1;")};
        CppFoldRanges folds = {0};
        cpp_lsp_folds(lines, COUNT(lines), &folds);
        bool has_imports = false;
        for (size_t i = 0; i < folds.len; ++i) {
            const CppFoldRange *fold = &folds.items[i];
            if (sv_eq_cstr(sv_from_cstr(fold->kind), "imports") && fold->start_line == 0 && fold->end_line == 2) has_imports = true;
        }
        CHECK(has_imports);
        cpp_lsp_folds_free(&folds);
    }
    {
        const StrView lines[] = {SV_LIT("#if defined(A)"), SV_LIT("int x = 1;"), SV_LIT("#else"), SV_LIT("int x = 2;"), SV_LIT("#endif")};
        CppFoldRanges folds = {0};
        cpp_lsp_folds(lines, COUNT(lines), &folds);
        bool has_region = false;
        for (size_t i = 0; i < folds.len; ++i) {
            const CppFoldRange *fold = &folds.items[i];
            if (sv_eq_cstr(sv_from_cstr(fold->kind), "region") && fold->start_line == 0 && fold->end_line == 4) has_region = true;
        }
        CHECK(has_region);
        cpp_lsp_folds_free(&folds);
    }
}

// --- Definition -------------------------------------------------------

static void test_definition(void) {
    {
        const StrView lines[] = {SV_LIT("int Helper(int x) { return x; }"), SV_LIT("int main() { return Helper(1); }")};
        CppIndexData index = {0};
        cpp_index_build(&index, lines, COUNT(lines), NULL);
        const CppIndexLocation location = cpp_index_definition_at(&index, lines, COUNT(lines), 1, 20);
        CHECK(location.found);
        CHECK(!location.path.len);
        CHECK(location.line == 0);
        cpp_index_free(&index);
    }
    {
        // A declaration and a definition: the definition wins.
        const StrView lines[] = {SV_LIT("void Draw(int index);"), SV_LIT("void f() { Draw(1); }"), SV_LIT("void Draw(int index) { }")};
        CppIndexData index = {0};
        cpp_index_build(&index, lines, COUNT(lines), NULL);
        const CppIndexLocation location = cpp_index_definition_at(&index, lines, COUNT(lines), 1, 12);
        CHECK(location.found);
        CHECK(location.line == 2);
        cpp_index_free(&index);
    }
    {
        const StrView lines[] = {SV_LIT("void f() { int local = 1; use(local); }")};
        CppIndexData index = {0};
        cpp_index_build(&index, lines, COUNT(lines), NULL);
        const CppIndexLocation location = cpp_index_definition_at(&index, lines, COUNT(lines), 0, 30);
        CHECK(location.found);
        CHECK(location.col == 15);
        cpp_index_free(&index);
    }
    {
        const StrView lines[] = {SV_LIT("#define LIMIT 4"), SV_LIT("int a[LIMIT];")};
        CppIndexData index = {0};
        cpp_index_build(&index, lines, COUNT(lines), NULL);
        const CppIndexLocation location = cpp_index_definition_at(&index, lines, COUNT(lines), 1, 7);
        CHECK(location.found);
        CHECK(location.line == 0);
        cpp_index_free(&index);
    }
    {
        const StrView lines[] = {SV_LIT("int x = 1;  ")};
        CppIndexData index = {0};
        cpp_index_build(&index, lines, COUNT(lines), NULL);
        CHECK(!cpp_index_definition_at(&index, lines, COUNT(lines), 0, 12).found);
        cpp_index_free(&index);
    }
}

// --- References -------------------------------------------------------

static void test_references(void) {
    {
        const StrView lines[] = {SV_LIT("void f() {"), SV_LIT("  int count = 0;"), SV_LIT("  count = count + 1;"), SV_LIT("  use(count);"), SV_LIT("}")};
        CppLspRefResult refs = references_at(lines, COUNT(lines), 1, 6);
        CHECK(sv_eq_cstr(str_view(&refs.name), "count"));
        CHECK(refs.ranges.len == 4);
        CHECK(refs.ranges.items[0].line == 1);
        CHECK(refs.ranges.items[0].is_write);
        CHECK(!refs.blocked_reason.len);
        cpp_lsp_reference_result_free(&refs);
    }
    {
        // Two locals of the same name in sibling scopes are two different
        // things, and renaming one must not touch the other.
        const StrView lines[] = {SV_LIT("void f() { { int v = 1; use(v); } { int v = 2; use(v); } }")};
        CppLspRefResult refs = references_at(lines, COUNT(lines), 0, 17);
        CHECK(refs.ranges.len == 2);
        cpp_lsp_reference_result_free(&refs);
    }
    {
        const StrView lines[] = {SV_LIT("#define LIMIT 4"), SV_LIT("int a[LIMIT];"), SV_LIT("int b[LIMIT];")};
        CppLspRefResult refs = references_at(lines, COUNT(lines), 1, 7);
        CHECK(refs.ranges.len == 3);
        cpp_lsp_reference_result_free(&refs);
    }
    const StrView lines[] = {SV_LIT("int x = 1;  ")};
    CppLspRefResult refs = references_at(lines, COUNT(lines), 0, 12);
    CHECK(!refs.ranges.len);
    cpp_lsp_reference_result_free(&refs);
}

// --- Signature help ---------------------------------------------------

static void test_signature_help(void) {
    {
        const StrView lines[] = {SV_LIT("void Connect(const char *host, int port, bool secure);"),
                             SV_LIT("void f() { Connect(\"localhost\", 80, true); }")};
        CppIndexSignature first = signature_at(lines, COUNT(lines), 1, 19);
        CHECK(first.found);
        CHECK(sv_find(str_view(&first.label), SV_LIT("Connect("), 0) != SV_NPOS);
        CHECK(first.params.len == 3);
        CHECK(first.active_param == 0);
        CppIndexSignature second = signature_at(lines, COUNT(lines), 1, 33);
        CHECK(second.found);
        CHECK(second.active_param == 1);
        CppIndexSignature third = signature_at(lines, COUNT(lines), 1, 37);
        CHECK(third.found);
        CHECK(third.active_param == 2);
        cpp_index_free_signature(&first);
        cpp_index_free_signature(&second);
        cpp_index_free_signature(&third);
    }
    {
        // A nested call: the signature is the inner one.
        const StrView lines[] = {SV_LIT("int Outer(int a);"), SV_LIT("int Inner(int b, int c);"), SV_LIT("void f() { Outer(Inner(1, 2)); }")};
        CppIndexSignature signature = signature_at(lines, COUNT(lines), 2, 26);
        CHECK(signature.found);
        CHECK(sv_find(str_view(&signature.label), SV_LIT("Inner"), 0) != SV_NPOS);
        CHECK(signature.active_param == 1);
        cpp_index_free_signature(&signature);
    }
    {
        const StrView lines[] = {SV_LIT("/// Connects to a host."), SV_LIT("void Connect(const char *host);"),
                             SV_LIT("void f() { Connect(\"x\"); }")};
        CppIndexSignature signature = signature_at(lines, COUNT(lines), 2, 19);
        CHECK(signature.found);
        CHECK(sv_find(str_view(&signature.documentation), SV_LIT("Connects to a host."), 0) != SV_NPOS);
        cpp_index_free_signature(&signature);
    }
    {
        // Qualified calls, through a namespace alias, and member calls on a known type.
        const StrView lines[] = {SV_LIT("namespace lib { double Mix(double a, double b); }"),
                             SV_LIT("namespace dm = lib;"),
                             SV_LIT("struct Box { int Area(int w, int h) const; };"),
                             SV_LIT("void f() { Box b; dm::Mix(1, b.Area(2, 3)); }")};
        CppIndexSignature qualified = signature_at(lines, COUNT(lines), 3, 29);
        CHECK(qualified.found);
        CHECK(sv_find(str_view(&qualified.label), SV_LIT("Mix("), 0) != SV_NPOS);
        CHECK(qualified.active_param == 1);
        CppIndexSignature member = signature_at(lines, COUNT(lines), 3, 39);
        CHECK(member.found);
        CHECK(sv_find(str_view(&member.label), SV_LIT("Area("), 0) != SV_NPOS);
        CHECK(member.active_param == 1);
        cpp_index_free_signature(&qualified);
        cpp_index_free_signature(&member);
    }
    {
        // Constructors: as an expression, in a declaration being typed, and qualified.
        const StrView lines[] = {SV_LIT("namespace ns { struct V { V(double d, int n); }; }"),
                             SV_LIT("void f() {"),
                             SV_LIT("  auto a = ns::V("),
                             SV_LIT("  ns::V v(1.0, "),
                             SV_LIT("}")};
        CppIndexSignature expr = signature_at(lines, COUNT(lines), 2, 17);
        CHECK(expr.found);
        CHECK(sv_find(str_view(&expr.label), SV_LIT("V(double d, int n)"), 0) != SV_NPOS);
        CppIndexSignature decl = signature_at(lines, COUNT(lines), 3, 15);
        CHECK(decl.found);
        CHECK(sv_find(str_view(&decl.label), SV_LIT("V(double d, int n)"), 0) != SV_NPOS);
        CHECK(decl.active_param == 1);
        cpp_index_free_signature(&expr);
        cpp_index_free_signature(&decl);
    }
    {
        // Explicit template arguments, an auto-paired `)`, and overloads picked by arity.
        const StrView lines[] = {SV_LIT("template <class T> T Get(const char *name);"),
                             SV_LIT("int Pick(int a);"),
                             SV_LIT("int Pick(int a, int b, int c);"),
                             SV_LIT("void f() { Get<int>(); Pick(1, ); }")};
        CppIndexSignature templated = signature_at(lines, COUNT(lines), 3, 20);
        CHECK(templated.found);
        CHECK(sv_find(str_view(&templated.label), SV_LIT("Get("), 0) != SV_NPOS);
        CppIndexSignature overload = signature_at(lines, COUNT(lines), 3, 31);
        CHECK(overload.found);
        CHECK(overload.params.len == 3);
        CHECK(overload.active_param == 1);
        cpp_index_free_signature(&templated);
        cpp_index_free_signature(&overload);
    }
    {
        // The hint keeps the doc's summary and moves each @param onto its parameter.
        const StrView lines[] = {SV_LIT("/**"), SV_LIT(" * @brief Draws uniform values."), SV_LIT(" *"),
                             SV_LIT(" * Longer details that a typing hint should not show."),
                             SV_LIT(" * @param lower Inclusive lower bound."), SV_LIT(" * @param upper Exclusive upper bound."),
                             SV_LIT(" */"), SV_LIT("double Draw(double lower, double upper = 1.0);"), SV_LIT("void f() { Draw(0, ); }")};
        CppIndexSignature signature = signature_at(lines, COUNT(lines), 8, 19);
        CHECK(signature.found);
        CHECK(signature.active_param == 1);
        CHECK(sv_find(str_view(&signature.documentation), SV_LIT("Draws uniform values."), 0) != SV_NPOS);
        CHECK(sv_find(str_view(&signature.documentation), SV_LIT("Longer details"), 0) == SV_NPOS);
        CHECK(signature.param_docs.len == 2);
        CHECK(signature.param_docs.len == 2 && sv_eq_cstr(str_view(&signature.param_docs.items[0]), "Inclusive lower bound."));
        CHECK(signature.param_docs.len == 2 && sv_eq_cstr(str_view(&signature.param_docs.items[1]), "Exclusive upper bound."));
        cpp_index_free_signature(&signature);
    }
    const StrView lines[] = {SV_LIT("int x = 1;")};
    CppIndexSignature signature = signature_at(lines, COUNT(lines), 0, 8);
    CHECK(!signature.found);
    cpp_index_free_signature(&signature);
}

// --- Vocabulary -------------------------------------------------------

static void test_vocabulary(void) {
    CHECK(cpp_lsp_keyword_vocab().count > 0);
    CHECK(cpp_lsp_std_vocab().count > 0);
    CHECK(cpp_lsp_header_vocab().count > 0);
    CHECK(cpp_lsp_directive_vocab().count > 0);
    // Generated from the real headers: these are the names a person
    // types, and none of them may go missing.
    CHECK(cpp_lsp_is_known_name(SV_LIT("vector")));
    CHECK(cpp_lsp_is_known_name(SV_LIT("string")));
    CHECK(cpp_lsp_is_known_name(SV_LIT("unique_ptr")));
    CHECK(cpp_lsp_is_known_name(SV_LIT("size_t")));
    CHECK(cpp_lsp_is_known_name(SV_LIT("printf")));
    CHECK(cpp_lsp_is_known_name(SV_LIT("transform")));
    CHECK(cpp_lsp_is_known_name(SV_LIT("nullptr")));
    CHECK(!cpp_lsp_is_known_name(SV_LIT("definitely_not_a_standard_name")));
    CHECK(sv_eq_cstr(cpp_lsp_header_for_name(SV_LIT("vector")), "vector"));
    CHECK(sv_eq_cstr(cpp_lsp_header_for_name(SV_LIT("sort")), "algorithm"));
    CHECK(cpp_lsp_type_members(SV_LIT("std::string")) != NULL);
    CHECK(cpp_lsp_type_members(SV_LIT("vector")) != NULL);
    CHECK(cpp_lsp_type_members(SV_LIT("NotAStandardType")) == NULL);
    // Every curated entry has both a signature and a sentence: a table
    // with half its cells empty is worse than no table.
    const CppLspVocab std_vocab = cpp_lsp_std_vocab();
    for (size_t i = 0; i < std_vocab.count; i++) {
        const CppLspVocabEntry entry = std_vocab.items[i];
        CHECK(entry.name != NULL && entry.name[0] != '\0');
        CHECK(entry.detail != NULL && entry.detail[0] != '\0');
        CHECK(entry.doc != NULL && entry.doc[0] != '\0');
    }
    const CppLspVocab keyword_vocab = cpp_lsp_keyword_vocab();
    for (size_t i = 0; i < keyword_vocab.count; i++) {
        const CppLspVocabEntry entry = keyword_vocab.items[i];
        CHECK(entry.detail != NULL && entry.detail[0] != '\0');
        CHECK(entry.doc != NULL && entry.doc[0] != '\0');
    }
}

// --- Robustness -------------------------------------------------------

static void check_truncation(StrView line) {
    CppFrontendResult result = {0};
    cpp_frontend_parse(&result, &line, 1, NULL);
    CHECK(result.truncated);
    cpp_frontend_free(&result);
}

static void test_robustness(void) {
    const StrView empty[] = {SV_LIT("")};
    CppDiagnosticRecords diagnostics = lint(empty, COUNT(empty), SV_LIT("test.cpp"), 0);
    CHECK(!diagnostics.len);
    cpp_lsp_free_diagnostics(&diagnostics);
    CppOutlineSymbols symbols = {0};
    cpp_lsp_collect_symbols(empty, COUNT(empty), &symbols);
    CHECK(!symbols.len);
    cpp_lsp_outline_free(&symbols);
    CppFoldRanges folds = {0};
    cpp_lsp_folds(empty, COUNT(empty), &folds);
    CHECK(!folds.len);
    cpp_lsp_folds_free(&folds);
    CppIndexData index = {0};
    cpp_index_build(&index, empty, COUNT(empty), NULL);
    CppIndexHover hover = cpp_index_hover_at(&index, empty, COUNT(empty), 0, 0, NULL);
    CHECK(!hover.found);
    str_free(&hover.text);
    CppIndexCompletions completion = cpp_index_complete_at(&index, empty[0], 0, 0, NULL);
    CHECK(completion.len > 0);  // keywords, at least
    cpp_index_free_completions(&completion);
    cpp_index_free(&index);

    // Deeply nested parentheses and braces must truncate without overflowing the stack.
    Str source = str_from_cstr("int x = ");
    for (int i = 0; i < 5000; ++i) str_push(&source, '(');
    str_push(&source, '1');
    for (int i = 0; i < 5000; ++i) str_push(&source, ')');
    str_push(&source, ';');
    check_truncation(str_view(&source));
    str_clear(&source);
    str_append_cstr(&source, "void f() ");
    for (int i = 0; i < 2000; ++i) str_append_cstr(&source, "{ ");
    for (int i = 0; i < 2000; ++i) str_append_cstr(&source, "} ");
    check_truncation(str_view(&source));
    str_free(&source);

    CppFrontendResult front = {0};
    const StrView incomplete[] = {SV_LIT("#if 1"), SV_LIT("class C {"), SV_LIT("  void f() {"), SV_LIT("    if (x) {")};
    cpp_frontend_parse(&front, incomplete, COUNT(incomplete), NULL);
    CHECK(front.parsed.unit);
    cpp_frontend_free(&front);
    const StrView recursive[] = {SV_LIT("#define A B"), SV_LIT("#define B A"), SV_LIT("int x = A;")};
    cpp_frontend_parse(&front, recursive, COUNT(recursive), NULL);
    CHECK(front.parsed.unit);
    cpp_frontend_free(&front);
    // Rescanning macro arguments shares the invocation's recursion limit.
    const StrView rescan[] = {SV_LIT("#define ID(x) x"), SV_LIT("#define A ID(A)"), SV_LIT("int x = A;")};
    cpp_frontend_parse(&front, rescan, COUNT(rescan), NULL);
    CHECK(front.truncated);
    CHECK(front.parsed.unit);
    cpp_frontend_free(&front);

    // A non-ASCII comment does not shift byte columns in subsequent lines.
    const StrView unicode[] = {SV_LIT("// \xc3\xa9\xc3\xa9\xc3\xa9 comment"),
                               SV_LIT("int unused_local_here = 1;"), SV_LIT("void f() { int unused = 1; }")};
    diagnostics = lint(unicode, COUNT(unicode), SV_LIT("test.cpp"), 0);
    for (size_t i = 0; i < diagnostics.len; ++i) {
        const CppPos pos = diagnostics.items[i].pos;
        CHECK(pos.col >= 0);
        CHECK(pos.line >= 0 && (size_t)pos.line < COUNT(unicode));
    }
    cpp_lsp_free_diagnostics(&diagnostics);
}

static CppIndexCompletions complete_at(const StrView *lines, size_t count, int line, int col,
                                       const CppIndexOptions *options) {
    CppIndexData index = {0};
    cpp_index_build(&index, lines, count, options);
    CppIndexCompletions items = cpp_index_complete_at(&index, lines[line], line, col, options);
    cpp_index_free(&index);
    return items;
}

static CppIndexCompletions complete_one(StrView line, int col) {
    return complete_at(&line, 1, 0, col, NULL);
}

static void check_empty_completions(CppIndexCompletions items) {
    CHECK(!items.len);
    cpp_index_free_completions(&items);
}

static CppIndexHover hover_at(const StrView *lines, size_t count, int line, int col,
                              const CppIndexOptions *options) {
    CppIndexData index = {0};
    cpp_index_build(&index, lines, count, options);
    CppIndexHover hover = cpp_index_hover_at(&index, lines, count, line, col, NULL);
    cpp_index_free(&index);
    return hover;
}

static CppIndexHover hover_one(StrView line, int col) {
    return hover_at(&line, 1, 0, col, NULL);
}

static void check_absent_hover(CppIndexHover hover) {
    CHECK(!hover.found);
    str_free(&hover.text);
}

static bool contains(const Str *text, const char *needle) {
    return sv_find(str_view(text), sv_from_cstr(needle), 0) != SV_NPOS;
}

static Str hover_text_at(const StrView *lines, size_t count, int line, StrView needle, int into,
                         const CppIndexOptions *options) {
    const size_t at = sv_find(lines[line], needle, 0);
    if (at == SV_NPOS) return (Str){0};
    CppIndexHover hover = hover_at(lines, count, line, (int)at + into, options);
    return hover.text;
}

static void check_hover_contains(const StrView *lines, size_t count, int line, StrView needle, int into,
                                 const CppIndexOptions *options, const char *expected) {
    Str hover = hover_text_at(lines, count, line, needle, into, options);
    CHECK(contains(&hover, expected));
    str_free(&hover);
}

static void test_completion(void) {
    {
        // Locals first, and the prefix filters the list.
        const StrView lines[] = {SV_LIT("void f() {"), SV_LIT("  int counter = 0;"), SV_LIT("  int count_max = 10;"), SV_LIT("  cou"), SV_LIT("}")};
        CppIndexCompletions items = complete_at(lines, COUNT(lines), 3, 5, NULL);
        bool has_counter = false;
        bool has_count_max = false;
        for (size_t i = 0; i < items.len; ++i) {
            const CppIndexCompletion *item = &items.items[i];
            if (sv_eq_cstr(str_view(&item->label), "counter")) has_counter = true;
            if (sv_eq_cstr(str_view(&item->label), "count_max")) has_count_max = true;
            CHECK(sv_starts_with(str_view(&item->label), SV_LIT("cou")));
            CHECK(sv_find_char(str_view(&item->label), '\n', 0) == SV_NPOS);
            CHECK(item->replace_start == 2);
            CHECK(item->replace_end == 5);
        }
        CHECK(has_counter);
        CHECK(has_count_max);
        cpp_index_free_completions(&items);
    }
    {
        // Members of a class defined in this file, after a `.`.
        const StrView lines[] = {SV_LIT("struct Point { int x = 0; int y = 0; void Move(int dx, int dy); };"),
                             SV_LIT("void f() { Point p; p. }")};
        CppIndexCompletions items = complete_at(lines, COUNT(lines), 1, 22, NULL);
        bool has_x = false;
        bool has_move = false;
        for (size_t i = 0; i < items.len; ++i) {
            const CppIndexCompletion *item = &items.items[i];
            if (sv_eq_cstr(str_view(&item->label), "x")) has_x = true;
            if (sv_eq_cstr(str_view(&item->label), "Move")) has_move = true;
        }
        CHECK(has_x);
        CHECK(has_move);
        cpp_index_free_completions(&items);
    }
    {
        // Through a pointer, and through a base class.
        const StrView lines[] = {SV_LIT("struct Base { int shared = 0; };"), SV_LIT("struct Derived : Base { int own = 0; };"),
                             SV_LIT("void f(Derived *d) { d->}")};
        CppIndexCompletions items = complete_at(lines, COUNT(lines), 2, 24, NULL);
        bool has_shared = false;
        bool has_own = false;
        for (size_t i = 0; i < items.len; ++i) {
            const CppIndexCompletion *item = &items.items[i];
            if (sv_eq_cstr(str_view(&item->label), "shared")) has_shared = true;
            if (sv_eq_cstr(str_view(&item->label), "own")) has_own = true;
        }
        CHECK(has_shared);
        CHECK(has_own);
        cpp_index_free_completions(&items);
    }
    {
        // A standard type answers from the built-in vocabulary.
        const StrView lines[] = {SV_LIT("#include <string>"), SV_LIT("void f() { std::string s; s.pu }")};
        CppIndexCompletions items = complete_at(lines, COUNT(lines), 1, 30, NULL);
        bool has_push_back = false;
        for (size_t i = 0; i < items.len; ++i) {
            const CppIndexCompletion *item = &items.items[i];
            if (sv_eq_cstr(str_view(&item->label), "push_back")) has_push_back = true;
        }
        CHECK(has_push_back);
        cpp_index_free_completions(&items);
    }
    {
        const StrView lines[] = {SV_LIT("namespace config { int width = 0; int height = 0; }"), SV_LIT("int f() { return config::w }")};
        CppIndexCompletions items = complete_at(lines, COUNT(lines), 1, 26, NULL);
        CHECK(items.len);
        CHECK(sv_eq_cstr(str_view(&items.items[0].label), "width"));
        cpp_index_free_completions(&items);
    }
    {
        // After a `#`, the directives.
        CppIndexCompletions items = complete_one(SV_LIT("#inc"), 4);
        CHECK(items.len);
        CHECK(sv_eq_cstr(str_view(&items.items[0].label), "include"));
        cpp_index_free_completions(&items);
    }
    {
        // Inside an angled include, the standard headers.
        CppIndexCompletions items = complete_one(SV_LIT("#include <vec"), 13);
        CHECK(items.len);
        CHECK(sv_eq_cstr(str_view(&items.items[0].label), "vector"));
        cpp_index_free_completions(&items);
    }
    {
        // Nothing inside a string or a comment.
        check_empty_completions(complete_one(SV_LIT("const char *s = \"text here\";"), 22));
        check_empty_completions(complete_one(SV_LIT("// a comment about x"), 18));
    }
    {
        // Keywords are offered where a name is.
        CppIndexCompletions items = complete_one(SV_LIT("void f() { ret }"), 14);
        bool has_return = false;
        for (size_t i = 0; i < items.len; ++i) {
            const CppIndexCompletion *item = &items.items[i];
            if (sv_eq_cstr(str_view(&item->label), "return")) has_return = true;
        }
        CHECK(has_return);
        cpp_index_free_completions(&items);
    }
}

// --- Hover ------------------------------------------------------------

static void test_hover(void) {
    {
        const StrView lines[] = {SV_LIT("/// The number of columns the pane shows."), SV_LIT("int column_count = 80;"),
                             SV_LIT("int f() { return column_count; }")};
        CppIndexHover info = hover_at(lines, COUNT(lines), 2, 19, NULL);
        CHECK(info.found);
        CHECK(contains(&info.text, "column_count"));
        CHECK(contains(&info.text, "The number of columns"));
        CHECK(info.line == 2);
        str_free(&info.text);
    }
    {
        const StrView lines[] = {SV_LIT("/** Draws one pane. */"), SV_LIT("void DrawPane(int index, bool active);"),
                             SV_LIT("void f() { DrawPane(0, true); }")};
        CppIndexHover info = hover_at(lines, COUNT(lines), 2, 12, NULL);
        CHECK(info.found);
        CHECK(contains(&info.text, "DrawPane(int index, bool active)"));
        CHECK(contains(&info.text, "Draws one pane."));
        str_free(&info.text);
    }
    {
        CppIndexHover info = hover_one(SV_LIT("constexpr int x = 1;"), 2);
        CHECK(info.found);
        CHECK(contains(&info.text, "compile time"));
        str_free(&info.text);
    }
    {
        const StrView lines[] = {SV_LIT("#define MAX_PANES 8"), SV_LIT("int panes[MAX_PANES];")};
        CppIndexHover info = hover_at(lines, COUNT(lines), 1, 12, NULL);
        CHECK(info.found);
        CHECK(contains(&info.text, "#define MAX_PANES 8"));
        str_free(&info.text);
    }
    {
        CppIndexHover info = hover_one(SV_LIT("#include <vector>"), 12);
        CHECK(info.found);
        CHECK(contains(&info.text, "<vector>"));
        str_free(&info.text);
    }
    {
        // Nothing inside a string, and nothing on whitespace. (A cursor
        // just *past* a word still means that word, which is why the
        // whitespace case needs two spaces to be about whitespace.)
        check_absent_hover(hover_one(SV_LIT("const char *s = \"vector\";"), 19));
        check_absent_hover(hover_one(SV_LIT("int x = 1;  "), 12));
    }
}

static void test_doxygen_hover(void) {
    // Block commands become sections; the example keeps its indentation and
    // moves after the contract; inline markers disappear.
    const char *raw =
        "@brief Draws @p n samples.\n"
        "\n"
        "Uses the shared generator.\n"
        "\n"
        "@par Example\n"
        "@code\n"
        "auto x = lib::draw(3,\n"
        "                   1.0);\n"
        "@endcode\n"
        "@param n     How many.\n"
        "@param scale Spread; must be\n"
        "             positive.\n"
        "@return The samples.\n"
        "@throws std::invalid_argument If scale <= 0.\n"
        "@see lib::seed()";
    Str out = cpp_lsp_format_doc(sv_from_cstr(raw));
    CHECK(sv_find(str_view(&out), SV_LIT("@"), 0) == SV_NPOS);
    CHECK(sv_starts_with(str_view(&out), SV_LIT("Draws n samples.")));
    CHECK(sv_find(str_view(&out), SV_LIT("Parameters:\n  n      How many.\n  scale  Spread; must be\n"), 0) != SV_NPOS);
    CHECK(sv_find(str_view(&out), SV_LIT("Returns: The samples."), 0) != SV_NPOS);
    CHECK(sv_find(str_view(&out), SV_LIT("Throws:\n  std::invalid_argument  If scale <= 0."), 0) != SV_NPOS);
    CHECK(sv_find(str_view(&out), SV_LIT("Example:\n    auto x = lib::draw(3,\n                       1.0);"), 0) != SV_NPOS);
    CHECK(sv_find(str_view(&out), SV_LIT("Throws:"), 0) < sv_find(str_view(&out), SV_LIT("Example:"), 0));
    CHECK(sv_find(str_view(&out), SV_LIT("See also: lib::seed()"), 0) != SV_NPOS);

    str_free(&out);

    // A reference list follows the example, keeps its items, and indents wrapped lines.
    {
        Str refs = cpp_lsp_format_doc(SV_LIT(
            "@brief Rounds.\n\n@par References\n- R Core Team. round.\n- Wilk, M. B. (1968).\n  Biometrika 55(1).\n\n"
            "@par Example\n@code\nround(2.5);\n@endcode\n@param x Value."));
        CHECK(sv_find(str_view(&refs), SV_LIT("References:\n- R Core Team. round.\n- Wilk, M. B. (1968).\n  Biometrika 55(1)."), 0) !=
              SV_NPOS);
        CHECK(sv_find(str_view(&refs), SV_LIT("Parameters:"), 0) < sv_find(str_view(&refs), SV_LIT("References:"), 0));
        CHECK(sv_find(str_view(&refs), SV_LIT("Rounds."), 0) < sv_find(str_view(&refs), SV_LIT("Parameters:"), 0));
        str_free(&refs);
    }

    // Through a real comment: `///` markers lose one space only, so code keeps its shape.
    {
        const StrView lines[] = {SV_LIT("/// @brief Sums."), SV_LIT("/// @code"), SV_LIT("/// f(1,"), SV_LIT("///   2);"), SV_LIT("/// @endcode"),
                             SV_LIT("int f(int a, int b = 2);"), SV_LIT("int g() { return f(1); }")};
        Str text = hover_text_at(lines, COUNT(lines), 6, SV_LIT("f(1)"), 0, NULL);
        CHECK(sv_find(str_view(&text), SV_LIT("    f(1,\n      2);"), 0) != SV_NPOS);
        // A default argument is shown as written.
        CHECK(sv_find(str_view(&text), SV_LIT("int f(int a, int b = 2)"), 0) != SV_NPOS);
        str_free(&text);
    }
    // A trailing `///<` documents a field.
    {
        const StrView lines[] = {SV_LIT("struct P {"), SV_LIT("  double alpha{1.0}; ///< opacity in [0, 1]"), SV_LIT("};"),
                             SV_LIT("double f(P p) { return p.alpha; }")};
        check_hover_contains(lines, COUNT(lines), 3, SV_LIT("alpha"), 1, NULL, "opacity in [0, 1]");
    }
}

static void test_hover_templates(void) {
    const StrView lines[] = {
        SV_LIT("#include <vector>"),
        SV_LIT("template <typename T>"),
        SV_LIT("class Column {"),
        SV_LIT(" public:"),
        SV_LIT("  /// Borrows the values."),
        SV_LIT("  const std::vector<T>& values() const { return v_; }"),
        SV_LIT("  /// Sets the title."),
        SV_LIT("  Column& set_title(const char* t);"),
        SV_LIT("  std::vector<T> v_;"),
        SV_LIT("};"),
        SV_LIT("/// One argument."),
        SV_LIT("int pick(int a);"),
        SV_LIT("/// Two arguments."),
        SV_LIT("int pick(int a, int b);"),
        SV_LIT("struct Row {"),
        SV_LIT("  /// Reads a number."),
        SV_LIT("  double get_double(const char* name) const;"),
        SV_LIT("};"),
        SV_LIT("template <typename... Keys> int group(Keys&&... keys);"),
        SV_LIT("int main() {"),
        SV_LIT("  Column<double> c;"),
        SV_LIT("  c.values();"),
        SV_LIT("  c.set_title(\"x\");"),
        SV_LIT("  pick(1, 2);"),
        SV_LIT("  auto fn = [](const auto& row) { return row.get_double(\"x\"); };"),
        SV_LIT("  return group(1, 2);"),
        SV_LIT("}"),
    };
    // A member of a class template, through `Column<double>`.
    check_hover_contains(lines, COUNT(lines), 21, SV_LIT("values"), 1, NULL, "Borrows the values.");
    // The declarator's `&` stays on the return type, and `&` is spaced from the name.
    Str set_title = hover_text_at(lines, COUNT(lines), 22, SV_LIT("set_title"), 1, NULL);
    CHECK(sv_find(str_view(&set_title), SV_LIT("Column& set_title(const char* t)"), 0) != SV_NPOS);
    str_free(&set_title);
    // The overload matching the call's argument count is the one shown; the other is listed.
    Str pick = hover_text_at(lines, COUNT(lines), 23, SV_LIT("pick"), 1, NULL);
    CHECK(sv_find(str_view(&pick), SV_LIT("Two arguments."), 0) != SV_NPOS);
    CHECK(sv_find(str_view(&pick), SV_LIT("One argument."), 0) == SV_NPOS);
    CHECK(sv_find(str_view(&pick), SV_LIT("Other overloads:\n  int pick(int a)"), 0) != SV_NPOS);
    str_free(&pick);
    // An `auto` lambda parameter: the member is found by name, flagged as a guess.
    Str row = hover_text_at(lines, COUNT(lines), 24, SV_LIT("get_double"), 1, NULL);
    CHECK(sv_find(str_view(&row), SV_LIT("Reads a number."), 0) != SV_NPOS);
    CHECK(sv_find(str_view(&row), SV_LIT("object type unknown here"), 0) != SV_NPOS);
    str_free(&row);
    // A static member reached through a `using` alias of its class.
    {
        const StrView alias[] = {SV_LIT("namespace lib {"), SV_LIT("struct Chart {"), SV_LIT("  /// Makes a box plot."),
                             SV_LIT("  static Chart boxplot(int n);"), SV_LIT("};"), SV_LIT("using Plot = Chart;"), SV_LIT("}"),
                             SV_LIT("int main() { auto p = lib::Plot::boxplot(1); return 0; }")};
        check_hover_contains(alias, COUNT(alias), 7, SV_LIT("boxplot"), 1, NULL, "Makes a box plot.");
    }
    // A pack is spelled once.
    Str group = hover_text_at(lines, COUNT(lines), 25, SV_LIT("group"), 1, NULL);
    CHECK(sv_find(str_view(&group), SV_LIT("Keys&&... keys)"), 0) != SV_NPOS);
    CHECK(sv_find(str_view(&group), SV_LIT("keys..."), 0) == SV_NPOS);
    str_free(&group);
}

static Str fixture_root(StrView name) {
    Str dir = {0};
    fs_temp_dir(&dir);
    Str root = path_join(str_view(&dir), name);
    str_free(&dir);
    fs_remove_all(str_cstr(&root));
    return root;
}

static void write_fixture(const Str *root, StrView relative, StrView contents) {
    Str path = path_join(str_view(root), relative);
    Str parent = str_from(path_dirname(str_view(&path)));
    CHECK(fs_mkdir_p(str_cstr(&parent)));
    CHECK(fs_write_file(str_cstr(&path), contents));
    str_free(&parent);
    str_free(&path);
}

static bool offers(const CppIndexCompletions *items, const char *label) {
    for (size_t i = 0; i < items->len; ++i) {
        if (sv_eq_cstr(str_view(&items->items[i].label), label)) return true;
    }
    return false;
}

static void test_include_resolution(void) {
    Str root = fixture_root(SV_LIT("mep-cpp-lsp-test-include"));
    Str src = path_join(str_view(&root), SV_LIT("src"));
    Str inc = path_join(str_view(&root), SV_LIT("inc"));
    CHECK(fs_mkdir_p(str_cstr(&src)));
    write_fixture(&root, SV_LIT("inc/lib/lib.hpp"),
                  SV_LIT("namespace lib {\n"
                         "/// Says hello.\n"
                         "void hello();\n"
                         "namespace detail { int depth(); }\n"
                         "class Frame { public: int rows() const; };\n"
                         "}\n"));
    const StrView lines[] = {SV_LIT("#include <lib/lib.hpp>"), SV_LIT("int main() {"),
                             SV_LIT("  lib::"), SV_LIT("  return 0;"), SV_LIT("}")};
    CppIndexOptions options = {
        .frontend = {.doc_dir = str_view(&src), .resolve_includes = true},
        .file_name = SV_LIT("main.cpp"), .check_files = true,
    };
    CppIndexCompletions items = complete_at(lines, COUNT(lines), 2, 7, &options);
    CHECK(!offers(&items, "hello"));
    cpp_index_free_completions(&items);

    const StrView dir = str_view(&inc);
    options.frontend.include_dirs = &dir;
    options.frontend.include_count = 1;
    items = complete_at(lines, COUNT(lines), 2, 7, &options);
    CHECK(offers(&items, "hello"));
    CHECK(offers(&items, "detail"));
    CHECK(offers(&items, "Frame"));
    cpp_index_free_completions(&items);

    const StrView complete[] = {SV_LIT("#include <lib/lib.hpp>"), SV_LIT("int main() {"),
                                SV_LIT("  lib::hello();"), SV_LIT("  return 0;"), SV_LIT("}")};
    CppIndexHover hover = hover_at(complete, COUNT(complete), 2, 8, &options);
    CHECK(hover.found);
    CHECK(contains(&hover.text, "lib::hello"));
    str_free(&hover.text);

    // An angled include skips sibling and ancestor paths.
    write_fixture(&root, SV_LIT("src/local.hpp"), SV_LIT("void local_fn();\n"));
    const StrView local[] = {SV_LIT("#include <local.hpp>"), SV_LIT("void f() { loc }")};
    items = complete_at(local, COUNT(local), 1, 14, &options);
    CHECK(!offers(&items, "local_fn"));
    cpp_index_free_completions(&items);
    write_fixture(&root, SV_LIT("inc/local.hpp"), SV_LIT("void installed_fn();\n"));
    write_fixture(&root, SV_LIT("ancestor.hpp"), SV_LIT("void ancestor_fn();\n"));
    const StrView includes[] = {SV_LIT("#include \"local.hpp\""), SV_LIT("#include <local.hpp>"),
                                SV_LIT("#include \"ancestor.hpp\""), SV_LIT("#include <lib/../local.hpp>")};
    const StrView expected[] = {SV_LIT("src/local.hpp"), SV_LIT("inc/local.hpp"),
                                SV_LIT("ancestor.hpp"), SV_LIT("inc/local.hpp")};
    CppFrontendResult parsed = {0};
    cpp_frontend_parse(&parsed, includes, COUNT(includes), &options.frontend);
    CHECK(parsed.includes.len == COUNT(expected));
    for (size_t i = 0; i < COUNT(expected); ++i) {
        Str path = path_join(str_view(&root), expected[i]);
        CHECK(sv_eq(str_view(&parsed.includes.items[i].resolved), str_view(&path)));
        str_free(&path);
    }
    cpp_frontend_free(&parsed);
    fs_remove_all(str_cstr(&root));
    str_free(&inc);
    str_free(&src);
    str_free(&root);
}

static void test_header_aliases_and_members(void) {
    Str root = fixture_root(SV_LIT("mep-cpp-lsp-test-alias"));
    Str src = path_join(str_view(&root), SV_LIT("src"));
    Str inc = path_join(str_view(&root), SV_LIT("inc"));
    CHECK(fs_mkdir_p(str_cstr(&src)));
    write_fixture(&root, SV_LIT("inc/lib/plot/base.hpp"),
                  SV_LIT("#pragma once\nnamespace lib { namespace plot {\n"
                         "class Base {\n public:\n  /// @brief Opens a window.\n  void show() const;\n};\n} }\n"));
    write_fixture(&root, SV_LIT("inc/lib/hist.hpp"),
                  SV_LIT("#pragma once\n#include <lib/plot/base.hpp>\nnamespace lib {\n"
                         "/// @brief A histogram.\nclass Hist : public plot::Base {\n public:\n"
                         "  /// @brief Sets the title.\n  Hist &set_title(int v);\n};\n"
                         "/// @brief Makes a histogram.\nHist make_hist();\nusing Chart = Hist;\n}\n"));
    write_fixture(&root, SV_LIT("inc/lib/all.hpp"),
                  SV_LIT("#pragma once\n#include <lib/hist.hpp>\n/// Short spelling.\nnamespace l = lib;\n"));
    const StrView lines[] = {
        SV_LIT("#include <lib/all.hpp>"), SV_LIT("int main() {"), SV_LIT("  l::Hist h;"),
        SV_LIT("  h.set_title(1).show();"), SV_LIT("  auto m = l::make_hist();"), SV_LIT("  m.show();"),
        SV_LIT("  l::Chart c;"), SV_LIT("  c.set_title(2);"), SV_LIT("  return 0;"), SV_LIT("}"),
    };
    const StrView dir = str_view(&inc);
    const CppIndexOptions options = {
        .frontend = {.doc_dir = str_view(&src), .include_dirs = &dir, .include_count = 1, .resolve_includes = true},
        .file_name = SV_LIT("main.cpp"), .check_files = true,
    };
    Str hist = hover_text_at(lines, COUNT(lines), 2, SV_LIT("Hist"), 1, &options);
    CHECK(contains(&hist, "lib::Hist"));
    CHECK(contains(&hist, "A histogram."));
    CHECK(!contains(&hist, "@brief"));
    str_free(&hist);
    check_hover_contains(lines, COUNT(lines), 3, SV_LIT("set_title"), 1, &options, "Sets the title.");
    check_hover_contains(lines, COUNT(lines), 3, SV_LIT("show"), 1, &options, "Opens a window.");
    check_hover_contains(lines, COUNT(lines), 4, SV_LIT("make_hist"), 1, &options, "Makes a histogram.");
    check_hover_contains(lines, COUNT(lines), 5, SV_LIT("show"), 1, &options, "lib::plot::Base::show");
    check_hover_contains(lines, COUNT(lines), 7, SV_LIT("set_title"), 1, &options, "lib::Hist::set_title");
    const StrView local[] = {SV_LIT("#include <lib/hist.hpp>"), SV_LIT("namespace q = lib;"),
                             SV_LIT("int main() { q::make_hist(); }")};
    check_hover_contains(local, COUNT(local), 2, SV_LIT("make_hist"), 1, &options, "lib::make_hist");
    fs_remove_all(str_cstr(&root));
    str_free(&inc);
    str_free(&src);
    str_free(&root);
}

static void cpp_lsp_test_native(void) {
    test_tokenizer();
    test_preprocessor();
    test_cyclic_base_lookup();
    test_parser();
    test_syntax_diagnostics();
    test_unused_bindings();
    test_shadowing();
    test_idiom_diagnostics();
    test_class_diagnostics();
    test_name_diagnostics();
    test_header_checks();
    test_realistic_file_is_quiet();
    test_symbols();
    test_folding();
    test_definition();
    test_references();
    test_signature_help();
    test_vocabulary();
    test_robustness();
    test_completion();
    test_hover();
    test_doxygen_hover();
    test_hover_templates();
    test_include_resolution();
    test_header_aliases_and_members();
}

static void test_declarator_text(void) {
    CppNodeFields function = {.kind = CPP_NODE_Placeholder};
    CHECK(function.kind == CPP_NODE_Placeholder);
    CHECK(function.start.line == 0 && function.start.col == 0 && !function.is_definition);
    CppAstTypeView type = {.base = SV_LIT("char"), .ptr_depth = 1};
    Str text = cpp_ast_type_text(type);
    CHECK(sv_eq_cstr(str_view(&text), "char *"));
    str_free(&text);
    CppAstParamView params[] = {{.name = SV_LIT("data"), .type = type, .has_default = true}, {.ellipsis = true}};
    text = cpp_ast_signature_text(SV_LIT("read"), params, COUNT(params), SV_LIT("const &"));
    CHECK(sv_eq_cstr(str_view(&text), "read(char *data = ..., ...) const &"));
    str_free(&text);
}

int main(void) {
    cpp_lsp_test_native();
    test_declarator_text();
    puts("mep-cpp-lsp-test: all checks passed");
    return 0;
}
