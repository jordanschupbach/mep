// Julia formatter checks and direct driver for tools/format_compare.py.
#include "julia_format.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"

static int checks;

static void check(bool ok, const char *expr, int line) {
    ++checks;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}

#define CHECK(c) check((c), #c, __LINE__)

static void read_stdin(Str *text) {
    char bytes[4096];
    for (;;) {
        size_t count = fread(bytes, 1, sizeof(bytes), stdin);
        if (!count) return;
        str_append_n(text, bytes, count);
    }
}

static int format_files(int argc, char **argv) {
    JuliaFormatOptions options = {100, 4};
    int status = 0;
    Str input = {0};
    for (int i = 2; i < argc; ++i) {
        const char *path = argv[i];
        if ((!strcmp(path, "-w") || !strcmp(path, "--width")) && i + 1 < argc) {
            options.width = atoi(argv[++i]);
            continue;
        }
        if (!strcmp(path, "--indent") && i + 1 < argc) {
            options.indent = atoi(argv[++i]);
            continue;
        }
        str_clear(&input);
        if (!strcmp(path, "-")) read_stdin(&input);
        else fs_read_file(path, &input);
        JuliaFormatResult result;
        julia_format(str_view(&input), &options, &result);
        if (!result.ok) {
            fprintf(stderr, "%s:%d: %s\n", path, result.error_line, str_cstr(&result.error));
            status = 1;
        } else {
            fwrite(str_cstr(&result.text), 1, result.text.len, stdout);
        }
        julia_format_free(&result);
    }
    str_free(&input);
    return status;
}

typedef struct Case {
    const char *src;
    const char *want;
} Case;

// Inputs and Runic.jl 1.5.0's output for them.
static const Case cases[] = {
    {"function f(x,y)\n"
    "  z=x+y\n"
    "  if z>1\n"
    "\treturn z\n"
    "  end\n"
    "  z\n"
    "end\n",
     "function f(x, y)\n"
    "    z = x + y\n"
    "    if z > 1\n"
    "        return z\n"
    "    end\n"
    "    return z\n"
    "end\n"},
    {"for i=1:10, j∈1:2 println(i) end\n"
    "x = [1,2 ,3]\n"
    "y = (a=1,b=2)\n",
     "for i in 1:10, j in 1:2\n"
    "    println(i)\n"
    "end\n"
    "x = [1, 2, 3]\n"
    "y = (a = 1, b = 2)\n"},
    {"a = 0x1\n"
    "b = 1.50\n"
    "c = .5e10\n"
    "f(::Int)=1\n"
    "T where T<:Real\n",
     "a = 0x01\n"
    "b = 1.5\n"
    "c = 0.5e10\n"
    "f(::Int) = 1\n"
    "T where {T <: Real}\n"},
    {"\n"
    "\n"
    "using  Foo,Bar\n"
    "export  a,b\n"
    "x = a ? b : c\n"
    "\n"
    "\n"
    "\n"
    "\n"
    "let a=1,b=2\n"
    "a+b\n"
    "end\n",
     "using Foo, Bar\n"
    "export a, b\n"
    "x = a ? b : c\n"
    "\n"
    "\n"
    "let a = 1, b = 2\n"
    "    a + b\n"
    "end\n"},
    {"s = \"\"\"\n"
    "  hello\n"
    "    world\n"
    "  \"\"\"\n"
    "function g()\n"
    "    \"\"\"\n"
    "    doc\n"
    "    \"\"\"\n"
    "end\n",
     "s = \"\"\"\n"
    "hello\n"
    "  world\n"
    "\"\"\"\n"
    "function g()\n"
    "    return \"\"\"\n"
    "    doc\n"
    "    \"\"\"\n"
    "end\n"},
    {"#! format: off\n"
    "x  =  1\n"
    "#! format: on\n"
    "y  =  2\n"
    "begin x; end\n",
     "#! format: off\n"
    "x  =  1\n"
    "#! format: on\n"
    "y = 2\n"
    "begin\n"
    "    x\n"
    "end\n"},
    {"try\n"
    " f()\n"
    "catch e\n"
    " g()\n"
    "finally\n"
    " h()\n"
    "end\n"
    "struct S\n"
    "x::Int\n"
    "end\n"
    "m = f(a,\n"
    " b)\n",
     "try\n"
    "    f()\n"
    "catch e\n"
    "    g()\n"
    "finally\n"
    "    h()\n"
    "end\n"
    "struct S\n"
    "    x::Int\n"
    "end\n"
    "m = f(\n"
    "    a,\n"
    "    b\n"
    ")\n"},
    {"g(x) = map(x) do y\n"
    " y\n"
    "end\n"
    "z = a:b+1\n"
    "q = a^ b\n"
    "r = x->x+1  # comment\n"
    "function h(a) a end\n",
     "g(x) = map(x) do y\n"
    "    y\n"
    "end\n"
    "z = a:(b + 1)\n"
    "q = a^b\n"
    "r = x -> x + 1  # comment\n"
    "function h(a)\n"
    "    return a\n"
    "end\n"},
};


static bool format_equals(StrView text, StrView expected) {
    JuliaFormatResult result;
    julia_format(text, NULL, &result);
    bool equal = sv_eq(str_view(&result.text), expected);
    julia_format_free(&result);
    return equal;
}

int main(int argc, char **argv) {
    if (argc >= 2 && !strcmp(argv[1], "--format")) return format_files(argc, argv);

    JuliaFormatResult result;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const Case *sample = &cases[i];
        julia_format(sv_from_cstr(sample->src), NULL, &result);
        CHECK(result.ok);
        StrView formatted = str_view(&result.text);
        bool equal = sv_eq_cstr(formatted, sample->want);
        if (!equal) fprintf(stderr, "--- got:\n%s--- want:\n%s", str_cstr(&result.text), sample->want);
        CHECK(equal);
        CHECK(format_equals(formatted, formatted));
        julia_format_free(&result);
    }

    CHECK(format_equals(SV_LIT("x"), SV_LIT("x\n")));
    CHECK(format_equals(SV_LIT("x = 1\r\ny = 2\r\n"), SV_LIT("x = 1\ny = 2\n")));
    CHECK(format_equals(SV_LIT("a\n\n\n\n\nb\n"), SV_LIT("a\n\n\nb\n")));
    CHECK(format_equals(SV_LIT(""), SV_LIT("\n")));

    StrView bad = SV_LIT("x = 1\nf(\n");
    julia_format(bad, NULL, &result);
    CHECK(!result.ok);
    CHECK(sv_eq(str_view(&result.text), bad));
    CHECK(result.error_line >= 1);
    julia_format_free(&result);

    // Runic refuses a let binding that is a call.
    julia_format(SV_LIT("let f(x)\n    a\nend\n"), NULL, &result);
    CHECK(!result.ok);
    julia_format_free(&result);

    // Only Julia 1.12's parser calls this ambiguous.
    julia_format(SV_LIT("q = :(function ($x)\n    1\nend)\n"), NULL, &result);
    CHECK(result.ok);
    julia_format_free(&result);

    printf("julia_format_test: %d checks passed\n", checks);
    return 0;
}
