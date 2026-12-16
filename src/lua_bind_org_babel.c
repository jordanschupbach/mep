// mep.org_* babel, export and macro helpers over org_doc.c and editor_org.c
// (pure functions of their arguments), the babel cache, and the Lua string
// array readers the other lua_bind_org*.c files share.

#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE  // popen/pclose under -std=c17; must precede every system header
#endif

#include "lua_bind_org.h"

#include "base/map.h"
#include "base/mem.h"
#include "editor_org.h"
#include "json.h"
#include "lua_env.h"
#include "lua_json.h"
#include "org_doc.h"
#include "persist.h"

#include "lauxlib.h"
#include "lua.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#if defined(_WIN32)
// The CRT spells the POSIX pipe functions with an underscore.
#define popen _popen
#define pclose _pclose
#endif

// --- Shared helpers -------------------------------------------------------

static void append_char(Str *s, char c) { str_append_n(s, &c, 1); }

void lua_org_check_string_array(lua_State *L, int idx) {
    const lua_Integer n = (lua_Integer)lua_rawlen(L, idx);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, idx, i);
        luaL_optstring(L, -1, "");
        lua_pop(L, 1);
    }
}

void lua_org_read_string_array(lua_State *L, int idx, StrList *out) {
    const lua_Integer n = (lua_Integer)lua_rawlen(L, idx);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, idx, i);
        // Up to the first NUL, as the std::string(const char *) copies were.
        strlist_push_cstr(out, lua_isnoneornil(L, -1) ? "" : lua_tostring(L, -1));
        lua_pop(L, 1);
    }
}

StrView *lua_org_views(const StrList *lines) {
    StrView *views = xmalloc((lines->len ? lines->len : 1) * sizeof *views);
    for (size_t i = 0; i < lines->len; i++) views[i] = str_view(&lines->items[i]);
    return views;
}

void lua_org_push_lines(lua_State *L, const StrList *items) {
    lua_createtable(L, (int)items->len, 0);
    for (size_t i = 0; i < items->len; i++) {
        lua_pushlstring(L, items->items[i].ptr, items->items[i].len);
        lua_rawseti(L, -2, (int)(i + 1));
    }
}

// Pushes {name = value, ...} from sorted name/value lists; a repeated name keeps
// its first value, as the std::map emplace_hint copies did.
void lua_org_push_sorted_map(lua_State *L, const StrList *names, const StrList *values) {
    lua_createtable(L, 0, (int)names->len);
    for (size_t i = 0; i < names->len; i++) {
        if (i > 0 && sv_eq(str_view(&names->items[i]), str_view(&names->items[i - 1]))) continue;
        lua_pushlstring(L, values->items[i].ptr, values->items[i].len);
        lua_setfield(L, -2, str_cstr(&names->items[i]));
    }
}

// Pushes {[word] = true, ...}.
void lua_org_push_set(lua_State *L, const StrList *words) {
    size_t unique = 0;
    for (size_t i = 0; i < words->len; i++)
        if (i == 0 || !sv_eq(str_view(&words->items[i]), str_view(&words->items[i - 1]))) unique++;
    lua_createtable(L, 0, (int)unique);
    for (size_t i = 0; i < words->len; i++) {
        lua_pushboolean(L, 1);
        lua_setfield(L, -2, str_cstr(&words->items[i]));
    }
}

static void push_str(lua_State *L, const Str *s) { lua_pushlstring(L, s->ptr ? s->ptr : "", s->len); }

// The string array at `idx` as views (owned by *store).
static StrView *read_views(lua_State *L, int idx, StrList *store) {
    lua_org_read_string_array(L, idx, store);
    return lua_org_views(store);
}

// --- Pure functions ported from editor.cpp ------------------------------

// OrgRoamSlugify: lowercased, each run of non-alphanumerics one '-', trimmed of '-'.
static void org_roam_slugify(StrView title, Str *out) {
    Str collapsed = STR_INIT;
    size_t i = 0;
    while (i < title.len) {
        const unsigned char c = (unsigned char)tolower((unsigned char)title.ptr[i]);
        if (isalnum(c)) {
            append_char(&collapsed, (char)c);
            i++;
        } else {
            append_char(&collapsed, '-');
            while (i < title.len && !isalnum((unsigned char)tolower((unsigned char)title.ptr[i]))) i++;
        }
    }
    size_t start = 0, end = collapsed.len;
    while (start < end && collapsed.ptr[start] == '-') start++;
    while (end > start && collapsed.ptr[end - 1] == '-') end--;
    str_append_n(out, collapsed.ptr ? collapsed.ptr + start : "", end - start);
    str_free(&collapsed);
}

static void org_export_heading(const char *format, int level, const char *title, Str *out) {
    if (strcmp(format, "html") == 0) {
        str_appendf(out, "<h%d>%s</h%d>", level, title, level);
        return;
    }
    if (strcmp(format, "markdown") == 0) {
        for (int i = 0; i < level; i++) append_char(out, '#');
        append_char(out, ' ');
        str_append_cstr(out, title);
        return;
    }
    const long long indent = level - 1LL > 0 ? (level - 1LL) * 2 : 0;
    for (long long i = 0; i < indent; i++) append_char(out, ' ');
    for (const char *p = title; *p; p++) append_char(out, (char)toupper((unsigned char)*p));
}

static size_t skip_ws(StrView s, size_t pos) {
    while (pos < s.len && isspace((unsigned char)s.ptr[pos])) pos++;
    return pos;
}

static bool is_macro_name_char(char c) { return isalnum((unsigned char)c) || c == '_' || c == '-'; }

// A `#+MACRO: name body` line (kBuiltinOrgExport's `'^%s*#%+MACRO:%s*([%w_%-]+)%s+(.*)$'`).
static bool match_macro_def(StrView line, StrView *name, StrView *body) {
    size_t i = skip_ws(line, 0);
    if (!sv_starts_with(sv_tail(line, i), SV_LIT("#+MACRO:"))) return false;
    i = skip_ws(line, i + 8);
    const size_t name_start = i;
    while (i < line.len && is_macro_name_char(line.ptr[i])) i++;
    if (i == name_start) return false;
    const size_t name_end = i, ws_start = i;
    i = skip_ws(line, i);
    if (i == ws_start) return false;
    *name = sv_sub(line, name_start, name_end - name_start);
    *body = sv_tail(line, i);
    return true;
}

// `$N` in a macro body replaced by the Nth comma-separated argument ("" past the end).
// (The C++ std::stoi threw on a number past INT_MAX; such a reference is "" here.)
static void expand_macro_dollar_refs(StrView def, StrView argstr, Str *out) {
    StrList args = STRLIST_INIT;
    size_t start = 0;
    for (size_t i = 0; i <= argstr.len; i++) {
        if (i == argstr.len || argstr.ptr[i] == ',') {
            strlist_push(&args, sv_sub(argstr, start, i - start));
            start = i + 1;
        }
    }
    size_t pos = 0;
    while (pos < def.len) {
        if (def.ptr[pos] == '$' && pos + 1 < def.len && isdigit((unsigned char)def.ptr[pos + 1])) {
            size_t i = pos + 1;
            long long n = 0;
            while (i < def.len && isdigit((unsigned char)def.ptr[i])) {
                if (n <= INT_MAX) n = n * 10 + (def.ptr[i] - '0');
                i++;
            }
            if (n >= 1 && n <= (long long)args.len) str_append_n(out, args.items[n - 1].ptr, args.items[n - 1].len);
            pos = i;
        } else {
            append_char(out, def.ptr[pos]);
            pos++;
        }
    }
    strlist_free(&args);
}

static const StrView *macro_get(const StrMap *macros, StrView name) { return strmap_get(macros, name); }

static void org_expand_macro_line(StrView line, const StrMap *macros, Str *out) {
    // Pass 1: {{{name(args)}}}
    Str pass1 = STR_INIT;
    size_t pos = 0;
    for (;;) {
        const size_t s = sv_find(line, SV_LIT("{{{"), pos);
        if (s == (size_t)-1 || s >= line.len) {
            str_append(&pass1, sv_tail(line, pos));
            break;
        }
        str_append(&pass1, sv_sub(line, pos, s - pos));
        size_t i = s + 3;
        const size_t name_start = i;
        while (i < line.len && is_macro_name_char(line.ptr[i])) i++;
        bool matched = false;
        if (i > name_start && i < line.len && line.ptr[i] == '(') {
            const StrView name = sv_sub(line, name_start, i - name_start);
            const size_t arg_start = i + 1;
            const size_t boundary = sv_find_char(line, '}', arg_start);
            if (boundary != (size_t)-1 && boundary < line.len && boundary >= arg_start + 1 &&
                line.ptr[boundary - 1] == ')' && boundary + 2 < line.len && line.ptr[boundary] == '}' &&
                line.ptr[boundary + 1] == '}' && line.ptr[boundary + 2] == '}') {
                const StrView argstr = sv_sub(line, arg_start, (boundary - 1) - arg_start);
                const StrView *def = macro_get(macros, name);
                if (!def) {
                    str_append_cstr(&pass1, "{{{");
                    str_append(&pass1, name);
                    str_append_cstr(&pass1, "(");
                    str_append(&pass1, argstr);
                    str_append_cstr(&pass1, ")}}}");
                } else {
                    expand_macro_dollar_refs(*def, argstr, &pass1);
                }
                pos = boundary + 3;
                matched = true;
            }
        }
        if (!matched) {
            str_append_cstr(&pass1, "{{{");
            pos = s + 3;
        }
    }
    // Pass 2: {{{name}}}
    const StrView p1 = str_view(&pass1);
    pos = 0;
    for (;;) {
        const size_t s = sv_find(p1, SV_LIT("{{{"), pos);
        if (s == (size_t)-1 || s >= p1.len) {
            str_append(out, sv_tail(p1, pos));
            break;
        }
        str_append(out, sv_sub(p1, pos, s - pos));
        size_t i = s + 3;
        const size_t name_start = i;
        while (i < p1.len && is_macro_name_char(p1.ptr[i])) i++;
        if (i > name_start && i + 2 < p1.len && p1.ptr[i] == '}' && p1.ptr[i + 1] == '}' && p1.ptr[i + 2] == '}') {
            const StrView name = sv_sub(p1, name_start, i - name_start);
            const StrView *def = macro_get(macros, name);
            if (def) {
                str_append(out, *def);
            } else {
                str_append_cstr(out, "{{{");
                str_append(out, name);
                str_append_cstr(out, "}}}");
            }
            pos = i + 3;
        } else {
            str_append_cstr(out, "{{{");
            pos = s + 3;
        }
    }
    str_free(&pass1);
}

// Fills `m` (StrView values) from the string-keyed string fields of the table at
// `idx`; a later duplicate (keys and values up to their first NUL) wins.
static void read_string_map(lua_State *L, int idx, StrMap *m) {
    lua_pushnil(L);
    while (lua_next(L, idx) != 0) {
        if (lua_type(L, -2) == LUA_TSTRING && lua_type(L, -1) == LUA_TSTRING) {
            *(StrView *)strmap_put(m, sv_from_cstr(lua_tostring(L, -2)), NULL) = sv_from_cstr(lua_tostring(L, -1));
        }
        lua_pop(L, 1);
    }
}

// --- Bindings ---------------------------------------------------------------

// mep.org_roam_slugify(title) -> slug string: see OrgRoamSlugify.
/**
 * @brief Implements mep.org_roam_slugify(title): converts a note title into a filesystem-safe slug.
 * @param L Lua state; arg 1 is the title string.
 * @return Number of values pushed (1: the slugified string).
 */
int l_org_roam_slugify(lua_State *L) {
    const char *title = luaL_checkstring(L, 1);
    Str slug = STR_INIT;
    org_roam_slugify(sv_from_cstr(title), &slug);
    push_str(L, &slug);
    str_free(&slug);
    return 1;
}

// mep.org_export_heading(format, level, title) -> heading string: see
// OrgExportHeading.
/**
 * @brief Implements mep.org_export_heading(format, level, title): formats a heading string for the given export format.
 * @param L Lua state; arg 1 is the export format name, arg 2 is the heading level, arg 3 is the heading title text.
 * @return Number of values pushed (1: the formatted heading string).
 */
int l_org_export_heading(lua_State *L) {
    const char *format = luaL_checkstring(L, 1);
    const int level = (int)luaL_checkinteger(L, 2);
    const char *title = luaL_checkstring(L, 3);
    Str result = STR_INIT;
    org_export_heading(format, level, title, &result);
    push_str(L, &result);
    str_free(&result);
    return 1;
}

// mep.org_html_escape(s) -> escaped string: see OrgHtmlEscape.
/**
 * @brief Implements mep.org_html_escape(s): HTML-escapes a string for org HTML export.
 * @param L Lua state; arg 1 is the string to escape.
 * @return Number of values pushed (1: the escaped string).
 */
int l_org_html_escape(lua_State *L) {
    const char *s = luaL_checkstring(L, 1);
    Str out = STR_INIT;
    for (const char *p = s; *p; p++) {
        if (*p == '&') {
            str_append_cstr(&out, "&amp;");
        } else if (*p == '<') {
            str_append_cstr(&out, "&lt;");
        } else if (*p == '>') {
            str_append_cstr(&out, "&gt;");
        } else {
            append_char(&out, *p);
        }
    }
    push_str(L, &out);
    str_free(&out);
    return 1;
}

// mep.org_subtree_end_lines({line1, ...}, row) -> row: see
// OrgSubtreeEndLines.
/**
 * @brief Implements mep.org_subtree_end_lines({line1, ...}, row): finds the last row of the subtree rooted at row, given a plain line array instead of a buffer.
 * @param L Lua state; arg 1 is a Lua array of the buffer's lines, arg 2 is the headline row.
 * @return Number of values pushed (1: the subtree's last row number).
 */
int l_org_subtree_end_lines(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_org_check_string_array(L, 1);
    const int row = (int)luaL_checkinteger(L, 2);
    StrList store = STRLIST_INIT, kws = STRLIST_INIT;
    StrView *lines = read_views(L, 1, &store);
    lua_env_org_todo_keywords(L, &kws);
    StrView *k = lua_org_views(&kws);
    const long long n = (long long)store.len;
    int level = 0;
    OrgHeadlineParse h;
    org_headline_parse_init(&h);
    if (row >= 1 && row <= n) {
        editor_org_parse_headline(lines[row - 1], k, kws.len, &h);
        if (h.is_headline) level = h.level;
    }
    long long end = n + 1;
    for (long long i = (long long)row + 1; i <= n; i++) {
        editor_org_parse_headline(lines[i - 1], k, kws.len, &h);
        if (h.is_headline && h.level <= level) {
            end = i;
            break;
        }
    }
    org_headline_parse_free(&h);
    free(k);
    free(lines);
    strlist_free(&kws);
    strlist_free(&store);
    lua_pushinteger(L, (int)end);
    return 1;
}

// mep.org_collect_macros({line1, ...}) -> {name = body, ...}: see
// OrgCollectMacros.
/**
 * @brief Implements mep.org_collect_macros({line1, ...}): collects #+MACRO: definitions from a set of lines.
 * @param L Lua state; arg 1 is a Lua array of lines to scan.
 * @return Number of values pushed (1: a {name = body, ...} table of macro definitions).
 */
int l_org_collect_macros(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_org_check_string_array(L, 1);
    StrList store = STRLIST_INIT;
    lua_org_read_string_array(L, 1, &store);
    StrMap macros;
    strmap_init(&macros, sizeof(StrView));
    for (size_t i = 0; i < store.len; i++) {
        StrView name, body;
        if (match_macro_def(str_view(&store.items[i]), &name, &body)) *(StrView *)strmap_put(&macros, name, NULL) = body;
    }
    lua_createtable(L, 0, (int)strmap_len(&macros));
    for (size_t i = 0; i < strmap_len(&macros); i++) {
        const StrView body = *(const StrView *)strmap_value_at(&macros, i);
        const StrView name = strmap_key_at(&macros, i);
        lua_pushlstring(L, body.ptr, body.len);
        lua_pushlstring(L, name.ptr, name.len);
        lua_insert(L, -2);
        lua_settable(L, -3);
    }
    strmap_free(&macros);
    strlist_free(&store);
    return 1;
}

// mep.org_expand_macro_line(line, macros) -> expanded string: see
// OrgExpandMacroLine.
/**
 * @brief Implements mep.org_expand_macro_line(line, macros): expands {{{macro(...)}}} references in a line using a table of macro definitions.
 * @param L Lua state; arg 1 is the line text, arg 2 is a Lua table mapping macro names to their bodies.
 * @return Number of values pushed (1: the expanded line).
 */
int l_org_expand_macro_line(lua_State *L) {
    const char *line = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    StrMap macros;
    strmap_init(&macros, sizeof(StrView));
    read_string_map(L, 2, &macros);
    Str result = STR_INIT;
    org_expand_macro_line(sv_from_cstr(line), &macros, &result);
    strmap_free(&macros);
    push_str(L, &result);
    str_free(&result);
    return 1;
}

// mep_org_babel_should_wrap_main(lang_key, args_str) -> bool: see
// OrgBabelShouldWrapMain. Bare global (not a mep.* field) -- kBuiltinOrgBabel
// and kBuiltinOrgPolyglot (two separate DoString chunks) both call this
// by its bare-global name, same reason as mep_org_src_block_at.
/**
 * @brief Implements the bare global mep_org_babel_should_wrap_main(lang_key, args_str): decides whether a babel source block needs a "main" wrapper for the given language and header args.
 * @param L Lua state; arg 1 is the language key, arg 2 is the block's header args string.
 * @return Number of values pushed (1: boolean, whether wrapping is needed).
 */
int l_org_babel_should_wrap_main_global(lua_State *L) {
    const char *lang_key = luaL_checkstring(L, 1);
    const char *args_str = luaL_checkstring(L, 2);
    lua_pushboolean(L, editor_org_babel_should_wrap_main(sv_from_cstr(lang_key), sv_from_cstr(args_str)));
    return 1;
}

// mep.org_babel_format_literal(raw) -> formatted literal string: see
// OrgBabelFormatLiteral. `raw` is coerced to a string on the Lua side
// first (luaL_checkstring already stringifies a number arg the same
// way `tostring(raw)` did).
/**
 * @brief Implements mep.org_babel_format_literal(raw): formats a raw babel result value as a literal-example string.
 * @param L Lua state; arg 1 is the raw value (coerced to a string by luaL_checkstring).
 * @return Number of values pushed (1: the formatted literal string).
 */
int l_org_babel_format_literal(lua_State *L) {
    const char *raw = luaL_checkstring(L, 1);
    Str result = STR_INIT;
    editor_org_babel_format_literal(sv_from_cstr(raw), &result);
    push_str(L, &result);
    str_free(&result);
    return 1;
}

// mep.org_parse_vars(args_str) -> {name = value, ...}: see OrgParseVars.
/**
 * @brief Implements mep.org_parse_vars(args_str): parses a babel header args string's :var entries.
 * @param L Lua state; arg 1 is the header args string.
 * @return Number of values pushed (1: a {name = value, ...} table of parsed variables).
 */
int l_org_parse_vars(lua_State *L) {
    const char *args_str = luaL_checkstring(L, 1);
    StrList names = STRLIST_INIT, values = STRLIST_INIT;
    editor_org_parse_vars(sv_from_cstr(args_str), &names, &values);
    lua_org_push_sorted_map(L, &names, &values);
    strlist_free(&names);
    strlist_free(&values);
    return 1;
}

// mep.org_parse_results(args_str) -> {[mode] = true, ...}: see
// OrgParseResults.
/**
 * @brief Implements mep.org_parse_results(args_str): parses a babel header args string's :results modes.
 * @param L Lua state; arg 1 is the header args string.
 * @return Number of values pushed (1: a {[mode] = true, ...} set-table of the requested results modes).
 */
int l_org_parse_results(lua_State *L) {
    const char *args_str = luaL_checkstring(L, 1);
    StrList modes = STRLIST_INIT;
    editor_org_parse_results(sv_from_cstr(args_str), &modes);
    lua_org_push_set(L, &modes);
    strlist_free(&modes);
    return 1;
}

// mep.org_header_arg(args_str, key) -> value string: see
// OrgHeaderArgValue. The reader the babel pipeline uses everywhere it
// used to pattern-match `':KEY%s+(%S+)'` in Lua, which only ever saw a
// value's first word.
/**
 * @brief Implements mep.org_header_arg(args_str, key): reads one header argument's whole value.
 * @param L Lua state; arg 1 is the header-args text, arg 2 the key without its colon.
 * @return Number of values pushed (1: the value, or nil when the key is not written).
 */
int l_org_header_arg(lua_State *L) {
    const char *args = luaL_checkstring(L, 1);
    const char *key = luaL_checkstring(L, 2);
    if (!org_header_arg_present(sv_from_cstr(args), sv_from_cstr(key))) {
        lua_pushnil(L);
        return 1;
    }
    Str value = STR_INIT;
    org_header_arg_value(sv_from_cstr(args), sv_from_cstr(key), &value);
    push_str(L, &value);
    str_free(&value);
    return 1;
}

// mep.org_shell_expand(value, cwd?) -> expanded value: runs the `$(...)`
// / backtick command substitutions and `$VAR` references in one header
// argument's value (OrgExpandShellSubstitutions) and hands back the
// result. What makes `:flags $(pkg-config --cflags foo)` reach the
// compiler as real include flags -- babel spawns argv directly, with no
// shell anywhere in the chain to do this for it.
//
// Each command runs synchronously under `/bin/sh -c` in `cwd` (the
// block's own run directory, so a substitution can name a relative path
// the block itself would), because the value is needed to *build* the
// argv that mep.job_start is then given -- there is nothing to defer it
// into. They are expected to be small (`pkg-config`, `uname`,
// `llvm-config`); a command that blocks blocks the UI thread, same as any
// other synchronous call from Lua.
static void run_shell_capture(void *ctx, StrView command, Str *out) {
    str_clear(out);
#if defined(__EMSCRIPTEN__)
    (void)ctx;
    (void)command;
#else
    // `cd` in the same shell rather than chdir() here: mep's own working
    // directory is shared with every other thread, and the substitution
    // must not move it. A single-quoted path with `'` escaped the POSIX
    // way ('\'') so a directory name may contain anything at all.
    const char *cwd = ctx;
    Str script = STR_INIT;
    if (cwd[0] != '\0') {
        str_append_cstr(&script, "cd '");
        for (const char *c = cwd; *c; c++) {
            if (*c == '\'') {
                str_append_cstr(&script, "'\\''");
            } else {
                append_char(&script, *c);
            }
        }
        str_append_cstr(&script, "' && ");
    }
    str_append(&script, command);
    // NOLINTBEGIN(cert-env33-c) -- running the document's own command is
    // the entire point here; the block it came from is about to be
    // compiled and executed anyway.
    FILE *pipe = popen(str_cstr(&script), "r");
    // NOLINTEND(cert-env33-c)
    str_free(&script);
    if (pipe == NULL) return;
    char buf[1024];
    while (fgets(buf, (int)sizeof buf, pipe) != NULL) str_append_cstr(out, buf);
    pclose(pipe);
#endif
}

/**
 * @brief Implements mep.org_shell_expand(value, cwd?): expands command substitutions and $VARs in a header-arg value.
 * @param L Lua state; arg 1 is the value, optional arg 2 the directory the commands run in.
 * @return Number of values pushed (1: the expanded value).
 */
int l_org_shell_expand(lua_State *L) {
    const char *value = luaL_checkstring(L, 1);
    const StrView v = sv_from_cstr(value);
    if (!org_value_needs_shell_expansion(v)) {
        lua_pushlstring(L, v.ptr, v.len);
        return 1;
    }
    const char *cwd = lua_isstring(L, 2) ? lua_tostring(L, 2) : "";
    Str expanded = STR_INIT;
    org_expand_shell_substitutions(v, run_shell_capture, (void *)cwd, &expanded);
    push_str(L, &expanded);
    str_free(&expanded);
    return 1;
}

// mep.org_merge_header_args({args1, args2, ...}) -> merged args string:
// see OrgMergeHeaderArgs.
/**
 * @brief Implements mep.org_merge_header_args({args, ...}): merges header-arg layers in precedence order.
 * @param L Lua state; arg 1 is an array of arguments strings, least significant first.
 * @return Number of values pushed (1: the merged arguments string).
 */
int l_org_merge_header_args(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_org_check_string_array(L, 1);
    StrList store = STRLIST_INIT;
    StrView *layers = read_views(L, 1, &store);
    Str merged = STR_INIT;
    org_merge_header_args(layers, store.len, &merged);
    free(layers);
    strlist_free(&store);
    push_str(L, &merged);
    str_free(&merged);
    return 1;
}

// mep.org_format_results({line, ...}, args_str, lang, file_link) ->
// {line, ...}, raw: see OrgFormatResultsBody/OrgResultsBodyIsRaw. `raw`
// tells the caller the lines are already org markup and must be spliced
// in untouched.
/**
 * @brief Implements mep.org_format_results(lines, args_str, lang, file_link): shapes a run's output into results lines.
 * @param L Lua state; arg 1 is the output lines, arg 2 the header args, arg 3 the language, arg 4 whether the output is already an org link.
 * @return Number of values pushed (2: the results lines, and whether they are raw org markup).
 */
int l_org_format_results(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_org_check_string_array(L, 1);
    const char *args = luaL_checkstring(L, 2);
    const char *lang = luaL_optstring(L, 3, "");
    const bool file_link = lua_toboolean(L, 4) != 0;
    OrgDocResultsOptions opts;
    org_results_options_init(&opts);
    org_results_options_from(sv_from_cstr(args), sv_from_cstr(lang), &opts);
    opts.file_link = file_link;
    StrList store = STRLIST_INIT, out = STRLIST_INIT;
    StrView *lines = read_views(L, 1, &store);
    org_format_results_body(lines, store.len, &opts, &out);
    free(lines);
    strlist_free(&store);
    lua_org_push_lines(L, &out);
    strlist_free(&out);
    lua_pushboolean(L, org_results_body_is_raw(&opts) ? 1 : 0);
    org_results_options_free(&opts);
    return 2;
}

// mep.org_results_is_raw(args_str, lang) -> bool: whether a block with
// those header args writes its results as unquoted org markup (`:results
// raw`/`org`/`verbatim`, a `:wrap`, a table/list/file). The same answer
// mep.org_format_results returns second, for the callers that have to
// know before they have any output to format -- finding the results
// already written needs it, since an unquoted body carries no marker.
/**
 * @brief Implements mep.org_results_is_raw(args_str, lang): reports whether a block's results body is unquoted org markup.
 * @param L Lua state; arg 1 is the header-args text, arg 2 the language.
 * @return Number of values pushed (1: the boolean).
 */
int l_org_results_is_raw(lua_State *L) {
    const char *args = luaL_checkstring(L, 1);
    const char *lang = luaL_optstring(L, 2, "");
    OrgDocResultsOptions opts;
    org_results_options_init(&opts);
    org_results_options_from(sv_from_cstr(args), sv_from_cstr(lang), &opts);
    lua_pushboolean(L, org_results_body_is_raw(&opts) ? 1 : 0);
    org_results_options_free(&opts);
    return 1;
}

// mep.org_results_handling(args_str) -> "replace"|"append"|"prepend"|
// "none"|"silent": the `:results` word that decides what happens to the
// results already under the block. "" (unwritten) reports as "replace",
// which is org's default.
/**
 * @brief Implements mep.org_results_handling(args_str): reads the `:results` handling facet.
 * @param L Lua state; arg 1 is the header-args text.
 * @return Number of values pushed (1: the handling word, defaulted to "replace").
 */
int l_org_results_handling(lua_State *L) {
    const char *args = luaL_checkstring(L, 1);
    Str results = STR_INIT, handling = STR_INIT;
    org_header_arg_value(sv_from_cstr(args), SV_LIT("results"), &results);
    org_results_facet_value(str_view(&results), SV_LIT("handling"), &handling);
    if (handling.len == 0) str_set(&handling, SV_LIT("replace"));
    push_str(L, &handling);
    str_free(&handling);
    str_free(&results);
    return 1;
}

// mep.org_noweb_expand({line, ...}, {name = body, ...}, sep, depth) ->
// {line, ...}: see OrgNowebExpand.
/**
 * @brief Implements mep.org_noweb_expand(body, blocks, sep, depth): expands `<<name>>` references in a block body.
 * @param L Lua state; arg 1 is the body lines, arg 2 a name->body table, arg 3 the `:noweb-sep` value, arg 4 the recursion limit.
 * @return Number of values pushed (1: the expanded body lines).
 */
int l_org_noweb_expand(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    luaL_checktype(L, 2, LUA_TTABLE);
    lua_org_check_string_array(L, 1);
    const char *sep = luaL_optstring(L, 3, "");
    const int depth = (int)luaL_optinteger(L, 4, 8);
    StrMap blocks;
    strmap_init(&blocks, sizeof(StrView));
    read_string_map(L, 2, &blocks);
    StrList store = STRLIST_INIT, out = STRLIST_INIT;
    StrView *body = read_views(L, 1, &store);
    org_noweb_expand(body, store.len, &blocks, sv_from_cstr(sep), depth, &out);
    free(body);
    strlist_free(&store);
    strmap_free(&blocks);
    lua_org_push_lines(L, &out);
    strlist_free(&out);
    return 1;
}

// mep.org_noweb_expands_in(noweb_value, context) -> bool: see
// OrgNowebExpandsIn.
/**
 * @brief Implements mep.org_noweb_expands_in(noweb, context): reports whether `:noweb` asks for expansion here.
 * @param L Lua state; arg 1 is the `:noweb` value, arg 2 the context ("eval", "tangle", "export").
 * @return Number of values pushed (1: the boolean).
 */
int l_org_noweb_expands_in(lua_State *L) {
    const char *noweb = luaL_optstring(L, 1, "");
    const char *context = luaL_checkstring(L, 2);
    lua_pushboolean(L, org_noweb_expands_in(sv_from_cstr(noweb), sv_from_cstr(context)) ? 1 : 0);
    return 1;
}

// mep.org_apply_block_switches({line, ...}, begin_line, counter) ->
// {line, ...}, next_counter: see OrgParseBlockSwitches/
// OrgApplyBlockSwitches. Returns the body unchanged (and the counter
// untouched) for a line carrying no switches, so a caller can apply it
// unconditionally.
/**
 * @brief Implements mep.org_apply_block_switches(body, begin_line, counter): applies `-n`/`+n`/`-r`/`-k` to a block body.
 * @param L Lua state; arg 1 is the body lines, arg 2 the `#+begin_` line, arg 3 the running `+n` counter.
 * @return Number of values pushed (2: the displayed body lines, and the advanced counter).
 */
int l_org_apply_block_switches(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_org_check_string_array(L, 1);
    const char *begin_line = luaL_checkstring(L, 2);
    int counter = (int)luaL_optinteger(L, 3, 1);
    OrgBlockSwitches sw = {false, false, 1, true};
    org_parse_block_switches(sv_from_cstr(begin_line), &sw);
    StrList store = STRLIST_INIT, out = STRLIST_INIT;
    StrView *body = read_views(L, 1, &store);
    org_apply_block_switches(body, store.len, &sw, &counter, &out);
    free(body);
    strlist_free(&store);
    lua_org_push_lines(L, &out);
    strlist_free(&out);
    lua_pushinteger(L, counter);
    return 2;
}

// mep.org_tangle_options(args_str) -> {shebang=, mode=, mkdirp=,
// padline=, comments=}: see OrgTangleOptionsFrom.
/**
 * @brief Implements mep.org_tangle_options(args_str): reads a block's tangle-side header arguments.
 * @param L Lua state; arg 1 is the header-args text.
 * @return Number of values pushed (1: the options table).
 */
int l_org_tangle_options(lua_State *L) {
    const char *args = luaL_checkstring(L, 1);
    OrgDocTangleOptions opts;
    org_tangle_options_init(&opts);
    org_tangle_options_from(sv_from_cstr(args), &opts);
    lua_createtable(L, 0, 5);
    push_str(L, &opts.shebang);
    lua_setfield(L, -2, "shebang");
    lua_pushinteger(L, org_parse_tangle_mode(str_view(&opts.mode)));
    lua_setfield(L, -2, "mode");
    lua_pushboolean(L, opts.mkdirp ? 1 : 0);
    lua_setfield(L, -2, "mkdirp");
    lua_pushboolean(L, opts.padline ? 1 : 0);
    lua_setfield(L, -2, "padline");
    push_str(L, &opts.comments);
    lua_setfield(L, -2, "comments");
    org_tangle_options_free(&opts);
    return 1;
}

// mep.org_tangle_comment(comments, prefix, org_file, name, row, opening)
// -> {line, ...}: see OrgTangleComment.
/**
 * @brief Implements mep.org_tangle_comment(...): renders the comment lines that bracket one tangled block.
 * @param L Lua state; args are the `:comments` value, the language's comment prefix, the org file, the block name, its row and whether this opens the block.
 * @return Number of values pushed (1: the comment lines, empty when `:comments` asks for none).
 */
int l_org_tangle_comment(lua_State *L) {
    const char *comments = luaL_optstring(L, 1, "");
    const char *prefix = luaL_optstring(L, 2, "# ");
    const char *org_file = luaL_optstring(L, 3, "");
    const char *name = luaL_optstring(L, 4, "");
    const int row = (int)luaL_optinteger(L, 5, 0);
    const bool opening = lua_toboolean(L, 6) != 0;
    StrList out = STRLIST_INIT;
    org_tangle_comment(sv_from_cstr(comments), sv_from_cstr(prefix), sv_from_cstr(org_file), sv_from_cstr(name), row,
                       opening, &out);
    lua_org_push_lines(L, &out);
    strlist_free(&out);
    return 1;
}

// mep.org_exports(exports_value) -> code_bool, results_bool: see
// OrgExportsCode/OrgExportsResults.
/**
 * @brief Implements mep.org_exports(value): reports what an export includes for a block.
 * @param L Lua state; arg 1 is the `:exports` value.
 * @return Number of values pushed (2: whether the code is included, and whether the results are).
 */
int l_org_exports(lua_State *L) {
    const char *value = luaL_optstring(L, 1, "");
    lua_pushboolean(L, org_exports_code(sv_from_cstr(value)) ? 1 : 0);
    lua_pushboolean(L, org_exports_results(sv_from_cstr(value)) ? 1 : 0);
    return 2;
}

// mep.org_splice_results({line, ...}, after_row, {block line, ...},
// handling[, raw_body]) -> {line, ...}: see OrgSpliceResultsBlock. One
// writer for both the live buffer and the export-time scratch copy, so
// `:wrap`, `:results drawer` and the rest are recognized as an existing
// results block by both rather than only by whichever grew its own
// matcher. `raw_body` says the block writes an unquoted body (the
// mep.org_format_results second return), which has no per-line marker
// to recognize it by.
/**
 * @brief Implements mep.org_splice_results(lines, after_row, block, handling, raw_body): writes a results block into a document copy.
 * @param L Lua state; arg 1 is the document lines, arg 2 the `#+end_src` row, arg 3 the results block, arg 4 the `:results` handling word, arg 5 whether the body is unquoted org markup.
 * @return Number of values pushed (1: the document with the results written).
 */
int l_org_splice_results(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    luaL_checktype(L, 3, LUA_TTABLE);
    lua_org_check_string_array(L, 1);
    const int after_row = (int)luaL_checkinteger(L, 2);
    lua_org_check_string_array(L, 3);
    const char *handling = luaL_optstring(L, 4, "replace");
    const bool raw_body = lua_toboolean(L, 5) != 0;
    StrList line_store = STRLIST_INIT, block_store = STRLIST_INIT, out = STRLIST_INIT;
    StrView *lines = read_views(L, 1, &line_store);
    StrView *block = read_views(L, 3, &block_store);
    org_splice_results_block(lines, line_store.len, after_row, block, block_store.len, sv_from_cstr(handling), raw_body,
                             &out);
    free(block);
    free(lines);
    strlist_free(&block_store);
    strlist_free(&line_store);
    lua_org_push_lines(L, &out);
    strlist_free(&out);
    return 1;
}

// mep.org_find_results({line, ...}, after_row[, raw_body]) -> start_row,
// end_row (or nil): see OrgFindResultsBlock.
/**
 * @brief Implements mep.org_find_results(lines, after_row, raw_body): locates the results block under a src block.
 * @param L Lua state; arg 1 is the document lines, arg 2 the `#+end_src` row, arg 3 whether the body is unquoted org markup.
 * @return Number of values pushed (2 rows, or 1 nil when no results block follows).
 */
int l_org_find_results(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_org_check_string_array(L, 1);
    const int after_row = (int)luaL_checkinteger(L, 2);
    const bool raw_body = lua_toboolean(L, 3) != 0;
    StrList store = STRLIST_INIT;
    StrView *lines = read_views(L, 1, &store);
    int start = 0, end = 0;
    const bool found = org_find_results_block(lines, store.len, after_row, &start, &end, raw_body);
    free(lines);
    strlist_free(&store);
    if (!found) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushinteger(L, start);
    lua_pushinteger(L, end);
    return 2;
}

// mep.org_apply_export_gates({line, ...}) -> {line, ...}: see
// OrgApplyExportGates. Applied by every export backend, on both the
// interactive path and the one-shot `mep --export-org` one -- `:exports`
// is a rendering decision, so it must not depend on whether babel ran.
/**
 * @brief Implements mep.org_apply_export_gates(lines): drops what each block's `:exports` leaves out.
 * @param L Lua state; arg 1 is the document's lines.
 * @return Number of values pushed (1: the gated document lines).
 */
int l_org_apply_export_gates(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_org_check_string_array(L, 1);
    StrList store = STRLIST_INIT, out = STRLIST_INIT;
    StrView *lines = read_views(L, 1, &store);
    org_apply_export_gates(lines, store.len, &out);
    free(lines);
    strlist_free(&store);
    lua_org_push_lines(L, &out);
    strlist_free(&out);
    return 1;
}

// Persisted babel result cache (NVIM_PARITY_PLAN.md Phase 34 follow-up:
// on-disk `:cache yes` persistence -- previously in-memory only, lost on
// restart). Stored at $XDG_DATA_HOME/mep/babel_cache.json as
// {"entries": {cache_key: [line, ...]}}, same MepDataDir()/ReadJsonFile/
// WriteJsonFile convention as the persisted project list
// (ed_list_projects/ed_add_project above) and the same generic
// PushJson/LuaToJson marshaling LSP already uses -- the cache is just an
// arbitrary Lua table (string key -> array of strings) from this side of
// the boundary, so no bespoke per-field (de)serialization is needed.
// Native-only, like the rest of persist.h; the wasm build's babel cache
// stays in-memory-only for the session, unchanged from before this
// change.
#if !defined(__EMSCRIPTEN__)
static Str babel_cache_path(void) {
    Str path = persist_data_dir();
    str_append_cstr(&path, "/babel_cache.json");
    return path;
}
#endif

/**
 * @brief Implements mep.babel_cache_load(): loads the persisted babel result cache from disk.
 * @param L Lua state.
 * @return Number of values pushed (1: the cache's "entries" table, or an empty table if there is no persisted cache -- native build only; the wasm build has no on-disk cache and always returns empty).
 */
int l_babel_cache_load(lua_State *L) {
#if !defined(__EMSCRIPTEN__)
    Str path = babel_cache_path();
    JsonValue doc;
    json_init(&doc);
    const bool ok = persist_read_json_file(str_cstr(&path), &doc);
    str_free(&path);
    if (ok && doc.type == JSON_OBJECT) {
        const JsonValue *entries = json_object_get(&doc, SV_LIT("entries"));
        if (entries && entries->type == JSON_OBJECT) {
            lua_push_json(L, entries);
            json_free(&doc);
            return 1;
        }
    }
    json_free(&doc);
#endif
    lua_newtable(L);
    return 1;
}

/**
 * @brief Implements mep.babel_cache_save(entries): persists the babel result cache to disk (a no-op on the wasm build).
 * @param L Lua state; arg 1 is the cache's {cache_key: [line, ...]} entries table.
 * @return Number of values pushed (0).
 */
int l_babel_cache_save(lua_State *L) {
#if !defined(__EMSCRIPTEN__)
    luaL_checktype(L, 1, LUA_TTABLE);
    JsonValue doc;
    json_init(&doc);
    json_set_object(&doc);
    lua_to_json(L, 1, json_object_set(&doc, SV_LIT("entries")));
    Str path = babel_cache_path();
    persist_write_json_file(str_cstr(&path), &doc);
    str_free(&path);
    json_free(&doc);
#endif
    return 0;
}
