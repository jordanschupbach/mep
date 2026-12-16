// mep's Lua formatter, driven directly.
//
// `mep-lua-format-test` runs the checks below;
// `mep-lua-format-test --format [-w N] [--indent N] FILE...` prints each file
// formatted ('-' reads stdin), for tools/format_compare.py.
#include "lua_format.h"
#include "base/fs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks;
static void check(bool ok, const char *expr, int line) {
    g_checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) check((c), #c, __LINE__)

static int format_files(int argc, char **argv) {
    LuaFormatOptions opts = LUA_FORMAT_OPTIONS_INIT;
    int status = 0;
    for (int k = 2; k < argc; k++) {
        const char *arg = argv[k];
        if ((!strcmp(arg, "-w") || !strcmp(arg, "--width")) && k + 1 < argc) {
            opts.width = atoi(argv[++k]);
            continue;
        }
        if (!strcmp(arg, "--spaces")) {
            opts.use_tabs = false;
            continue;
        }
        if (!strcmp(arg, "--no-verify")) {
            opts.verify = false;
            continue;
        }
        if (!strcmp(arg, "--indent") && k + 1 < argc) {
            opts.indent = atoi(argv[++k]);
            continue;
        }

        Str src = {0};
        if (!strcmp(arg, "-")) {
            char buf[4096];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, stdin)))
                str_append_n(&src, buf, n);
        } else
            fs_read_file(arg, &src);
        LuaFormatResult r;
        lua_format(str_view(&src), &opts, &r);
        if (!r.ok) {
            fprintf(stderr, "%s:%d: %s\n", arg, r.error_line, str_cstr(&r.error));
            status = 1;
        } else
            fwrite(str_cstr(&r.text), 1, r.text.len, stdout);
        lua_format_result_free(&r);
        str_free(&src);
    }
    return status;
}

static const LuaFormatOptions defaults = LUA_FORMAT_OPTIONS_INIT;
static bool formats_with(const char *input, const char *expected, const LuaFormatOptions *opts) {
    LuaFormatResult r;
    lua_format(sv_from_cstr(input), opts, &r);
    bool ok = r.ok && sv_eq_cstr(str_view(&r.text), expected);
    if (!ok)
        fprintf(stderr, "input:\n%s\ngot (ok=%d %s):\n%s\nwant:\n%s\n", input, r.ok, str_cstr(&r.error),
                str_cstr(&r.text), expected);
    else {
        LuaFormatResult again;
        lua_format(str_view(&r.text), opts, &again);
        ok = again.ok && sv_eq(str_view(&again.text), str_view(&r.text));
        lua_format_result_free(&again);
    }
    lua_format_result_free(&r);
    return ok;
}
static bool formats(const char *input, const char *expected) {
    return formats_with(input, expected, &defaults);
}
static bool refused(StrView src) {
    LuaFormatResult r;
    lua_format(src, &defaults, &r);
    bool failed = !r.ok;
    lua_format_result_free(&r);
    return failed;
}
int main(int argc, char **argv) {
    if (argc >= 2 && !strcmp(argv[1], "--format")) return format_files(argc, argv);
    CHECK(defaults.width == 120);
    CHECK(defaults.indent == 4);
    CHECK(defaults.use_tabs);
    LuaFormatResult once, again;
    lua_format(SV_LIT("x\n"), &defaults, &once);
    lua_format(str_view(&once.text), &defaults, &again);
    CHECK(sv_eq(str_view(&once.text), str_view(&again.text)));
    lua_format_result_free(&once);
    lua_format_result_free(&again);
    // Quotes: prefer double quotes unless that needs more escapes.
    CHECK(formats("local s = 'it\\'s'\n", "local s = \"it's\"\n"));
    CHECK(formats("local s = 'a\"b'\n", "local s = 'a\"b'\n"));
    CHECK(formats("local s = \"x\"  ..  'y'\n", "local s = \"x\" .. \"y\"\n"));
    CHECK(formats("local s = [[\nline\n]]\n", "local s = [[\nline\n]]\n"));

    // Call parentheses are always added.
    CHECK(formats("print 'x'\n", "print(\"x\")\n"));
    CHECK(formats("f{a=1}\n", "f({ a = 1 })\n"));
    CHECK(formats("obj:method(1):other 'x'\n", "obj:method(1):other(\"x\")\n"));

    // Tables: single line when they fit, unless the source broke after `{`.
    CHECK(formats("local t = {1,2,3}\n", "local t = { 1, 2, 3 }\n"));
    CHECK(formats("local t = {\n1, 2}\n", "local t = {\n\t1,\n\t2,\n}\n"));
    CHECK(formats("local t = {a=1,['b']=2;3}\n", "local t = { a = 1, [\"b\"] = 2, 3 }\n"));

    // Comments are all kept, trailing ones stay on their line.
    CHECK(formats(
        "-- head\nlocal x = 1 -- trailing\n--[[ block ]] local y = 2\nfunction f() -- c\n  return x -- r\nend\n",
        "-- head\nlocal x = 1 -- trailing\n--[[ block ]]\nlocal y = 2\nfunction f() -- c\n\treturn x -- r\nend\n"));
    CHECK(formats("return { f = function() --[==[ x ]==] end }\n",
                  "return {\n\tf = function() --[==[ x ]==]\n\tend,\n}\n"));
    CHECK(formats("-- stylua: ignore\nlocal   x   =   1\nlocal   y   =   2\n",
                  "-- stylua: ignore\nlocal   x   =   1\nlocal y = 2\n"));
    CHECK(formats("#!/usr/bin/lua\nprint(1)\n", "#!/usr/bin/lua\nprint(1)\n"));

    // Statements, blocks and blank lines.
    CHECK(formats("if a then b() elseif c then d() else e() end\n",
                  "if a then\n\tb()\nelseif c then\n\td()\nelse\n\te()\nend\n"));
    CHECK(formats("local function f(a,b,...) return a+b end\n", "local function f(a, b, ...)\n\treturn a + b\nend\n"));
    CHECK(formats("for i=1,10,2 do print(i) end\nfor k,v in pairs(t) do end\n",
                  "for i = 1, 10, 2 do\n\tprint(i)\nend\nfor k, v in pairs(t) do\nend\n"));
    CHECK(formats("repeat x = x + 1 until x > 10\n", "repeat\n\tx = x + 1\nuntil x > 10\n"));
    CHECK(formats("a = 1; b = 2;\n", "a = 1\nb = 2\n"));
    CHECK(formats("\n\n\nlocal a = 1\n\n\n\nlocal b = 2\n\n\n", "local a = 1\n\nlocal b = 2\n"));

    // Expressions: `- -x` would lex as a comment; redundant parentheses go.
    CHECK(formats("local x = - -y\n", "local x = -(-y)\n"));
    CHECK(formats("local x = ((a))\n", "local x = a\n"));

    // Long lines: binary expressions hang at the operators, calls break their arguments.
    CHECK(formats("local result = some_function_name(argument_one, argument_two) + "
                  "another_function_name(argument_three, argument_four) + third\n",
                  "local result = some_function_name(argument_one, argument_two)\n"
                  "\t+ another_function_name(argument_three, argument_four)\n\t+ third\n"));
    LuaFormatOptions narrow = defaults;
    narrow.width = 40;
    narrow.indent = 2;
    narrow.use_tabs = false;
    CHECK(formats_with("call_a_function_with_many_args(first_argument_value, second_argument_value)\n",
                       "call_a_function_with_many_args(\n  first_argument_value,\n  second_argument_value\n)\n",
                       &narrow));

    LuaFormatResult bad;
    lua_format(SV_LIT("local x = = 1\n"), &defaults, &bad);
    CHECK(!bad.ok);
    CHECK(sv_eq_cstr(str_view(&bad.text), "local x = = 1\n"));
    lua_format_result_free(&bad);
    CHECK(refused(SV_LIT("f(\n")));
    Str deep = str_from_cstr("x = ");
    for (int i = 0; i < 3000; i++)
        str_push(&deep, '(');
    str_push(&deep, 'a');
    for (int i = 0; i < 3000; i++)
        str_push(&deep, ')');
    str_push(&deep, '\n');
    CHECK(refused(str_view(&deep)));
    str_free(&deep);
    Str chain = str_from_cstr("x = a");
    for (int i = 0; i < 5000; i++)
        str_append_cstr(&chain, " + a");
    str_push(&chain, '\n');
    CHECK(refused(str_view(&chain)));
    str_free(&chain);
    printf("lua_format_test: %d checks passed\n", g_checks);
    return 0;
}
