// mep's Swift formatter, driven directly.
//
// `mep-swift-format-test` runs the checks below;
// `mep-swift-format-test --format [--indent N] FILE...` prints each file
// formatted ('-' reads stdin); `--check FILE...` reports, per file, whether it
// formats, whether the result is a fixed point and how many lines change.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "swift_format.h"

namespace {
int g_checks = 0;

void Check(bool ok, const char *expr, int line) {
    g_checks++;
    if (ok) return;
    std::fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    std::abort();
}
#define CHECK(c) Check((c), #c, __LINE__)

std::string ReadPath(const std::string &arg) {
    std::stringstream ss;
    if (arg == "-") {
        ss << std::cin.rdbuf();
    } else {
        std::ifstream in(arg, std::ios::binary);
        ss << in.rdbuf();
    }
    return ss.str();
}

int FormatFiles(int argc, char **argv) {
    swiftfmt::Options opts;
    int status = 0;
    for (int k = 2; k < argc; k++) {
        const std::string arg = argv[k];
        if (arg == "--indent" && k + 1 < argc) {
            opts.indent = std::atoi(argv[++k]);
            continue;
        }
        const swiftfmt::Result r = swiftfmt::Format(ReadPath(arg), opts);
        if (!r.ok) {
            std::fprintf(stderr, "%s:%d: %s\n", arg.c_str(), r.error_line, r.error.c_str());
            status = 1;
            continue;
        }
        std::fwrite(r.text.data(), 1, r.text.size(), stdout);
    }
    return status;
}

int CheckFiles(int argc, char **argv) {
    int status = 0;
    for (int k = 2; k < argc; k++) {
        const std::string src = ReadPath(argv[k]);
        const auto t0 = std::chrono::steady_clock::now();
        const swiftfmt::Result r = swiftfmt::Format(src);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (!r.ok) {
            std::printf("%s: refused (line %d: %s)\n", argv[k], r.error_line, r.error.c_str());
            status = 1;
            continue;
        }
        const swiftfmt::Result again = swiftfmt::Format(r.text);
        std::istringstream a(src), b(r.text);
        std::string la, lb;
        int changed = 0, first = 0;
        for (int n = 1; std::getline(a, la) && std::getline(b, lb); n++) {
            if (la != lb) {
                if (!first) first = n;
                changed++;
            }
        }
        const bool fixed = again.ok && again.text == r.text;
        if (!fixed) status = 1;
        std::printf("%s: %d lines changed%s%s, %.1f ms\n", argv[k], changed,
                    first ? (" (first at " + std::to_string(first) + ")").c_str() : "",
                    fixed ? "" : ", NOT A FIXED POINT", ms);
    }
    return status;
}

struct Case {
    const char *name;
    const char *in;
    const char *out;
};

// Input -> expected output. Every expected output must also be a fixed point.
const Case kCases[] = {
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

void TestCases() {
    for (const Case &c : kCases) {
        const swiftfmt::Result r = swiftfmt::Format(c.in);
        if (!r.ok || r.text != c.out) {
            std::fprintf(stderr, "case \"%s\":\n--- want ---\n%s--- got (%s) ---\n%s\n", c.name, c.out,
                         r.ok ? "ok" : r.error.c_str(), r.text.c_str());
        }
        CHECK(r.ok);
        CHECK(r.text == c.out);
        const swiftfmt::Result again = swiftfmt::Format(r.text);
        if (!again.ok || again.text != r.text) std::fprintf(stderr, "case \"%s\" is not a fixed point\n", c.name);
        CHECK(again.ok && again.text == r.text);
    }
}

void TestOptions() {
    swiftfmt::Options o;
    o.indent = 2;
    const swiftfmt::Result r = swiftfmt::Format("struct A {\nfunc f() {\nreturn\n}\n}\n", o);
    CHECK(r.ok);
    CHECK(r.text == "struct A {\n  func f() {\n    return\n  }\n}\n");
}

void TestRefusals() {
    // Unterminated literals and comments, unbalanced brackets: refused, text unchanged.
    for (const char *src : {"let s = \"abc\n", "let s = \"\"\"\nabc\n", "/* open\nlet x = 1\n", "func f() {\n",
                            "let x = (1))\n", "let y = [1, 2)\n"}) {
        const swiftfmt::Result r = swiftfmt::Format(src);
        if (r.ok) std::fprintf(stderr, "not refused: %s\n", src);
        CHECK(!r.ok);
        CHECK(r.text == src);
        CHECK(!r.error.empty());
    }
    // A multi-line string whose lines cannot move left without changing its value stays put.
    const char *src = "        let s = \"\"\"\n  a\n  \"\"\"\n";
    const swiftfmt::Result r = swiftfmt::Format(src);
    CHECK(r.ok);
    CHECK(r.text == "let s = \"\"\"\n  a\n  \"\"\"\n");
}

void TestLexer() {
    using swiftfmt::TokKind;
    const std::string src =
        "/// Doc\n@objc public func f(_ x: Int) -> String? { return \"a\\(x)b\" } // c\n#if DEBUG\nlet r = #/a/#\n#endif\n";
    const std::vector<swiftfmt::Token> toks = swiftfmt::Lex(src);
    CHECK(toks[0].kind == TokKind::DocComment);
    bool saw_attr = false, saw_string = false, saw_directive = false, saw_regex = false, saw_arrow = false;
    for (const swiftfmt::Token &t : toks) {
        if (t.kind == TokKind::Attribute && t.text == "@objc") saw_attr = true;
        if (t.kind == TokKind::String && t.text == "\"a\\(x)b\"") saw_string = true;
        if (t.kind == TokKind::Directive && t.text == "#if DEBUG") saw_directive = true;
        if (t.kind == TokKind::Regex && t.text == "#/a/#") saw_regex = true;
        if (t.kind == TokKind::Operator && t.text == "->") saw_arrow = true;
    }
    CHECK(saw_attr && saw_string && saw_directive && saw_regex && saw_arrow);
    CHECK(swiftfmt::IsKeyword("func") && !swiftfmt::IsKeyword("get"));
    // `x?.y` is a postfix `?`; `a ?? b` one operator.
    const std::vector<swiftfmt::Token> t2 = swiftfmt::Lex("x?.y ?? z");
    CHECK(t2[1].text == "?" && t2[2].text == "." && t2[4].text == "??");
}

// A large generated file formats quickly and is a fixed point.
void TestLarge() {
    std::string src = "import Foundation\n\n";
    for (int i = 0; i < 3000; i++) {
        src += "/// Function " + std::to_string(i) + ".\n";
        src += "public func f" + std::to_string(i) + "(_ a: Int, b: [String: Double]) throws -> Int? {\n";
        src += "    let x = a * 2 + Int(b[\"k\"] ?? 0)\n    return x > 0 ? x : nil\n}\n\n";
    }
    src.pop_back();
    const auto t0 = std::chrono::steady_clock::now();
    const swiftfmt::Result r = swiftfmt::Format(src);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    CHECK(r.ok);
    CHECK(r.text == src);
    std::printf("swift_format_test: %zu lines in %.1f ms\n", static_cast<size_t>(std::count(src.begin(), src.end(), '\n')), ms);
    CHECK(ms < 3000);
}

// The datamunge-shaped fixture (test/fixtures/swift) is a fixed point.
void TestFixtures() {
#ifdef MEP_SOURCE_DIR
    for (const char *name : {"/test/fixtures/swift/example.swift", "/test/fixtures/swift/Sources/Datamunge/Datamunge.swift"}) {
        const std::string path = std::string(MEP_SOURCE_DIR) + name;
        const std::string src = ReadPath(path);
        if (src.empty()) continue;
        const swiftfmt::Result r = swiftfmt::Format(src);
        if (!r.ok) std::fprintf(stderr, "%s: %s (line %d)\n", path.c_str(), r.error.c_str(), r.error_line);
        CHECK(r.ok);
        if (r.text != src) {
            std::istringstream a(src), b(r.text);
            std::string la, lb;
            for (int n = 1; std::getline(a, la) && std::getline(b, lb); n++) {
                if (la != lb) {
                    std::fprintf(stderr, "%s differs at line %d:\n  want %s\n  got  %s\n", name, n, la.c_str(), lb.c_str());
                    break;
                }
            }
        }
        CHECK(r.text == src);
    }
#endif
}

}  // namespace

int main(int argc, char **argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--format") == 0) return FormatFiles(argc, argv);
    if (argc >= 2 && std::strcmp(argv[1], "--check") == 0) return CheckFiles(argc, argv);
    TestCases();
    TestOptions();
    TestRefusals();
    TestLexer();
    TestLarge();
    TestFixtures();
    std::printf("swift_format_test: %d checks passed\n", g_checks);
    return 0;
}
