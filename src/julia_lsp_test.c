// Direct tests of the Julia LSP document and query API.
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "julia_lsp_diagnostics.h"
#include "julia_lsp_wire.h"
#include "julia_package_index.h"

static int checks;

static void check(bool ok, const char *expr, int line) {
    ++checks;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

static JuliaWireDocument *open_document(const char *text) {
    return julia_wire_open(sv_from_cstr(text), SV_LIT(""));
}

static void query(JuliaWireResult *result, const JuliaWireDocument *doc, JuliaWireMethod method,
                  int line, int column, StrView name) {
    arena_free(&result->arena);
    *result = (JuliaWireResult){0};
    arena_init(&result->arena);
    JuliaWireQuery request = {.method = method, .line = line, .column = column, .new_name = name};
    julia_wire_query(doc, &request, result);
}

static void query_at(JuliaWireResult *result, const JuliaWireDocument *doc, JuliaWireMethod method,
                     int line, int column) {
    query(result, doc, method, line, column, SV_LIT(""));
}

static bool has(StrView text, const char *part) {
    return sv_find(text, sv_from_cstr(part), 0) != SV_NPOS;
}

static const JuliaWireDiagnostic *find(const JuliaWireResult *result, const char *code) {
    for (size_t i = 0; i < result->count; ++i)
        if (sv_eq_cstr(result->data.diagnostics[i].code, code)) return &result->data.diagnostics[i];
    return NULL;
}

static JuliaWireResult diagnostics(const char *text) {
    JuliaWireDocument *doc = open_document(text);
    JuliaWireResult result = {0};
    arena_init(&result.arena);
    julia_wire_diagnostics(doc, &result);
    julia_wire_close(doc);
    return result;
}

static bool has_code(const char *text, const char *code) {
    JuliaWireResult result = diagnostics(text);
    bool found = find(&result, code) != NULL;
    arena_free(&result.arena);
    return found;
}

static void test_syntax(void) {
    // JuliaSyntax's own message and position.
    JuliaWireResult ds = diagnostics("x = (1 +\nf(a b)\n");
    const JuliaWireDiagnostic *d = find(&ds, "syntax-error");
    CHECK(d != NULL);
    CHECK(sv_eq_cstr(d->message, "Expected `)` or `,`"));
    CHECK(d->range.line == 1);
    arena_free(&ds.arena);
    Str message = julia_lsp_first_syntax_error(SV_LIT("x = (1 +\nf(a b)\n"));
    CHECK(sv_eq_cstr(str_view(&message), "2:4: Expected `)` or `,`"));
    str_free(&message);
    const char *valid = "function f(x)\n  x+1\nend\n";
    message = julia_lsp_first_syntax_error(sv_from_cstr(valid));
    CHECK(!message.len);
    str_free(&message);
    ds = diagnostics("function f(x)\n    x + 1\nend\n");
    CHECK(!ds.count);
    arena_free(&ds.arena);
}

static void test_lowering(void) {
    JuliaWireResult dup = diagnostics("f(x, x) = 1\n");
    const JuliaWireDiagnostic *d = find(&dup, "duplicate-argument");
    CHECK(d != NULL);
    CHECK(sv_eq_cstr(d->message, "function argument name not unique: \"x\""));
    arena_free(&dup.arena);
    CHECK(has_code("function g(a; a=1) end\n", "duplicate-argument"));
    CHECK(has_code("break\n", "break-outside-loop"));
    CHECK(!has_code("for i in 1:2\n    i > 1 && break\nend\n", "break-outside-loop"));
    CHECK(has_code("struct S\n    a\n    a::Int\nend\n", "duplicate-field"));
    CHECK(has_code("f(a=1, a=2)\n", "duplicate-keyword-argument"));
    CHECK(has_code("function m()\n    const y = 1\n    y\nend\n", "local-const"));
    CHECK(has_code("function q(x)\n    local x = 1\n    x\nend\n", "local-argument-conflict"));
    CHECK(has_code("let\n    local x\n    global x\nend\n", "local-global-conflict"));
}

static void test_lints(void) {
    JuliaWireResult ds = diagnostics("function f(x, y)\n    z = 1\n    w = x\n    return w\nend\n");
    const JuliaWireDiagnostic *u = find(&ds, "unused-local");
    CHECK(u != NULL && u->range.line == 1);
    const JuliaWireDiagnostic *a = find(&ds, "unused-argument");
    CHECK(a != NULL && has(a->message, "`y`"));
    arena_free(&ds.arena);
    // Loops and closures update an enclosing local: no unused report.
    CHECK(!has_code("function f()\n    s = 0\n    for i in 1:3\n        s += i\n    end\n    s\nend\n",
                   "unused-local"));
    CHECK(!has_code("function f()\n    n = 0\n    g = () -> (n += 1)\n    g()\n    n\nend\n", "unused-local"));
    CHECK(has_code("h(x) where {T} = x\n", "unused-type-parameter"));
    CHECK(!has_code("h(x::T) where {T} = x\n", "unused-type-parameter"));
    CHECK(has_code("x = 1\nx == nothing\n", "compare-nothing"));
    CHECK(has_code("function f()\n    return 1\n    2\nend\n", "unreachable"));
    // A near miss of a local is reported; an unknown name with no near miss is not.
    JuliaWireResult nm = diagnostics("module M\nfunction f()\n    length_total = 3\n    length_totl + 1\nend\nend\n");
    const JuliaWireDiagnostic *n = find(&nm, "undefined-name");
    CHECK(n != NULL && has(n->message, "length_total"));
    arena_free(&nm.arena);
    CHECK(!has_code("function f()\n    some_package_function(1)\nend\n", "undefined-name"));
    // A file's top level may be include()d: its names are never knowable.
    CHECK(!has_code("function f()\n    length_total = 3\n    length_totl + 1\nend\n", "undefined-name"));
    // Dispatch-only and catch-all arguments, string-macro interpolation, named tuples.
    CHECK(!has_code("f(x::Int; kw...) = 1\n", "unused-argument"));
    CHECK(!has_code("function f(p)\n    link = p\n    styled\"{link=$link}\"\nend\n", "unused-local"));
    CHECK(!has_code("f(x) = (read = x, write = false)\n", "unused-local"));
    CHECK(!has_code("function f(p)\n    exe = p\n    run(`$exe -e 1`)\nend\n", "unused-local"));
    CHECK(!has_code("module M\nconst A{T} = Union{Vector{T}, Set{T}}\nf(::A) = 1\nend\n", "undefined-name"));
    CHECK(!has_code("h(s::S{T}) where {T} = s\n", "unused-type-parameter"));
    CHECK(!has_code("h(a::A) where {T, A<:AbstractVector{T}} = a\n", "unused-type-parameter"));
    CHECK(!has_code("x = 1\n@testset for i in 1:2\n    x = i\nend\n", "soft-scope"));
    // Soft scope at the top level.
    CHECK(has_code("s = 0\nfor i in 1:3\n    s = i\nend\n", "soft-scope"));
    CHECK(!has_code("s = 0\nfor i in 1:3\n    global s = i\nend\n", "soft-scope"));
}

static void test_navigation(void) {
    JuliaWireDocument *doc = open_document("function f(x)\n    y = x + 1\n    y * 2\nend\nf(3)\n");
    JuliaWireResult result = {0};
    query_at(&result, doc, JULIA_WIRE_DEFINITION, 2, 4);
    CHECK(result.count == 1 && result.data.locations[0].range.line == 1 && result.data.locations[0].range.column == 4);
    query_at(&result, doc, JULIA_WIRE_REFERENCES, 1, 4);
    CHECK(result.count == 2);
    query(&result, doc, JULIA_WIRE_RENAME, 0, 11, SV_LIT("arg"));
    CHECK(result.count == 2);
    query(&result, doc, JULIA_WIRE_RENAME, 0, 11, SV_LIT("y"));
    CHECK(!result.count && result.error.len);
    query_at(&result, doc, JULIA_WIRE_DEFINITION, 4, 0);
    CHECK(result.count == 1 && result.data.locations[0].range.line == 0);
    arena_free(&result.arena);
    julia_wire_close(doc);
}

static JuliaWireTextTarget hover(JuliaWireResult *result, const JuliaWireDocument *doc, int line, int column) {
    query_at(result, doc, JULIA_WIRE_HOVER, line, column);
    return result->data.target;
}

static void test_hover_completion(void) {
    JuliaWireDocument *doc = open_document("\"\"\"\n    twice(x)\n\nDoubles.\n\"\"\"\ntwice(x) = 2x\ntwice(1)\nsum([1])\n"
                                           "using LinearAlgebra\nnorm\nfo");
    JuliaWireResult result = {0};
    JuliaWireTextTarget target = hover(&result, doc, 6, 1);
    CHECK(target.found && has(target.text, "Doubles."));
    target = hover(&result, doc, 7, 1);
    CHECK(target.found && has(target.text, "Base"));
    target = hover(&result, doc, 9, 1);
    CHECK(target.found && has(target.text, "LinearAlgebra"));
    query_at(&result, doc, JULIA_WIRE_COMPLETION, 10, 2);
    bool has_for = false, has_foldl = false;
    for (size_t i = 0; i < result.count; ++i) {
        StrView label = result.data.completions[i].label;
        has_for |= sv_eq_cstr(label, "for");
        has_foldl |= sv_eq_cstr(label, "foldl");
    }
    CHECK(has_for && has_foldl);

    julia_wire_close(doc);
    doc = open_document("twice(x) = 2x\ntwice(");
    query_at(&result, doc, JULIA_WIRE_SIGNATURE, 1, 6);
    CHECK(result.data.signature.found && sv_eq_cstr(result.data.signature.label, "twice(x)"));
    arena_free(&result.arena);
    julia_wire_close(doc);
}

static void test_outline(void) {
    JuliaWireDocument *doc = open_document("module M\nstruct P\n    x::Int\nend\nf(p::P) = p.x\nmacro m(e)\n    e\nend\n"
                                           "const K = 1\nend\n");
    JuliaWireResult result = {0};
    query_at(&result, doc, JULIA_WIRE_SYMBOLS, 0, 0);
    const JuliaWireSymbol *syms = result.data.symbols;
    CHECK(result.count == 6);
    CHECK(sv_eq_cstr(syms[0].name, "M") && sv_eq_cstr(syms[1].name, "P") && sv_eq_cstr(syms[2].name, "x") &&
          syms[2].parent == 1);
    CHECK(sv_eq_cstr(syms[4].name, "@m"));
    query_at(&result, doc, JULIA_WIRE_FOLDS, 0, 0);
    CHECK(result.count && result.data.folds[0].start == 0);
    arena_free(&result.arena);
    julia_wire_close(doc);
}

static void test_robustness(void) {
    julia_wire_close(NULL);
    static const char src[] =
        "module M\nusing Base: @kwdef\n\"\"\"doc\"\"\"\nfunction f(x::T, y=1; k...) where {T<:Real}\n"
        "    z = [i^2 for i in 1:x if isodd(i)]\n    s = \"a$(x)b\"\n    try\n        g(x) do a\n            a + 1\n"
        "        end\n    catch e\n        rethrow()\n    end\n    return z, s\nend\n@kwdef struct S{T}\n    a::T = 1\nend\n"
        "x -> x'\nq = :(a + $b)\nend\n";
    int line = 0, column = 0;
    for (size_t n = 0; n < sizeof(src); ++n) {
        JuliaWireDocument *doc = julia_wire_open(sv_make(src, n), SV_LIT(""));
        JuliaWireResult result = {0};
        arena_init(&result.arena);
        julia_wire_diagnostics(doc, &result);
        static const JuliaWireMethod methods[] = {
            JULIA_WIRE_COMPLETION, JULIA_WIRE_HOVER, JULIA_WIRE_SIGNATURE, JULIA_WIRE_DEFINITION,
            JULIA_WIRE_REFERENCES, JULIA_WIRE_SYMBOLS, JULIA_WIRE_FOLDS,
        };
        for (size_t i = 0; i < sizeof(methods) / sizeof(*methods); ++i)
            query_at(&result, doc, methods[i], line, column);
        arena_free(&result.arena);
        julia_wire_close(doc);
        if (src[n] == '\n') {
            ++line;
            column = 0;
        } else {
            ++column;
        }
    }
}

static void test_packages(void) {
    const char *temp = getenv("TMPDIR");
    Str root = str_from(sv_from_cstr(temp && *temp ? temp : "/tmp"));
    str_append(&root, SV_LIT("/mep-julia-lsp-test-XXXXXX"));
    CHECK(mkdtemp(root.ptr) != NULL);
    Str path = str_from(str_view(&root));
    str_append(&path, SV_LIT("/Shapes/src"));
    CHECK(fs_mkdir_p(str_cstr(&path)));
    str_append(&path, SV_LIT("/Shapes.jl"));
    static const char source[] =
        "\"\"\"\n    Shapes\n\nNative shapes.\n\"\"\"\n"
        "module Shapes\n"
        "module _Rosetta\nabstract type NativeObject end\nend\n"
        "using ._Rosetta: NativeObject\n"
        "export NativeObject, Shape, Circle, area, golden\n"
        "\"\"\"\n    Shape <: NativeObject\n\nA shape.\n\"\"\"\n"
        "abstract type Shape <: NativeObject end\n"
        "abstract type Circle <: Shape end\n"
        "\"\"\"\n    Circle(radius::Float64) -> Circle\n\nA circle of `radius`.\n\"\"\"\n"
        "Circle(radius) = nothing\n"
        "\"\"\"\n    area\n\nMethods for `Circle`.\n\"\"\"\n"
        "function area end\n"
        "\"\"\"\n    area(self::Circle) -> Float64\n\nThe area, in square units.\n\"\"\"\n"
        "area(self::Circle, args...) = 0.0\n"
        "\"\"\"\n    size(self::Circle) -> Int\n\nVertices.\n\"\"\"\n"
        "Base.size(self::Circle, args...) = 0\n"
        "\"\"\"\n    repeat(text::String, n::Int) -> String\n\nNot exported (Base has `repeat`).\n\"\"\"\n"
        "repeat(args...) = nothing\n"
        "\"\"\"\n    golden::Float64\n\nThe golden ratio.\n\"\"\"\n"
        "golden = nothing\n"
        "end # module Shapes\n";
    CHECK(fs_write_file(str_cstr(&path), sv_from_cstr(source)));
    StrView load_path = str_view(&root);
    julia_package_set_load_path(&load_path, 1, true);

    JuliaWireDocument *doc = open_document("using Shapes\nc = Circle(2.0)\nx = area(c)\ny = size(c)\n"
                                           "Shapes.repeat(\"a\", 2)\ngolden\nar");
    JuliaWireResult result = {0};
    arena_init(&result.arena);
    julia_wire_diagnostics(doc, &result);
    CHECK(!find(&result, "undefined-name"));
    JuliaWireTextTarget target = hover(&result, doc, 2, 5);
    CHECK(target.found && has(target.text, "area(self::Circle) -> Float64") &&
          has(target.text, "The area, in square units.") && has(target.text, "in `Shapes`"));
    CHECK(has(hover(&result, doc, 1, 5).text, "A circle of `radius`."));
    target = hover(&result, doc, 3, 5);
    CHECK(target.found && has(target.text, "Vertices."));
    CHECK(has(hover(&result, doc, 4, 8).text, "Not exported"));
    CHECK(has(hover(&result, doc, 5, 2).text, "The golden ratio."));
    CHECK(has(hover(&result, doc, 0, 8).text, "Native shapes."));

    query_at(&result, doc, JULIA_WIRE_COMPLETION, 6, 2);
    bool area = false;
    for (size_t i = 0; i < result.count; ++i) {
        const JuliaWireCompletion *item = &result.data.completions[i];
        area |= sv_eq_cstr(item->label, "area") && has(item->documentation, "square units");
    }
    CHECK(area);
    query_at(&result, doc, JULIA_WIRE_DEFINITION, 2, 5);
    CHECK(result.count && has(result.data.locations[0].path, "Shapes.jl") && result.data.locations[0].range.line > 0);
    julia_wire_close(doc);

    doc = open_document("using Shapes\nShapes.rep");
    query_at(&result, doc, JULIA_WIRE_COMPLETION, 1, 10);
    bool repeat = false;
    for (size_t i = 0; i < result.count; ++i) repeat |= sv_eq_cstr(result.data.completions[i].label, "repeat");
    CHECK(repeat);
    julia_wire_close(doc);

    doc = open_document("using Shapes\narea(");
    query_at(&result, doc, JULIA_WIRE_SIGNATURE, 1, 5);
    CHECK(result.data.signature.found && has(result.data.signature.label, "area(self::Circle)"));
    julia_wire_close(doc);

    JuliaWireResult unknown = diagnostics("using NotThere\nfoo()");
    CHECK(!find(&unknown, "undefined-name"));
    arena_free(&unknown.arena);
    arena_free(&result.arena);
    julia_package_set_load_path(NULL, 0, false);
    CHECK(fs_remove_all(str_cstr(&root)));
    str_free(&path);
    str_free(&root);
}

int main(void) {
    test_syntax();
    test_lowering();
    test_lints();
    test_navigation();
    test_hover_completion();
    test_outline();
    test_robustness();
    test_packages();
    printf("julia_lsp_test: %d checks passed\n", checks);
    return 0;
}
