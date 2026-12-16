// mep.* text utilities with no editor state: tree-sitter readers (captures,
// folds, outline), R Markdown chunks, TeX commands and the fast maths
// renderer, URL normalising, ANSI colour parsing, LeetCode's HTML, the
// document exporters and the Python docstring formatter.

#include "lua_bind_textutil.h"

#include "base/mem.h"
#include "base/str.h"
#include "doc_export.h"
#include "editor_bridge.h"
#include "notebook_doc.h"
#include "python_doc_format.h"
#include "tex/tex_backend.h"
#include "treesitter_extract.h"
#include "treesitter_queries.h"
#include "treesitter_structure_queries.h"
#include "url_util.h"

#include "lauxlib.h"
#include "lua.h"

#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

static void textutil_push_strings(lua_State *L, const StrList *list) {
    lua_createtable(L, (int)list->len, 0);
    for (size_t i = 0; i < list->len; i++) {
        lua_pushlstring(L, str_cstr(&list->items[i]), list->items[i].len);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
}

/** @brief Implements mep.python_doc_format(text[, width]): formats display documentation, never source code. */
int l_python_doc_format(lua_State *L) {
    size_t len = 0;
    const char *text = luaL_checklstring(L, 1, &len);
    const int width = (int)luaL_optinteger(L, 2, 72);
    Str formatted = python_doc_format(sv_make(text, len), width);
    lua_pushlstring(L, str_cstr(&formatted), formatted.len);
    str_free(&formatted);
    return 1;
}

// mep.ts_captures(filetype, text[, cache_key]) -> array of {row, col_start, col_end,
// capture} (1-indexed row/col_start, col_end exclusive -- same
// convention mep.deco_add's opts table expects), or nil if no
// Treesitter grammar is vendored for `filetype` (see treesitter_queries.c).
// The caller (kBuiltinSyntax's mep.syntax_highlight in builtin_lua.c) maps
// each `capture` name to a highlight group and feeds it straight into
// mep.deco_add, exactly like the hand-rolled lexer it upgrades.
/**
 * @brief Implements mep.ts_captures(filetype, text[, cache_key]): runs the vendored Treesitter grammar (if any) for a filetype over source text.
 * @param L Lua state; arg 1 is the filetype, arg 2 the source text, optional arg 3 an independent parse cache key.
 * @return Number of values pushed (1: array of {row, col_start, col_end, capture} spans, or nil if no grammar is vendored).
 */
int l_ts_captures(lua_State *L) {
    const char *filetype = luaL_checkstring(L, 1);
    size_t len = 0;
    const char *text = luaL_checklstring(L, 2, &len);
    if (!mep_ts_has_grammar(sv_from_cstr(filetype))) {
        lua_pushnil(L);
        return 1;
    }
    const char *cache_key = luaL_optstring(L, 3, "");
    MepTsHighlightSpans spans = mep_ts_highlight(sv_from_cstr(filetype), sv_make(text, len), sv_from_cstr(cache_key));
    lua_createtable(L, (int)spans.len, 0);
    for (size_t i = 0; i < spans.len; i++) {
        lua_createtable(L, 0, 4);
        lua_pushinteger(L, spans.items[i].row + 1);
        lua_setfield(L, -2, "row");
        lua_pushinteger(L, spans.items[i].col_start + 1);
        lua_setfield(L, -2, "col_start");
        lua_pushinteger(L, spans.items[i].col_end + 1);
        lua_setfield(L, -2, "col_end");
        lua_pushlstring(L, spans.items[i].capture.ptr, spans.items[i].capture.len);
        lua_setfield(L, -2, "capture");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    mep_ts_highlight_spans_free(&spans);
    return 1;
}

// mep.ts_fold_ranges(filetype, text) -> array of {start_row, end_row}
// (1-indexed, inclusive -- mep.fold_create's own convention), or nil if
// `filetype` has no Treesitter fold query (see treesitter_queries.c's
// FoldQueryTable -- only the core compiled-in languages with real block/body
// grammar nodes have one; markdown/org keep their own heading-based fold
// providers instead). The caller (kBuiltinSyntax's mep.syntax_fold in
// builtin_lua.c) feeds each range straight into mep.fold_create under a
// dedicated 'treesitter' provider.
/**
 * @brief Implements mep.ts_fold_ranges(filetype, text): runs the compiled-in Treesitter fold query (if any) over source text.
 * @param L Lua state; arg 1 is the filetype, arg 2 the source text.
 * @return Number of values pushed (1: array of {start_row, end_row} 1-indexed inclusive ranges, or nil if no fold query exists for filetype).
 */
int l_ts_fold_ranges(lua_State *L) {
    const char *filetype = luaL_checkstring(L, 1);
    size_t len = 0;
    const char *text = luaL_checklstring(L, 2, &len);
    if (!ts_fold_query(sv_from_cstr(filetype))) {
        lua_pushnil(L);
        return 1;
    }
    MepTsFoldRanges ranges = mep_ts_fold_ranges_collect(sv_from_cstr(filetype), sv_make(text, len));
    lua_createtable(L, (int)ranges.len, 0);
    for (size_t i = 0; i < ranges.len; i++) {
        lua_createtable(L, 0, 2);
        lua_pushinteger(L, ranges.items[i].start_row + 1);
        lua_setfield(L, -2, "start_row");
        lua_pushinteger(L, ranges.items[i].end_row + 1);
        lua_setfield(L, -2, "end_row");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    mep_ts_fold_ranges_free(&ranges);
    return 1;
}

// mep.ts_structure(filetype, text) -> array of {row, col, start_row,
// end_row, name, kind, depth} (row/col 1-indexed, matching mep.set_cursor's
// convention; start_row/end_row also 1-indexed for the same reason
// mep.ts_fold_ranges' is), in document order, or nil if `filetype` has no
// Treesitter structure query (treesitter_structure_queries.h's own curated
// language set -- narrower than TreesitterHasGrammar's, see that header's
// top comment). The caller (kBuiltinStructure's mep.structure_refresh,
// builtin_lua.c) builds either a scratch-buffer outline or a sidebar section
// from this directly; `depth` is already nesting-resolved (TreesitterStructure's
// own containment-stack pass), so the Lua side never recomputes it.
// `start_row`/`end_row` together give the definition's real span, used by
// kBuiltinStructure's own "which item is the cursor in/near" tracking --
// `row` alone (the name token) isn't enough for containment since it's
// often not the first line of a multi-line signature.
/**
 * @brief Implements mep.ts_structure(filetype, text): runs the vendored Treesitter structure query (if any) over source text to build a document outline.
 * @param L Lua state; arg 1 is the filetype, arg 2 the source text.
 * @return Number of values pushed (1: array of {row, col, start_row, end_row, name, kind, depth} nodes in document order, or nil if no structure query exists for filetype).
 */
int l_ts_structure(lua_State *L) {
    const char *filetype = luaL_checkstring(L, 1);
    size_t len = 0;
    const char *text = luaL_checklstring(L, 2, &len);
    if (!ts_structure_query(sv_from_cstr(filetype))) {
        lua_pushnil(L);
        return 1;
    }
    MepTsOutline nodes = mep_ts_outline_collect(sv_from_cstr(filetype), sv_make(text, len));
    lua_createtable(L, (int)nodes.len, 0);
    for (size_t i = 0; i < nodes.len; i++) {
        const TsOutlineEntry *node = &nodes.items[i];
        lua_createtable(L, 0, 7);
        lua_pushinteger(L, node->row + 1);
        lua_setfield(L, -2, "row");
        lua_pushinteger(L, node->col + 1);
        lua_setfield(L, -2, "col");
        lua_pushinteger(L, node->start_row + 1);
        lua_setfield(L, -2, "start_row");
        lua_pushinteger(L, node->end_row + 1);
        lua_setfield(L, -2, "end_row");
        lua_pushlstring(L, node->name.ptr, node->name.len);
        lua_setfield(L, -2, "name");
        lua_pushlstring(L, node->kind.ptr, node->kind.len);
        lua_setfield(L, -2, "kind");
        lua_pushinteger(L, node->depth);
        lua_setfield(L, -2, "depth");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    mep_ts_outline_free(&nodes);
    return 1;
}

/**
 * @brief Implements mep.rmd_chunks(lines): the knitr chunks of an R Markdown text (ScanRmdChunks).
 * @param L Lua state; arg 1 an array of line strings.
 * @return Number of values pushed (1: an array of {engine=, label=, eval=, header=, first=, last=, close=} with
 * 1-based rows: header the ```{...} line, first..last the body (last < first when empty), close the closing fence).
 */
int l_rmd_chunks(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    const lua_Integer n = luaL_len(L, 1);
    StrList lines = STRLIST_INIT;
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        size_t len = 0;
        const char *line = lua_tolstring(L, -1, &len);
        strlist_push(&lines, line ? sv_make(line, len) : SV_LIT(""));
        lua_pop(L, 1);
    }
    StrView *views = (StrView *)xmalloc((lines.len + 1) * sizeof *views);
    for (size_t i = 0; i < lines.len; i++) views[i] = str_view(&lines.items[i]);
    NbSpanArray spans = ARRAY_INIT;
    nb_scan_rmd_chunks(views, lines.len, &spans);
    free(views);
    strlist_free(&lines);
    lua_newtable(L);
    lua_Integer k = 1;
    for (size_t i = 0; i < spans.len; i++) {
        const NbCellSpan *sp = &spans.items[i];
        if (sp->type != NB_CELL_CODE) continue;
        lua_createtable(L, 0, 7);
        lua_pushstring(L, str_cstr(&sp->engine));
        lua_setfield(L, -2, "engine");
        lua_pushstring(L, str_cstr(&sp->label));
        lua_setfield(L, -2, "label");
        lua_pushboolean(L, sp->eval);
        lua_setfield(L, -2, "eval");
        lua_pushinteger(L, sp->marker_row + 1);
        lua_setfield(L, -2, "header");
        lua_pushinteger(L, sp->first_row + 1);
        lua_setfield(L, -2, "first");
        lua_pushinteger(L, sp->end_row);
        lua_setfield(L, -2, "last");
        lua_pushinteger(L, sp->close_row + 1);
        lua_setfield(L, -2, "close");
        lua_rawseti(L, -2, k++);
    }
    nb_spans_free(&spans);
    return 1;
}

// mep.math_render_fast(body, px, path) -> bool: sets a LaTeX fragment
// (`$..$`, `\[..\]` ...) with the editor's own typesetter at `px` and
// writes it to `path` as a PNG shaped like the TeX renders -- the
// instant stand-in a presentation shows while TeX works.
/**
 * @brief Implements mep.math_render_fast(body, px, path): renders a math fragment in-process to a PNG.
 * @param L Lua state.
 * @return Number of values pushed (1: whether it was written).
 */
int l_math_render_fast(lua_State *L) {
    const char *body = luaL_checkstring(L, 1);
    const float px = (float)luaL_checknumber(L, 2);
    const char *path = luaL_checkstring(L, 3);
    lua_pushboolean(L, editor_math_render_fast_png(body, px, path) ? 1 : 0);
    return 1;
}

// mep.tex_command(engine, system_command, builtin_tool, tex, outdir[, keep_logs])
// -> {argv=, exe=, reruns=, leaves_files=}: the TeX switch's command table
// (tex/tex_backend.h), shared with mep-mepml so the two cannot spell an
// engine differently. kBuiltinTex's mep.tex_compile runs what it returns.
/**
 * @brief Implements mep.tex_command(...): the argv and traits of one TeX compile.
 * @param L Lua state.
 * @return Number of values pushed (1: the command table).
 */
int l_tex_command(lua_State *L) {
    const char *engine = luaL_checkstring(L, 1);
    const char *system_command = luaL_optstring(L, 2, "");
    const char *builtin_tool = luaL_optstring(L, 3, "mep-tex");
    const char *tex = luaL_checkstring(L, 4);
    const char *outdir = luaL_checkstring(L, 5);
    TexEngineCommand c = tex_compile_command(sv_from_cstr(engine), sv_from_cstr(system_command),
                                             sv_from_cstr(builtin_tool), sv_from_cstr(tex), sv_from_cstr(outdir),
                                             lua_toboolean(L, 6) != 0);
    lua_createtable(L, 0, 4);
    lua_createtable(L, (int)c.argv.len, 0);
    for (size_t i = 0; i < c.argv.len; i++) {
        lua_pushstring(L, str_cstr(&c.argv.items[i]));
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    lua_setfield(L, -2, "argv");
    lua_pushstring(L, str_cstr(&c.exe));
    lua_setfield(L, -2, "exe");
    lua_pushboolean(L, c.reruns ? 1 : 0);
    lua_setfield(L, -2, "reruns");
    lua_pushboolean(L, c.leaves_files ? 1 : 0);
    lua_setfield(L, -2, "leaves_files");
    tex_engine_command_free(&c);
    return 1;
}

// mep.tex_system_command_names() -> {...}: the system engines offered by name.
/**
 * @brief Implements mep.tex_system_command_names(): the TeX system engines known by name.
 * @param L Lua state.
 * @return Number of values pushed (1: an array of names).
 */
int l_tex_system_command_names(lua_State *L) {
    const size_t n = tex_system_command_count();
    lua_createtable(L, (int)n, 0);
    for (size_t i = 0; i < n; i++) {
        lua_pushstring(L, tex_system_command_name(i));
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    return 1;
}

// mep.tex_error_line(lines) -> string | nil: the line of a TeX compile's
// output worth showing (tex/tex_backend.h, TexErrorLine).
/**
 * @brief Implements mep.tex_error_line(lines): picks the error line out of a TeX compile's output.
 * @param L Lua state.
 * @return Number of values pushed (1: the line, or nil).
 */
int l_tex_error_line(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    const lua_Integer n = luaL_len(L, 1);
    StrList lines = STRLIST_INIT;
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        const char *l = lua_tostring(L, -1);
        if (l) strlist_push_cstr(&lines, l);
        lua_pop(L, 1);
    }
    StrView *views = (StrView *)xmalloc((lines.len + 1) * sizeof *views);
    for (size_t i = 0; i < lines.len; i++) views[i] = str_view(&lines.items[i]);
    Str line = tex_error_line(views, lines.len);
    free(views);
    strlist_free(&lines);
    if (line.len == 0) lua_pushnil(L);
    else lua_pushstring(L, str_cstr(&line));
    str_free(&line);
    return 1;
}

// mep.url_normalize(text) -> what the omnibar would load for `text`
// (urlutil::NormalizeOmnibarInput): "localhost:8000" -> "http://localhost:8000",
// ":8080/x" -> "http://localhost:8080/x", "example.com" -> "https://example.com";
// a URL with a scheme or a local path comes back unchanged.
/**
 * @brief Implements mep.url_normalize(text): normalizes omnibar input into a loadable target.
 * @param L Lua state; arg 1 the typed text.
 * @return Number of values pushed (1: the normalized target).
 */
int l_url_normalize(lua_State *L) {
    Str out = url_normalize_omnibar_input(sv_from_cstr(luaL_checkstring(L, 1)));
    lua_pushlstring(L, str_cstr(&out), out.len);
    str_free(&out);
    return 1;
}

/**
 * @brief Implements mep.url_resolve(base, ref): resolves a reference against an absolute URL.
 * @param L Lua state; arg 1 the base URL, arg 2 the reference.
 * @return Number of values pushed (1: the absolute URL).
 */
int l_url_resolve(lua_State *L) {
    const char *base = luaL_checkstring(L, 1);
    const char *ref = luaL_checkstring(L, 2);
    Str out = url_resolve(sv_from_cstr(base), sv_from_cstr(ref));
    lua_pushlstring(L, str_cstr(&out), out.len);
    str_free(&out);
    return 1;
}

// mep.doc_export_html_to_latex(html, title, author, base_dir): thin
// binding over doc_export.h's ExportHtmlToLatex -- see its own header for
// the actual conversion. Pure string in, string out, no I/O of its own
// (kBuiltinOrgExport, builtin_lua.c, writes the returned LaTeX to a .tex file
// itself, then compiles it through mep.tex_compile, the TeX switch
// mep_org_latex_render uses for math-fragment previews too). Native + wasm both fine here -- no
// filesystem access except reading a local <img src>, guarded the same
// way ExportHtmlToOdt below already is.
int l_doc_export_html_to_latex(lua_State *L) {
    const char *html = luaL_checkstring(L, 1);
    const char *title = luaL_optstring(L, 2, "");
    const char *author = luaL_optstring(L, 3, "");
    const char *base_dir = luaL_optstring(L, 4, "");
    Str latex = doc_export_html_to_latex(sv_from_cstr(html), sv_from_cstr(title), sv_from_cstr(author),
                                         sv_from_cstr(base_dir), SV_LIT(""));
    lua_pushlstring(L, str_cstr(&latex), latex.len);
    str_free(&latex);
    return 1;
}

// mep.doc_export_html_to_odt(html, out_path, title, author, base_dir):
// thin binding over doc_export.h's ExportHtmlToOdt. Returns true on
// success; on failure returns false plus an error string (so a caller
// can `local ok, err = mep.doc_export_html_to_odt(...)`).
int l_doc_export_html_to_odt(lua_State *L) {
    const char *html = luaL_checkstring(L, 1);
    const char *out_path = luaL_checkstring(L, 2);
    const char *title = luaL_optstring(L, 3, "");
    const char *author = luaL_optstring(L, 4, "");
    const char *base_dir = luaL_optstring(L, 5, "");
#if !defined(__EMSCRIPTEN__)
    Str error = STR_INIT;
    const bool ok = doc_export_html_to_odt(sv_from_cstr(html), out_path, sv_from_cstr(title), sv_from_cstr(author),
                                           sv_from_cstr(base_dir), &error);
    lua_pushboolean(L, ok);
    if (!ok) lua_pushlstring(L, str_cstr(&error), error.len);
    str_free(&error);
    return ok ? 1 : 2;
#else
    (void)html;
    (void)out_path;
    (void)title;
    (void)author;
    (void)base_dir;
    // Same "no local filesystem outside the bridge" constraint as
    // mep.html_open -- writing an arbitrary .odt to a native path isn't
    // meaningful in the wasm sandbox.
    lua_pushboolean(L, false);
    lua_pushliteral(L, "mep.doc_export_html_to_odt: not supported in the wasm build");
    return 2;
#endif
}

// --- mep.ansi_render ----------------------------------------------------------

// SGR (Select Graphic Rendition) color codes -> mep highlight group --
// mep_ansi_sgr_hl's own port (kBuiltinRun, builtin_lua.c).
static const char *ansi_sgr_hl(long long code) {
    switch (code) {
        case 31:
        case 91: return "Red";
        case 32:
        case 92: return "Green";
        case 33:
        case 93: return "Yellow";
        case 34:
        case 94: return "Blue";
        case 35:
        case 95: return "Purple";
        case 36:
        case 96: return "Cyan";
        default: return NULL;
    }
}

typedef struct AnsiSpan {
    int row;  // 1-indexed
    int col_start;
    int col_end;
    const char *hl;  // a static group name
} AnsiSpan;
typedef ARRAY(AnsiSpan) AnsiSpanList;

typedef struct AnsiState {
    StrList lines;  // lines.items[0] is Lua's lines[1], etc.
    AnsiSpanList spans;
    int row;
    const char *hl;  // NULL: no colour
    int span_start;  // -1 = no open span
} AnsiState;

static int ansi_line_end(const AnsiState *st) { return (int)st->lines.items[st->row - 1].len + 1; }

// Closes the open highlight span (if any) at `end_col`.
static void ansi_close_span(AnsiState *st, int end_col) {
    if (st->hl && st->span_start >= 0) {
        AnsiSpan span = {st->row, st->span_start, end_col, st->hl};
        array_push(&st->spans, span);
    }
    st->span_start = -1;
}

// One SGR parameter list ("1;31"): codes applied left to right, "" or "0"
// resetting, a recognised colour code setting the group, anything else
// (including non-numeric codes) leaving it alone.
static void ansi_apply_sgr(AnsiState *st, StrView params) {
    size_t seg_start = 0;
    for (size_t p = 0; p <= params.len; p++) {
        if (p < params.len && params.ptr[p] != ';') continue;
        const StrView code = sv_make(params.ptr + seg_start, p - seg_start);
        seg_start = p + 1;
        bool all_digits = code.len > 0;
        for (size_t c = 0; c < code.len && all_digits; c++)
            if (!isdigit((unsigned char)code.ptr[c])) all_digits = false;
        if (code.len == 0 || sv_eq(code, SV_LIT("0"))) {
            st->hl = NULL;
        } else if (all_digits) {
            long long value = 0;
            for (size_t c = 0; c < code.len && value <= INT_MAX; c++) value = value * 10 + (code.ptr[c] - '0');
            const char *hl = value <= INT_MAX ? ansi_sgr_hl(value) : NULL;
            if (hl) st->hl = hl;
        }
    }
}

// mep_ansi_render's own port: re-parses a raw accumulated output byte
// stream into plain lines + SGR color-span decorations every call (same
// "re-parse from scratch, not incremental" choice the original made --
// see kBuiltinRun's own header comment on why). Only `m` (SGR) escape
// sequences are interpreted; every other CSI sequence is skipped over
// (consumed, not rendered) -- this is color-only handling, not a real
// cursor-addressable terminal grid.
static void ansi_render(StrView raw, AnsiState *st) {
    strlist_push(&st->lines, SV_LIT(""));
    st->row = 1;
    st->hl = NULL;
    st->span_start = -1;
    size_t i = 0;
    const size_t n = raw.len;
    while (i < n) {
        const char c = raw.ptr[i];
        if (c == '\x1b' && i + 1 < n && raw.ptr[i + 1] == '[') {
            size_t seq_end = i + 2;
            while (seq_end < n && !isalpha((unsigned char)raw.ptr[seq_end])) seq_end++;
            if (seq_end >= n) break;  // no terminating letter -- matches "if not seq_end then break"
            if (raw.ptr[seq_end] == 'm') {
                ansi_close_span(st, ansi_line_end(st));
                ansi_apply_sgr(st, sv_make(raw.ptr + i + 2, seq_end - (i + 2)));
                if (st->hl) st->span_start = ansi_line_end(st);
            }
            i = seq_end + 1;
        } else if (c == '\n') {
            ansi_close_span(st, ansi_line_end(st));
            st->row++;
            strlist_push(&st->lines, SV_LIT(""));
            if (st->hl) st->span_start = 1;
            i++;
        } else if (c == '\r') {
            i++;
        } else {
            str_push(&st->lines.items[st->row - 1], c);
            i++;
        }
    }
    ansi_close_span(st, ansi_line_end(st));
}

// mep.ansi_render(raw) -> lines, spans: see AnsiRender above.
// kBuiltinRun's own mep_term_redraw (builtin_lua.c) feeds `spans` straight
// into mep.buffer_deco_add, same {row=, col_start=, col_end=, hl=} shape
// mep_ansi_render always returned.
/**
 * @brief Implements mep.ansi_render(raw): parses raw terminal output into plain lines and SGR color-highlight spans.
 * @param L Lua state; arg 1 is the raw output text.
 * @return Number of values pushed (2: the array of lines, and the array of {row=, col_start=, col_end=, hl=} spans).
 */
int l_ansi_render(lua_State *L) {
    const char *raw = luaL_checkstring(L, 1);
    AnsiState st;
    memset(&st, 0, sizeof st);
    ansi_render(sv_from_cstr(raw), &st);
    textutil_push_strings(L, &st.lines);
    lua_createtable(L, (int)st.spans.len, 0);
    for (size_t k = 0; k < st.spans.len; k++) {
        lua_createtable(L, 0, 4);
        lua_pushinteger(L, st.spans.items[k].row);
        lua_setfield(L, -2, "row");
        lua_pushinteger(L, st.spans.items[k].col_start);
        lua_setfield(L, -2, "col_start");
        lua_pushinteger(L, st.spans.items[k].col_end);
        lua_setfield(L, -2, "col_end");
        lua_pushstring(L, st.spans.items[k].hl);
        lua_setfield(L, -2, "hl");
        lua_rawseti(L, -2, (lua_Integer)k + 1);
    }
    strlist_free(&st.lines);
    array_free(&st.spans);
    return 2;
}

// --- mep.leetcode_html_to_text --------------------------------------------------

// gsub('<[bB][rR]%s*/?>', '\n'): <br>/<br/>/<br />/<BR> etc, replaced with a newline.
static Str strip_br_tags(StrView s) {
    Str out = STR_INIT;
    size_t i = 0;
    while (i < s.len) {
        if (s.ptr[i] == '<' && i + 2 < s.len && (s.ptr[i + 1] == 'b' || s.ptr[i + 1] == 'B') &&
            (s.ptr[i + 2] == 'r' || s.ptr[i + 2] == 'R')) {
            size_t j = i + 3;
            while (j < s.len && isspace((unsigned char)s.ptr[j])) j++;
            if (j < s.len && s.ptr[j] == '/') j++;
            if (j < s.len && s.ptr[j] == '>') {
                str_push(&out, '\n');
                i = j + 1;
                continue;
            }
        }
        str_push(&out, s.ptr[i]);
        i++;
    }
    return out;
}

// gsub('</%a+>', '\n'): any closing tag replaced with a newline.
static Str strip_closing_tags(StrView s) {
    Str out = STR_INIT;
    size_t i = 0;
    while (i < s.len) {
        if (s.ptr[i] == '<' && i + 1 < s.len && s.ptr[i + 1] == '/') {
            size_t j = i + 2;
            const size_t letters_start = j;
            while (j < s.len && isalpha((unsigned char)s.ptr[j])) j++;
            if (j > letters_start && j < s.len && s.ptr[j] == '>') {
                str_push(&out, '\n');
                i = j + 1;
                continue;
            }
        }
        str_push(&out, s.ptr[i]);
        i++;
    }
    return out;
}

// gsub('<[^>]*>', ''): every remaining tag stripped entirely.
static Str strip_any_tags(StrView s) {
    Str out = STR_INIT;
    size_t i = 0;
    while (i < s.len) {
        if (s.ptr[i] == '<') {
            size_t j = i + 1;
            while (j < s.len && s.ptr[j] != '>') j++;
            if (j < s.len) {
                i = j + 1;
                continue;
            }
        }
        str_push(&out, s.ptr[i]);
        i++;
    }
    return out;
}

// Every non-overlapping literal `from` replaced with `to`, left to right.
static void replace_all_literal(Str *s, const char *from, const char *to) {
    const StrView f = sv_from_cstr(from), t = sv_from_cstr(to);
    Str out = STR_INIT;
    size_t pos = 0;
    for (;;) {
        const size_t hit = sv_find(str_view(s), f, pos);
        if (hit == SV_NPOS) break;
        str_append_n(&out, s->ptr + pos, hit - pos);
        str_append(&out, t);
        pos = hit + f.len;
    }
    str_append_n(&out, s->ptr + pos, s->len - pos);
    str_free(s);
    *s = out;
}

// mep_leetcode_html_to_text's own port: a rough HTML -> plain-text pass
// over LeetCode's `content` field (kBuiltinLeetcode) -- not a real HTML
// parser, good enough for a read-only problem statement, not meant to
// round-trip. The three tag-stripping passes and six entity decodes run in
// the exact order the original's chained gsub calls did (order matters --
// &amp;lt; decoding to &lt; only happens *after* the &lt; pass already
// ran, so it's deliberately left as literal "&lt;" in the output).
static void leetcode_html_to_text(StrView html, StrList *out) {
    Str a = strip_br_tags(html);
    Str b = strip_closing_tags(str_view(&a));
    Str text = strip_any_tags(str_view(&b));
    str_free(&a);
    str_free(&b);
    replace_all_literal(&text, "&lt;", "<");
    replace_all_literal(&text, "&gt;", ">");
    replace_all_literal(&text, "&amp;", "&");
    replace_all_literal(&text, "&nbsp;", " ");
    replace_all_literal(&text, "&quot;", "\"");
    replace_all_literal(&text, "&#39;", "'");
    str_push(&text, '\n');
    size_t start = 0;
    for (size_t p = 0; p < text.len; p++) {
        if (text.ptr[p] != '\n') continue;
        size_t a0 = start, b0 = p;
        start = p + 1;
        while (a0 < b0 && isspace((unsigned char)text.ptr[a0])) a0++;
        while (b0 > a0 && isspace((unsigned char)text.ptr[b0 - 1])) b0--;
        const bool prev_nonempty = out->len > 0 && out->items[out->len - 1].len > 0;
        if (b0 > a0 || prev_nonempty) strlist_push(out, sv_make(text.ptr + a0, b0 - a0));
    }
    str_free(&text);
    size_t lead = 0;
    while (lead < out->len && out->items[lead].len == 0) lead++;
    if (lead) {
        for (size_t i = 0; i < lead; i++) str_free(&out->items[i]);
        memmove(out->items, out->items + lead, (out->len - lead) * sizeof *out->items);
        out->len -= lead;
    }
    while (out->len > 0 && out->items[out->len - 1].len == 0) str_free(&out->items[--out->len]);
}

// mep.leetcode_html_to_text(html) -> array of plain-text lines: see
// LeetcodeHtmlToText above.
/**
 * @brief Implements mep.leetcode_html_to_text(html): converts LeetCode problem HTML into an array of plain-text lines.
 * @param L Lua state; arg 1 is the HTML string (defaults to "" if omitted).
 * @return Number of values pushed (1: the array of plain-text lines).
 */
int l_leetcode_html_to_text(lua_State *L) {
    const char *html = luaL_optstring(L, 1, "");
    StrList lines = STRLIST_INIT;
    leetcode_html_to_text(sv_from_cstr(html), &lines);
    textutil_push_strings(L, &lines);
    strlist_free(&lines);
    return 1;
}
