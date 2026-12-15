// mep's Swift formatter, driven directly.
//
// `mep-swift-format-test` runs the checks below;
// `mep-swift-format-test --format [--indent N] FILE...` prints each file
// formatted ('-' reads stdin); `--check FILE...` reports, per file, whether it
// formats, whether the result is a fixed point and how many lines change.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/thread.h"
#include "swift_format.h"

static int g_checks = 0;

static void check(bool ok, const char *expr, int line) {
    g_checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

static Str read_path(const char *arg) {
    Str out = STR_INIT;
    if (strcmp(arg, "-") == 0) {
        char buf[65536];
        size_t got;
        while ((got = fread(buf, 1, sizeof buf, stdin)) > 0) str_append_n(&out, buf, got);
    } else if (!fs_read_file(arg, &out)) {
        str_clear(&out);
    }
    return out;
}

static SwiftFormatResult format_default(StrView src) { return swift_format_source(src, NULL); }

static bool result_is(const SwiftFormatResult *r, StrView want) { return sv_eq(str_view(&r->text), want); }

// The next '\n'-terminated line of *rest, as std::getline reads it: false at the end.
static bool next_line(StrView *rest, StrView *line) {
    if (!rest->len) return false;
    const size_t nl = sv_find_char(*rest, '\n', 0);
    if (nl == SV_NPOS) {
        *line = *rest;
        *rest = sv_make(rest->ptr + rest->len, 0);
    } else {
        *line = sv_sub(*rest, 0, nl);
        *rest = sv_tail(*rest, nl + 1);
    }
    return true;
}

static int format_files(int argc, char **argv) {
    SwiftFormatOptions opts = SWIFT_FORMAT_OPTIONS_INIT;
    int status = 0;
    for (int k = 2; k < argc; k++) {
        const char *arg = argv[k];
        if (strcmp(arg, "--indent") == 0 && k + 1 < argc) {
            opts.indent = atoi(argv[++k]);
            continue;
        }
        Str src = read_path(arg);
        SwiftFormatResult r = swift_format_source(str_view(&src), &opts);
        if (!r.ok) {
            fprintf(stderr, "%s:%d: %s\n", arg, r.error_line, str_cstr(&r.error));
            status = 1;
        } else {
            fwrite(r.text.ptr, 1, r.text.len, stdout);
        }
        swift_format_result_free(&r);
        str_free(&src);
    }
    return status;
}

static int check_files(int argc, char **argv) {
    int status = 0;
    for (int k = 2; k < argc; k++) {
        Str src = read_path(argv[k]);
        const int64_t t0 = time_monotonic_ns();
        SwiftFormatResult r = format_default(str_view(&src));
        const double ms = (double)(time_monotonic_ns() - t0) / 1e6;
        if (!r.ok) {
            printf("%s: refused (line %d: %s)\n", argv[k], r.error_line, str_cstr(&r.error));
            status = 1;
        } else {
            SwiftFormatResult again = format_default(str_view(&r.text));
            StrView a = str_view(&src), b = str_view(&r.text), la, lb;
            int changed = 0, first = 0;
            for (int n = 1; next_line(&a, &la) && next_line(&b, &lb); n++) {
                if (!sv_eq(la, lb)) {
                    if (!first) first = n;
                    changed++;
                }
            }
            const bool fixed = again.ok && sv_eq(str_view(&again.text), str_view(&r.text));
            if (!fixed) status = 1;
            char first_at[48] = "";
            if (first) snprintf(first_at, sizeof first_at, " (first at %d)", first);
            printf("%s: %d lines changed%s%s, %.1f ms\n", argv[k], changed, first_at, fixed ? "" : ", NOT A FIXED POINT", ms);
            swift_format_result_free(&again);
        }
        swift_format_result_free(&r);
        str_free(&src);
    }
    return status;
}

typedef struct Case {
    const char *name;
    const char *in;
    const char *out;
} Case;

// Input -> expected output. Every expected output must also be a fixed point.
static const Case kCases[] = {
    {"indent blocks",
     "func f(_ x: Int) -> Int {\nif x > 0 {\nreturn 1\n} else {\nreturn 2\n}\n}\n",
     "func f(_ x: Int) -> Int {\n    if x > 0 {\n        return 1\n    } else {\n        return 2\n    }\n}\n"},
    {"type members",
     "public final class A: B, C {\nprivate var x: Int? = nil\npublic init(y: Int) { self.x = y }\n"
     "public static func make() -> A {\nreturn A(y: 1)\n}\n}\n",
     "public final class A: B, C {\n    private var x: Int? = nil\n    public init(y: Int) { self.x = y }\n"
     "    public static func make() -> A {\n        return A(y: 1)\n    }\n}\n"},
    {"binary operators written tight",
     "let a=b+c*2\nvar s=a%3\nlet t=a ?? b\nlet u=a&&b||c\nlet v=x==y\nlet w=x>=3\nlet f: (Int)->Int = g\nz+=1\n",
     "let a = b + c * 2\nvar s = a % 3\nlet t = a ?? b\nlet u = a && b || c\nlet v = x == y\nlet w = x >= 3\n"
     "let f: (Int) -> Int = g\nz += 1\n"},
    {"prefix, postfix and one-sided operators are kept",
     "let a = -b\nlet c = x!\nlet d = y?.z\nlet e = !f\nlet g = try? h()\nlet r = 0..<n\nlet s = 1...5\nfoo(&x)\nlet t = [-1, +2]\n",
     "let a = -b\nlet c = x!\nlet d = y?.z\nlet e = !f\nlet g = try? h()\nlet r = 0..<n\nlet s = 1...5\nfoo(&x)\nlet t = [-1, +2]\n"},
    {"commas, colons and brackets",
     "let xs = [1 ,2,3]\nlet d = [\"a\":1, \"b\" : 2]\nfunc f(x:Int, y :String) {}\nfoo( a, b )\nlet e: [String:Int] = [:]\n",
     "let xs = [1, 2, 3]\nlet d = [\"a\": 1, \"b\" : 2]\nfunc f(x: Int, y : String) {}\nfoo(a, b)\nlet e: [String: Int] = [:]\n"},
    {"compound names keep their colons",
     "let s = #selector(f(_:with:))\nlet g = h(_:)\n",
     "let s = #selector(f(_:with:))\nlet g = h(_:)\n"},
    {"brace spacing",
     "if x{\nfoo()\n}else{\nbar()\n}\nlet c = xs.map{ $0 + 1 }\n",
     "if x {\n    foo()\n} else {\n    bar()\n}\nlet c = xs.map { $0 + 1 }\n"},
    {"switch",
     "switch x {\ncase 1:\nfoo()\ncase 2, 3:\nbar()\n@unknown default:\nbreak\n}\n",
     "switch x {\ncase 1:\n    foo()\ncase 2, 3:\n    bar()\n@unknown default:\n    break\n}\n"},
    {"enum cases are not switch labels",
     "enum E {\ncase a\ncase b(Int)\n}\n",
     "enum E {\n    case a\n    case b(Int)\n}\n"},
    {"method chains and continued lines",
     "let r = xs\n.filter { $0 > 1 }\n.map { x in\nx * 2\n}\nlet t = a +\nb\nfoo()\n",
     "let r = xs\n    .filter { $0 > 1 }\n    .map { x in\n        x * 2\n    }\nlet t = a +\n    b\nfoo()\n"},
    {"multi-line conditions",
     "guard let a = b,\nlet c = d else {\nreturn\n}\n",
     "guard let a = b,\n    let c = d else {\n    return\n}\n"},
    {"multi-line arguments",
     "let x = foo(\na,\n[\n1,\n],\nb: {\nbar()\n}\n)\n",
     "let x = foo(\n    a,\n    [\n        1,\n    ],\n    b: {\n        bar()\n    }\n)\n"},
    {"closures and trailing closures",
     "do {\nlet df = try DataFrame()\ntry df.apply { row in\nprint(row)\n}\n} catch {\nprint(error)\n}\n",
     "do {\n    let df = try DataFrame()\n    try df.apply { row in\n        print(row)\n    }\n} catch {\n    print(error)\n}\n"},
    {"doc comment moves with its line",
     "struct A {\n/**\n * Doc.\n *\n * - Returns: 1\n */\nfunc f() -> Int { 1 }\n/// Line doc.\nvar x = 1\n}\n",
     "struct A {\n    /**\n     * Doc.\n     *\n     * - Returns: 1\n     */\n    func f() -> Int { 1 }\n    /// Line doc.\n    var x = 1\n}\n"},
    {"multi-line strings move with their first line",
     "func f() {\nlet s = \"\"\"\n    a  \n      b\n    \"\"\"\nprint(s)\n}\n",
     "func f() {\n    let s = \"\"\"\n        a  \n          b\n        \"\"\"\n    print(s)\n}\n"},
    {"strings, interpolation and raw strings are kept",
     "let a = \"x=\\(y+1) {\"\nlet b = #\"raw \\(n) \"quoted\" \"#\nlet c = \"\\(f(\"in)ner\"))\"\n",
     "let a = \"x=\\(y+1) {\"\nlet b = #\"raw \\(n) \"quoted\" \"#\nlet c = \"\\(f(\"in)ner\"))\"\n"},
    {"conditional compilation",
     "#if canImport(Glibc)\nimport Glibc\n#else\nimport Darwin\n#endif\nfunc f() {\n#if DEBUG\nprint(1)\n#endif\n}\n",
     "#if canImport(Glibc)\nimport Glibc\n#else\nimport Darwin\n#endif\nfunc f() {\n    #if DEBUG\n    print(1)\n    #endif\n}\n"},
    {"branches with their own braces",
     "#if os(Linux)\nfunc f() {\n#else\nfunc f(x: Int) {\n#endif\nprint(1)\n}\n",
     "#if os(Linux)\nfunc f() {\n#else\nfunc f(x: Int) {\n#endif\n    print(1)\n}\n"},
    {"trailing whitespace and final newline",
     "let a = 1   \n\n\nlet b = 2\n\n\n",
     "let a = 1\n\n\nlet b = 2\n"},
    {"comments keep their spacing",
     "let a = 1    // one\nlet bb = 22  // two\n/* block */ let c = 3\n",
     "let a = 1    // one\nlet bb = 22  // two\n/* block */ let c = 3\n"},
    {"attributes and generics",
     "@discardableResult\npublic func f<T: Equatable>(_ x: [T]) -> Array<T>? where T: Hashable {\nreturn nil\n}\n"
     "@available(*, deprecated, message: \"no\")\nfunc g() {}\n",
     "@discardableResult\npublic func f<T: Equatable>(_ x: [T]) -> Array<T>? where T: Hashable {\n    return nil\n}\n"
     "@available(*, deprecated, message: \"no\")\nfunc g() {}\n"},
    {"regex literals are kept",
     "let r = /a=b+c/\nlet s = #/x = y/#\nlet q = a / b / c\n",
     "let r = /a=b+c/\nlet s = #/x = y/#\nlet q = a / b / c\n"},
    {"operator declarations",
     "static func ==(lhs: A, rhs: A) -> Bool { lhs.x == rhs.x }\nprefix func -(x: A) -> A { x }\n",
     "static func ==(lhs: A, rhs: A) -> Bool { lhs.x == rhs.x }\nprefix func -(x: A) -> A { x }\n"},
    {"ternary on several lines",
     "let v = cond\n? a\n: b\n",
     "let v = cond\n    ? a\n    : b\n"},
    {"arguments aligned under a hanging bracket keep their alignment and move with it",
     "func f() {\nprint(\"a\",\n      \"b\")\nlet xs = [1, 2,\n3]\n}\n",
     "func f() {\n    print(\"a\",\n          \"b\")\n    let xs = [1, 2,\n        3]\n}\n"},
    {"line comments lose trailing blanks",
     "let a = 1 // c   \n//   \n",
     "let a = 1 // c\n//\n"},
    {"tabs become spaces",
     "func f() {\n\tlet x = 1\n\t\treturn\n}\n",
     "func f() {\n    let x = 1\n    return\n}\n"},
};

static void test_cases(void) {
    for (size_t i = 0; i < sizeof kCases / sizeof kCases[0]; i++) {
        const Case *c = &kCases[i];
        SwiftFormatResult r = format_default(sv_from_cstr(c->in));
        if (!r.ok || !result_is(&r, sv_from_cstr(c->out))) {
            fprintf(stderr, "case \"%s\":\n--- want ---\n%s--- got (%s) ---\n%s\n", c->name, c->out,
                    r.ok ? "ok" : str_cstr(&r.error), str_cstr(&r.text));
        }
        CHECK(r.ok);
        CHECK(result_is(&r, sv_from_cstr(c->out)));
        SwiftFormatResult again = format_default(str_view(&r.text));
        if (!again.ok || !result_is(&again, str_view(&r.text))) fprintf(stderr, "case \"%s\" is not a fixed point\n", c->name);
        CHECK(again.ok && result_is(&again, str_view(&r.text)));
        swift_format_result_free(&again);
        swift_format_result_free(&r);
    }
}

static void test_options(void) {
    const SwiftFormatOptions o = {100, 2};
    SwiftFormatResult r = swift_format_source(SV_LIT("struct A {\nfunc f() {\nreturn\n}\n}\n"), &o);
    CHECK(r.ok);
    CHECK(result_is(&r, SV_LIT("struct A {\n  func f() {\n    return\n  }\n}\n")));
    swift_format_result_free(&r);
}

static void test_refusals(void) {
    // Unterminated literals and comments, unbalanced brackets: refused, text unchanged.
    static const char *const srcs[] = {"let s = \"abc\n", "let s = \"\"\"\nabc\n", "/* open\nlet x = 1\n", "func f() {\n",
                                       "let x = (1))\n", "let y = [1, 2)\n"};
    for (size_t i = 0; i < sizeof srcs / sizeof srcs[0]; i++) {
        SwiftFormatResult r = format_default(sv_from_cstr(srcs[i]));
        if (r.ok) fprintf(stderr, "not refused: %s\n", srcs[i]);
        CHECK(!r.ok);
        CHECK(result_is(&r, sv_from_cstr(srcs[i])));
        CHECK(r.error.len > 0);
        swift_format_result_free(&r);
    }
    // A multi-line string whose lines cannot move left without changing its value stays put.
    SwiftFormatResult r = format_default(SV_LIT("        let s = \"\"\"\n  a\n  \"\"\"\n"));
    CHECK(r.ok);
    CHECK(result_is(&r, SV_LIT("let s = \"\"\"\n  a\n  \"\"\"\n")));
    swift_format_result_free(&r);
}

static void test_lexer(void) {
    const StrView src =
        SV_LIT("/// Doc\n@objc public func f(_ x: Int) -> String? { return \"a\\(x)b\" } // c\n#if DEBUG\nlet r = #/a/#\n#endif\n");
    SwiftTokenList toks = swift_lex(src);
    CHECK(toks.items[0].kind == SWIFT_TOK_DOC_COMMENT);
    bool saw_attr = false, saw_string = false, saw_directive = false, saw_regex = false, saw_arrow = false;
    for (size_t i = 0; i < toks.len; i++) {
        const SwiftToken *t = &toks.items[i];
        if (t->kind == SWIFT_TOK_ATTRIBUTE && sv_eq_cstr(t->text, "@objc")) saw_attr = true;
        if (t->kind == SWIFT_TOK_STRING && sv_eq_cstr(t->text, "\"a\\(x)b\"")) saw_string = true;
        if (t->kind == SWIFT_TOK_DIRECTIVE && sv_eq_cstr(t->text, "#if DEBUG")) saw_directive = true;
        if (t->kind == SWIFT_TOK_REGEX && sv_eq_cstr(t->text, "#/a/#")) saw_regex = true;
        if (t->kind == SWIFT_TOK_OPERATOR && sv_eq_cstr(t->text, "->")) saw_arrow = true;
    }
    CHECK(saw_attr && saw_string && saw_directive && saw_regex && saw_arrow);
    CHECK(swift_is_keyword(SV_LIT("func")) && !swift_is_keyword(SV_LIT("get")));
    array_free(&toks);
    // `x?.y` is a postfix `?`; `a ?? b` one operator.
    SwiftTokenList t2 = swift_lex(SV_LIT("x?.y ?? z"));
    CHECK(sv_eq_cstr(t2.items[1].text, "?") && sv_eq_cstr(t2.items[2].text, ".") && sv_eq_cstr(t2.items[4].text, "??"));
    array_free(&t2);
}

// A large generated file formats quickly and is a fixed point.
static void test_large(void) {
    Str src = str_from(SV_LIT("import Foundation\n\n"));
    for (int i = 0; i < 3000; i++) {
        str_appendf(&src, "/// Function %d.\n", i);
        str_appendf(&src, "public func f%d(_ a: Int, b: [String: Double]) throws -> Int? {\n", i);
        str_append_cstr(&src, "    let x = a * 2 + Int(b[\"k\"] ?? 0)\n    return x > 0 ? x : nil\n}\n\n");
    }
    str_truncate(&src, src.len - 1);
    const int64_t t0 = time_monotonic_ns();
    SwiftFormatResult r = format_default(str_view(&src));
    const double ms = (double)(time_monotonic_ns() - t0) / 1e6;
    CHECK(r.ok);
    CHECK(result_is(&r, str_view(&src)));
    size_t lines = 0;
    for (size_t i = 0; i < src.len; i++) lines += src.ptr[i] == '\n';
    printf("swift_format_test: %zu lines in %.1f ms\n", lines, ms);
    CHECK(ms < 3000);
    swift_format_result_free(&r);
    str_free(&src);
}

// The datamunge-shaped fixture (test/fixtures/swift) is a fixed point.
static void test_fixtures(void) {
#ifdef MEP_SOURCE_DIR
    static const char *const names[] = {"/test/fixtures/swift/example.swift", "/test/fixtures/swift/Sources/Datamunge/Datamunge.swift"};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        Str path = str_from(SV_LIT(MEP_SOURCE_DIR));
        str_append_cstr(&path, names[i]);
        Str src = read_path(str_cstr(&path));
        if (src.len) {
            SwiftFormatResult r = format_default(str_view(&src));
            if (!r.ok) fprintf(stderr, "%s: %s (line %d)\n", str_cstr(&path), str_cstr(&r.error), r.error_line);
            CHECK(r.ok);
            if (!result_is(&r, str_view(&src))) {
                StrView a = str_view(&src), b = str_view(&r.text), la, lb;
                for (int n = 1; next_line(&a, &la) && next_line(&b, &lb); n++) {
                    if (!sv_eq(la, lb)) {
                        fprintf(stderr, "%s differs at line %d:\n  want %.*s\n  got  %.*s\n", names[i], n, (int)la.len, la.ptr,
                                (int)lb.len, lb.ptr);
                        break;
                    }
                }
            }
            CHECK(result_is(&r, str_view(&src)));
            swift_format_result_free(&r);
        }
        str_free(&src);
        str_free(&path);
    }
#endif
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--format") == 0) return format_files(argc, argv);
    if (argc >= 2 && strcmp(argv[1], "--check") == 0) return check_files(argc, argv);
    test_cases();
    test_options();
    test_refusals();
    test_lexer();
    test_large();
    test_fixtures();
    printf("swift_format_test: %d checks passed\n", g_checks);
    return 0;
}
