#include "ruby_lsp.h"
#include "base/fs.h"
#include "base/mem.h"
#include "base/thread.h"
#include "ruby_lsp_cache.h"
#include "ruby_lsp_markdown.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks;
static Arena scratch;
static ARRAY(RubyNativeDocument *) documents;

static void Clear(void) {
    for (size_t i = 0; i < documents.len; ++i) ruby_lsp_document_free(documents.items[i]);
    array_free(&documents);
    arena_free(&scratch);
}

static void Check(bool ok, const char *expr, int line) {
    ++g_checks;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) Check((c), #c, __LINE__)

static const char *Save(Str text) {
    const char *saved = arena_strndup(&scratch, str_cstr(&text), text.len);
    str_free(&text);
    return saved;
}

static const char *Cat(const char *a, const char *b) {
    Str text = str_from(sv_from_cstr(a));
    str_append_cstr(&text, b);
    return Save(text);
}

static const char *Prefix(const char *text, size_t length) {
    return arena_strndup(&scratch, text, length);
}

static const char *Replace(const char *source, const char *part, const char *replacement) {
    const char *at = strstr(source, part);
    CHECK(at != NULL);
    Str text = str_from(sv_make(source, (size_t)(at - source)));
    str_append_cstr(&text, replacement);
    str_append_cstr(&text, at + strlen(part));
    return Save(text);
}

static bool Eq(const char *a, const char *b) { return strcmp(a, b) == 0; }
static bool Has(const char *text, const char *part) { return strstr(text, part) != NULL; }
static bool EqStr(Str text, const char *expected) { return sv_eq_cstr(str_view(&text), expected); }
static bool HasStr(Str text, const char *part) { return Has(str_cstr(&text), part); }

typedef ARRAY(StrView) TestLines;
static TestLines Lines(const char *text) {
    TestLines lines = {0};
    StrView rest = sv_from_cstr(text), line;
    while (sv_split_next(&rest, '\n', &line)) array_push(&lines, line);
    return lines;
}

static RubyNativeDocument *Analyze(const char *text, const char *path) {
    TestLines lines = Lines(text);
    RubyNativeDocument *doc = ruby_lsp_document_new(lines.items, lines.len, sv_from_cstr(path));
    array_free(&lines);
    array_push(&documents, doc);
    return doc;
}

static int LastLine(const char *text) {
    int line = 0;
    for (const char *p = text; *p; ++p) if (*p == '\n') ++line;
    return line;
}

static int LastCol(const char *text) {
    const char *last = strrchr(text, '\n');
    return (int)strlen(last ? last + 1 : text);
}

static void Pos(const char *src, const char *needle, int nth, int offset, int *line, int *col) {
    const char *at = src;
    for (int i = 0; i <= nth; ++i) {
        at = strstr(at, needle);
        if (!at) {
            fprintf(stderr, "test bug: %s not found\n", needle);
            abort();
        }
        if (i < nth) ++at;
    }
    at += offset;
    const char *row = src;
    *line = 0;
    for (const char *p = src; p < at; ++p) {
        if (*p == '\n') {
            ++*line;
            row = p + 1;
        }
    }
    *col = (int)(at - row);
}

static const char *ReadFile(const char *path) {
    Str text = {0};
    CHECK(fs_read_file(path, &text));
    return Save(text);
}

static const char kFixture[] = MEP_SOURCE_DIR "/test/fixtures/ruby/datamunge";

typedef struct { RubySourceRange range; const char *message, *code; int severity; } TestDiagnostic;
typedef struct { size_t len; TestDiagnostic *items; } TestDiagnostics;
static TestDiagnostics Diagnostics(const RubyNativeDocument *doc) {
    RubySourceDiagnostics result = ruby_document_diagnostics(doc);
    TestDiagnostics view = {result.len, arena_calloc(&scratch, result.len, sizeof(TestDiagnostic))};
    for (size_t i = 0; i < result.len; ++i) {
        RubySourceDiagnostic *item = &result.items[i];
        view.items[i] = (TestDiagnostic){item->range, Save(item->message), item->code, item->severity};
        item->message = (Str){0};
    }
    ruby_lsp_diagnostics_free(&result);
    return view;
}

typedef struct { const char *name, *detail; int kind, parent; } TestSymbol;
typedef struct { size_t len; TestSymbol *items; } TestSymbolsResult;
static TestSymbolsResult Symbols(const RubyNativeDocument *doc) {
    RubyOutline result = ruby_document_outline(doc);
    TestSymbolsResult view = {result.len, arena_calloc(&scratch, result.len, sizeof(TestSymbol))};
    for (size_t i = 0; i < result.len; ++i) {
        RubyOutlineSymbol *item = &result.items[i];
        view.items[i] = (TestSymbol){Save(item->name), Save(item->detail), item->kind, item->parent};
        item->name = item->detail = (Str){0};
    }
    ruby_lsp_outline_free(&result);
    return view;
}

static const TestSymbol *FindSymbol(TestSymbolsResult symbols, const char *name) {
    for (size_t i = 0; i < symbols.len; ++i) if (Eq(symbols.items[i].name, name)) return &symbols.items[i];
    return NULL;
}

typedef struct { bool found; const char *text; } TestHover;
static TestHover Hover(const RubyNativeDocument *doc, int line, int col) {
    RubyInferOps native = ruby_document_infer(doc);
    RubyTarget target = ruby_document_target(doc, line, col);
    RubyNavigationHover result = ruby_navigation_hover(&native, ruby_document_path(doc), &target);
    ruby_lsp_target_free(&target);
    return (TestHover){result.found, Save(result.text)};
}

typedef struct { const char *label, *detail, *documentation; int kind; } TestCompletion;
typedef struct { size_t len; TestCompletion *items; } TestCompletions;
static TestCompletions Completions(const RubyNativeDocument *doc, int line, int col) {
    RubySuggestions result = ruby_document_completions(doc, line, col);
    TestCompletions view = {result.len, arena_calloc(&scratch, result.len, sizeof(TestCompletion))};
    for (size_t i = 0; i < result.len; ++i) {
        RubySuggestion *item = &result.items[i];
        view.items[i] = (TestCompletion){Save(item->label), Save(item->detail), Save(item->documentation), item->kind};
        item->label = item->detail = item->documentation = (Str){0};
    }
    ruby_lsp_suggestions_free(&result);
    return view;
}

static const TestCompletion *Item(TestCompletions items, const char *name) {
    for (size_t i = 0; i < items.len; ++i) if (Eq(items.items[i].label, name)) return &items.items[i];
    return NULL;
}

typedef struct { RubySourceRange range; const char *path; } TestLocation;
typedef struct { size_t len; TestLocation *items; } TestLocations;
static TestLocations Definition(const RubyNativeDocument *doc, int line, int col) {
    RubyInferOps native = ruby_document_infer(doc);
    RubyTarget target = ruby_document_target(doc, line, col);
    RubyNavigationLocations result = ruby_navigation_definitions(&native, ruby_document_path(doc), &target);
    TestLocations view = {result.len, arena_calloc(&scratch, result.len, sizeof(TestLocation))};
    for (size_t i = 0; i < result.len; ++i) {
        const RubyNavigationLocation *item = &result.items[i];
        view.items[i] = (TestLocation){item->range, arena_strndup(&scratch, item->path.ptr ? item->path.ptr : "", item->path.len)};
    }
    ruby_navigation_locations_free(&result);
    ruby_lsp_target_free(&target);
    return view;
}

typedef struct { size_t len; bool first_definition, second_definition; } TestReferences;
static TestReferences References(const RubyNativeDocument *doc, int line, int col) {
    RubyInferOps native = ruby_document_infer(doc);
    RubyTarget target = ruby_document_target(doc, line, col);
    RubyOccurrences result = ruby_navigation_references(&native, &target);
    TestReferences view = {result.len, result.len > 0 && result.items[0].definition,
                           result.len > 1 && result.items[1].definition};
    ruby_lsp_occurrences_free(&result);
    ruby_lsp_target_free(&target);
    return view;
}

static size_t Rename(const RubyNativeDocument *doc, int line, int col, const char *name, Str *error) {
    RubyInferOps native = ruby_document_infer(doc);
    RubyTarget target = ruby_document_target(doc, line, col);
    RubyRenameRanges result = ruby_navigation_rename(&native, &target, sv_from_cstr(name), error);
    size_t count = result.len;
    ruby_navigation_rename_free(&result);
    ruby_lsp_target_free(&target);
    return count;
}

static bool CanRename(const RubyNativeDocument *doc, int line, int col) {
    RubyTarget target = ruby_document_target(doc, line, col);
    bool found = target.kind == RUBY_TARGET_LOCAL;
    ruby_lsp_target_free(&target);
    return found;
}

typedef struct { size_t len; RubySignature *items; } TestSignatureList;
typedef struct { bool found; TestSignatureList signatures; int active_signature, active_param; } TestSignature;
static TestSignature Signature(const RubyNativeDocument *doc, int line, int col) {
    RubyInferOps native = ruby_document_infer(doc);
    RubySignatureHelp help = ruby_lsp_signature_help(&native, ruby_document_offset(doc, line > 40 ? line - 40 : 0, 0),
                                                     ruby_document_offset(doc, line, col));
    TestSignature result = {help.signatures.len > 0,
        {help.signatures.len, arena_calloc(&scratch, help.signatures.len, sizeof(RubySignature))},
        help.active_signature, help.active_parameter};
    for (size_t i = 0; i < help.signatures.len; ++i) {
        const RubySignature *source = &help.signatures.items[i];
        RubySignature *dest = &result.signatures.items[i];
        dest->label.ptr = arena_strndup(&scratch, str_cstr(&source->label), source->label.len);
        dest->label.len = source->label.len;
        dest->documentation.ptr = arena_strndup(&scratch, str_cstr(&source->documentation), source->documentation.len);
        dest->documentation.len = source->documentation.len;
        dest->parameters.len = source->parameters.len;
        dest->parameters.items = arena_calloc(&scratch, source->parameters.len, sizeof(*dest->parameters.items));
        for (size_t j = 0; j < source->parameters.len; ++j) {
            const RubySignatureParameter *param = &source->parameters.items[j];
            RubySignatureParameter *copy = &dest->parameters.items[j];
            copy->label.ptr = arena_strndup(&scratch, str_cstr(&param->label), param->label.len);
            copy->label.len = param->label.len;
            copy->documentation.ptr = arena_strndup(&scratch, str_cstr(&param->documentation), param->documentation.len);
            copy->documentation.len = param->documentation.len;
        }
    }
    ruby_lsp_signature_help_free(&help);
    return result;
}

static RubyFoldRanges Folds(const RubyNativeDocument *doc) {
    size_t count;
    const StrView *lines = ruby_document_lines(doc, &count);
    RubyFoldRanges result = ruby_lsp_fold_ranges(ruby_document_infer(doc).root, lines, count);
    RubyFoldRanges view = {.len = result.len, .items = arena_calloc(&scratch, result.len, sizeof(RubyFoldRange))};
    if (result.len) memcpy(view.items, result.items, result.len * sizeof(*result.items));
    ruby_lsp_fold_ranges_free(&result);
    return view;
}

static const char *DocFor(const RubyNativeDocument *doc, const char *name) {
    return Save(ruby_lsp_doc_for(ruby_document_infer(doc).world, ruby_document_path(doc), sv_from_cstr(name)));
}

static RubyFormatEdit Format(const char *source, Str *error) {
    TestLines lines = Lines(source);
    RubyFormatEdit edit = ruby_lsp_format_edit(lines.items, lines.len, 100, error);
    array_free(&lines);
    return edit;
}

// --- Diagnostics ------------------------------------------------------------------------

static void TestSyntaxDiagnostics(void) {
    TestDiagnostics diags = Diagnostics(Analyze("def foo\n  1 +\nend\n", NULL));
    CHECK(diags.len && Eq(diags.items[0].code, "syntax-error"));
    diags = Diagnostics(Analyze("class Foo\n  def bar\n    1\n  end\n", NULL));
    CHECK(diags.len == 1 && Has(diags.items[0].message, "`class` without a matching `end`"));
    diags = Diagnostics(Analyze("x = [1, 2\nputs x\n", NULL));
    CHECK(diags.len);
    diags = Diagnostics(Analyze("foo(1, 2))\n", NULL));
    CHECK(diags.len && diags.items[0].range.line == 0);
    // Valid Ruby: no diagnostics at all (zero false positives).
    const char *valid[] = {
        "x = 1\nputs x\n",
        "def m(a, b = 2, *r, c:, d: 3, **kw, &blk) = a + b\n",
        "text = <<~EOS\n  hello #{name}\n  world\nEOS\nputs text\n",
        "words = %w[a b c]\nsyms = %i[x y]\n",
        "=begin\nblock comment\n=end\nputs 1\n",
        "case x\nwhen 1 then :a\nelse :b\nend\n",
        "case [1, 2]\nin [y, *] then y\nend\n",
        "foo&.bar ||= baz\n",
        "begin\n  risky\nrescue ArgumentError, TypeError => e\n  warn e.message\nensure\n  done\nend\n",
        "h = { a: 1, 'b' => 2 }\n",
        "l = ->(x, y = 1) { x * y }\nl.(2)\n",
        "class Foo < Struct.new(:a, :b)\n  def to_s = \"#{a}#{b}\"\nend\n",
        "puts(/a+b/.match?(\"aab\") ? 1 : 2)\n",
        "x = if a then b else c end\n",
        "obj.method_call arg1, key: value do |r|\n  r.next\nend\n",
        "__END__\nanything goes here ( [ {\n",
        "def self.x; end\nclass << self\n  attr_reader :y\nend\n",
        "a, (b, c), *d = 1, [2, 3], 4\n",
        "puts \"a\" \\\n  \"b\"\n",
        "value = data.dig(:a, 0)&.then { _1 * 2 }\n",
        "",
    };
    for (size_t i = 0; i < sizeof(valid) / sizeof(valid[0]); ++i) {
        const char *src = valid[i];
        TestDiagnostics d = Diagnostics(Analyze(src, NULL));
        if (d.len) fprintf(stderr, "unexpected diagnostic in: %s -> %s\n", src, d.items[0].message);
        CHECK(!d.len);
    }
}

static void TestRequireRelativeDiagnostic(void) {
    const char *path = Cat(kFixture, "/lib/datamunge.rb");
    RubyNativeDocument *ok = Analyze(ReadFile(path), path);
    CHECK(Diagnostics(ok).len == 0);
    RubyNativeDocument *bad = Analyze("require_relative 'not_there'\nrequire 'not_on_path_either'\n", path);
    TestDiagnostics d = Diagnostics(bad);
    // A missing `require` is not reported (gems, stdlib); a missing relative file is.
    CHECK(d.len == 1 && Eq(d.items[0].code, "missing-require") && d.items[0].severity == 2);
}

// --- Outline / folding ------------------------------------------------------------------

static void TestSymbols(void) {
    const char *src =
        "module Outer\n"
        "  VERSION = '1'\n"
        "  class Inner < Base\n"
        "    attr_accessor :x, :y\n"
        "    def initialize(x)\n"
        "      @x = x\n"
        "    end\n"
        "    def self.build = new(1)\n"
        "    class << self\n"
        "      def helper; end\n"
        "    end\n"
        "    private\n"
        "    def secret; end\n"
        "  end\n"
        "end\n"
        "def top_level(a); end\n";
    TestSymbolsResult syms = Symbols(Analyze(src, NULL));
    const TestSymbol *outer = FindSymbol(syms, "Outer");
    const TestSymbol *inner = FindSymbol(syms, "Inner");
    CHECK(outer && outer->kind == 2 && outer->parent == -1);
    CHECK(inner && inner->kind == 5 && Eq(inner->detail, "< Base"));
    CHECK(Eq(syms.items[(size_t)(inner->parent)].name, "Outer"));
    CHECK(FindSymbol(syms, "VERSION") && FindSymbol(syms, "VERSION")->kind == 14);
    CHECK(FindSymbol(syms, "x") && FindSymbol(syms, "x")->kind == 7 && FindSymbol(syms, "y"));
    CHECK(FindSymbol(syms, "initialize") && Eq(FindSymbol(syms, "initialize")->detail, "(x)"));
    CHECK(FindSymbol(syms, "self.build") && FindSymbol(syms, "self.helper") && FindSymbol(syms, "secret"));
    CHECK(Eq(syms.items[(size_t)(FindSymbol(syms, "secret")->parent)].name, "Inner"));
    CHECK(FindSymbol(syms, "top_level") && FindSymbol(syms, "top_level")->kind == 12 && FindSymbol(syms, "top_level")->parent == -1);
    // Folds: the module, the multi-line def, comment runs.
    RubyFoldRanges folds = Folds(Analyze("# a\n# b\nmodule M\n  def f\n    1\n  end\nend\n", NULL));
    bool module_fold = false, def_fold = false, comment_fold = false;
    for (size_t i = 0; i < folds.len; ++i) {
        const RubyFoldRange f = folds.items[i];
        if (f.start == 2 && f.end == 5) module_fold = true;
        if (f.start == 3 && f.end == 4) def_fold = true;
        if (f.start == 0 && f.end == 1 && f.comment) comment_fold = true;
    }
    CHECK(module_fold && def_fold && comment_fold);
}

// --- In-document hover / completion / definition ---------------------------------------------

static void TestLocalAnalysis(void) {
    const char *src =
        "class Point\n"
        "  # The x coordinate.\n"
        "  # @return [Float]\n"
        "  attr_reader :x\n"
        "\n"
        "  # Makes a point.\n"
        "  # @param x [Float] across\n"
        "  # @param y [Float] down\n"
        "  def initialize(x, y = 0.0)\n"
        "    @x = x\n"
        "    @y = y\n"
        "  end\n"
        "\n"
        "  # Distance to +other+.\n"
        "  # @param other [Point]\n"
        "  # @return [Float]\n"
        "  def dist(other)\n"
        "    dx = other.x - x\n"
        "    Math.sqrt(dx * dx)\n"
        "  end\n"
        "end\n"
        "\n"
        "p1 = Point.new(1.0, 2.0)\n"
        "d = p1.dist(Point.new(0.0))\n"
        "names = %w[a b]\n"
        "names.each do |n|\n"
        "  puts n.upcase\n"
        "end\n"
        "p1.";
    RubyNativeDocument *doc = Analyze(src, NULL);
    // Hover on a method call: the YARD docs and the signature.
    int l, c;
    Pos(src, "dist(Point", 0, 1, &l, &c);
    TestHover h = Hover(doc, l, c);
    CHECK(h.found && Has(h.text, "Point#dist(other) -> Float") && Has(h.text, "Distance to +other+."));
    // Hover on a local: its inferred type.
    Pos(src, "p1.dist", 0, 0, &l, &c);
    h = Hover(doc, l, c);
    CHECK(h.found && Has(h.text, "p1: Point") && Has(h.text, "local variable"));
    Pos(src, "d = p1", 0, 0, &l, &c);
    CHECK(Has(Hover(doc, l, c).text, "d: Float"));
    // A parameter's type from @param.
    Pos(src, "other.x", 0, 0, &l, &c);
    h = Hover(doc, l, c);
    CHECK(Has(h.text, "other: Point") && Has(h.text, "parameter"));
    // `other.x`: the attribute, through the parameter's YARD type.
    Pos(src, "other.x", 0, 6, &l, &c);
    h = Hover(doc, l, c);
    CHECK(h.found && Has(h.text, "Point#x -> Float") && Has(h.text, "The x coordinate."));
    // `Point.new`: initialize's signature and docs.
    Pos(src, "Point.new(1.0", 0, 6, &l, &c);
    h = Hover(doc, l, c);
    CHECK(h.found && Has(h.text, "Point.new(x, y = 0.0)") && Has(h.text, "Makes a point."));
    // Block parameter over %w[]: a String.
    Pos(src, "n.upcase", 0, 0, &l, &c);
    CHECK(Has(Hover(doc, l, c).text, "n: String"));
    Pos(src, "upcase", 0, 0, &l, &c);
    CHECK(Has(Hover(doc, l, c).text, "String#upcase"));
    // An instance variable's type.
    Pos(src, "@y = y", 0, 1, &l, &c);
    CHECK(Has(Hover(doc, l, c).text, "@y: Float"));
    // Completion after `p1.`: Point's methods (not initialize), with docs.
    const int last = LastLine(src);
    TestCompletions items = Completions(doc, last, 3);
    CHECK(Item(items, "dist") && Has(Item(items, "dist")->documentation, "Distance to"));
    CHECK(Eq(Item(items, "dist")->detail, "dist(other) -> Float  (Point)"));
    CHECK(Item(items, "x") && !Item(items, "initialize"));
    CHECK(Item(items, "frozen?"));  // Object's methods too
    // Bare completion: locals, methods of self, constants, keywords.
    const char *body = Prefix(src, strlen(src) - 3);
    items = Completions(Analyze(Cat(body, "Po"), NULL), last, 2);
    CHECK(Item(items, "Point") && Item(items, "Point")->kind == 7);
    items = Completions(Analyze(Cat(body, "n"), NULL), last, 1);
    CHECK(Item(items, "names") && Eq(Item(items, "names")->detail, "Array<String>"));
    CHECK(Item(items, "next") && Item(items, "next")->kind == 14);
    CHECK(!Item(items, "n"));  // the block parameter is out of scope here
    // Definition of a method and of a local.
    Pos(src, "dist(Point", 0, 1, &l, &c);
    TestLocations defs = Definition(doc, l, c);
    CHECK(defs.len == 1 && !defs.items[0].path[0] && defs.items[0].range.line == 16);
    Pos(src, "dx * dx", 0, 0, &l, &c);
    defs = Definition(doc, l, c);
    CHECK(defs.len == 1 && defs.items[0].range.line == 17 && defs.items[0].range.col == 4);
    // References and rename of a local.
    Pos(src, "dx = other", 0, 0, &l, &c);
    TestReferences refs = References(doc, l, c);
    CHECK(refs.len == 3 && refs.first_definition && !refs.second_definition);
    Str err = {0};
    CHECK(Rename(doc, l, c, "delta", &err) == 3 && !err.len);
    Rename(doc, l, c, "Bad", &err);
    CHECK(err.len);
    str_clear(&err);
    Pos(src, "dist(Point", 0, 1, &l, &c);
    Rename(doc, l, c, "x", &err);
    CHECK(err.len);  // methods are not renamed
    CHECK(!CanRename(doc, l, c));
    // References of a method: every call and the def.
    CHECK(References(doc, l, c).len == 2);
    str_free(&err);
}

static void TestSignatureHelpLocal(void) {
    const char *src =
        "# Greets.\n"
        "# @param name [String] who\n"
        "# @param punct [String] the ending\n"
        "# @param loud [Boolean] shout\n"
        "def greet(name, punct = '!', loud: false)\n"
        "end\n"
        "greet('bob', ";
    RubyNativeDocument *doc = Analyze(src, NULL);
    TestSignature sh = Signature(doc, 6, 13);
    CHECK(sh.found && sh.signatures.len == 1);
    CHECK(EqStr(sh.signatures.items[0].label, "greet(name, punct = '!', loud: false)"));
    CHECK(sh.active_param == 1 && sh.signatures.items[0].parameters.len == 3);
    CHECK(EqStr(sh.signatures.items[0].parameters.items[1].label, "punct = '!'") && HasStr(sh.signatures.items[0].parameters.items[1].documentation, "the ending"));
    CHECK(HasStr(sh.signatures.items[0].documentation, "Greets."));
    // A keyword argument selects its parameter.
    sh = Signature(Analyze(Cat(src, "loud: "), NULL), 6, 19);
    CHECK(sh.found && sh.active_param == 2);
    // Not inside a call: nothing; a def's own parameter list is not a call.
    CHECK(!Signature(Analyze("x = (1 + ", NULL), 0, 9).found);
    CHECK(!Signature(Analyze("def greet(na", NULL), 0, 12).found);
    // Strings with parentheses and commas do not confuse it.
    sh = Signature(Analyze(Cat(src, "'a, (b'"), NULL), 6, 20);
    CHECK(sh.found && sh.active_param == 1);
    // Builtins: Kernel#format.
    sh = Signature(Analyze("format('%d', ", NULL), 0, 13);
    CHECK(sh.found && EqStr(sh.signatures.items[0].label, "format(format_string, *args)") && sh.active_param == 1);
}

// --- The datamunge stub through the load path -------------------------------------------------

static void TestLoadPathStub(void) {
    const char *example = Cat(kFixture, "/examples/basic.rb");
    const char *src = ReadFile(example);
    // `# CMD: ruby -I ../lib` finds lib/datamunge.rb (so does the ancestors' lib/ search).
    RubyNativeDocument *doc = Analyze(src, example);
    CHECK(Diagnostics(doc).len == 0);
    // Hover: a class method with keywords, its YARD docs, and where it is.
    int l, c;
    Pos(src, "read_csv", 0, 0, &l, &c);
    TestHover h = Hover(doc, l, c);
    CHECK(h.found && Has(h.text, "Datamunge::Frame.read_csv(path, sep: \",\") -> Frame"));
    CHECK(Has(h.text, "Reads a CSV file.") && Has(h.text, "**Parameters**") && Has(h.text, "`path` (`String`)"));
    CHECK(Has(h.text, "**Raises** `IOError`") && Has(h.text, "datamunge.rb:"));
    // The local's type comes from @return; the overloaded method shows both signatures.
    Pos(src, "frame.column", 0, 7, &l, &c);
    h = Hover(doc, l, c);
    CHECK(h.found && Has(h.text, "Datamunge::Frame#column(index) -> Column"));
    CHECK(Has(h.text, "Datamunge::Frame#column(name, default = nil) -> Column") && Has(h.text, "By position."));
    // `col` is a Column (resolved inside the Datamunge namespace), defined in another file.
    Pos(src, "col.sum", 0, 4, &l, &c);
    h = Hover(doc, l, c);
    CHECK(h.found && Has(h.text, "Datamunge::Column#sum -> Float") && Has(h.text, "column.rb:"));
    // A module method and the namespaces.
    Pos(src, "mean", 0, 0, &l, &c);
    h = Hover(doc, l, c);
    CHECK(h.found && Has(h.text, "Datamunge.mean(values, skip_nan: false) -> Float") &&
          Has(h.text, "**Raises** `ArgumentError` — if +values+ is empty"));
    Pos(src, "Datamunge::Frame", 0, 12, &l, &c);
    h = Hover(doc, l, c);
    CHECK(h.found && Has(h.text, "class Datamunge::Frame < NativeObject") && Has(h.text, "A column-oriented data frame."));
    Pos(src, "Datamunge::Frame", 0, 2, &l, &c);
    CHECK(Has(Hover(doc, l, c).text, "Data frames and statistics."));
    // The require: the file it loads.
    Pos(src, "datamunge'", 0, 2, &l, &c);
    h = Hover(doc, l, c);
    CHECK(h.found && Has(h.text, "lib/datamunge.rb"));

    // Definition: into the stub files.
    Pos(src, "read_csv", 0, 0, &l, &c);
    TestLocations defs = Definition(doc, l, c);
    CHECK(defs.len == 1 && Has(defs.items[0].path, "lib/datamunge.rb") && defs.items[0].range.line > 0);
    Pos(src, "col.sum", 0, 4, &l, &c);
    defs = Definition(doc, l, c);
    CHECK(defs.len == 1 && Has(defs.items[0].path, "datamunge/column.rb"));
    Pos(src, "datamunge'", 0, 2, &l, &c);
    defs = Definition(doc, l, c);
    CHECK(defs.len == 1 && Has(defs.items[0].path, "lib/datamunge.rb") && defs.items[0].range.line == 0);

    // Completion after `frame.`: Frame's methods with their YARD docs, plus inherited ones.
    const char *typed = Cat(src, "frame.");
    const int last = LastLine(typed);
    TestCompletions items = Completions(Analyze(typed, example), last, 6);
    const TestCompletion *filter = Item(items, "filter");
    CHECK(filter && filter->kind == 2);
    CHECK(Eq(filter->detail, "filter(column, value = nil, **options) -> Frame  (Datamunge::Frame)"));
    CHECK(Has(filter->documentation, "Keeps the rows") && Has(filter->documentation, "**Options**") &&
          Has(filter->documentation, "`:strict` (`Boolean`, default `false`)") &&
          Has(filter->documentation, "```ruby\nframe.filter(\"x\", 1.0)\n```"));
    CHECK(Item(items, "alive?") && Item(items, "rows") && Item(items, "name") && Item(items, "map"));
    CHECK(!Item(items, "read_csv") && !Item(items, "initialize"));
    // `Datamunge::Frame.`: class methods and new (with initialize's docs).
    items = Completions(Analyze(Cat(src, "Datamunge::Frame."), example), last, 17);
    CHECK(Item(items, "read_csv") && Item(items, "new") && Has(Item(items, "new")->documentation, "Creates a frame"));
    CHECK(Has(Item(items, "new")->detail, "new(rows = 0, name = nil)"));
    // `Datamunge::`: the namespace's members and module methods.
    items = Completions(Analyze(Cat(src, "Datamunge::"), example), last, 11);
    CHECK(Item(items, "Frame") && Item(items, "Column") && Item(items, "GOLDEN") && Item(items, "VERSION") &&
          Item(items, "mean"));
    CHECK(Has(Item(items, "GOLDEN")->documentation, "The golden ratio."));
    // `require '...'`: files on the load path.
    items = Completions(Analyze("# CMD: ruby -I ../lib\nrequire 'datamunge/c", example), 1, 20);
    CHECK(Item(items, "column") && items.len == 1);
    items = Completions(Analyze("# CMD: ruby -I ../lib\nrequire 'datam", example), 1, 14);
    CHECK(Item(items, "datamunge") && Item(items, "datamunge/"));

    // Signature help: overloads, keywords, `new`, module functions.
    const char *call = Cat(src, "frame.column(\"x\", ");
    TestSignature sh = Signature(Analyze(call, example), last, 18);
    CHECK(sh.found && sh.signatures.len == 2 && EqStr(sh.signatures.items[0].label, "column(index)"));
    CHECK(EqStr(sh.signatures.items[1].label, "column(name, default = nil)") && sh.active_signature == 1 && sh.active_param == 1);
    CHECK(HasStr(sh.signatures.items[1].parameters.items[1].documentation, "`Column, nil`") && HasStr(sh.signatures.items[1].documentation, "By name."));
    const char *call2 = Cat(src, "Datamunge::Frame.read_csv(\"a.csv\", sep: ");
    sh = Signature(Analyze(call2, example), last, LastCol(call2));
    CHECK(sh.found && EqStr(sh.signatures.items[0].label, "read_csv(path, sep: \",\")") && sh.active_param == 1);
    const char *call3 = Cat(src, "Datamunge::Frame.new(");
    sh = Signature(Analyze(call3, example), last, LastCol(call3));
    CHECK(sh.found && EqStr(sh.signatures.items[0].label, "new(rows = 0, name = nil)") && sh.active_param == 0);
    CHECK(HasStr(sh.signatures.items[0].parameters.items[0].documentation, "the initial row count"));
    const char *call4 = Cat(src, "Datamunge::Column::Stats.variance([1.0], ");
    sh = Signature(Analyze(call4, example), last, LastCol(call4));
    CHECK(sh.found && EqStr(sh.signatures.items[0].label, "variance(values, ddof = 1)") && sh.active_param == 1);

    // Block parameters typed by @yieldparam; Array<Column> elements through `each`.
    const char *blk = Cat(src, "frame.each { |row| row.first }\nframe.columns.each { |cc| cc.sum }\n");
    RubyNativeDocument *doc4 = Analyze(blk, example);
    Pos(blk, "row.first", 0, 0, &l, &c);
    CHECK(Has(Hover(doc4, l, c).text, "row: Array<Float>"));
    Pos(blk, "cc.sum", 0, 3, &l, &c);
    CHECK(Has(Hover(doc4, l, c).text, "Datamunge::Column#sum"));

    // --doc lookups (the Ruby UI's Help).
    CHECK(Has(DocFor(doc, "Datamunge::Frame#filter"), "Keeps the rows"));
    CHECK(Has(DocFor(doc, "Datamunge::Frame.read_csv"), "Reads a CSV file."));
    CHECK(Has(DocFor(doc, "Datamunge::Frame.new"), "Creates a frame"));
    CHECK(Has(DocFor(doc, "Datamunge::Frame"), "**Methods**") &&
          Has(DocFor(doc, "Datamunge::Frame"), "`#filter`"));
    CHECK(Has(DocFor(doc, "Frame"), "A column-oriented data frame."));
    CHECK(Has(DocFor(doc, "filter"), "Keeps the rows"));
    CHECK(Has(DocFor(doc, "puts"), "standard output"));
    CHECK(Has(DocFor(doc, "Datamunge::GOLDEN"), "The golden ratio."));
    CHECK(!DocFor(doc, "Nope::Missing")[0]);
}

static void TestRubylibAndLoadPath(void) {
    // RUBYLIB (here the test override) finds the stub from anywhere.
    const StrView dir = sv_from_cstr(Cat(kFixture, "/lib"));
    ruby_index_set_load_override(&dir, 1, true);
    const char *src = "require 'datamunge'\nf = Datamunge::Frame.new\nf.filter";
    RubyNativeDocument *doc = Analyze(src, "/tmp/nowhere/script.rb");
    TestHover h = Hover(doc, 2, 4);
    CHECK(h.found && Has(h.text, "Keeps the rows"));
    ruby_index_set_load_override(NULL, 0, false);
    ruby_index_set_load_override(NULL, 0, true);
    // Without it, and without a lib/ nearby, nothing is found (and nothing is reported).
    RubyNativeDocument *doc2 = Analyze(src, "/tmp/nowhere/script.rb");
    CHECK(!Hover(doc2, 2, 4).found);
    CHECK(Diagnostics(doc2).len == 0);

    // $LOAD_PATH.unshift File.expand_path('../vendor_lib', __dir__) in the file itself.
    Str temp = {0};
    fs_temp_dir(&temp);
    str_appendf(&temp, "/mep-ruby-lsp-test-%lld", (long long)time_monotonic_ns());
    const char *tmp = Save(temp);
    CHECK(fs_mkdir_p(Cat(tmp, "/app/bin")));
    CHECK(fs_mkdir_p(Cat(tmp, "/app/vendor_lib/shapes")));
    CHECK(fs_write_file(Cat(tmp, "/app/vendor_lib/shapes.rb"), SV_LIT("require 'shapes/circle'\n")));
    CHECK(fs_write_file(Cat(tmp, "/app/vendor_lib/shapes/circle.rb"),
        SV_LIT("module Shapes\n  # A circle.\n  class Circle\n    # The area.\n    # @return [Float]\n    def area; end\n"
               "  end\nend\n")));
    const char *script =
        "$LOAD_PATH.unshift File.expand_path('../vendor_lib', __dir__)\nrequire 'shapes'\nShapes::Circle.new.area\n";
    RubyNativeDocument *doc3 = Analyze(script, Cat(tmp, "/app/bin/run.rb"));
    h = Hover(doc3, 2, 21);
    CHECK(h.found && Has(h.text, "Shapes::Circle#area -> Float") && Has(h.text, "The area."));
    // The workspace root's lib dirs: <root>/*/lib.
    CHECK(fs_mkdir_p(Cat(tmp, "/ws/ruby/lib")));
    CHECK(fs_write_file(Cat(tmp, "/ws/ruby/lib/wsgem.rb"), SV_LIT("# Workspace gem.\nmodule Wsgem\nend\n")));
    ruby_index_set_workspace(sv_from_cstr(Cat(tmp, "/ws")));
    RubyNativeDocument *doc4 = Analyze("require 'wsgem'\nWsgem\n", Cat(tmp, "/ws/x.rb"));
    CHECK(Has(Hover(doc4, 1, 2).text, "Workspace gem."));
    ruby_index_set_workspace((StrView){0});
    ruby_index_set_load_override(NULL, 0, false);
    CHECK(fs_remove_all(tmp));
}

static void TestYardEdgeCases(void) {
    const char *src =
        "# Summary line.\n"
        "#\n"
        "# Longer description with `code`.\n"
        "#\n"
        "# @param [Integer] count how many (types before the name)\n"
        "# @param opts [Hash{Symbol => Object}] options\n"
        "# @option opts [String] :label (\"none\") the label\n"
        "# @yield [item] each item\n"
        "# @yieldparam item [String] the item\n"
        "# @return [Array<String>, nil] the items\n"
        "#   or nil when there are none\n"
        "# @note Slow.\n"
        "# @deprecated Use {#other} instead.\n"
        "# @see #other\n"
        "# @example\n"
        "#   things(2) do |t|\n"
        "#     puts t\n"
        "#   end\n"
        "def things(count, opts = {}); end\n"
        "things(1)\n";
    RubyNativeDocument *doc = Analyze(src, NULL);
    TestHover h = Hover(doc, 19, 2);
    CHECK(h.found);
    CHECK(Has(h.text, "Summary line.\n\nLonger description with `code`."));
    CHECK(Has(h.text, "`count` (`Integer`) — how many (types before the name)"));
    CHECK(Has(h.text, "`opts` (`Hash{Symbol => Object}`)"));
    CHECK(Has(h.text, "`:label` (`String`, default `\"none\"`) in `opts` — the label"));
    CHECK(Has(h.text, "**Yields** [item] each item") && Has(h.text, "`item` (`String`)"));
    CHECK(Has(h.text, "**Returns** `Array<String>, nil` — the items or nil when there are none"));
    CHECK(Has(h.text, "**Note:** Slow.") && Has(h.text, "**Deprecated.** Use {#other} instead."));
    CHECK(Has(h.text, "```ruby\nthings(2) do |t|\n  puts t\nend\n```"));
    CHECK(Has(h.text, "-> Array<String>, nil"));
    // A comment separated by a blank line is not the doc; magic comments are not either.
    RubyNativeDocument *doc2 = Analyze("# frozen_string_literal: true\nclass A; end\n# stray\n\ndef b; end\nb\n", NULL);
    CHECK(!Has(Hover(doc2, 1, 7).text, "frozen"));
    CHECK(Hover(doc2, 5, 0).found && !Has(Hover(doc2, 5, 0).text, "stray"));
}

static void TestInheritanceAndMixins(void) {
    const char *src =
        "module Greeting\n"
        "  # Says hi.\n"
        "  def hi; end\n"
        "end\n"
        "class Animal\n"
        "  # Makes a sound.\n"
        "  def speak; end\n"
        "  # @return [Animal]\n"
        "  def self.create; end\n"
        "end\n"
        "class Dog < Animal\n"
        "  include Greeting\n"
        "  def fetch\n"
        "    speak\n"
        "    hi\n"
        "    self.speak\n"
        "  end\n"
        "end\n"
        "Dog.create.speak\n";
    RubyNativeDocument *doc = Analyze(src, NULL);
    CHECK(Has(Hover(doc, 13, 5).text, "Animal#speak") && Has(Hover(doc, 13, 5).text, "Makes a sound."));
    CHECK(Has(Hover(doc, 14, 4).text, "Says hi."));
    // Class methods are inherited; @return [Animal] types the chain.
    CHECK(Has(Hover(doc, 18, 5).text, "Animal.create"));
    CHECK(Has(Hover(doc, 18, 12).text, "Animal#speak"));
    // Completion while typing `self.` (the class does not parse yet).
    const char *typed = Replace(src, "self.speak", "self.");
    TestCompletions items = Completions(Analyze(typed, NULL), 15, 9);
    CHECK(Item(items, "fetch") && Item(items, "speak") && Item(items, "hi"));
}

static void TestRobustness(void) {
    // Every query on every prefix of a file must not crash.
    Str source = {0};
    CHECK(fs_read_file(Cat(kFixture, "/lib/datamunge.rb"), &source));
    str_append_cstr(&source, "x = Datamunge::Frame.new(1)\nx.filter('a', strict: true) { |r| r }\n<<~E\n  h\nE\n");
    const char *src = str_cstr(&source);
    for (size_t n = 0; n <= strlen(src); n += 7) {
        const char *prefix = Prefix(src, n);
        RubyNativeDocument *doc = Analyze(prefix, Cat(kFixture, "/lib/datamunge.rb"));
        const int last = LastLine(prefix);
        const int col = LastCol(prefix);
        Diagnostics(doc);
        Completions(doc, last, col);
        Hover(doc, last, col);
        Signature(doc, last, col);
        Definition(doc, last, col);
        References(doc, last, col);
        Symbols(doc);
        size_t line_count;
        const StrView *lines = ruby_document_lines(doc, &line_count);
        RubyFoldRanges fold = ruby_lsp_fold_ranges(ruby_document_infer(doc).root, lines, line_count);
        ruby_lsp_fold_ranges_free(&fold);
        Clear();
    }
    str_free(&source);
    // Out-of-range positions.
    RubyNativeDocument *doc = Analyze("x = 1\n", NULL);
    Hover(doc, 99, 99);
    Completions(doc, -1, 0);
    Signature(doc, 5, 5);
    Definition(doc, 0, 999);
    // Formatting through the server: one edit over the changed lines, or none when formatted.
    Str err = {0};
    RubyFormatEdit edit = Format("def f(a,b)\nx=a+b\nend\n", &err);
    CHECK(!err.len && edit.changed && EqStr(edit.text, "def f(a, b)\n  x = a + b\n"));
    CHECK(edit.line == 0 && edit.end_line == 2 && edit.end_col == 0);
    str_free(&edit.text);
    edit = Format("def f(a, b)\n  a\nend\n", &err);
    CHECK(!err.len && !edit.changed);
    str_free(&edit.text);
    edit = Format("def f(\n", &err);
    CHECK(err.len);
    str_free(&edit.text);
    str_free(&err);
}

int main(void) {
    TestSyntaxDiagnostics();
    Clear();
    TestRequireRelativeDiagnostic();
    Clear();
    TestSymbols();
    Clear();
    TestLocalAnalysis();
    Clear();
    TestSignatureHelpLocal();
    Clear();
    TestLoadPathStub();
    Clear();
    TestRubylibAndLoadPath();
    Clear();
    TestYardEdgeCases();
    Clear();
    TestInheritanceAndMixins();
    Clear();
    TestRobustness();
    Clear();
    printf("ruby_lsp_test: %d checks passed\n", g_checks);
    return 0;
}
