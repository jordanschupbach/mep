// Windowless test for objc_lsp.cpp -- the analysis half of mep's own
// Objective-C language server (`mep-objc-lsp`) -- and for m_dialect.h, which
// tells Objective-C .m/.h files from Octave's and C's. Drives the pure
// functions directly: no process, no JSON-RPC client. CHECK(), never
// assert(): the Release build strips assert(). The workspace is
// test/fixtures/objc: a header with doc comments (Shapes.h), its
// implementation (Shapes.m) and a program using both (main.m). The real
// datamunge binding is indexed when it is found (MEP_OBJC_DATAMUNGE names the
// datamunge checkout); the clang and clang-format checks run only when those
// are on PATH.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include "m_dialect.h"
#include "objc_lsp.h"

namespace {
int g_checks = 0;

void Check(bool ok, const char *expr, int line) {
    g_checks++;
    if (ok) return;
    std::fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    std::abort();
}
#define CHECK(c) Check((c), #c, __LINE__)

bool Has(const std::string &hay, const std::string &needle) { return hay.find(needle) != std::string::npos; }

std::vector<std::string> L(const std::string &text) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : text) {
        if (c == '\n') {
            out.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    out.push_back(cur);
    return out;
}

std::string ReadFile(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

const std::string kFixtures = std::string(MEP_SOURCE_DIR) + "/test/fixtures/objc";
const std::string kMain = kFixtures + "/main.m";
const std::string kHeader = kFixtures + "/Shapes.h";
const std::string kImpl = kFixtures + "/Shapes.m";

// The (line, col) of the `nth` occurrence of `needle`, plus `delta`.
std::pair<int, int> Find(const std::vector<std::string> &lines, const std::string &needle, int nth = 0, int delta = 0) {
    for (size_t l = 0; l < lines.size(); l++) {
        for (size_t at = lines[l].find(needle); at != std::string::npos; at = lines[l].find(needle, at + 1)) {
            if (nth-- == 0) return {static_cast<int>(l), static_cast<int>(at) + delta};
        }
    }
    std::fprintf(stderr, "fixture has no %s\n", needle.c_str());
    std::abort();
}

bool HasLabel(const std::vector<ObjcLspCompletionItem> &items, const std::string &label) {
    for (const auto &it : items) {
        if (it.label == label) return true;
    }
    return false;
}

std::string Labels(const std::vector<ObjcLspCompletionItem> &items) {
    std::string s;
    for (const auto &it : items) s += it.label + " ";
    return s;
}

// Completion at the end of `text` inserted as a statement in main.m's @autoreleasepool block.
std::vector<ObjcLspCompletionItem> CompleteAfter(const std::string &text) {
    std::string src = ReadFile(kMain);
    const size_t at = src.find("        printf(\"%f %ld");
    src.insert(at, "        " + text + "\n");
    const auto lines = L(src);
    const auto [line, col] = Find(lines, "        " + text, 0, static_cast<int>(text.size()) + 8);
    const auto doc = ObjcLspAnalyze(lines, kMain);
    return ObjcLspCompletions(*doc, line, col);
}

void TestDialect() {
    // .m: Octave unless the text says Objective-C.
    CHECK(std::string(MDialect("function y = f(x)\n  y = x + 1;\nend\n")) == "octave");
    CHECK(std::string(MDialect("% a script\n# comment\nx = [1 2 3];\ndisp(x)\n")) == "octave");
    CHECK(std::string(MDialect("x = 1;\n- (x)\n")) == "octave");
    CHECK(std::string(MDialect("#import <Foundation/Foundation.h>\nint main(void) { return 0; }\n")) == "objc");
    CHECK(std::string(MDialect("// header\n#include \"DM.h\"\n")) == "objc");
    CHECK(std::string(MDialect("@implementation Foo\n@end\n")) == "objc");
    CHECK(std::string(MDialect("- (void)run {\n}\n")) == "objc");
    CHECK(std::string(MDialect("/*\n@interface in a comment\n*/\nx = 1;\n")) == "octave");
    // .h: an Objective-C header only on clear evidence.
    CHECK(ObjcHeader("#import <Foundation/Foundation.h>\n@interface A : NSObject\n@end\n"));
    CHECK(ObjcHeader("#pragma once\n@class B;\n"));
    CHECK(ObjcHeader("#ifndef X_H\n#define X_H\nNS_ASSUME_NONNULL_BEGIN\nNS_ASSUME_NONNULL_END\n#endif\n"));
    CHECK(ObjcHeader("#import \"Other.h\"\n"));
    CHECK(!ObjcHeader("#ifndef X_H\n#define X_H\n#include <stdio.h>\nint f(int x);\n#endif\n"));
    CHECK(!ObjcHeader("#pragma once\n#include <vector>\nnamespace a { class B { public: int x; }; }\n"));
    CHECK(!ObjcHeader("#import \"msxml6.tlb\" rename_namespace(\"x\")\nstruct S { int a; };\n"));
    CHECK(!ObjcHeader("// @interface in a comment\n/* @class X; */\nint g;\n"));
    CHECK(!ObjcHeader("#define AT(x) @x\nint at;\n"));
    CHECK(IsObjcSource("mm", "int main() {}\n"));
    CHECK(IsObjcSource("M", "@interface A\n@end\n"));
    CHECK(!IsObjcSource("m", "disp(1)\n"));
    CHECK(!IsObjcSource("c", "@interface A\n@end\n"));
}

void TestDiagnostics() {
    for (const std::string &f : {kMain, kHeader, kImpl}) {
        const auto doc = ObjcLspAnalyze(L(ReadFile(f)), f);
        const auto diags = ObjcLspDiagnostics(*doc);
        for (const auto &d : diags) std::fprintf(stderr, "%s\n", ObjcLspFormatDiagnostic(f, d).c_str());
        CHECK(diags.empty());
    }
    const auto bad = ObjcLspAnalyze(L("int main(void) {\n    int x = ;\n    [foo bar\n}\n"), "");
    const auto diags = ObjcLspDiagnostics(*bad);
    CHECK(!diags.empty());
    CHECK(diags[0].severity == ObjcLspSeverity::Error);
    CHECK(diags[0].range.line >= 1);
    CHECK(Has(ObjcLspFormatDiagnostic("x.m", diags[0]), "x.m:"));
    CHECK(ObjcLspDiagnosticFails(diags[0]));
    // Constructs the vendored grammar was patched for, and literals, blocks, generics.
    CHECK(ObjcLspDiagnostics(*ObjcLspAnalyze(L("NS_ASSUME_NONNULL_BEGIN\n"
                                               "typedef NS_ENUM(NSInteger, K) { KA, KB };\n"
                                               "typedef NS_OPTIONS(NSUInteger, O) { OA = 1 << 0 };\n"
                                               "@interface A : NSObject <NSCopying>\n"
                                               "@property (nonatomic, copy, nullable) void (^cb)(int);\n"
                                               "- (NSArray<NSString *> *)names;\n"
                                               "@end\n"
                                               "NS_ASSUME_NONNULL_END\n")))
              .empty());
    CHECK(ObjcLspDiagnostics(*ObjcLspAnalyze(L("void f(void) {\n"
                                               "    NSDictionary *d = @{@\"a\": @1, @\"b\": @[@2.5, @YES]};\n"
                                               "    void (^blk)(id) = ^(id x) { NSLog(@\"%@\", x); };\n"
                                               "    @try { blk(d); } @catch (NSException *e) { } @finally { }\n"
                                               "}\n")))
              .empty());
    // Without MEP_OBJC_LINT=1, clang does not run.
    ::unsetenv("MEP_OBJC_LINT");
    bool ran = true;
    CHECK(ObjcLspClangLint(L("int main(void) { return x; }\n"), "", &ran).empty());
    CHECK(!ran);
}

void TestClangLint() {
    ::setenv("MEP_OBJC_LINT", "1", 1);
    bool ran = false;
    const auto t0 = std::chrono::steady_clock::now();
    const auto diags = ObjcLspClangLint(L("int main(void) {\n    return undefined_name;\n}\n"), kFixtures + "/x.m", &ran);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    ::unsetenv("MEP_OBJC_LINT");
    if (!ran) {
        std::printf("objc_lsp_test: no clang on PATH, clang -fsyntax-only checks skipped\n");
        return;
    }
    std::printf("objc_lsp_test: clang -fsyntax-only ran in %lld ms\n", static_cast<long long>(ms));
    CHECK(!diags.empty());
    CHECK(diags[0].range.line == 1);
    CHECK(diags[0].range.col == 11);
    CHECK(diags[0].code == "clang");
    CHECK(Has(diags[0].message, "undefined_name"));
}

void TestWorkspace() {
    ::unsetenv("MEP_OBJC_PATH");
    ObjcLspSetWorkspace({kFixtures});
    CHECK(ObjcLspIndexSize() > 10);
    // --doc forms.
    CHECK(Has(ObjcLspDocFor("Shape", nullptr), "A shape with an area."));
    CHECK(Has(ObjcLspDocFor("Shape", nullptr), "`- scaleBy:around:y:`"));
    CHECK(Has(ObjcLspDocFor("Shape.area", nullptr), "- (double)area"));
    CHECK(Has(ObjcLspDocFor("Shape.name", nullptr), "The shape's name."));
    CHECK(Has(ObjcLspDocFor("+[Shape unitSquare]", nullptr), "A unit square."));
    CHECK(ObjcLspDocFor("-[Shape unitSquare]", nullptr).empty());
    const std::string init = ObjcLspDocFor("Shape initWithName:sides:", nullptr);
    CHECK(Has(init, "**Parameters**"));
    CHECK(Has(init, "- `sides` — The number of sides; 0 for a circle."));
    CHECK(Has(init, "**Returns** The shape."));
    CHECK(Has(ObjcLspDocFor("scaleBy:around:y:", nullptr), "along both axes"));
    CHECK(Has(ObjcLspDocFor("ShapeKindSquare", nullptr), "in `ShapeKind`"));
    CHECK(Has(ObjcLspDocFor("ShapeKindCircle", nullptr), "round"));  // a trailing `///<`
    CHECK(Has(ObjcLspDocFor("ShapePerimeter", nullptr), "double ShapePerimeter(Shape *shape, double scale)"));
    CHECK(Has(ObjcLspDocFor("NSLog", nullptr), "Logs a message"));
    CHECK(Has(ObjcLspDocFor("NSString.UTF8String", nullptr), "UTF-8"));
    CHECK(ObjcLspDocFor("NoSuchThing", nullptr).empty());
    // A saved file is read again.
    ObjcLspIndexFile(kHeader);
    CHECK(Has(ObjcLspDocFor("Shape", nullptr), "A shape with an area."));
}

void TestCompletion() {
    // `[Class ` -> class methods; `[instance ` -> instance methods.
    auto items = CompleteAfter("[Shape ");
    CHECK(HasLabel(items, "unitSquare"));
    CHECK(HasLabel(items, "alloc"));
    CHECK(!HasLabel(items, "area"));
    items = CompleteAfter("[sq ");
    CHECK(HasLabel(items, "area"));
    CHECK(HasLabel(items, "scaleBy:around:y:"));
    CHECK(HasLabel(items, "initWithName:sides:"));
    CHECK(HasLabel(items, "isKindOfClass:"));  // NSObject's, through the superclass
    CHECK(!HasLabel(items, "unitSquare"));
    for (const auto &it : items) {
        if (it.label == "scaleBy:around:y:") {
            CHECK(it.insert_text == "scaleBy:");
            CHECK(Has(it.documentation, "along both axes"));
            CHECK(Has(it.detail, "- (void)scaleBy:(double)factor"));
        }
    }
    items = CompleteAfter("[sq sc");
    CHECK(HasLabel(items, "scaleBy:around:y:"));
    CHECK(!HasLabel(items, "area"));
    CHECK(items[0].replace_end - items[0].replace_start == 2);
    // After a keyword argument: the selector's next part.
    items = CompleteAfter("[sq scaleBy:2.0 ");
    if (!HasLabel(items, "around:")) std::fprintf(stderr, "completions: %s\n", Labels(items).c_str());
    CHECK(HasLabel(items, "around:"));
    CHECK(items.size() == 1);
    items = CompleteAfter("[sq scaleBy:2.0 around:1 ");
    CHECK(HasLabel(items, "y:"));
    // Nested messages: alloc keeps the class, init returns instancetype.
    CHECK(HasLabel(CompleteAfter("[[Shape alloc] "), "initWithName:sides:"));
    CHECK(HasLabel(CompleteAfter("[[[Shape alloc] initWithName:@\"a\" sides:1] "), "area"));
    CHECK(HasLabel(CompleteAfter("[[Shape unitSquare] "), "area"));
    // `id` typed by its initializer.
    CHECK(HasLabel(CompleteAfter("[any "), "area"));
    // Dot syntax: properties (and getters).
    items = CompleteAfter("sq.");
    CHECK(HasLabel(items, "name"));
    CHECK(HasLabel(items, "sides"));
    CHECK(HasLabel(items, "area"));
    CHECK(HasLabel(items, "description"));
    CHECK(!HasLabel(items, "scaleBy:around:y:"));
    CHECK(HasLabel(CompleteAfter("sq.name."), "UTF8String"));
    CHECK(HasLabel(CompleteAfter("sq.name.len"), "length"));
    // Generics: the element type of NSArray<Shape *>.
    CHECK(HasLabel(CompleteAfter("all.firstObject."), "sides"));
    CHECK(HasLabel(CompleteAfter("all[0]."), "sides"));
    CHECK(HasLabel(CompleteAfter("[all[0] "), "area"));
    CHECK(HasLabel(CompleteAfter("[[all objectAtIndex:0] "), "area"));
    // Literals and Foundation.
    CHECK(HasLabel(CompleteAfter("[@\"x\" "), "stringByAppendingString:"));
    CHECK(HasLabel(CompleteAfter("[NSString "), "stringWithFormat:"));
    CHECK(HasLabel(CompleteAfter("[@[] "), "componentsJoinedByString:"));
    CHECK(HasLabel(CompleteAfter("@(1)."), "doubleValue"));
    // Casts.
    CHECK(HasLabel(CompleteAfter("[(Shape *)any "), "area"));
    CHECK(HasLabel(CompleteAfter("((Shape *)any)."), "sides"));
    // Plain identifiers: locals, declarations, keywords, Foundation.
    items = CompleteAfter("s");
    CHECK(HasLabel(items, "sq"));
    CHECK(!HasLabel(items, "s"));  // the loop variable is out of scope here
    CHECK(HasLabel(items, "sizeof"));
    CHECK(HasLabel(CompleteAfter("Sha"), "ShapePerimeter"));
    CHECK(HasLabel(CompleteAfter("Sha"), "ShapeKindCircle"));
    CHECK(HasLabel(CompleteAfter("NSL"), "NSLog"));
    CHECK(HasLabel(CompleteAfter("NSMutableA"), "NSMutableArray"));
    CHECK(HasLabel(CompleteAfter("@auto"), "autoreleasepool"));
    // The receiver itself is being typed: identifiers.
    CHECK(HasLabel(CompleteAfter("[s"), "sq"));
    // Inside the implementation: self (instance and class side), ivars.
    const std::string impl = ReadFile(kImpl);
    {
        std::string src = impl;
        src.insert(src.find("    return _scale * _scale;"), "    [self \n");
        const auto lines = L(src);
        const auto [line, col] = Find(lines, "    [self ", 0, 10);
        const auto doc = ObjcLspAnalyze(lines, kImpl);
        items = ObjcLspCompletions(*doc, line, col);
        CHECK(HasLabel(items, "area"));
        CHECK(!HasLabel(items, "unitSquare"));
        items = ObjcLspCompletions(*doc, line, 5);
        CHECK(HasLabel(items, "self"));
    }
    {
        std::string src = impl;
        src.insert(src.find("    return [[self alloc]"), "    [self \n");
        const auto lines = L(src);
        const auto [line, col] = Find(lines, "    [self ", 0, 10);
        const auto doc = ObjcLspAnalyze(lines, kImpl);
        items = ObjcLspCompletions(*doc, line, col);
        CHECK(HasLabel(items, "unitSquare"));
        CHECK(!HasLabel(items, "area"));
    }
    {
        std::string src = impl;
        src.insert(src.find("    return _scale * _scale;"), "    _sc\n");
        const auto lines = L(src);
        const auto [line, col] = Find(lines, "    _sc", 0, 7);
        items = ObjcLspCompletions(*ObjcLspAnalyze(lines, kImpl), line, col);
        CHECK(HasLabel(items, "_scale"));
    }
}

void TestHoverAndSignature() {
    const auto lines = L(ReadFile(kMain));
    const auto doc = ObjcLspAnalyze(lines, kMain);
    auto [l, c] = Find(lines, "[s area]", 0, 4);
    auto h = ObjcLspHover(*doc, l, c);
    CHECK(h.found);
    CHECK(Has(h.text, "- (double)area"));
    CHECK(Has(h.text, "The area."));
    CHECK(Has(h.text, "Shapes.h:"));
    std::tie(l, c) = Find(lines, "Shape unitSquare", 0, 8);
    h = ObjcLspHover(*doc, l, c);
    CHECK(Has(h.text, "+ (instancetype)unitSquare"));
    std::tie(l, c) = Find(lines, "Shape *sq", 0, 1);
    h = ObjcLspHover(*doc, l, c);
    CHECK(Has(h.text, "@interface Shape : NSObject"));
    CHECK(Has(h.text, "A shape with an area."));
    CHECK(Has(h.text, "```\nShape *s ="));  // the @code block
    std::tie(l, c) = Find(lines, "around:0", 0, 2);
    h = ObjcLspHover(*doc, l, c);
    CHECK(Has(h.text, "scaleBy:(double)factor around:(double)x y:(double)y"));
    std::tie(l, c) = Find(lines, "s.name", 0, 3);
    h = ObjcLspHover(*doc, l, c);
    CHECK(Has(h.text, "The shape's name."));
    std::tie(l, c) = Find(lines, "UTF8String", 0, 1);
    CHECK(Has(ObjcLspHover(*doc, l, c).text, "NUL-terminated UTF-8"));
    std::tie(l, c) = Find(lines, "ShapePerimeter(", 0, 2);
    CHECK(Has(ObjcLspHover(*doc, l, c).text, "The perimeter of a shape."));
    std::tie(l, c) = Find(lines, "sq scaleBy", 0, 1);
    h = ObjcLspHover(*doc, l, c);
    CHECK(Has(h.text, "Shape *sq"));
    CHECK(Has(h.text, "local variable"));
    std::tie(l, c) = Find(lines, "printf(", 0, 2);
    CHECK(Has(ObjcLspHover(*doc, l, c).text, "Writes formatted output to stdout."));
    std::tie(l, c) = Find(lines, "[any sides]", 0, 6);
    CHECK(Has(ObjcLspHover(*doc, l, c).text, "The number of sides."));
    // Signature help: the keyword selector, its current part.
    std::string src = ReadFile(kMain);
    src.insert(src.find("        printf(\"%f %ld"), "        [sq scaleBy:2 around:\n");
    auto ls = L(src);
    std::tie(l, c) = Find(ls, "        [sq scaleBy:2 around:", 0, 30);
    auto sd = ObjcLspAnalyze(ls, kMain);
    auto sh = ObjcLspSignatureAt(*sd, l, c);
    CHECK(sh.found);
    CHECK(sh.label == "- (void)scaleBy:(double)factor around:(double)x y:(double)y");
    CHECK(sh.params.size() == 3);
    CHECK(sh.params[1] == "around:(double)x");
    CHECK(sh.active_param == 1);
    CHECK(Has(sh.documentation, "along both axes"));
    sh = ObjcLspSignatureAt(*sd, l, c - 8);  // inside `scaleBy:`'s argument
    CHECK(sh.found);
    CHECK(sh.active_param == 0);
    // The second part of initWithName:sides:.
    src = ReadFile(kMain);
    src.insert(src.find("        printf(\"%f %ld"), "        [[Shape alloc] initWithName:@\"x\" sides:\n");
    ls = L(src);
    std::tie(l, c) = Find(ls, "@\"x\" sides:", 0, 11);
    sd = ObjcLspAnalyze(ls, kMain);
    sh = ObjcLspSignatureAt(*sd, l, c);
    CHECK(sh.found);
    CHECK(sh.active_param == 1);
    CHECK(Has(sh.documentation, "The number of sides"));
    // A C function call.
    std::tie(l, c) = Find(lines, "ShapePerimeter(sq, ", 0, 19);
    sh = ObjcLspSignatureAt(*doc, l, c);
    CHECK(sh.found);
    CHECK(sh.label == "double ShapePerimeter(Shape *shape, double scale)");
    CHECK(sh.active_param == 1);
    std::tie(l, c) = Find(lines, "printf(\"%f %ld", 0, 7);
    sh = ObjcLspSignatureAt(*doc, l, c);
    CHECK(sh.found);
    CHECK(Has(sh.label, "printf(const char *format, ...)"));
}

void TestNavigation() {
    const auto lines = L(ReadFile(kMain));
    const auto doc = ObjcLspAnalyze(lines, kMain);
    // A method: its declaration and its implementation.
    auto [l, c] = Find(lines, "Shape unitSquare", 0, 8);
    auto defs = ObjcLspDefinition(*doc, l, c);
    bool in_h = false, in_m = false;
    for (const auto &d : defs) {
        in_h = in_h || std::filesystem::path(d.path).filename() == "Shapes.h";
        in_m = in_m || std::filesystem::path(d.path).filename() == "Shapes.m";
    }
    CHECK(in_h);
    CHECK(in_m);
    std::tie(l, c) = Find(lines, "[s area]", 0, 4);
    in_m = false;
    for (const auto &d : ObjcLspDefinition(*doc, l, c)) in_m = in_m || std::filesystem::path(d.path).filename() == "Shapes.m";
    CHECK(in_m);
    // A class: its @interface first.
    std::tie(l, c) = Find(lines, "Shape *sq", 0, 1);
    defs = ObjcLspDefinition(*doc, l, c);
    CHECK(!defs.empty());
    CHECK(std::filesystem::path(defs[0].path).filename() == "Shapes.h");
    CHECK(defs[0].range.line == Find(L(ReadFile(kHeader)), "@interface Shape", 0).first);
    // A local.
    std::tie(l, c) = Find(lines, "sq scaleBy", 0, 0);
    defs = ObjcLspDefinition(*doc, l, c);
    CHECK(defs.size() == 1);
    CHECK(defs[0].path.empty());
    CHECK(defs[0].range.line == Find(lines, "Shape *sq").first);
    // Foundation's names have no file.
    std::tie(l, c) = Find(lines, "printf(", 0, 1);
    CHECK(ObjcLspDefinition(*doc, l, c).empty());
    // From the implementation to the header's declaration.
    const auto ilines = L(ReadFile(kImpl));
    const auto idoc = ObjcLspAnalyze(ilines, kImpl);
    std::tie(l, c) = Find(ilines, "(double)area", 0, 9);
    defs = ObjcLspDefinition(*idoc, l, c);
    bool to_header = false;
    for (const auto &d : defs) to_header = to_header || std::filesystem::path(d.path).filename() == "Shapes.h";
    CHECK(to_header);
    // References and rename: a local within its scope.
    std::tie(l, c) = Find(lines, "Shape *sq", 0, 7);
    auto refs = ObjcLspReferences(*doc, l, c);
    CHECK(refs.size() == 4);
    CHECK(refs[0].is_definition);
    std::string err;
    auto edits = ObjcLspRename(*doc, l, c, "square", &err);
    CHECK(err.empty());
    CHECK(edits.size() == 4);
    CHECK(edits[0].new_text == "square");
    ObjcLspRename(*doc, l, c, "1bad", &err);
    CHECK(!err.empty());
    // The loop variable `s` is not `sq`, nor the `%s` in a string.
    std::tie(l, c) = Find(lines, "(Shape *s in", 0, 8);
    refs = ObjcLspReferences(*doc, l, c);
    CHECK(refs.size() == 3);
    // A selector part: every message with that selector, and nothing else.
    std::tie(l, c) = Find(lines, "[s area]", 0, 4);
    refs = ObjcLspReferences(*doc, l, c);
    CHECK(refs.size() == 1);
    const auto rt = ObjcLspPrepareRename(*doc, l, c);
    CHECK(rt.found);
    CHECK(rt.placeholder == "area");
    // Foundation's names and keywords are not renamed.
    std::tie(l, c) = Find(lines, "printf(", 0, 1);
    CHECK(!ObjcLspPrepareRename(*doc, l, c).found);
    std::tie(l, c) = Find(lines, "return 0", 0, 1);
    CHECK(!ObjcLspPrepareRename(*doc, l, c).found);
    // In the implementation: a method's own selector part in its header and in messages.
    std::tie(l, c) = Find(ilines, "initWithName:(NSString", 0, 2);
    refs = ObjcLspReferences(*idoc, l, c);
    CHECK(refs.size() == 2);  // the definition and `[[self alloc] initWithName:...]`
    // An instance variable, used bare in methods.
    std::tie(l, c) = Find(ilines, "double _scale", 0, 8);
    refs = ObjcLspReferences(*idoc, l, c);
    CHECK(refs.size() == 5);
}

void TestOutline() {
    const auto hlines = L(ReadFile(kHeader));
    const auto hdoc = ObjcLspAnalyze(hlines, kHeader);
    const auto syms = ObjcLspSymbols(*hdoc);
    int cls = -1;
    for (size_t i = 0; i < syms.size(); i++) {
        if (syms[i].name == "Shape") cls = static_cast<int>(i);
    }
    CHECK(cls >= 0);
    CHECK(syms[static_cast<size_t>(cls)].kind == ObjcLspSymbolKind::Class);
    int methods = 0, props = 0;
    for (const auto &s : syms) {
        if (s.parent == cls && s.kind == ObjcLspSymbolKind::Method) methods++;
        if (s.parent == cls && s.kind == ObjcLspSymbolKind::Property) props++;
    }
    CHECK(methods == 4);
    CHECK(props == 2);
    bool square = false;
    for (const auto &s : syms) {
        if (s.name == "+unitSquare") square = true;
        if (s.name == "ShapeKindSquare") CHECK(s.kind == ObjcLspSymbolKind::EnumMember && s.parent >= 0);
    }
    CHECK(square);
    const auto rows = ObjcLspOutline(*hdoc);
    CHECK(!rows.empty());
    bool init = false;
    for (const auto &r : rows) {
        if (r.qualified == "-[Shape initWithName:sides:]") {
            init = true;
            CHECK(r.kind == "method");
            CHECK(r.summary == "Creates a shape.");
            CHECK(r.depth == 1);
        }
    }
    CHECK(init);
    // Folds: the @interface, a method body, the doc comment runs.
    const auto folds = ObjcLspFolds(*hdoc);
    bool iface = false, comment = false;
    for (const auto &f : folds) {
        if (f.start_line == Find(hlines, "@interface Shape").first) iface = true;
        if (f.kind == "comment") comment = true;
    }
    CHECK(iface);
    CHECK(comment);
    const auto ilines = L(ReadFile(kImpl));
    const auto ifolds = ObjcLspFolds(*ObjcLspAnalyze(ilines, kImpl));
    bool body = false;
    for (const auto &f : ifolds) {
        if (f.start_line == Find(ilines, "- (instancetype)initWithName").first) body = true;
    }
    CHECK(body);
}

void TestFormat() {
    if (!ObjcLspCanFormat()) {
        std::printf("objc_lsp_test: no clang-format on PATH, formatting checks skipped\n");
        return;
    }
    std::string err;
    const std::string out = ObjcLspFormatText("@implementation A\n-(void)f{[self  g:1   h:2];}\n@end\n", &err, "a.m");
    CHECK(err.empty());
    CHECK(Has(out, "- (void)f {"));
    CHECK(Has(out, "[self g:1 h:2];"));
    const auto edits = ObjcLspFormat(L("int  x;\n"), &err, "a.m");
    CHECK(err.empty());
    CHECK(edits.size() == 1);
    CHECK(edits[0].new_text == "int x;");
    CHECK(ObjcLspFormat(L("int x;\n"), &err, "a.m").empty());
}

void TestRunCommand() {
    const std::string cmd = ObjcLspRunCommand(kMain);
    CHECK(Has(cmd, "clang"));
    CHECK(Has(cmd, "'" + kMain + "'"));
    CHECK(Has(cmd, "/mep/objc/"));
    CHECK(Has(cmd, "-I'" + kFixtures + "'"));
}

void TestLargeFile() {
    std::string src = "#import <Foundation/Foundation.h>\n";
    for (int i = 0; i < 1500; i++) {
        const std::string n = std::to_string(i);
        src += "/// Class " + n + ".\n@interface C" + n + " : NSObject\n/// Method.\n- (int)m" + n +
               ":(int)a b:(NSString *)b;\n/// Property.\n@property (nonatomic) double p" + n + ";\n@end\n\n";
    }
    const auto lines = L(src);
    const auto t0 = std::chrono::steady_clock::now();
    const auto doc = ObjcLspAnalyze(lines, "");
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    std::printf("objc_lsp_test: analysed a %zu-line file in %lld ms\n", lines.size(), static_cast<long long>(ms));
    CHECK(ObjcLspSymbols(*doc).size() == 4500);
    CHECK(ObjcLspDiagnostics(*doc).empty());
    CHECK(ms < 3000);
}

void TestRealDatamunge() {
    const char *env = std::getenv("MEP_OBJC_DATAMUNGE");
    const char *home = std::getenv("HOME");
    const std::string root = env ? env : std::string(home ? home : "") + "/projects/datamunge";
    const std::string dir = root + "/src/datamungeobjc/objc";
    const std::string binding = dir + "/DM.h";
    if (!std::filesystem::exists(binding)) {
        std::printf("objc_lsp_test: no datamunge binding at %s, skipped\n", binding.c_str());
        return;
    }
    ::setenv("MEP_OBJC_PATH", dir.c_str(), 1);
    auto t0 = std::chrono::steady_clock::now();
    ObjcLspSetWorkspace({});
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    std::printf("objc_lsp_test: indexed datamunge's binding (DM.h + DM.m, %zu declarations) in %lld ms\n",
                ObjcLspIndexSize(), static_cast<long long>(ms));
    CHECK(ObjcLspIndexSize() > 6000);
    CHECK(ms < 3000);
    const std::string sel = ObjcLspDocFor("DMDataFrame initWithValues:names:", nullptr);
    std::printf("--- datamunge --doc \"DMDataFrame initWithValues:names:\" ---\n%s\n", sel.c_str());
    CHECK(Has(sel, "- (instancetype)initWithValues:(NSArray<NSNumber *> *)values names:(NSArray<NSString *> *)names"));
    CHECK(Has(sel, "Copy a numeric vector into a one-column DataFrame."));
    CHECK(Has(sel, "- `names` — Exactly one nonempty column name."));
    CHECK(Has(ObjcLspDocFor("DMDataFrame", nullptr), "`- addNumericColumn:values:`"));
    CHECK(Has(ObjcLspDocFor("DMDataFrame.nrows", nullptr), "datamunge::DataFrame::nrows"));
    // The binding itself as an open document.
    for (const std::string &f : {binding, dir + "/DM.m"}) {
        const auto blines = L(ReadFile(f));
        t0 = std::chrono::steady_clock::now();
        const auto bdoc = ObjcLspAnalyze(blines, f);
        ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        std::printf("objc_lsp_test: analysed datamunge's %s (%zu lines) in %lld ms\n",
                    std::filesystem::path(f).filename().c_str(), blines.size(), static_cast<long long>(ms));
        CHECK(ObjcLspDiagnostics(*bdoc).empty());
    }
    // The examples: clean, and hover/completion on datamunge calls. They `#import "DM.h"`, found
    // through MEP_OBJC_PATH.
    const std::filesystem::path examples = root + "/examples/objc";
    int files = 0;
    for (const auto &e : std::filesystem::directory_iterator(examples)) {
        if (e.path().extension() != ".m") continue;
        const auto elines = L(ReadFile(e.path().string()));
        const auto edoc = ObjcLspAnalyze(elines, e.path().string());
        const auto diags = ObjcLspDiagnostics(*edoc);
        for (const auto &d : diags) std::fprintf(stderr, "%s\n", ObjcLspFormatDiagnostic(e.path().string(), d).c_str());
        CHECK(diags.empty());
        files++;
    }
    CHECK(files >= 20);
    const std::string ex = (examples / "dataframe_ex.m").string();
    const auto elines = L(ReadFile(ex));
    const auto edoc = ObjcLspAnalyze(elines, ex);
    auto [l, c] = Find(elines, "[sales addStringColumn:", 0, 8);
    auto h = ObjcLspHover(*edoc, l, c);
    std::printf("--- hover on addStringColumn in dataframe_ex.m ---\n%s\n", h.text.c_str());
    CHECK(Has(h.text, "- (void)addStringColumn:(NSString *)columnName values:(NSArray<NSString *> *)values"));
    CHECK(Has(h.text, "datamunge::DataFrame::add_string_column"));
    std::tie(l, c) = Find(elines, "DMDataFrame *sales", 0, 1);
    CHECK(Has(ObjcLspHover(*edoc, l, c).text, "@interface DMDataFrame : DMObject"));
    std::tie(l, c) = Find(elines, "[sales ", 0, 7);
    const auto items = ObjcLspCompletions(*edoc, l, c);
    CHECK(HasLabel(items, "addNumericColumn:values:"));
    CHECK(HasLabel(items, "addNumericColumn:values:validMask:"));
    CHECK(HasLabel(items, "nrows"));
    std::printf("objc_lsp_test: %zu completions after `[sales `\n", items.size());
    ::unsetenv("MEP_OBJC_PATH");
}
}  // namespace

int main() {
    TestDialect();
    TestDiagnostics();
    TestClangLint();
    TestWorkspace();
    TestCompletion();
    TestHoverAndSignature();
    TestNavigation();
    TestOutline();
    TestFormat();
    TestRunCommand();
    TestLargeFile();
    TestRealDatamunge();
    std::printf("objc_lsp_test: %d checks passed\n", g_checks);
    return 0;
}
