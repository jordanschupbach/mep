// Lua language server queries, compiler diagnostics, and LuaCATS stubs.
#include "lua_lsp.h"
#include "lua_lsp_meta.h"
#include "test_workspace.h"
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <sys/utime.h>
#else
#include <utime.h>
#endif

static int g_checks;
static void check(bool ok, const char *expr, int line) {
    g_checks++;
    if (!ok) {
        fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
        abort();
    }
}
#define CHECK(c) check((c), #c, __LINE__)
#define EQ(s, t) sv_eq_cstr(str_view(&(s)), t)
#define Contains(s, t) (sv_find(str_view(&(s)), SV_LIT(t), 0) != SV_NPOS)

static LuaLspDoc *analyze(StrView src, StrView path, int *last, int *col) {
    ARRAY(StrView) lines = {0};
    StrView line;
    while (sv_split_next(&src, '\n', &line))
        array_push(&lines, line);
    if (last) *last = (int)lines.len - 1;
    if (col) *col = (int)lines.items[lines.len - 1].len;
    LuaLspDoc *doc = lua_lsp_analyze(lines.items, lines.len, path);
    array_free(&lines);
    return doc;
}
static LuaLspDoc *document(const char *src) {
    return analyze(sv_from_cstr(src), SV_LIT(""), NULL, NULL);
}
static void diagnostics(LuaLspDiagArray *ds, const char *src) {
    LuaLspDoc *doc = document(src);
    lua_lsp_diags_free(ds);
    lua_lsp_diagnostics(doc, ds);
    lua_lsp_doc_free(doc);
}
static int Count(LuaLspDiagArray ds, const char *code) {
    int count = 0;
    for (size_t i = 0; i < ds.len; i++)
        if (!strcmp(ds.items[i].code, code)) count++;
    return count;
}
static const LuaLspDiag *Find(LuaLspDiagArray ds, const char *code) {
    for (size_t i = 0; i < ds.len; i++)
        if (!strcmp(ds.items[i].code, code)) return &ds.items[i];
    return NULL;
}
static bool luac(const char *src, const char *expected) {
    Str msg = {0};
    lua_lsp_luac_check(&msg, sv_from_cstr(src), SV_LIT("t.lua"));
    bool ok = EQ(msg, expected);
    str_free(&msg);
    return ok;
}
static bool Has(LuaLspItemArray items, const char *label) {
    for (size_t i = 0; i < items.len; i++)
        if (EQ(items.items[i].label, label)) return true;
    return false;
}
static void TestLuac(void) {
    CHECK(luac("local x = 1\nreturn x\n", ""));
    CHECK(luac("x = = 1", "t.lua:1: unexpected symbol near '='"));
    CHECK(luac("if x then\nprint(1)\n", "t.lua:3: 'end' expected (to close 'if' at line 1) near <eof>"));
    CHECK(luac("local s = \"abc\n", "t.lua:1: unfinished string near '\"abc'"));
    CHECK(luac("goto nowhere", "t.lua:1: no visible label 'nowhere' for <goto> at line 1"));
    CHECK(luac("local x <const> = 1\nx = 2", "t.lua:2: attempt to assign to const variable 'x'"));
    CHECK(luac("local x <foo> = 1", "t.lua:1: unknown attribute 'foo'"));
    CHECK(luac("function f() return ... end", "t.lua:1: cannot use '...' outside a vararg function near '...'"));
    CHECK(luac("for i = 1, 2 do break end\nbreak", "t.lua:2: break outside loop at line 2"));
    CHECK(luac("x = 0x", "t.lua:1: malformed number near '0x'"));
    // Shebang lines are skipped, as luaL_loadfile does.
    CHECK(luac("#!/usr/bin/lua\nprint(1)\n", ""));
}

static void TestSyntaxDiagnostic(void) {
    LuaLspDiagArray ds = {0};
    diagnostics(&ds, "local a = 1\nlocal b = = 2\nprint(a, b)\n");
    CHECK(ds.len && ds.items[0].severity == LUA_LSP_SEV_ERROR);
    CHECK(ds.items[0].range.line == 1 && EQ(ds.items[0].message, "unexpected symbol near '='"));
    // No unused-* on a repaired tree.
    CHECK(Count(ds, "unused-local") == 0);
    lua_lsp_diags_free(&ds);
}

static void TestUnused(void) {
    LuaLspDiagArray ds = {0};
    diagnostics(&ds, "local used = 1\nlocal unused = 2\nlocal _ignored = 3\nprint(used)\n");
    CHECK(Count(ds, "unused-local") == 1);
    const LuaLspDiag *d = Find(ds, "unused-local");
    CHECK(d && d->range.line == 1 && d->range.col == 6 && d->unnecessary);
    CHECK(d && d->severity == LUA_LSP_SEV_WARNING);

    // Assigned but never read.
    diagnostics(&ds, "local x\nx = 5\n");
    CHECK(Count(ds, "unused-value") == 1);

    // An argument is reported only when nothing after it is used, and only for a function with its own signature.
    diagnostics(&ds, "local function f(a, b, c)\n  return b\nend\nreturn f\n");
    CHECK(Count(ds, "unused-argument") == 1);
    d = Find(ds, "unused-argument");
    CHECK(d && EQ(d->message, "unused argument 'c'") && d->severity == LUA_LSP_SEV_HINT);
    diagnostics(&ds, "local t = {}\nfunction t.cb(ev) end\nfunction t:m(x) end\ncall(function(y) end)\nreturn t\n");
    CHECK(Count(ds, "unused-argument") == 0);

    // A loop variable.
    diagnostics(&ds, "for i, v in ipairs(t) do print(v) end\n");
    CHECK(Count(ds, "unused-loop-variable") == 1);
    // A to-be-closed variable is used by being closed.
    diagnostics(&ds, "do local f <close> = io.open('x') end\n");
    CHECK(Count(ds, "unused-local") == 0);
    // Used from a nested function.
    diagnostics(&ds, "local n = 0\nreturn function() n = n + 1 return n end\n");
    CHECK(Count(ds, "unused-local") == 0 && Count(ds, "unused-value") == 0);
    lua_lsp_diags_free(&ds);
}

static void TestShadowing(void) {
    LuaLspDiagArray ds = {0};
    diagnostics(&ds, "local x = 1\nprint(x)\ndo\n  local x = 2\n  print(x)\nend\n");
    CHECK(Count(ds, "shadowed-local") == 1);
    diagnostics(&ds, "local x = 1\nprint(x)\nlocal x = 2\nprint(x)\n");
    CHECK(Count(ds, "redefined-local") == 1);
    // `local x = x or 1` reads the outer x: deliberate.
    diagnostics(&ds, "local x = 1\nprint(x)\ndo local x = x or 2 print(x) end\n");
    CHECK(Count(ds, "shadowed-local") == 0);
    // A parameter named like an outer local: a different function, ordinary.
    diagnostics(&ds, "local path = 1\nprint(path)\nlocal function f(path) return path end\nreturn f\n");
    CHECK(Count(ds, "shadowed-local") == 0);
    lua_lsp_diags_free(&ds);
}

static void TestGlobals(void) {
    // A typo of a known name.
    LuaLspDiagArray ds = {0};
    diagnostics(&ds, "pirnt('hi')\n");
    const LuaLspDiag *d = Find(ds, "undefined-global");
    CHECK(d && EQ(d->message, "undefined global 'pirnt'; did you mean 'print'?"));
    diagnostics(&ds, "local config = {}\nreturn confgi\n");
    d = Find(ds, "undefined-global");
    CHECK(d && EQ(d->message, "undefined global 'confgi'; did you mean 'config'?"));
    // An unknown name that is not a near miss: some other file or the host defines it.
    diagnostics(&ds, "describe('x', function() it('y', function() end) end)\nfoo_from_elsewhere()\n");
    CHECK(Count(ds, "undefined-global") == 0);
    // Defined in this file.
    diagnostics(&ds, "function helper() end\nhelper()\n");
    CHECK(Count(ds, "undefined-global") == 0);
    // mep's API is known.
    diagnostics(&ds, "mep.map('n', 'x', function() end)\n");
    CHECK(Count(ds, "undefined-global") == 0);
    // luacheck inline declarations.
    diagnostics(&ds, "-- luacheck: globals prnt\nprnt()\n");
    CHECK(Count(ds, "undefined-global") == 0);

    // Names from other Lua versions, unless the file tests for them.
    diagnostics(&ds, "local a, b = unpack(t)\nreturn a, b\n");
    d = Find(ds, "deprecated-global");
    CHECK(d && d->deprecated && d->severity == LUA_LSP_SEV_INFORMATION);
    diagnostics(&ds, "local unpack = table.unpack or unpack\nreturn unpack(t)\n");
    CHECK(Count(ds, "deprecated-global") == 0);
    diagnostics(&ds, "local env = getfenv and getfenv() or _ENV\nreturn env\n");
    CHECK(Count(ds, "deprecated-global") == 0);

    // Setting a global in a module.
    diagnostics(&ds, "local M = {}\nhelper = 1\nfunction M.f() end\nreturn M\n");
    CHECK(Count(ds, "global-in-module") == 1);
    diagnostics(&ds, "helper = 1\nreturn 0\n");
    CHECK(Count(ds, "global-in-module") == 0);
    lua_lsp_diags_free(&ds);
}

static void TestStatementLints(void) {
    LuaLspDiagArray ds = {0};
    diagnostics(&ds, "local a, b = 1, 2, 3\nreturn a, b\n");
    CHECK(Count(ds, "unbalanced-assignment") == 1);
    diagnostics(&ds, "local a, b = 1\nreturn a, b\n");
    CHECK(Count(ds, "unbalanced-assignment") == 1);
    diagnostics(&ds, "local a, b = f()\nlocal c, d = nil\nreturn a, b, c, d\n");
    CHECK(Count(ds, "unbalanced-assignment") == 0);

    diagnostics(&ds, "local t = {a = 1, b = 2, a = 3, [\"b\"] = 4, [1] = 5, 6}\nreturn t\n");
    CHECK(Count(ds, "duplicate-key") == 2);

    diagnostics(&ds, "for i = 1, 3 do\n  break\n  print(i)\nend\n");
    CHECK(Count(ds, "unreachable-code") == 1);
    diagnostics(&ds, "for i = 1, 3 do\n  goto continue\n  print(i)\n  ::continue::\nend\n");
    CHECK(Count(ds, "unreachable-code") == 1);

    diagnostics(&ds, "if x then\nend\nif y then\n  -- nothing yet\nend\n");
    CHECK(Count(ds, "empty-block") == 1);

    diagnostics(&ds, "local s = string.format('%d %s', 1)\nlocal t = ('%5.2f%%'):format(1, 2)\nreturn s, t\n");
    CHECK(Count(ds, "format-arguments") == 2);
    diagnostics(&ds, "local s = string.format('%d %s', f())\nreturn s\n");
    CHECK(Count(ds, "format-arguments") == 0);

    diagnostics(&ds, "local x = 1\nx = x\nreturn x\n");
    CHECK(Count(ds, "self-assignment") == 1);

    diagnostics(&ds, "::top::\nprint(1)\n");
    CHECK(Count(ds, "unused-label") == 1);

    // `-- luacheck: ignore` on a line silences it.
    diagnostics(&ds, "local unused = 1 -- luacheck: ignore\n");
    CHECK(Count(ds, "unused-local") == 0);
    lua_lsp_diags_free(&ds);
}

static void TestHover(void) {
    LuaLspHoverResult h = {0};
    LuaLspDoc *doc = document("-- Adds two numbers.\nlocal function add(a, b)\n  return a + b\nend\n"
                              "print(add(1, 2))\nlocal s = string.format('%d', 1)\nlocal n = mep.get_line(1)\n"
                              "local M = {}\n--- Greets.\nfunction M.greet(name) return name end\nM.greet('x')\n"
                              "local u = s:upper()\n");
    lua_lsp_hover_free(&h);
    lua_lsp_hover(doc, 4, 7, &h); // add
    CHECK(h.found && Contains(h.text, "local function add(a, b)"));
    CHECK(Contains(h.text, "Adds two numbers."));
    lua_lsp_hover_free(&h);
    lua_lsp_hover(doc, 2, 9, &h); // a (parameter)
    CHECK(h.found && Contains(h.text, "(parameter) a"));
    lua_lsp_hover_free(&h);
    lua_lsp_hover(doc, 4, 1, &h); // print
    CHECK(h.found && Contains(h.text, "function print(...)"));
    lua_lsp_hover_free(&h);
    lua_lsp_hover(doc, 5, 18, &h); // format
    CHECK(h.found && Contains(h.text, "function string.format(formatstring, ...)"));
    CHECK(Contains(h.text, "sprintf"));
    lua_lsp_hover_free(&h);
    lua_lsp_hover(doc, 6, 15, &h); // get_line
    CHECK(h.found && Contains(h.text, "function mep.get_line(row)"));
    lua_lsp_hover_free(&h);
    lua_lsp_hover(doc, 10, 3, &h); // M.greet use
    CHECK(h.found && Contains(h.text, "function M.greet(name)"));
    CHECK(Contains(h.text, "Greets."));
    lua_lsp_hover_free(&h);
    lua_lsp_hover(doc, 11, 13, &h); // s:upper
    CHECK(h.found && Contains(h.text, "string.upper"));
    lua_lsp_hover_free(&h);
    lua_lsp_hover(doc, 0, 3, &h); // in a comment
    CHECK(!h.found);
    lua_lsp_hover_free(&h);
    lua_lsp_doc_free(doc);
}
static void TestCompletion(void) {
    LuaLspItemArray items = {0};
    LuaLspDoc *doc = document("local alpha = 1\nlocal function beta() end\nal");
    lua_lsp_items_free(&items);
    lua_lsp_completions(doc, 2, 2, &items);
    CHECK(items.len && EQ(items.items[0].label, "alpha"));
    CHECK(items.items[0].replace_start == 0 && items.items[0].replace_end == 2);

    lua_lsp_doc_free(doc);
    doc = document("string.fo");
    lua_lsp_items_free(&items);
    lua_lsp_completions(doc, 0, 9, &items);
    bool format = Has(items, "format");
    CHECK(format && items.len == 1);

    lua_lsp_doc_free(doc);
    doc = document("mep.get_");
    lua_lsp_items_free(&items);
    lua_lsp_completions(doc, 0, 8, &items);
    bool get_line = Has(items, "get_line");
    CHECK(get_line);

    // Members this file assigns, through a local root.
    lua_lsp_doc_free(doc);
    doc = document("local M = {size = 1}\nfunction M.run() end\nM.");
    lua_lsp_items_free(&items);
    lua_lsp_completions(doc, 2, 2, &items);
    CHECK(Has(items, "run") && Has(items, "size"));
    // Keywords, and nothing inside a string or comment.
    lua_lsp_doc_free(doc);
    doc = document("loc");
    lua_lsp_items_free(&items);
    lua_lsp_completions(doc, 0, 3, &items);
    CHECK(items.len && EQ(items.items[0].label, "local"));
    lua_lsp_doc_free(doc);
    doc = document("print('loc");
    lua_lsp_items_free(&items);
    lua_lsp_completions(doc, 0, 10, &items);
    CHECK(!items.len);
    lua_lsp_doc_free(doc);
    doc = document("-- loc");
    lua_lsp_items_free(&items);
    lua_lsp_completions(doc, 0, 6, &items);
    CHECK(!items.len);
    // A local not yet in scope is not offered.
    lua_lsp_doc_free(doc);
    doc = document("lat\nlocal later = 1");
    lua_lsp_items_free(&items);
    lua_lsp_completions(doc, 0, 3, &items);
    for (size_t i = 0; i < items.len; i++) {
        LuaLspItem it = items.items[i];
        CHECK(!(EQ(it.label, "later") && it.kind == LUA_LSP_KIND_VARIABLE));
    }
    lua_lsp_items_free(&items);
    lua_lsp_doc_free(doc);
}
static void TestSignature(void) {
    LuaLspSigHelp sh = {0};
    LuaLspDoc *doc = document("string.format('%d', ");
    lua_lsp_sig_free(&sh);
    lua_lsp_signature_at(doc, 0, 20, &sh);
    CHECK(sh.found && EQ(sh.label, "string.format(formatstring, ...)") && sh.active_param == 1);
    CHECK(sh.params.len == 2 && EQ(sh.params.items[0], "formatstring"));

    lua_lsp_doc_free(doc);
    doc = document("local function add(a, b) return a + b end\nadd(1, ");
    lua_lsp_sig_free(&sh);
    lua_lsp_signature_at(doc, 1, 7, &sh);
    CHECK(sh.found && EQ(sh.label, "add(a, b)") && sh.active_param == 1);

    lua_lsp_doc_free(doc);
    doc = document("local s = 'x'\ns:sub(");
    lua_lsp_sig_free(&sh);
    lua_lsp_signature_at(doc, 1, 6, &sh);
    CHECK(sh.found && sh.params.len == 2 && EQ(sh.params.items[0], "i") && sh.active_param == 0);

    lua_lsp_doc_free(doc);
    doc = document("print(f(1), ");
    lua_lsp_sig_free(&sh);
    lua_lsp_signature_at(doc, 0, 12, &sh);
    CHECK(sh.found && EQ(sh.label, "print(...)") && sh.active_param == 1);
    lua_lsp_sig_free(&sh);
    lua_lsp_doc_free(doc);
}
static void TestNavigation(void) {
    LuaLspDoc *doc = document("local x = 1\nlocal function f()\n  return x + 1\nend\nx = f()\n"
                              "for i = 1, 2 do goto skip ::skip:: end\nglobal_thing = 1\nprint(global_thing)\n");

    LuaLspRangeArray defs = {0};
    LuaLspRefArray refs = {0};
    lua_lsp_definition(doc, 2, 9, &defs);
    CHECK(defs.len == 1 && defs.items[0].line == 0 && defs.items[0].col == 6);
    lua_lsp_references(doc, 0, 6, &refs);
    CHECK(refs.len == 3 && refs.items[0].is_definition);
    defs.len = 0;
    lua_lsp_definition(doc, 5, 22, &defs);
    CHECK(defs.len == 1 && defs.items[0].line == 5 && defs.items[0].col == 28);
    defs.len = 0;
    lua_lsp_definition(doc, 7, 8, &defs);
    CHECK(defs.len == 1 && defs.items[0].line == 6);
    array_free(&refs);
    lua_lsp_references(doc, 7, 8, &refs);
    CHECK(refs.len == 2);
    array_free(&defs);
    array_free(&refs);
    Str err = {0};
    LuaLspEditArray edits = {0};
    lua_lsp_rename(doc, 0, 6, SV_LIT("y"), &edits, &err);
    CHECK(!err.len && edits.len == 3);
    lua_lsp_edits_free(&edits);
    LuaLspRenameResult target = {0};
    lua_lsp_prepare_rename(doc, 0, 6, &target);
    CHECK(target.found);
    lua_lsp_rename_result_free(&target);
    lua_lsp_prepare_rename(doc, 7, 1, &target);
    CHECK(!target.found);
    lua_lsp_rename_result_free(&target);
    const char *invalid[] = {"f", "print", "end"};
    for (size_t i = 0; i < 3; i++) {
        str_clear(&err);
        lua_lsp_rename(doc, 0, 6, sv_from_cstr(invalid[i]), &edits, &err);
        CHECK(!edits.len && err.len);
        lua_lsp_edits_free(&edits);
    }
    str_free(&err);
    lua_lsp_doc_free(doc);
}
static void TestSymbolsFolds(void) {
    LuaLspDoc *doc = document("local M = {}\n\nfunction M.new(x)\n  local function helper() end\n  return x\nend\n\n"
                              "function M:method()\nend\n\n-- one\n-- two\n-- three\nlocal t = {\n  a = 1,\n  "
                              "b = function() end,\n}\nreturn M\n");
    LuaLspSymArray syms = {0};
    lua_lsp_symbols(doc, &syms);
    bool newf = false, method = false, helper = false, field_b = false;
    for (size_t i = 0; i < syms.len; i++) {
        LuaLspSym s = syms.items[i];
        if (EQ(s.name, "M.new") && s.kind == LUA_LSP_SYM_FUNCTION) newf = true;
        if (EQ(s.name, "M:method") && s.kind == LUA_LSP_SYM_METHOD) method = true;
        if (EQ(s.name, "helper") && s.parent >= 0 && EQ(syms.items[s.parent].name, "M.new")) helper = true;
        if (EQ(s.name, "b") && s.parent >= 0 && EQ(syms.items[s.parent].name, "t")) field_b = true;
    }
    CHECK(newf && method && helper && field_b);
    LuaLspFoldRangeArray folds = {0};
    lua_lsp_folds(doc, &folds);
    bool fn_fold = false, comment_fold = false, table_fold = false;
    for (size_t i = 0; i < folds.len; i++) {
        LuaLspFoldRange f = folds.items[i];
        if (f.start_line == 2 && f.end_line == 4) fn_fold = true;
        if (f.start_line == 10 && f.end_line == 12 && !strcmp(f.kind, "comment")) comment_fold = true;
        if (f.start_line == 13 && f.end_line == 15) table_fold = true;
    }
    CHECK(fn_fold && comment_fold && table_fold);
    array_free(&folds);
    lua_lsp_syms_free(&syms);
    lua_lsp_doc_free(doc);
}
static void TestRobustness(void) {
    // Every query on every prefix of a file must not crash.
    const char src[] =
        "#!/usr/bin/env lua\n-- A module.\nlocal M = {}\nlocal fmt <const> = string.format\n\n"
        "--- Makes one.\nfunction M.new(name, ...)\n  local self = setmetatable({name = name, n = select('#', ...)}, "
        "{__index = M})\n  return self\nend\n\nfunction M:greet(greeting)\n  for i = 1, self.n do\n    if i % 2 == 0 "
        "then goto continue end\n    print(fmt('%s, %s! (%d)', greeting or 'hi', self.name, i))\n    "
        "::continue::\n  end\n  local t = {[1] = 'a'; 'b', x = [[long\nstring]], y = 0x1p4, z = 3 // 2}\n  "
        "repeat local k = next(t) until not k\n  while false do end\n  return #t, t.x:upper(), ~1 << 2\nend\n\n"
        "return M\n";

    for (size_t n = 0; n < sizeof src; n++) {
        int last, col;
        LuaLspDoc *doc = analyze(sv_make(src, n), SV_LIT(""), &last, &col);
        LuaLspDiagArray ds = {0};
        LuaLspItemArray items = {0};
        LuaLspHoverResult h = {0};
        LuaLspSigHelp sh = {0};
        LuaLspRangeArray defs = {0};
        LuaLspRefArray refs = {0};
        LuaLspRenameResult target = {0};
        LuaLspSymArray syms = {0};
        LuaLspFoldRangeArray folds = {0};
        lua_lsp_diagnostics(doc, &ds);
        lua_lsp_completions(doc, last, col, &items);
        lua_lsp_hover(doc, last, col, &h);
        lua_lsp_signature_at(doc, last, col, &sh);
        lua_lsp_definition(doc, last, col, &defs);
        lua_lsp_references(doc, last, col, &refs);
        lua_lsp_prepare_rename(doc, last, col, &target);
        lua_lsp_symbols(doc, &syms);
        lua_lsp_folds(doc, &folds);
        lua_lsp_diags_free(&ds);
        lua_lsp_items_free(&items);
        lua_lsp_hover_free(&h);
        lua_lsp_sig_free(&sh);
        array_free(&defs);
        array_free(&refs);
        lua_lsp_rename_result_free(&target);
        lua_lsp_syms_free(&syms);
        array_free(&folds);
        lua_lsp_doc_free(doc);
    }
    LuaLspDiagArray ds = {0};
    diagnostics(&ds, src);
    for (size_t i = 0; i < ds.len; i++) {
        Str msg = {0};
        lua_lsp_format_diagnostic(&msg, SV_LIT("robust.lua"), &ds.items[i]);
        fprintf(stderr, "  %s\n", str_cstr(&msg));
        str_free(&msg);
    }
    CHECK(!ds.len);
    lua_lsp_diags_free(&ds);
}
static void TestFormat(void) {
    Str err = {0};
    LuaLspEditArray edits = {0};
    StrView src[] = {SV_LIT("local x = 1"), SV_LIT("")};
    lua_lsp_format(src, 2, 0, &edits, &err);
    CHECK(!edits.len);
    lua_lsp_format(src, 1, 0, &edits, &err);
    CHECK(!edits.len);
    StrView change[] = {src[0], SV_LIT("local y  =  2"), SV_LIT("return x + y"), src[1]};
    lua_lsp_format(change, 4, 0, &edits, &err);
    CHECK(edits.len == 1);
    CHECK(edits.items[0].range.line == 1 && edits.items[0].range.end_line == 2 &&
          EQ(edits.items[0].new_text, "local y = 2\n"));
    lua_lsp_edits_free(&edits);
    StrView bad = SV_LIT("local = 1");
    lua_lsp_format(&bad, 1, 0, &edits, &err);
    CHECK(!edits.len && err.len);
    lua_lsp_edits_free(&edits);
    str_free(&err);
}
static const char kStub[] = "---@meta datamunge\n"
                            "-- Generated by Rosetta: never loaded at run time.\n"
                            "\n"
                            "---@class datamunge\n"
                            "local datamunge = {}\n"
                            "\n"
                            "---A mutable cell for C++ reference parameters.\n"
                            "---@param value any The initial value.\n"
                            "---@return datamunge.ref\n"
                            "function datamunge.ref(value) end\n"
                            "\n"
                            "---@class datamunge.ref\n"
                            "---@field value any\n"
                            "\n"
                            "---Adds three integers, Socha & Dorigo style.\n"
                            "---\n"
                            "---Longer description paragraph.\n"
                            "---@param a integer first term\n"
                            "---@param b? integer second term (default: 10)\n"
                            "---@param c? integer third term (default: 100)\n"
                            "---@return integer # the sum\n"
                            "function datamunge.add(a, b, c) end\n"
                            "\n"
                            "---Hypothesis test sidedness.\n"
                            "---@enum datamunge.Alternative\n"
                            "datamunge.Alternative = {\n"
                            "    TwoSided = 0,\n"
                            "    Less = 1,\n"
                            "    Greater = 2,\n"
                            "}\n"
                            "\n"
                            "---A dual number value + derivative*eps.\n"
                            "---@class datamunge.Dual\n"
                            "---@overload fun(value: number, derivative?: number): datamunge.Dual\n"
                            "datamunge.Dual = {}\n"
                            "\n"
                            "---The real part: the function value.\n"
                            "---@return number\n"
                            "function datamunge.Dual:value() end\n"
                            "\n"
                            "---Product: this * `other`, with derivative a'b + ab' (product rule).\n"
                            "---@param other datamunge.Dual Right operand.\n"
                            "---@return datamunge.Dual # A new Dual; neither operand changes.\n"
                            "function datamunge.Dual:multiply(other) end\n"
                            "\n"
                            "---Sum.\n"
                            "---@param other datamunge.Dual|number\n"
                            "---@return datamunge.Dual\n"
                            "function datamunge.Dual:add(other) end\n"
                            "\n"
                            "---Reverse-mode tape.\n"
                            "---@class datamunge.Tape\n"
                            "---@overload fun(): datamunge.Tape\n"
                            "datamunge.Tape = {}\n"
                            "\n"
                            "---Reverse sweep from `output`.\n"
                            "---@param output datamunge.Var A Var recorded on this tape.\n"
                            "---@return number[] # One adjoint per node.\n"
                            "function datamunge.Tape:backward(output) end\n"
                            "\n"
                            "---Records a new independent leaf variable on `tape`.\n"
                            "---@class datamunge.Var\n"
                            "---@overload fun(tape: datamunge.Tape, value: number): datamunge.Var\n"
                            "datamunge.Var = {}\n"
                            "\n"
                            "---This node's index on its Tape.\n"
                            "---@return integer\n"
                            "function datamunge.Var:index() end\n"
                            "\n"
                            "---A 2-D vector.\n"
                            "---@class datamunge.Vec2\n"
                            "---@field x number Horizontal component.\n"
                            "---@field y number Vertical component.\n"
                            "---@overload fun(x: number, y: number): datamunge.Vec2\n"
                            "---@overload fun(): datamunge.Vec2\n"
                            "datamunge.Vec2 = {}\n"
                            "\n"
                            "---Base shape.\n"
                            "---@class datamunge.Shape\n"
                            "datamunge.Shape = {}\n"
                            "\n"
                            "---Area of the shape.\n"
                            "---@return number\n"
                            "function datamunge.Shape:area() end\n"
                            "\n"
                            "---A circle.\n"
                            "---@class datamunge.Circle: datamunge.Shape\n"
                            "---@overload fun(radius: number): datamunge.Circle\n"
                            "datamunge.Circle = {}\n"
                            "\n"
                            "---Builds a unit circle (static method).\n"
                            "---@return datamunge.Circle\n"
                            "function datamunge.Circle.unit() end\n"
                            "\n"
                            "return datamunge\n";

static void TestMetaParse(void) {
    LmModule *m = lua_meta_parse(sv_from_cstr(kStub), SV_LIT("datamunge.lua"));
    CHECK(sv_eq_cstr(m->meta_name, "datamunge") && sv_eq_cstr(m->root_type, "datamunge"));
    const LmMember *add = lua_meta_member(m, SV_LIT("datamunge"), SV_LIT("add"));
    CHECK(add && add->kind == LM_MEMBER_FUNCTION && add->func->params.len == 3);
    const LmParam *b = &add->func->params.items[1];
    CHECK(sv_eq_cstr(b->name, "b") && b->optional && sv_eq_cstr(b->type, "integer"));
    CHECK(add->func->returns.len == 1 && sv_eq_cstr(add->func->returns.items[0].doc, "the sum"));
    CHECK(sv_eq_cstr(add->func->doc, "Adds three integers, Socha & Dorigo style.\n\nLonger description paragraph."));
    const LmEnum *alt = lua_meta_enum(m, SV_LIT("datamunge.Alternative"));
    CHECK(alt && alt->members.len == 3 && sv_eq_cstr(alt->members.items[1].name, "Less") &&
          sv_eq_cstr(alt->members.items[1].value, "1"));
    const LmClass *circle = lua_meta_class(m, SV_LIT("datamunge.Circle"));
    CHECK(circle && circle->bases.len == 1 && sv_eq_cstr(circle->bases.items[0], "datamunge.Shape"));
    CHECK(lua_meta_member(m, SV_LIT("datamunge.Circle"), SV_LIT("area")));
    const LmClass *vec = lua_meta_class(m, SV_LIT("datamunge.Vec2"));
    CHECK(vec && vec->fields.len == 2 && vec->overloads.len == 2);
    Str result = {0};
    lua_meta_fun_return(&result, vec->overloads.items[0]);
    CHECK(EQ(result, "datamunge.Vec2"));
    str_free(&result);
    LmParamList params = {0};
    lua_meta_fun_params(SV_LIT("fun(value: number, derivative?: number): datamunge.Dual"), &params);
    CHECK(params.len == 2);
    array_free(&params);
    const LmMember *ref = lua_meta_member(m, SV_LIT("datamunge"), SV_LIT("ref"));
    CHECK(ref && ref->kind == LM_MEMBER_FUNCTION && lua_meta_class(m, SV_LIT("datamunge.ref")));
    CHECK(sv_eq_cstr(lua_meta_class_of_type_view(SV_LIT("datamunge.Dual?")), "datamunge.Dual"));
    CHECK(sv_eq_cstr(lua_meta_class_of_type_view(SV_LIT("nil|datamunge.Dual")), "datamunge.Dual"));
    CHECK(!lua_meta_class_of_type_view(SV_LIT("number[]")).len);
    lua_meta_module_unref(m);
}

static LuaLspDoc *with_suffix(const char *src, const char *suffix, StrView path) {
    Str input = str_from_cstr(src);
    str_append_cstr(&input, suffix);
    LuaLspDoc *doc = analyze(str_view(&input), path, NULL, NULL);
    str_free(&input);
    return doc;
}
static bool finds(const StrList *dirs, const char *name) {
    LmModule *m = lua_meta_find(dirs, sv_from_cstr(name));
    bool found = m != NULL;
    lua_meta_module_unref(m);
    return found;
}

static void TestMetaStubs(void) {
    Str root = test_workspace();
    const char *stub = "build/lua/prefix/share/lua/library/datamunge.lua";
    test_write_file(root, stub, kStub);
    test_write_file(root, ".luarc.json", "{\"workspace.library\": [\"build/lua/prefix/share/lua/library\"]}\n");
    test_write_file(root, "build/lua/prefix/share/lua/library/plain.lua", "return {}\n");
    Str filename = path_join(str_view(&root), SV_LIT("src/example.lua"));
    StrView path = str_view(&filename);
    StrList dirs = {0};
    lua_meta_library_dirs(path, &dirs);
    CHECK(dirs.len && Contains(dirs.items[dirs.len - 1], "share/lua/library"));
    CHECK(finds(&dirs, "datamunge"));
    CHECK(!finds(&dirs, "plain"));
    CHECK(!finds(&dirs, "../x"));
    strlist_free(&dirs);
    const char *src = "local m = require(\"datamunge\")\n"                     // 0
                      "local x = m.Dual(2, 1)\n"                               // 1
                      "local y = x:multiply(x)\n"                              // 2
                      "local z = x:multiply(y):add(x)\n"                       // 3
                      "local t = m.Tape()\n"                                   // 4
                      "local v = m.Var(t, 2)\n"                                // 5
                      "print(m.add(1, 2), m.Alternative.Less, v:index(), z)\n" // 6
                      "local c = m.Circle.unit()\n"                            // 7
                      "print(c:area(), t, m.Whatever)\n";                      // 8
    LuaLspDoc *doc = with_suffix(src, "", path);
    LuaLspHoverResult h = {0};
    // Hover.
    lua_lsp_hover_free(&h);
    lua_lsp_hover(doc, 6, 9, &h); // m.add
    printf("--- hover m.add ---\n%s\n", str_cstr(&h.text));
    CHECK(h.found && Contains(h.text, "function datamunge.add(a: integer, b?: integer, c?: integer) -> integer"));
    CHECK(Contains(h.text, "Socha & Dorigo") && Contains(h.text, "first term") && Contains(h.text, "the sum"));
    lua_lsp_hover_free(&h);
    lua_lsp_hover(doc, 2, 14, &h); // x:multiply
    printf("--- hover x:multiply ---\n%s\n", str_cstr(&h.text));
    CHECK(h.found && Contains(h.text, "function datamunge.Dual:multiply(other: datamunge.Dual) -> datamunge.Dual"));
    CHECK(Contains(h.text, "product rule"));
    lua_lsp_hover_free(&h);
    lua_lsp_hover(doc, 3, 25, &h); // x:multiply(y):add
    CHECK(h.found && Contains(h.text, "function datamunge.Dual:add("));
    lua_lsp_hover_free(&h);
    lua_lsp_hover(doc, 1, 13, &h); // m.Dual
    CHECK(h.found && Contains(h.text, "class datamunge.Dual") &&
          Contains(h.text, "datamunge.Dual(value: number, derivative?: number)"));
    CHECK(Contains(h.text, "`multiply`"));
    lua_lsp_hover_free(&h);
    lua_lsp_hover(doc, 6, 23, &h); // m.Alternative
    CHECK(h.found && Contains(h.text, "enum datamunge.Alternative") && Contains(h.text, "Greater = 2"));
    lua_lsp_hover_free(&h);
    lua_lsp_hover(doc, 6, 33, &h); // .Less
    CHECK(h.found && Contains(h.text, "datamunge.Alternative.Less = 1") && Contains(h.text, "sidedness"));
    lua_lsp_hover_free(&h);
    lua_lsp_hover(doc, 6, 42, &h); // v:index
    CHECK(h.found && Contains(h.text, "datamunge.Var:index() -> integer"));
    lua_lsp_hover_free(&h);
    lua_lsp_hover(doc, 8, 9, &h); // c:area, inherited through datamunge.Circle: datamunge.Shape
    CHECK(h.found && Contains(h.text, "datamunge.Shape:area() -> number"));
    lua_lsp_hover_free(&h);
    lua_lsp_hover(doc, 3, 6, &h); // the local z
    CHECK(h.found && Contains(h.text, "local z: datamunge.Dual"));
    lua_lsp_hover_free(&h);
    lua_lsp_hover(doc, 0, 6, &h); // the local m
    CHECK(h.found && Contains(h.text, "local m: datamunge"));

    const char *line = "local function f(p) return p:multiply(p):index() end\n";
    LuaLspDoc *pdoc = with_suffix("local m = require(\"datamunge\")\n", line, path);
    int multiply = (int)(strstr(line, "multiply") - line) + 1;
    int index_col = (int)(strstr(line, "index") - line) + 1;
    lua_lsp_hover_free(&h);
    lua_lsp_hover(pdoc, 1, multiply, &h);
    CHECK(h.found && Contains(h.text, "datamunge.Dual:multiply(other: datamunge.Dual)"));
    lua_lsp_hover_free(&h);
    lua_lsp_hover(pdoc, 1, index_col, &h);
    CHECK(h.found && Contains(h.text, "datamunge.Var:index() -> integer"));
    lua_lsp_hover_free(&h);
    lua_lsp_doc_free(pdoc);
    pdoc = with_suffix(line, "", path);
    lua_lsp_hover(pdoc, 0, multiply, &h);
    CHECK(!h.found);
    lua_lsp_hover_free(&h);
    lua_lsp_doc_free(pdoc);
    LuaLspDiagArray ds = {0};
    lua_lsp_diagnostics(doc, &ds);
    CHECK(!ds.len);
    lua_lsp_diags_free(&ds);
    LuaLspDoc *query = NULL;
    LuaLspItemArray items = {0};
    LuaLspSigHelp sh = {0};
    // Completion.
    lua_lsp_doc_free(query);
    query = with_suffix(src, "m.", path);
    lua_lsp_items_free(&items);
    lua_lsp_completions(query, 9, 2, &items);
    CHECK(Has(items, "add") && Has(items, "Dual") && Has(items, "Alternative") && Has(items, "ref") &&
          Has(items, "Circle"));
    for (size_t i = 0; i < items.len; i++) {
        const LuaLspItem it = items.items[i];
        if (EQ(it.label, "add")) CHECK(it.kind == LUA_LSP_KIND_FUNCTION && Contains(it.documentation, "Socha"));
        if (EQ(it.label, "Dual")) CHECK(it.kind == LUA_LSP_KIND_CLASS);
        if (EQ(it.label, "Alternative")) CHECK(it.kind == LUA_LSP_KIND_ENUM);
    }
    lua_lsp_doc_free(query);
    query = with_suffix(src, "x:", path);
    lua_lsp_items_free(&items);
    lua_lsp_completions(query, 9, 2, &items);
    CHECK(Has(items, "multiply") && Has(items, "value") && Has(items, "add") && !Has(items, "upper"));
    lua_lsp_doc_free(query);
    query = with_suffix(src, "local w = x:multiply(y):mu", path);
    lua_lsp_items_free(&items);
    lua_lsp_completions(query, 9, 26, &items);
    CHECK(items.len == 1 && EQ(items.items[0].label, "multiply") && items.items[0].replace_start == 24);
    lua_lsp_doc_free(query);
    query = with_suffix(src, "m.Alternative.", path);
    lua_lsp_items_free(&items);
    lua_lsp_completions(query, 9, 14, &items);
    CHECK(items.len == 3 && Has(items, "TwoSided") && items.items[0].kind == LUA_LSP_KIND_ENUM_MEMBER);
    lua_lsp_doc_free(query);
    query = with_suffix(src, "m.Circle.", path);
    lua_lsp_items_free(&items);
    lua_lsp_completions(query, 9, 9, &items);
    CHECK(Has(items, "unit") && Has(items, "area"));
    lua_lsp_doc_free(query);
    query = with_suffix(src, "c:", path);
    lua_lsp_items_free(&items);
    lua_lsp_completions(query, 9, 2, &items);
    CHECK(Has(items, "area") && !Has(items, "unit"));
    lua_lsp_doc_free(query);
    query = with_suffix(src, "local p = m.Vec2(1, 2)\np.", path);
    lua_lsp_items_free(&items);
    lua_lsp_completions(query, 10, 2, &items);
    CHECK(Has(items, "x") && Has(items, "y"));
    // A require typed straight into a chain.
    lua_lsp_doc_free(query);
    query = with_suffix("", "require('datamunge').Du", path);
    lua_lsp_items_free(&items);
    lua_lsp_completions(query, 0, 23, &items);
    CHECK(items.len == 1 && EQ(items.items[0].label, "Dual"));

    // Signature help.
    lua_lsp_doc_free(query);
    query = with_suffix(src, "m.add(1, ", path);
    lua_lsp_sig_free(&sh);
    lua_lsp_signature_at(query, 9, 9, &sh);
    CHECK(sh.found && EQ(sh.label, "datamunge.add(a: integer, b?: integer, c?: integer) -> integer"));
    CHECK(sh.active_param == 1 && sh.params.len == 3 && EQ(sh.params.items[1], "b?: integer"));
    lua_lsp_doc_free(query);
    query = with_suffix(src, "x:multiply(y):add(", path);
    lua_lsp_sig_free(&sh);
    lua_lsp_signature_at(query, 9, 18, &sh);
    CHECK(sh.found && EQ(sh.label, "datamunge.Dual:add(other: datamunge.Dual|number) -> datamunge.Dual"));
    lua_lsp_doc_free(query);
    query = with_suffix(src, "m.Vec2(1, ", path);
    lua_lsp_sig_free(&sh);
    lua_lsp_signature_at(query, 9, 10, &sh);
    CHECK(sh.found && EQ(sh.label, "datamunge.Vec2(x: number, y: number)") && sh.active_param == 1);
    lua_lsp_doc_free(query);
    query = with_suffix(src, "m.Dual.multiply(", path);
    lua_lsp_sig_free(&sh);
    lua_lsp_signature_at(query, 9, 16, &sh);
    CHECK(sh.found && sh.params.len == 2 && EQ(sh.params.items[0], "self: datamunge.Dual"));

    lua_lsp_items_free(&items);
    lua_lsp_sig_free(&sh);
    lua_lsp_doc_free(query);
    LuaLspDoc *bare = document(src);
    lua_lsp_hover(bare, 6, 9, &h);
    CHECK(!h.found);
    lua_lsp_hover_free(&h);
    lua_lsp_diagnostics(bare, &ds);
    CHECK(!ds.len);
    lua_lsp_diags_free(&ds);
    lua_lsp_doc_free(bare);

    Str lib = path_join(str_view(&root), SV_LIT("build/lua/prefix/share/lua/library"));
#ifdef _WIN32
    _putenv_s("MEP_LUA_LIBRARY", str_cstr(&lib));
#else
    setenv("MEP_LUA_LIBRARY", str_cstr(&lib), 1);
#endif
    Str elsewhere = path_join(path_dirname(str_view(&root)), SV_LIT("elsewhere.lua"));
    query = with_suffix(src, "", str_view(&elsewhere));
    lua_lsp_hover(query, 6, 9, &h);
    CHECK(h.found);
    lua_lsp_hover_free(&h);
    lua_lsp_doc_free(query);
    str_free(&elsewhere);
#ifdef _WIN32
    _putenv_s("MEP_LUA_LIBRARY", "");
#else
    unsetenv("MEP_LUA_LIBRARY");
#endif
    // Same-length edit. Make the timestamp distinct even on coarse filesystems.
    Str changed = str_from_cstr(kStub);
    char *where = strstr(changed.ptr, "Adds three integers");
    if (!where) abort();
    memcpy(where, "Sums", 4);
    test_write_file(root, stub, str_cstr(&changed));
    str_free(&changed);
    Str file = path_join(str_view(&root), sv_from_cstr(stub));
    time_t now = time(NULL);
#ifdef _WIN32
    struct _utimbuf times = {now, now + 5};
    if (_utime(str_cstr(&file), &times)) abort();
#else
    struct utimbuf times = {now, now + 5};
    if (utime(str_cstr(&file), &times)) abort();
#endif
    str_free(&file);
    query = with_suffix(src, "", path);
    lua_lsp_hover(query, 6, 9, &h);
    CHECK(Contains(h.text, "Sums three integers"));
    lua_lsp_hover_free(&h);
    lua_lsp_doc_free(query);

    Str config = path_join(str_view(&root), SV_LIT(".luarc.json"));
    if (!fs_remove(str_cstr(&config))) abort();
    str_free(&config);
    for (size_t i = 0; i < lib.len; i++)
        if (lib.ptr[i] == '\\') lib.ptr[i] = '/';
    Str json = str_printf("{\n  // libraries\n  \"workspace\": {\"library\": [\"%s\",]}\n}\n", str_cstr(&lib));
    test_write_file(root, ".luarc.jsonc", str_cstr(&json));
    str_free(&json);
    query = with_suffix(src, "", path);
    lua_lsp_hover(query, 6, 9, &h);
    CHECK(h.found);
    lua_lsp_hover_free(&h);
    lua_lsp_doc_free(query);
    lua_lsp_doc_free(doc);
    str_free(&lib);
    str_free(&filename);
    test_workspace_free(&root);
}
int main(void) {
    TestLuac();
    TestFormat();
    TestSyntaxDiagnostic();
    TestUnused();
    TestShadowing();
    TestGlobals();
    TestStatementLints();
    TestHover();
    TestCompletion();
    TestSignature();
    TestNavigation();
    TestSymbolsFolds();
    TestRobustness();
    TestMetaParse();
    TestMetaStubs();
    printf("lua_lsp_test: %d checks passed\n", g_checks);
    return 0;
}
