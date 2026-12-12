// mep's Lua language server, analysis half: see lua_lsp.h.
//
// Everything sits on lua_parse.h, a port of Lua 5.4's own lexer and parser:
// its first error is luac's, and it resolves every name the way the
// compiler does (local, upvalue, else a global through _ENV). On top of
// that tree:
//
//   - lints in the spirit of luacheck (unused locals and arguments, values
//     assigned and never read, shadowing, unbalanced assignments, duplicate
//     table keys, unreachable code, empty branches, string.format argument
//     counts, names from other Lua versions), and an undefined-global check
//     that stays silent when the file plainly runs in a host it cannot see;
//   - hover, completion and signature help from the reference manual and
//     mep's own API (lua_lsp_vocab.c, generated), plus the file's own
//     functions and the members it assigns to its tables;
//   - the same for native modules documented by LuaCATS meta stubs
//     (lua_lsp_meta.h, found through `.luarc.json`), with the types of
//     locals built from them (`local x = m.Dual(1)`, `x:multiply(x)`);
//   - definition, references and rename by real scope, document symbols and
//     folding ranges.
#include "lua_lsp.h"

#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/map.h"
#include "base/mem.h"
#include "base/sort.h"
#include "base/thread.h"
#include "lua_format.h"
#include "lua_lsp_meta.h"
#include "lua_lsp_vocab.h"
#include "lua_parse.h"

#define SA(out, lit) str_append_cstr((out), (lit))
#define SV(out, v) str_append((out), (v))

static StrView sv0(void) { return sv_make("", 0); }

// ---- vocabulary ------------------------------------------------------------------------------------------------

static Once g_api_once = ONCE_INIT;
static StrMap g_api;  // name -> const LuaLspApi * (the first entry of a name, as unordered_map::emplace kept)

static void api_init(void) {
    strmap_init(&g_api, sizeof(const LuaLspApi *));
    size_t n = 0;
    const LuaLspApi *t = LuaLspApiTable(&n);
    for (size_t i = 0; i < n; i++) {
        bool added = false;
        const LuaLspApi **slot = strmap_put(&g_api, sv_from_cstr(t[i].name), &added);
        if (added) *slot = &t[i];
    }
}

static const LuaLspApi *find_api(StrView name) {
    once_run(&g_api_once, api_init);
    const LuaLspApi *const *a = strmap_get(&g_api, name);
    return a ? *a : NULL;
}

// Globals of the hosts Lua is usually embedded in. A file that uses them is
// not wrong, only written for a host this server does not model.
static const char *const kHostGlobals[] = {
    // standalone lua
    "arg",
    // LuaJIT
    "jit", "bit", "ffi",
    // Neovim
    "vim",
    // LÖVE
    "love",
    // awesome wm
    "awesome", "client", "screen", "root", "tag", "mouse", "mousegrabber", "keygrabber", "selection",
    // Hammerspoon
    "hs", "spoon",
    // OpenResty / nginx, Redis scripting
    "ngx", "ndk", "redis", "KEYS", "ARGV", "cjson",
    // busted / luassert
    "describe", "it", "insulate", "expose", "before_each", "after_each", "setup", "teardown", "lazy_setup",
    "lazy_teardown", "strict_setup", "strict_teardown", "pending", "spy", "stub", "mock", "finally",
    "randomize",
    // wireshark, conky, mpv, minetest, roblox (a few unmistakable roots)
    "mp", "minetest", "core", "game", "workspace", "script",
    // LÖVR
    "lovr", "vec2", "vec3", "vec4", "quat", "mat4", "Vec2", "Vec3", "Vec4", "Quat", "Mat4",
};

static bool is_host_global(StrView name) {
    for (size_t i = 0; i < sizeof kHostGlobals / sizeof *kHostGlobals; i++) {
        if (sv_eq_cstr(name, kHostGlobals[i])) return true;
    }
    return false;
}

static bool is_known_global(StrView name) {
    if (sv_eq_cstr(name, "_ENV")) return true;
    const LuaLspApi *a = find_api(name);
    if (a && strcmp(a->source, "old") != 0) return true;
    return is_host_global(name);
}

static const char *const kKeywords[] = {"and",  "break", "do",     "else", "elseif", "end",   "false", "for",
                                        "function", "goto", "if", "in",   "local",  "nil",   "not",   "or",
                                        "repeat",   "return", "then", "true", "until", "while"};

static bool is_ident_start(char c) { return isalpha((unsigned char)c) || c == '_'; }
static bool is_word_char(char c) { return isalnum((unsigned char)c) || c == '_'; }

static bool is_identifier(StrView s) {
    if (s.len == 0 || !is_ident_start(s.ptr[0])) return false;
    for (size_t i = 0; i < s.len; i++) {
        if (!is_word_char(s.ptr[i])) return false;
    }
    return !lua_parse_is_reserved(s);
}

// std::string::substr(pos, n), `pos` at most the length.
static StrView sub(StrView s, size_t pos, size_t n) {
    if (pos > s.len) pos = s.len;
    if (n > s.len - pos) n = s.len - pos;
    return sv_make(s.ptr + pos, n);
}

static StrView trim(StrView s) {
    size_t a = 0, b = s.len;
    while (a < b && isspace((unsigned char)s.ptr[a])) a++;
    while (b > a && isspace((unsigned char)s.ptr[b - 1])) b--;
    return sv_make(s.ptr + a, b - a);
}

static void one_line(Str *out, StrView s, size_t max) {
    Str o = STR_INIT;
    bool space = false;
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        if (c == '\n' || c == '\t' || c == ' ' || c == '\r') {
            space = o.len != 0;
            continue;
        }
        if (space) str_push(&o, ' ');
        space = false;
        str_push(&o, c);
    }
    if (o.len > max) {
        str_truncate(&o, max - 3);
        SA(&o, "...");
    }
    SV(out, str_view(&o));
    str_free(&o);
}

// ---- tree walking ----------------------------------------------------------------------------------------------

typedef struct Ctx {
    LuaNode *parent;
    LuaFuncBody *func;  // innermost enclosing function (null: main chunk)
} Ctx;

typedef void (*Visitor)(LuaNode *n, const Ctx *ctx, void *ud);

static void walk_node(LuaNode *n, const Ctx *ctx, Visitor f, void *ud);

static void walk_block(const LuaBlock *b, const Ctx *ctx, Visitor f, void *ud) {
    for (size_t i = 0; i < b->stats.len; i++) walk_node(b->stats.items[i], ctx, f, ud);
}

static void walk_list(const LuaNodeList *l, const Ctx *c, Visitor f, void *ud) {
    for (size_t i = 0; i < l->len; i++) walk_node(l->items[i], c, f, ud);
}

static void walk_node(LuaNode *n, const Ctx *ctx, Visitor f, void *ud) {
    if (!n) return;
    f(n, ctx, ud);
    Ctx c;
    c.parent = n;
    c.func = ctx->func;
    switch (n->kind) {
        case LP_BINARY:
        case LP_INDEX:
            walk_node(n->a, &c, f, ud);
            walk_node(n->b, &c, f, ud);
            break;
        case LP_UNARY:
        case LP_PAREN:
        case LP_FIELD:
        case LP_CALL_STAT:
            walk_node(n->a, &c, f, ud);
            break;
        case LP_CALL:
            walk_node(n->a, &c, f, ud);
            walk_list(&n->list, &c, f, ud);
            break;
        case LP_TABLE:
            for (size_t i = 0; i < n->fields.len; i++) {
                walk_node(n->fields.items[i].key, &c, f, ud);
                walk_node(n->fields.items[i].value, &c, f, ud);
            }
            break;
        case LP_FUNCTION:
        case LP_LOCAL_FUNCTION:
            if (n->func) {
                Ctx fc = c;
                fc.func = n->func;
                walk_block(&n->func->body, &fc, f, ud);
            }
            break;
        case LP_FUNCTION_STAT:
            if (n->targets.len) walk_node(array_last(&n->targets), &c, f, ud);
            if (n->func) {
                Ctx fc = c;
                fc.func = n->func;
                walk_block(&n->func->body, &fc, f, ud);
            }
            break;
        case LP_LOCAL:
        case LP_RETURN:
            walk_list(&n->list, &c, f, ud);
            break;
        case LP_ASSIGN:
            walk_list(&n->targets, &c, f, ud);
            walk_list(&n->list, &c, f, ud);
            break;
        case LP_DO:
            walk_block(&n->block, &c, f, ud);
            break;
        case LP_WHILE:
            walk_node(n->b, &c, f, ud);
            walk_block(&n->block, &c, f, ud);
            break;
        case LP_REPEAT:
            walk_block(&n->block, &c, f, ud);
            walk_node(n->b, &c, f, ud);
            break;
        case LP_IF:
            for (size_t i = 0; i < n->clauses.len; i++) {
                walk_node(n->clauses.items[i].cond, &c, f, ud);
                walk_block(&n->clauses.items[i].body, &c, f, ud);
            }
            break;
        case LP_NUM_FOR:
            walk_node(n->a, &c, f, ud);
            walk_node(n->b, &c, f, ud);
            walk_node(n->c, &c, f, ud);
            walk_block(&n->block, &c, f, ud);
            break;
        case LP_GEN_FOR:
            walk_list(&n->list, &c, f, ud);
            walk_block(&n->block, &c, f, ud);
            break;
        default:
            break;
    }
}

static void walk_root(const LuaBlock *root, Visitor f, void *ud) {
    const Ctx c = {NULL, NULL};
    walk_block(root, &c, f, ud);
}

// Every block in the tree, with the statement that owns it.
typedef void (*BlockFn)(const LuaBlock *b, LuaNode *owner, const char *what, void *ud);

typedef struct BlockWalk {
    BlockFn f;
    void *ud;
} BlockWalk;

static void for_each_block_visit(LuaNode *n, const Ctx *c, void *vud) {
    (void)c;
    BlockWalk *w = vud;
    switch (n->kind) {
        case LP_FUNCTION:
        case LP_LOCAL_FUNCTION:
        case LP_FUNCTION_STAT:
            if (n->func) w->f(&n->func->body, n, "function", w->ud);
            break;
        case LP_DO:
            w->f(&n->block, n, "do", w->ud);
            break;
        case LP_WHILE:
            w->f(&n->block, n, "while", w->ud);
            break;
        case LP_REPEAT:
            w->f(&n->block, n, "repeat", w->ud);
            break;
        case LP_NUM_FOR:
        case LP_GEN_FOR:
            w->f(&n->block, n, "for", w->ud);
            break;
        case LP_IF:
            for (size_t i = 0; i < n->clauses.len; i++)
                w->f(&n->clauses.items[i].body, n, i == 0 ? "if" : n->clauses.items[i].cond ? "elseif" : "else", w->ud);
            break;
        default:
            break;
    }
}

static void for_each_block(const LuaBlock *root, BlockFn f, void *ud) {
    f(root, NULL, "chunk", ud);
    BlockWalk w = {f, ud};
    walk_root(root, for_each_block_visit, &w);
}

// ---- the document ----------------------------------------------------------------------------------------------

typedef struct LuaHit {
    int start, end;
    LuaNode *node;  // Name / Field / method Call / Goto / Label
    LuaVar *var;    // a declaration (node is null) or a Name's local
} LuaHit;

typedef struct LuaMemberDef {
    StrView key;     // "#<var id>.f.g" for a local root, "name.f.g" for a global root (in the doc's arena)
    int name_start, name_end;
    LuaNode *value;  // the assigned value (a Function for a function definition)
    LuaFuncBody *func;
    bool method;
    int line;
} LuaMemberDef;

struct LuaLspDoc {
    ARRAY(StrView) lines;          // views into text
    Str text;
    ARRAY(int) line_starts;
    LuaParseResult *parse;
    ARRAY(LuaHit) hits;            // sorted by start
    IntMap ctx;                    // node -> Ctx
    IntMap var_id;                 // var -> int
    ARRAY(LuaMemberDef) members;
    StrMap global_defs;            // name -> LuaNode *, the first assignment of each global
    StrMap luacheck_globals;       // -- luacheck: globals a b
    IntMap ignored_lines;          // -- luacheck: ignore (on that line)
    bool ignore_all;
    // LuaCATS stubs (lua_lsp_meta.h) for the modules this file requires, by
    // module name; null when there is none. Filled by lua_lsp_analyze, and
    // lazily for a require typed since (completion on a half-typed line).
    Str path;
    StrMap modules;                // name -> LmModule * (null: none)
    bool lib_dirs_ready;
    StrList lib_dirs;
    Arena arena;                   // member keys, type names made while answering
};

static uint64_t pkey(const void *p) { return (uint64_t)(uintptr_t)p; }

static const LmModule *doc_module(const LuaLspDoc *cdoc, StrView name) {
    LuaLspDoc *doc = (LuaLspDoc *)cdoc;  // the module cache is mutable
    LmModule *const *have = strmap_get(&doc->modules, name);
    if (have) return *have;
    if (!doc->lib_dirs_ready) {
        lua_meta_library_dirs(str_view(&doc->path), &doc->lib_dirs);
        doc->lib_dirs_ready = true;
    }
    LmModule *mod = doc->lib_dirs.len == 0 ? NULL : lua_meta_find(&doc->lib_dirs, name);
    bool added = false;
    LmModule **slot = strmap_put(&doc->modules, name, &added);
    *slot = mod;
    return mod;
}

// The modules in name order (std::map's), as indices into doc->modules; free with free().
static size_t *modules_in_order(const LuaLspDoc *doc) { return strmap_sorted_order(&doc->modules); }

static void doc_pos(const LuaLspDoc *doc, int off, int *line, int *col) {
    const int tl = (int)doc->text.len;
    off = off < 0 ? 0 : off > tl ? tl : off;
    // upper_bound over line_starts
    size_t lo = 0, hi = doc->line_starts.len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (doc->line_starts.items[mid] <= off) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    const int l = (int)lo - 1;
    *line = l;
    *col = off - doc->line_starts.items[l];
}

static int doc_off(const LuaLspDoc *doc, int line, int col) {
    if (line < 0) return 0;
    if ((size_t)line >= doc->line_starts.len) return (int)doc->text.len;
    const int ls = doc->line_starts.items[line];
    const int len = (int)doc->lines.items[line].len;
    return ls + (col < 0 ? 0 : col > len ? len : col);
}

static LuaLspRange doc_range(const LuaLspDoc *doc, int a, int b) {
    LuaLspRange r;
    doc_pos(doc, a, &r.line, &r.col);
    doc_pos(doc, b, &r.end_line, &r.end_col);
    return r;
}

static int doc_line_of(const LuaLspDoc *doc, int off) {
    int l = 0, c = 0;
    doc_pos(doc, off, &l, &c);
    return l;
}

static StrView doc_slice(const LuaLspDoc *doc, int a, int b) {
    if (a < 0) a = 0;
    if (b > (int)doc->text.len) b = (int)doc->text.len;
    return b > a ? sv_make(doc->text.ptr + a, (size_t)(b - a)) : sv0();
}

static const LuaHit *doc_hit_at(const LuaLspDoc *doc, int off) {
    const LuaHit *best = NULL;
    for (size_t i = 0; i < doc->hits.len; i++) {
        const LuaHit *h = &doc->hits.items[i];
        if (h->start > off) break;
        if (off <= h->end && (!best || h->start >= best->start)) best = h;
    }
    return best;
}

static void doc_var_key(Str *out, const LuaLspDoc *doc, const LuaVar *v) {
    const int *id = intmap_get(&doc->var_id, pkey(v));
    str_appendf(out, "#%d", id ? *id : -1);
}

static int doc_scope_end(const LuaLspDoc *doc, const LuaVar *v) { return v->scope_end > 0 ? v->scope_end : (int)doc->text.len; }

static const Ctx *doc_ctx(const LuaLspDoc *doc, const void *n) { return intmap_get(&doc->ctx, pkey(n)); }

static LuaNode *const *global_def(const LuaLspDoc *doc, StrView name) { return strmap_get(&doc->global_defs, name); }

static StrView doc_intern(const LuaLspDoc *cdoc, StrView s) {
    LuaLspDoc *doc = (LuaLspDoc *)cdoc;
    return sv_make(arena_strndup(&doc->arena, s.ptr ? s.ptr : "", s.len), s.len);
}

// "a.b.c" for a chain of fields over a name: the root's key (a local's "#id"
// or a global's name) and the path after it. False for anything else.
static bool chain_key(const LuaLspDoc *doc, const LuaNode *n, Str *key) {
    ARRAY(StrView) parts = ARRAY_INIT;
    while (n && n->kind == LP_FIELD) {
        array_push(&parts, n->text);
        n = n->a;
    }
    bool ok = false;
    if (n && n->kind == LP_NAME) {
        Str k = STR_INIT;
        if (n->var) {
            doc_var_key(&k, doc, n->var);
        } else if (!n->custom_env) {
            SV(&k, n->text);
        }
        if (k.len) {
            for (size_t i = parts.len; i-- > 0;) {
                str_push(&k, '.');
                SV(&k, parts.items[i]);
            }
            str_clear(key);
            SV(key, str_view(&k));
            ok = true;
        }
        str_free(&k);
    }
    array_free(&parts);
    return ok;
}

// The same for display: "M.f" whatever M is. Appends; false (nothing appended) for anything else.
static bool chain_text(Str *out, const LuaNode *n) {
    if (!n) return false;
    if (n->kind == LP_NAME) {
        SV(out, n->text);
        return n->text.len != 0;
    }
    if (n->kind == LP_FIELD) {
        const size_t before = out->len;
        if (!chain_text(out, n->a)) {
            str_truncate(out, before);
            return false;
        }
        str_push(out, '.');
        SV(out, n->text);
        return true;
    }
    return false;
}

static void param_list(Str *out, const LuaFuncBody *f) {
    str_push(out, '(');
    bool first = true;
    for (size_t i = 0; i < f->params.len; i++) {
        const LuaVar *p = f->params.items[i];
        if (p->kind == LP_VAR_SELF) continue;
        if (!first) SA(out, ", ");
        SV(out, p->name);
        first = false;
    }
    if (f->vararg) SA(out, first ? "..." : ", ...");
    str_push(out, ')');
}

static void push_member(LuaLspDoc *doc, StrView key, int ns, int ne, LuaNode *value, LuaFuncBody *func, bool method,
                        int line) {
    LuaMemberDef m;
    m.key = doc_intern(doc, key);
    m.name_start = ns;
    m.name_end = ne;
    m.value = value;
    m.func = func;
    m.method = method;
    m.line = line;
    array_push(&doc->members, m);
}

static void record_table_members(LuaLspDoc *doc, StrView key, const LuaNode *table, int depth) {
    if (!table || table->kind != LP_TABLE || depth > 4) return;
    for (size_t i = 0; i < table->fields.len; i++) {
        const LuaTableField *tf = &table->fields.items[i];
        if (tf->kind != LP_FIELD_NAMED) continue;
        Str k = STR_INIT;
        SV(&k, key);
        str_push(&k, '.');
        SV(&k, tf->name);
        push_member(doc, str_view(&k), tf->name_start, tf->name_end, tf->value,
                    tf->value && tf->value->kind == LP_FUNCTION ? tf->value->func : NULL, false,
                    doc_line_of(doc, tf->name_start));
        const StrView kept = array_last(&doc->members).key;
        str_free(&k);
        record_table_members(doc, kept, tf->value, depth + 1);
    }
}

static void index_visit(LuaNode *n, const Ctx *c, void *ud) {
    LuaLspDoc *doc = ud;
    bool added_ctx = false;
    *(Ctx *)intmap_put(&doc->ctx, pkey(n), &added_ctx) = *c;
    switch (n->kind) {
        case LP_NAME: {
            const LuaHit h = {n->name_start, n->name_end, n, n->var};
            array_push(&doc->hits, h);
            if (!n->var && n->is_write && !n->custom_env && !global_def(doc, n->text)) {
                bool added = false;
                *(LuaNode **)strmap_put(&doc->global_defs, n->text, &added) = n;
            }
            break;
        }
        case LP_FIELD:
        case LP_GOTO:
        case LP_LABEL: {
            const LuaHit h = {n->name_start, n->name_end, n, NULL};
            array_push(&doc->hits, h);
            break;
        }
        case LP_CALL:
            if (n->method) {
                const LuaHit h = {n->name_start, n->name_end, n, NULL};
                array_push(&doc->hits, h);
            }
            break;
        case LP_FUNCTION_STAT:
            if (n->targets.len > 1) {
                Str key = STR_INIT;
                if (chain_key(doc, array_last(&n->targets), &key)) {
                    push_member(doc, str_view(&key), array_last(&n->targets)->name_start,
                                array_last(&n->targets)->name_end, n, n->func, n->method, n->line);
                }
                str_free(&key);
            }
            break;
        case LP_ASSIGN:
            for (size_t i = 0; i < n->targets.len; i++) {
                LuaNode *t = n->targets.items[i];
                LuaNode *v = i < n->list.len ? n->list.items[i] : NULL;
                Str key = STR_INIT;
                if (t->kind == LP_FIELD && chain_key(doc, t, &key)) {
                    push_member(doc, str_view(&key), t->name_start, t->name_end, v,
                                v && v->kind == LP_FUNCTION ? v->func : NULL, false, doc_line_of(doc, t->name_start));
                    record_table_members(doc, array_last(&doc->members).key, v, 0);
                    // _G.x = ... defines the global x.
                    if (t->a && t->a->kind == LP_NAME && !t->a->var && sv_eq_cstr(t->a->text, "_G") &&
                        !global_def(doc, t->text)) {
                        bool added = false;
                        *(LuaNode **)strmap_put(&doc->global_defs, t->text, &added) = t;
                    }
                } else if (t->kind == LP_NAME && chain_key(doc, t, &key)) {
                    record_table_members(doc, str_view(&key), v, 0);
                }
                str_free(&key);
            }
            break;
        case LP_LOCAL:
            for (size_t i = 0; i < n->vars.len && i < n->list.len; i++) {
                Str key = STR_INIT;
                doc_var_key(&key, doc, n->vars.items[i]);
                record_table_members(doc, str_view(&key), n->list.items[i], 0);
                str_free(&key);
            }
            break;
        default:
            break;
    }
}

static int hit_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const LuaHit *x = a, *y = b;
    return x->start < y->start ? -1 : x->start > y->start ? 1 : 0;
}

static void doc_index(LuaLspDoc *doc) {
    LuaParseResult *pr = doc->parse;
    for (size_t i = 0; i < pr->vars.len; i++) {
        LuaVar *v = pr->vars.items[i];
        bool added = false;
        *(int *)intmap_put(&doc->var_id, pkey(v), &added) = (int)i;
        const LuaHit h = {v->start, v->end, NULL, v};
        array_push(&doc->hits, h);
    }
    walk_root(&pr->chunk, index_visit, doc);
    sort_like_std(doc->hits.items, doc->hits.len, sizeof *doc->hits.items, hit_cmp, NULL);
    // luacheck inline options.
    for (size_t ci = 0; ci < pr->comments.len; ci++) {
        const LuaComment *cm = &pr->comments.items[ci];
        const StrView body = doc_slice(doc, cm->start, cm->end);
        const size_t at = sv_find(body, SV_LIT("luacheck:"), 0);
        if (at == SV_NPOS) continue;
        const StrView rest = sub(body, at + 9, SV_NPOS);
        size_t i = 0;
        while (i < rest.len && isspace((unsigned char)rest.ptr[i])) i++;
        const size_t ws = i;
        while (i < rest.len && is_word_char(rest.ptr[i])) i++;
        const StrView word = sub(rest, ws, i - ws);
        ARRAY(StrView) names = ARRAY_INIT;
        while (i < rest.len) {
            while (i < rest.len && !is_word_char(rest.ptr[i])) i++;
            const size_t s = i;
            while (i < rest.len && is_word_char(rest.ptr[i])) i++;
            if (i > s) array_push(&names, sub(rest, s, i - s));
        }
        if (sv_eq_cstr(word, "globals") || sv_eq_cstr(word, "read_globals") || sv_eq_cstr(word, "new_globals") ||
            sv_eq_cstr(word, "new_read_globals")) {
            for (size_t k = 0; k < names.len; k++) {
                bool added = false;
                strmap_put(&doc->luacheck_globals, names.items[k], &added);
            }
        } else if (sv_eq_cstr(word, "ignore") || sv_eq_cstr(word, "no")) {
            // On a line of its own at the top: the whole file; after code: that line.
            const int l = doc_line_of(doc, cm->start);
            const StrView line = doc->lines.items[l];
            size_t first = 0;
            while (first < line.len && (line.ptr[first] == ' ' || line.ptr[first] == '\t')) first++;
            const bool own_line = first < line.len && doc->line_starts.items[l] + (int)first == cm->start;
            if (own_line && names.len == 0) {
                doc->ignore_all = true;
            } else {
                bool added = false;
                intmap_put(&doc->ignored_lines, (uint64_t)(int64_t)l, &added);
            }
        }
        array_free(&names);
    }
}

static void require_visit(LuaNode *n, const Ctx *c, void *ud) {
    (void)c;
    LuaLspDoc *doc = ud;
    if (n->kind == LP_CALL && !n->method && n->a && n->a->kind == LP_NAME && !n->a->var &&
        sv_eq_cstr(n->a->text, "require") && n->list.len && n->list.items[0]->kind == LP_STRING)
        doc_module(doc, n->list.items[0]->value);
}

LuaLspDoc *lua_lsp_analyze(const StrView *lines, size_t n, StrView path) {
    LuaLspDoc *doc = xcalloc(1, sizeof *doc);
    arena_init(&doc->arena);
    intmap_init(&doc->ctx, sizeof(Ctx));
    intmap_init(&doc->var_id, sizeof(int));
    strmap_init(&doc->global_defs, sizeof(LuaNode *));
    strmap_init(&doc->luacheck_globals, 1);
    intmap_init(&doc->ignored_lines, 1);
    strmap_init(&doc->modules, sizeof(LmModule *));
    str_set(&doc->path, path);
    const size_t nl = n ? n : 1;
    for (size_t i = 0; i < nl; i++) {
        array_push(&doc->line_starts, (int)doc->text.len);
        if (i) {
            array_last(&doc->line_starts)++;
            str_push(&doc->text, '\n');
        }
        if (n) SV(&doc->text, lines[i]);
    }
    for (size_t i = 0; i < nl; i++) {
        const StrView l = n ? lines[i] : sv0();
        array_push(&doc->lines, sv_make(doc->text.ptr ? doc->text.ptr + doc->line_starts.items[i] : "", l.len));
    }
    doc->parse = lua_parse(str_view(&doc->text));
    doc_index(doc);
    // Load (or take from the cache) the stub of every module required by name.
    walk_root(&doc->parse->chunk, require_visit, doc);
    return doc;
}

void lua_lsp_doc_free(LuaLspDoc *doc) {
    if (!doc) return;
    for (size_t i = 0; i < strmap_len(&doc->modules); i++) lua_meta_module_unref(*(LmModule **)strmap_value_at(&doc->modules, i));
    strmap_free(&doc->modules);
    strlist_free(&doc->lib_dirs);
    str_free(&doc->path);
    intmap_free(&doc->ignored_lines);
    strmap_free(&doc->luacheck_globals);
    strmap_free(&doc->global_defs);
    array_free(&doc->members);
    intmap_free(&doc->var_id);
    intmap_free(&doc->ctx);
    array_free(&doc->hits);
    lua_parse_result_free(doc->parse);
    array_free(&doc->line_starts);
    str_free(&doc->text);
    array_free(&doc->lines);
    arena_free(&doc->arena);
    free(doc);
}

// ---- diagnostics -----------------------------------------------------------------------------------------------

static int format_specifiers(StrView fmt, bool *ok) {
    int n = 0;
    *ok = true;
    for (size_t i = 0; i < fmt.len; i++) {
        if (fmt.ptr[i] != '%') continue;
        i++;
        if (i < fmt.len && fmt.ptr[i] == '%') continue;
        while (i < fmt.len && strchr("-+ #0", fmt.ptr[i])) i++;
        while (i < fmt.len && isdigit((unsigned char)fmt.ptr[i])) i++;
        if (i < fmt.len && fmt.ptr[i] == '.') {
            i++;
            while (i < fmt.len && isdigit((unsigned char)fmt.ptr[i])) i++;
        }
        if (i >= fmt.len || !strchr("cdiouxXaAfeEgGqsp", fmt.ptr[i])) {
            *ok = false;
            return 0;
        }
        n++;
    }
    return n;
}

static const LuaNode *initializer_of(const LuaVar *v) {
    if (!v->decl) return NULL;
    if (v->decl->kind == LP_LOCAL) {
        for (size_t i = 0; i < v->decl->vars.len; i++) {
            if (v->decl->vars.items[i] == v) return i < v->decl->list.len ? v->decl->list.items[i] : NULL;
        }
    }
    return NULL;
}

static bool multi_valued(const LuaNode *e) { return e && (e->kind == LP_CALL || e->kind == LP_VARARG); }

static bool block_has_comment(const LuaLspDoc *doc, int a, int b) {
    for (size_t i = 0; i < doc->parse->comments.len; i++) {
        const LuaComment *c = &doc->parse->comments.items[i];
        if (c->start >= a && c->start < b) return true;
    }
    return false;
}

static const char *var_what(const LuaVar *v) {
    switch (v->kind) {
        case LP_VAR_PARAM:
            return "argument";
        case LP_VAR_FOR:
            return "loop variable";
        case LP_VAR_LOCAL_FUNCTION:
            return "function";
        case LP_VAR_SELF:
            return "self";
        default:
            return "variable";
    }
}

// Optimal string alignment distance, capped.
static int edit_distance(StrView a, StrView b, int cap) {
    const size_t n = a.len, m = b.len;
    if ((n > m ? n - m : m - n) > (size_t)cap) return cap + 1;
    const size_t w = m + 1;
    int *d = xcalloc((n + 1) * w, sizeof *d);
    for (size_t i = 0; i <= n; i++) d[i * w] = (int)i;
    for (size_t j = 0; j <= m; j++) d[j] = (int)j;
    for (size_t i = 1; i <= n; i++) {
        for (size_t j = 1; j <= m; j++) {
            const int cost = a.ptr[i - 1] == b.ptr[j - 1] ? 0 : 1;
            int v = d[(i - 1) * w + j] + 1;
            if (d[i * w + j - 1] + 1 < v) v = d[i * w + j - 1] + 1;
            if (d[(i - 1) * w + j - 1] + cost < v) v = d[(i - 1) * w + j - 1] + cost;
            d[i * w + j] = v;
            if (i > 1 && j > 1 && a.ptr[i - 1] == b.ptr[j - 2] && a.ptr[i - 2] == b.ptr[j - 1] &&
                d[(i - 2) * w + j - 2] + 1 < d[i * w + j])
                d[i * w + j] = d[(i - 2) * w + j - 2] + 1;
        }
    }
    const int r = d[n * w + m];
    free(d);
    return r;
}

typedef struct Suggest {
    StrView name;
    int cap;
    StrView best;
    int best_d;
} Suggest;

static void consider(Suggest *s, StrView c) {
    if (sv_eq(c, s->name) || c.len < 3) return;
    // Case-only differences are a different name in a case-sensitive language, but still a typo.
    const int dist = edit_distance(s->name, c, s->cap);
    if (dist < s->best_d) {
        s->best_d = dist;
        s->best = c;
    }
}

// A known name the unknown global `g` is probably a misspelling of, or "".
static StrView suggest_name(const LuaLspDoc *doc, const LuaNode *g) {
    const StrView name = g->text;
    if (name.len < 3) return sv0();
    Suggest s = {name, name.len <= 5 ? 1 : 2, sv0(), 0};
    s.best_d = s.cap + 1;
    for (size_t i = 0; i < doc->parse->vars.len; i++) {
        const LuaVar *v = doc->parse->vars.items[i];
        if (v->scope_start <= g->start && g->start <= doc_scope_end(doc, v)) consider(&s, v->name);
    }
    size_t *order = strmap_sorted_order(&doc->global_defs);
    for (size_t i = 0; i < strmap_len(&doc->global_defs); i++) consider(&s, strmap_key_at(&doc->global_defs, order[i]));
    free(order);
    size_t count = 0;
    const LuaLspApi *table = LuaLspApiTable(&count);
    for (size_t i = 0; i < count; i++) {
        if (strcmp(table[i].source, "old") == 0 || strchr(table[i].name, '.') || strchr(table[i].name, ':')) continue;
        consider(&s, sv_from_cstr(table[i].name));
    }
    return s.best;
}

typedef struct Diags {
    const LuaLspDoc *doc;
    LuaLspDiagArray *out;
    int cut;
} Diags;

static LuaLspDiag *diag_add(Diags *ds, int a, int b, LuaLspSev sev, const char *code, Str *msg) {
    LuaLspDiag d;
    memset(&d, 0, sizeof d);
    d.range = doc_range(ds->doc, a, a > b ? a : b);
    d.severity = sev;
    d.code = code;
    d.message = *msg;
    *msg = (Str)STR_INIT;
    array_push(ds->out, d);
    return &array_last(ds->out);
}

// Takes `msg` (freed when the lint is dropped).
static LuaLspDiag *lint(Diags *ds, int a, int b, LuaLspSev sev, const char *code, Str *msg) {
    if (a > ds->cut || intmap_has(&ds->doc->ignored_lines, (uint64_t)(int64_t)doc_line_of(ds->doc, a))) {
        str_free(msg);
        return NULL;
    }
    return diag_add(ds, a, b, sev, code, msg);
}

static const LuaNode *ctx_parent(const LuaLspDoc *doc, const void *n) {
    const Ctx *c = doc_ctx(doc, n);
    return c ? c->parent : NULL;
}

// A name tested anywhere (`unpack or table.unpack`, `if setfenv then`, `type(f) == ...`).
static bool is_test(const LuaLspDoc *doc, const LuaNode *g) {
    const LuaNode *child = g;
    const LuaNode *p = ctx_parent(doc, g);
    while (p) {
        if (p->kind == LP_BINARY && (sv_eq_cstr(p->text, "or") || sv_eq_cstr(p->text, "and") || sv_eq_cstr(p->text, "==") ||
                                     sv_eq_cstr(p->text, "~=")))
            return true;
        if (p->kind == LP_UNARY && sv_eq_cstr(p->text, "not")) return true;
        if (p->kind == LP_IF || p->kind == LP_WHILE) return true;
        if (p->kind == LP_CALL && p->a && p->a->kind == LP_NAME && sv_eq_cstr(p->a->text, "type") && p->a != child)
            return true;
        const bool climb = p->kind == LP_PAREN || p->kind == LP_FIELD || p->kind == LP_BINARY ||
                           (p->kind == LP_CALL && p->a == child);
        if (!climb) return false;
        child = p;
        p = ctx_parent(doc, p);
    }
    return false;
}

static void diag_stat_visit(LuaNode *n, const Ctx *c, void *ud) {
    (void)c;
    Diags *ds = ud;
    const LuaLspDoc *doc = ds->doc;
    switch (n->kind) {
        case LP_LOCAL:
        case LP_ASSIGN: {
            const size_t nvars = n->kind == LP_LOCAL ? n->vars.len : n->targets.len;
            const size_t nexp = n->list.len;
            const bool lone_nil = nexp == 1 && n->list.items[0]->kind == LP_NIL;
            if (nexp > 0 && nexp != nvars && !lone_nil && !(nexp < nvars && multi_valued(array_last(&n->list)))) {
                Str m = STR_INIT;
                if (nexp > nvars) {
                    str_appendf(&m, "value assignment: %zu variable%s but %zu values; the extra values are discarded", nvars,
                                nvars == 1 ? "" : "s", nexp);
                    lint(ds, n->list.items[nvars]->start, array_last(&n->list)->end, LUA_LSP_SEV_WARNING,
                         "unbalanced-assignment", &m);
                } else {
                    str_appendf(&m, "value assignment: %zu variables but %zu value%s; the rest are set to nil", nvars, nexp,
                                nexp == 1 ? "" : "s");
                    lint(ds, n->start, array_last(&n->list)->end, LUA_LSP_SEV_WARNING, "unbalanced-assignment", &m);
                }
            }
            if (n->kind == LP_ASSIGN && nvars == nexp) {
                for (size_t i = 0; i < nvars; i++) {
                    const LuaNode *t = n->targets.items[i], *v = n->list.items[i];
                    if (t->kind == LP_NAME && v->kind == LP_NAME && sv_eq(t->text, v->text) && t->var == v->var) {
                        Str m = STR_INIT;
                        str_appendf(&m, "'%.*s' is assigned to itself", (int)t->text.len, t->text.ptr);
                        lint(ds, t->start, v->end, LUA_LSP_SEV_WARNING, "self-assignment", &m);
                    }
                }
            }
            break;
        }
        case LP_TABLE: {
            StrMap seen;  // key -> const LuaTableField *
            strmap_init(&seen, sizeof(const LuaTableField *));
            long long next_index = 1;
            for (size_t fi = 0; fi < n->fields.len; fi++) {
                const LuaTableField *tf = &n->fields.items[fi];
                Str key = STR_INIT;
                int ka = tf->start, kb = tf->start;
                if (tf->kind == LP_FIELD_NAMED) {
                    SA(&key, "s:");
                    SV(&key, tf->name);
                    ka = tf->name_start;
                    kb = tf->name_end;
                } else if (tf->kind == LP_FIELD_KEYED && tf->key && tf->key->kind == LP_STRING) {
                    SA(&key, "s:");
                    SV(&key, tf->key->value);
                    ka = tf->key->start;
                    kb = tf->key->end;
                } else if (tf->kind == LP_FIELD_KEYED && tf->key && tf->key->kind == LP_NUMBER) {
                    const StrView t = tf->key->text;
                    bool digits = t.len > 0;
                    for (size_t k = 0; k < t.len; k++) digits = digits && t.ptr[k] >= '0' && t.ptr[k] <= '9';
                    if (digits && t.len < 15) {
                        char buf[16];
                        memcpy(buf, t.ptr, t.len);
                        buf[t.len] = '\0';
                        str_appendf(&key, "n:%lld", strtoll(buf, NULL, 10));
                    }
                    ka = tf->key->start;
                    kb = tf->key->end;
                } else if (tf->kind == LP_FIELD_POSITIONAL) {
                    next_index++;
                    str_free(&key);
                    continue;  // positional keys only collide with explicit ones; track but never report
                }
                if (key.len == 0) {
                    str_free(&key);
                    continue;
                }
                const LuaTableField *const *first = strmap_get(&seen, str_view(&key));
                if (first) {
                    Str m = STR_INIT;
                    SA(&m, "duplicate key ");
                    SV(&m, doc_slice(doc, ka, kb));
                    str_appendf(&m, " in table (first on line %d)", doc_line_of(doc, (*first)->start) + 1);
                    lint(ds, ka, kb, LUA_LSP_SEV_WARNING, "duplicate-key", &m);
                } else {
                    bool added = false;
                    *(const LuaTableField **)strmap_put(&seen, str_view(&key), &added) = tf;
                }
                str_free(&key);
            }
            (void)next_index;
            strmap_free(&seen);
            break;
        }
        case LP_CALL: {
            // string.format("...", args) and ("..."):format(args)
            const LuaNode *fmt = NULL;
            size_t first_arg = 0;
            if (!n->method && n->a && n->a->kind == LP_FIELD && sv_eq_cstr(n->a->text, "format") && n->a->a &&
                n->a->a->kind == LP_NAME && !n->a->a->var && sv_eq_cstr(n->a->a->text, "string") && n->list.len) {
                fmt = n->list.items[0];
                first_arg = 1;
            } else if (n->method && sv_eq_cstr(n->text, "format") && n->a &&
                       (n->a->kind == LP_STRING ||
                        (n->a->kind == LP_PAREN && n->a->a && n->a->a->kind == LP_STRING))) {
                fmt = n->a->kind == LP_STRING ? n->a : n->a->a;
                first_arg = 0;
            }
            if (fmt && fmt->kind == LP_STRING) {
                bool ok = true;
                const int want = format_specifiers(fmt->value, &ok);
                const int have = (int)(n->list.len - first_arg);
                const bool open_ended = have > 0 && multi_valued(array_last(&n->list));
                if (ok && (have > want || (have < want && !open_ended))) {
                    Str m = STR_INIT;
                    str_appendf(&m, "format string takes %d argument%s but is given %d", want, want == 1 ? "" : "s", have);
                    lint(ds, n->start, n->end, LUA_LSP_SEV_WARNING, "format-arguments", &m);
                }
            }
            break;
        }
        default:
            break;
    }
}

static void diag_block(const LuaBlock *b, LuaNode *owner, const char *what, void *ud) {
    Diags *ds = ud;
    // Unreachable: anything after break/goto/return in the same block.
    for (size_t i = 0; i + 1 < b->stats.len; i++) {
        const LuaNode *s = b->stats.items[i];
        if (s->kind != LP_BREAK && s->kind != LP_GOTO && s->kind != LP_RETURN) continue;
        size_t j = i + 1;
        while (j < b->stats.len && (b->stats.items[j]->kind == LP_EMPTY || b->stats.items[j]->kind == LP_LABEL)) {
            if (b->stats.items[j]->kind == LP_LABEL) {
                j = b->stats.len;  // a label makes what follows reachable
                break;
            }
            j++;
        }
        if (j < b->stats.len) {
            Str m = str_from_cstr("unreachable code");
            LuaLspDiag *d = lint(ds, b->stats.items[j]->start, array_last(&b->stats)->end, LUA_LSP_SEV_WARNING,
                                 "unreachable-code", &m);
            if (d) d->unnecessary = true;
        }
        break;
    }
    // Empty branches (a comment inside counts as content: `-- nothing to do`).
    if (owner && b->stats.len == 0 &&
        (strcmp(what, "if") == 0 || strcmp(what, "elseif") == 0 || strcmp(what, "else") == 0 || strcmp(what, "do") == 0)) {
        int a = owner->start, e = owner->end;
        if (owner->kind == LP_IF) {
            for (size_t i = 0; i < owner->clauses.len; i++) {
                if (&owner->clauses.items[i].body != b) continue;
                a = owner->clauses.items[i].kw;
                e = i + 1 < owner->clauses.len ? owner->clauses.items[i + 1].kw : owner->end;
            }
        }
        if (!block_has_comment(ds->doc, a, e)) {
            Str m = STR_INIT;
            str_appendf(&m, "empty %s block", what);
            lint(ds, a, a + (int)strlen(what), LUA_LSP_SEV_INFORMATION, "empty-block", &m);
        }
    }
}

typedef struct LabelScan {
    StrMap gotos;  // "<func ptr>\x01name" -> present
    ARRAY(const LuaNode *) labels;
    ARRAY(const LuaFuncBody *) label_funcs;
} LabelScan;

static void goto_key(Str *k, const LuaFuncBody *f, StrView name) {
    str_appendf(k, "%p", (const void *)f);
    str_push(k, '\x01');
    SV(k, name);
}

static void label_visit(LuaNode *n, const Ctx *c, void *ud) {
    LabelScan *ls = ud;
    if (n->kind == LP_GOTO) {
        Str k = STR_INIT;
        goto_key(&k, c->func, n->text);
        bool added = false;
        strmap_put(&ls->gotos, str_view(&k), &added);
        str_free(&k);
    }
    if (n->kind == LP_LABEL) {
        array_push(&ls->labels, n);
        array_push(&ls->label_funcs, c->func);
    }
}

static int diag_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const LuaLspDiag *x = a, *y = b;
    if (x->range.line != y->range.line) return x->range.line < y->range.line ? -1 : 1;
    return x->range.col < y->range.col ? -1 : x->range.col > y->range.col ? 1 : 0;
}

static void str_msg_q(Str *m, const char *pre, StrView name, const char *post) {
    SA(m, pre);
    SV(m, name);
    SA(m, post);
}

void lua_lsp_diagnostics(const LuaLspDoc *doc, LuaLspDiagArray *outp) {
    LuaLspDiagArray out = ARRAY_INIT;
    const LuaParseResult *pr = doc->parse;
    Diags ds = {doc, &out, 0};
    if (pr->errors.len) {
        const LuaParseError *e = &pr->errors.items[0];
        int a = e->start, b = e->end;
        if (e->line <= 0 && pr->first_error_offset >= 0) a = b = pr->first_error_offset;
        if (b <= a && a < (int)doc->text.len) b = a + 1;
        Str m = str_from(e->message);
        diag_add(&ds, a, b, LUA_LSP_SEV_ERROR, e->code.len == 0 ? "syntax-error" : e->code.ptr, &m);
    }
    if (doc->ignore_all) goto done;
    const bool broken = pr->has_error;
    ds.cut = broken && pr->first_error_offset >= 0 ? pr->first_error_offset : (int)doc->text.len;

    // -- variables --
    for (size_t vi = 0; vi < pr->vars.len; vi++) {
        const LuaVar *v = pr->vars.items[vi];
        if (broken) break;  // a repaired tree loses uses: no unused-* on it
        if (v->name.len == 0 || v->name.ptr[0] == '_' || v->kind == LP_VAR_SELF || v->attrib == LP_ATTRIB_CLOSE) continue;
        const bool read = v->reads.len != 0;
        if (!read && v->writes.len == 0) {
            if (v->kind == LP_VAR_PARAM) {
                // A callback, a method or a table's function implements an interface: its
                // parameters are dictated by the caller. Only a plain local or global function
                // is reported, and only for an argument it could drop (none after it is used).
                const LuaNode *d = v->decl;
                bool own_signature = false;
                if (d && d->kind == LP_LOCAL_FUNCTION) own_signature = true;
                if (d && d->kind == LP_FUNCTION_STAT && d->targets.len == 1) own_signature = true;
                if (d && d->kind == LP_FUNCTION) {
                    const Ctx *c = doc_ctx(doc, d);
                    own_signature = c && c->parent && c->parent->kind == LP_LOCAL;
                }
                if (!own_signature) continue;
                const LuaFuncBody *f = NULL;
                if (d && d->func) f = d->func;
                bool later_used = false;
                if (f) {
                    bool after = false;
                    for (size_t k = 0; k < f->params.len; k++) {
                        const LuaVar *p = f->params.items[k];
                        if (p == v) {
                            after = true;
                            continue;
                        }
                        if (after && (p->reads.len || p->writes.len)) later_used = true;
                    }
                    if (f->vararg) {
                        // `...` used after it: the argument is positional padding.
                        const int a = f->open_paren, b = f->end_kw;
                        const StrView body = doc_slice(doc, a, b);
                        const int from = f->close_paren - a;
                        if (sv_find(body, SV_LIT("..."), (size_t)(int64_t)from) != SV_NPOS && from >= 0) later_used = true;
                    }
                }
                if (later_used) continue;
                Str m = STR_INIT;
                str_msg_q(&m, "unused argument '", v->name, "'");
                LuaLspDiag *d2 = lint(&ds, v->start, v->end, LUA_LSP_SEV_HINT, "unused-argument", &m);
                if (d2) d2->unnecessary = true;
                continue;
            }
            const bool loop = v->kind == LP_VAR_FOR;
            Str m = STR_INIT;
            SA(&m, "unused ");
            SA(&m, var_what(v));
            str_msg_q(&m, " '", v->name, "'");
            LuaLspDiag *d2 = lint(&ds, v->start, v->end, loop ? LUA_LSP_SEV_HINT : LUA_LSP_SEV_WARNING,
                                  loop ? "unused-loop-variable" : "unused-local", &m);
            if (d2) d2->unnecessary = true;
            continue;
        }
        if (!read && v->writes.len && v->kind != LP_VAR_PARAM) {
            Str m = STR_INIT;
            SA(&m, var_what(v));
            str_msg_q(&m, " '", v->name, "' is assigned but never read");
            lint(&ds, v->start, v->end, LUA_LSP_SEV_WARNING, "unused-value", &m);
        }
    }
    for (size_t vi = 0; vi < pr->vars.len; vi++) {
        const LuaVar *v = pr->vars.items[vi];
        const LuaVar *s = v->shadows;
        if (!s || v->name.len == 0 || v->name.ptr[0] == '_' || v->kind == LP_VAR_SELF) continue;
        // `local x = x or default`, `local print = print`: deliberate.
        bool reads_outer = false;
        if (v->kind == LP_VAR_LOCAL && v->decl) {
            for (size_t k = 0; k < s->reads.len; k++) {
                const LuaNode *r = s->reads.items[k];
                if (r->start >= v->decl->start && r->start < v->scope_start) reads_outer = true;
            }
        }
        if (reads_outer) continue;
        if (s->owner != v->owner) continue;  // a parameter or local over an outer function's name: ordinary
        const Ctx *vc = v->decl ? doc_ctx(doc, v->decl) : NULL;
        const Ctx *sc = s->decl ? doc_ctx(doc, s->decl) : NULL;
        const bool same_scope = s->owner == v->owner && v->decl && s->decl && v->decl->kind != LP_FUNCTION && vc && sc &&
                                vc->parent == sc->parent && s->kind == LP_VAR_LOCAL && v->kind == LP_VAR_LOCAL;
        const int sl = doc_line_of(doc, s->start) + 1;
        Str m = STR_INIT;
        SA(&m, same_scope ? "redefinition of " : "shadowing ");
        SA(&m, var_what(s));
        str_msg_q(&m, " '", s->name, "'");
        str_appendf(&m, " from line %d", sl);
        lint(&ds, v->start, v->end, same_scope ? LUA_LSP_SEV_HINT : LUA_LSP_SEV_INFORMATION,
             same_scope ? "redefined-local" : "shadowed-local", &m);
    }

    // -- globals --
    if (!broken) {
        bool env_tricks = false;
        for (size_t i = 0; i < pr->globals.len; i++) {
            const LuaNode *g = pr->globals.items[i];
            if (g->custom_env || sv_eq_cstr(g->text, "setfenv") || sv_eq_cstr(g->text, "module") ||
                sv_eq_cstr(g->text, "_ENV") || sv_eq_cstr(g->text, "getfenv"))
                env_tricks = true;
        }
        for (size_t i = 0; i < pr->vars.len; i++) {
            if (sv_eq_cstr(pr->vars.items[i]->name, "_ENV")) env_tricks = true;
        }
        const StrView text = str_view(&doc->text);
        if (sv_find(text, SV_LIT("setmetatable(_G"), 0) != SV_NPOS || sv_find(text, SV_LIT("setmetatable (_G"), 0) != SV_NPOS)
            env_tricks = true;
        // An unknown global is only reported when it looks like a typo of a name that is
        // known here: a global read can come from any file or host this server cannot see.
        StrMap suggestion;  // name -> StrView ("" = no suggestion)
        strmap_init(&suggestion, sizeof(StrView));
        for (size_t i = 0; i < pr->globals.len; i++) {
            const LuaNode *g = pr->globals.items[i];
            if (env_tricks || g->is_write || g->custom_env) continue;
            if (is_known_global(g->text) || global_def(doc, g->text) || strmap_has(&doc->luacheck_globals, g->text) ||
                find_api(g->text))
                continue;
            StrView *sg = strmap_get(&suggestion, g->text);
            if (!sg) {
                bool added = false;
                const StrView best = suggest_name(doc, g);
                sg = strmap_put(&suggestion, g->text, &added);
                *sg = best;
            }
            if (sg->len == 0) continue;
            Str m = STR_INIT;
            str_msg_q(&m, "undefined global '", g->text, "'; did you mean '");
            SV(&m, *sg);
            SA(&m, "'?");
            lint(&ds, g->name_start, g->name_end, LUA_LSP_SEV_WARNING, "undefined-global", &m);
        }
        strmap_free(&suggestion);
        // Names from other Lua versions, unless guarded (`table.unpack or unpack`) or the file
        // checks which Lua it runs on.
        const bool version_aware = sv_find(text, SV_LIT("_VERSION"), 0) != SV_NPOS || sv_find(text, SV_LIT("jit"), 0) != SV_NPOS;
        // A name tested anywhere (`unpack or table.unpack`, `if setfenv then`, `type(f) == ...`)
        // marks the file as written for several versions: none of its uses is reported.
        StrMap tested;
        strmap_init(&tested, 1);
        for (size_t i = 0; i < pr->globals.len; i++) {
            const LuaNode *g = pr->globals.items[i];
            if (!g->is_write && find_api(g->text) && is_test(doc, g)) {
                bool added = false;
                strmap_put(&tested, g->text, &added);
            }
        }
        for (size_t i = 0; i < pr->globals.len; i++) {
            const LuaNode *g = pr->globals.items[i];
            if (g->is_write || g->custom_env || global_def(doc, g->text) || strmap_has(&tested, g->text)) continue;
            const LuaLspApi *old = find_api(g->text);
            if (!old || strcmp(old->source, "old") != 0) continue;
            if (version_aware) continue;
            Str m = STR_INIT;
            str_msg_q(&m, "'", g->text, "' is not in Lua 5.4 (");
            SA(&m, old->doc);
            SA(&m, ")");
            LuaLspDiag *d = lint(&ds, g->name_start, g->name_end, LUA_LSP_SEV_INFORMATION, "deprecated-global", &m);
            if (d) d->deprecated = true;
        }
        strmap_free(&tested);
        // Setting a global in a module (a file that returns its table).
        bool is_module = false;
        if (pr->chunk.stats.len && array_last(&pr->chunk.stats)->kind == LP_RETURN &&
            array_last(&pr->chunk.stats)->list.len == 1) {
            const LuaNode *r = array_last(&pr->chunk.stats)->list.items[0];
            if (r->kind == LP_TABLE) is_module = true;
            if (r->kind == LP_NAME && r->var) {
                const LuaNode *init = initializer_of(r->var);
                is_module = init && init->kind == LP_TABLE;
            }
        }
        if (is_module) {
            for (size_t i = 0; i < pr->globals.len; i++) {
                const LuaNode *g = pr->globals.items[i];
                if (!g->is_write || g->custom_env || is_known_global(g->text) || strmap_has(&doc->luacheck_globals, g->text))
                    continue;
                const Ctx *c = doc_ctx(doc, g);
                if (c && c->func) continue;  // inside a function: maybe on purpose
                Str m = STR_INIT;
                str_msg_q(&m, "setting global '", g->text, "' in a module (did you mean `local ");
                SV(&m, g->text);
                SA(&m, "`?)");
                lint(&ds, g->name_start, g->name_end, LUA_LSP_SEV_WARNING, "global-in-module", &m);
            }
        }
    }

    // -- statements and expressions --
    walk_root(&pr->chunk, diag_stat_visit, &ds);
    for_each_block(&pr->chunk, diag_block, &ds);

    // Unused labels: no goto names them in the same function.
    {
        LabelScan ls;
        memset(&ls, 0, sizeof ls);
        strmap_init(&ls.gotos, 1);
        walk_root(&pr->chunk, label_visit, &ls);
        if (!broken) {
            for (size_t i = 0; i < ls.labels.len; i++) {
                const LuaNode *l = ls.labels.items[i];
                Str k = STR_INIT;
                goto_key(&k, ls.label_funcs.items[i], l->text);
                const bool used = strmap_has(&ls.gotos, str_view(&k));
                str_free(&k);
                if (used) continue;
                Str m = STR_INIT;
                str_msg_q(&m, "unused label '", l->text, "'");
                LuaLspDiag *d = lint(&ds, l->name_start, l->name_end, LUA_LSP_SEV_HINT, "unused-label", &m);
                if (d) d->unnecessary = true;
            }
        }
        strmap_free(&ls.gotos);
        array_free(&ls.labels);
        array_free(&ls.label_funcs);
    }

    sort_stable(out.items, out.len, sizeof *out.items, diag_cmp, NULL);
done:
    for (size_t i = 0; i < out.len; i++) array_push(outp, out.items[i]);
    array_free(&out);
}

void lua_lsp_diags_free(LuaLspDiagArray *a) {
    for (size_t i = 0; i < a->len; i++) str_free(&a->items[i].message);
    array_free(a);
}

void lua_lsp_format_diagnostic(Str *out, StrView path, const LuaLspDiag *d) {
    const char *sev = d->severity == LUA_LSP_SEV_ERROR         ? "error"
                      : d->severity == LUA_LSP_SEV_WARNING     ? "warning"
                      : d->severity == LUA_LSP_SEV_INFORMATION ? "info"
                                                               : "hint";
    SV(out, path);
    str_appendf(out, ":%d:%d: %s: ", d->range.line + 1, d->range.col + 1, sev);
    SV(out, str_view(&d->message));
    SA(out, " [");
    SA(out, d->code);
    SA(out, "]");
}

bool lua_lsp_diagnostic_fails(const LuaLspDiag *d) {
    return d->severity == LUA_LSP_SEV_ERROR || d->severity == LUA_LSP_SEV_WARNING;
}

// ---- hover / completion / signatures ---------------------------------------------------------------------------

static void api_signature_label(Str *out, const LuaLspApi *a) {
    StrView sig = sv_from_cstr(a->signature);
    const size_t arrow = sv_find(sig, SV_LIT(" -> "), 0);
    if (arrow != SV_NPOS) sig = sub(sig, 0, arrow);
    SA(out, a->name);
    SV(out, sig);
}

static void api_hover(Str *out, const LuaLspApi *a) {
    SA(out, "```lua\n");
    if (strcmp(a->kind, "function") == 0) {
        SA(out, "function ");
        SA(out, a->name);
        SA(out, a->signature[0] ? a->signature : "(...)");
    } else if (strcmp(a->kind, "table") == 0) {
        SA(out, a->name);
        SA(out, ": table");
    } else {
        SA(out, a->name);
        SA(out, ": ");
        SA(out, a->kind);
    }
    SA(out, "\n```");
    if (strcmp(a->source, "old") == 0) {
        SA(out, "\n\nNot in Lua 5.4: ");
        SA(out, a->doc);
        return;
    }
    if (a->doc[0]) {
        SA(out, "\n\n");
        SA(out, a->doc);
    }
    if (strcmp(a->source, "std") == 0) SA(out, "\n\n*Lua 5.4 standard library*");
}

static size_t first_not_of_space_tab(StrView l) {
    for (size_t i = 0; i < l.len; i++) {
        if (l.ptr[i] != ' ' && l.ptr[i] != '\t') return i;
    }
    return SV_NPOS;
}

// The `--` comments directly above a line, as markdown. Appends.
static void doc_comment_above(Str *out, const LuaLspDoc *doc, int line) {
    ARRAY(StrView) got = ARRAY_INIT;
    int want = line - 1;
    const LuaCommentList *cs = &doc->parse->comments;
    for (size_t k = cs->len; k-- > 0;) {
        int cl = 0, cc = 0, el = 0, ec = 0;
        doc_pos(doc, cs->items[k].start, &cl, &cc);
        doc_pos(doc, cs->items[k].end, &el, &ec);
        if (el > want) continue;
        if (el < want) break;
        // Only a comment alone on its line.
        const StrView l = doc->lines.items[cl];
        if (first_not_of_space_tab(l) != (size_t)cc) break;
        StrView body = doc_slice(doc, cs->items[k].start, cs->items[k].end);
        if (cs->items[k].block) {
            const size_t open = sv_find_char(body, '[', 3);
            size_t close = SV_NPOS;
            {
                // rfind(']', pos): the last ']' at or before pos
                const size_t pos = body.len >= 2 ? body.len - 2 : 0;
                for (size_t i = (pos < body.len ? pos + 1 : body.len); i-- > 0;) {
                    if (body.ptr[i] == ']') {
                        close = i;
                        break;
                    }
                }
            }
            if (open != SV_NPOS && close != SV_NPOS && close > open) {
                const size_t s = sv_find_char(body, '[', open + 1);
                body = sub(body, s + 1, close - s - 1);
                while (body.len && body.ptr[body.len - 1] == '=') body.len--;
            }
            array_push(&got, body);
        } else {
            size_t i = 0;
            while (i < body.len && body.ptr[i] == '-') i++;
            if (i < body.len && body.ptr[i] == ' ') i++;
            array_push(&got, sub(body, i, SV_NPOS));
        }
        want = cl - 1;
    }
    const size_t before = out->len;
    for (size_t k = got.len; k-- > 0;) {
        const StrView s = got.items[k];
        if (sv_find(s, SV_LIT("luacheck:"), 0) != SV_NPOS) continue;
        if (out->len > before) str_push(out, '\n');
        SV(out, s);
    }
    array_free(&got);
}

// ---- types from LuaCATS stubs ------------------------------------------------------------------------------------
//
// Just enough inference for a native module: `require` gives the stub's
// module table, `m.Class(...)` an instance of the class, a function or
// method call what its first `---@return` names, `.field` its `---@field`
// type. A local takes the type of its initializer; nothing else is tracked
// (parameters, reassignments, loops stay unknown).

typedef enum LuaTypeKind { LT_NONE, LT_VALUE, LT_CLASS_TABLE, LT_ENUM_TABLE, LT_ENUM_VALUE, LT_FUNC } LuaTypeKind;

typedef struct LuaType {
    LuaTypeKind k;
    const LmModule *mod;
    StrView name;    // Value: its type; ClassTable / EnumTable / EnumValue: the class or enum
    StrView member;  // EnumValue: the member's name
    const LmFunc *fn;
} LuaType;

static LuaType no_type(void) {
    LuaType t;
    memset(&t, 0, sizeof t);
    return t;
}

static bool module_defines(const LmModule *m, StrView type) {
    return m && (lua_meta_has_members(m, type) || lua_meta_class(m, type) || lua_meta_enum(m, type));
}

// The loaded stub that defines `type`, `hint`'s first.
static const LmModule *stub_defining(const LuaLspDoc *doc, const LmModule *hint, StrView type) {
    if (module_defines(hint, type)) return hint;
    const LmModule *found = NULL;
    size_t *order = modules_in_order(doc);
    for (size_t i = 0; i < strmap_len(&doc->modules); i++) {
        const LmModule *m = *(LmModule **)strmap_value_at(&doc->modules, order[i]);
        if (module_defines(m, type)) {
            found = m;
            break;
        }
    }
    free(order);
    return found;
}

static LuaType value_of_type(const LuaLspDoc *doc, const LmModule *hint, StrView type) {
    LuaType t = no_type();
    const StrView cls = lua_meta_class_of_type_view(type);
    if (cls.len == 0) return t;
    t.mod = stub_defining(doc, hint, cls);
    if (!t.mod) return t;
    t.k = LT_VALUE;
    t.name = cls;
    return t;
}

static LuaType module_type(const LuaLspDoc *doc, StrView name) {
    LuaType t = no_type();
    const LmModule *m = doc_module(doc, name);
    if (!m || m->root_type.len == 0) return t;
    t.k = LT_VALUE;
    t.mod = m;
    t.name = m->root_type;
    return t;
}

static const LmMember *meta_member(const LuaType *base, StrView name) {
    if ((base->k != LT_VALUE && base->k != LT_CLASS_TABLE) || !base->mod) return NULL;
    return lua_meta_member(base->mod, base->name, name);
}

static LuaType member_of(const LuaLspDoc *doc, const LuaType *base, StrView name) {
    LuaType t = no_type();
    if (base->k == LT_ENUM_TABLE) {
        const LmEnum *e = lua_meta_enum(base->mod, base->name);
        if (!e) return t;
        for (size_t i = 0; i < e->members.len; i++) {
            if (!sv_eq(e->members.items[i].name, name)) continue;
            t.k = LT_ENUM_VALUE;
            t.mod = base->mod;
            t.name = base->name;
            t.member = name;
            return t;
        }
        return t;
    }
    const LmMember *m = meta_member(base, name);
    if (!m) return t;
    t.mod = base->mod;
    switch (m->kind) {
        case LM_MEMBER_FUNCTION:
            t.k = LT_FUNC;
            t.fn = m->func;
            t.name = name;
            return t;
        case LM_MEMBER_FIELD:
            return value_of_type(doc, base->mod, m->type);
        case LM_MEMBER_CLASS:
            t.k = LT_CLASS_TABLE;
            t.mod = stub_defining(doc, base->mod, m->type);
            t.name = m->type;
            return t.mod ? t : no_type();
        case LM_MEMBER_ENUM:
            t.k = LT_ENUM_TABLE;
            t.mod = stub_defining(doc, base->mod, m->type);
            t.name = m->type;
            return t.mod && lua_meta_enum(t.mod, m->type) ? t : no_type();
    }
    return no_type();
}

// What calling a value of type `callee` gives.
static LuaType return_of(const LuaLspDoc *doc, const LuaType *callee) {
    if (callee->k == LT_FUNC && callee->fn) {
        if (callee->fn->returns.len == 0) return no_type();
        return value_of_type(doc, callee->mod, callee->fn->returns.items[0].type);
    }
    if (callee->k == LT_CLASS_TABLE) {
        const LmClass *c = lua_meta_class(callee->mod, callee->name);
        if (c && c->overloads.len) {
            Str r = STR_INIT;
            lua_meta_fun_return(&r, c->overloads.items[0]);
            // The type text is built here: keep it (and so the class named in it) with the document.
            const StrView kept = doc_intern(doc, str_view(&r));
            str_free(&r);
            if (kept.len) return value_of_type(doc, callee->mod, kept);
        }
        LuaType t = *callee;
        t.k = LT_VALUE;
        return t;
    }
    return no_type();
}

static LuaType expr_type(const LuaLspDoc *doc, const LuaNode *e, int depth);

static LuaType var_type(const LuaLspDoc *doc, const LuaVar *v, int depth) {
    if (!v || depth > 32) return no_type();
    return expr_type(doc, initializer_of(v), depth + 1);
}

static LuaType global_type(const LuaLspDoc *doc, StrView name, int depth) {
    LuaNode *const *def = global_def(doc, name);
    if (!def || depth > 32) return no_type();
    const LuaNode *stat = ctx_parent(doc, *def);
    if (!stat || stat->kind != LP_ASSIGN) return no_type();
    for (size_t i = 0; i < stat->targets.len && i < stat->list.len; i++) {
        if (stat->targets.items[i] == *def) return expr_type(doc, stat->list.items[i], depth + 1);
    }
    return no_type();
}

static LuaType expr_type(const LuaLspDoc *doc, const LuaNode *e, int depth) {
    if (!e || depth > 32 || strmap_len(&doc->modules) == 0) return no_type();
    switch (e->kind) {
        case LP_PAREN:
            return expr_type(doc, e->a, depth + 1);
        case LP_NAME:
            return e->var ? var_type(doc, e->var, depth + 1) : e->custom_env ? no_type() : global_type(doc, e->text, depth + 1);
        case LP_FIELD: {
            const LuaType b = expr_type(doc, e->a, depth + 1);
            return member_of(doc, &b, e->text);
        }
        case LP_INDEX:
            if (e->b && e->b->kind == LP_STRING) {
                const LuaType b = expr_type(doc, e->a, depth + 1);
                return member_of(doc, &b, e->b->value);
            }
            return no_type();
        case LP_CALL:
            if (e->method) {
                const LuaType b = expr_type(doc, e->a, depth + 1);
                const LuaType m = member_of(doc, &b, e->text);
                return return_of(doc, &m);
            }
            if (e->a && e->a->kind == LP_NAME && !e->a->var && sv_eq_cstr(e->a->text, "require") && e->list.len &&
                e->list.items[0]->kind == LP_STRING)
                return module_type(doc, e->list.items[0]->value);
            {
                const LuaType c = expr_type(doc, e->a, depth + 1);
                return return_of(doc, &c);
            }
        default:
            return no_type();
    }
}

static void type_label(Str *out, const LuaType *t) {
    switch (t->k) {
        case LT_VALUE:
            SV(out, t->name);
            return;
        case LT_CLASS_TABLE:
            SA(out, "class ");
            SV(out, t->name);
            return;
        case LT_ENUM_TABLE:
            SA(out, "enum ");
            SV(out, t->name);
            return;
        case LT_ENUM_VALUE:
            SV(out, t->name);
            return;
        case LT_FUNC:
            if (t->fn) {
                SA(out, "function ");
                lua_meta_signature(out, t->fn, sv0());
            } else {
                SA(out, "function");
            }
            return;
        default:
            return;
    }
}

// Hover markdown for what `t` is, "" when the stubs say nothing. Appends.
static void type_hover(Str *out, const LuaType *t) {
    switch (t->k) {
        case LT_FUNC:
            lua_meta_func_hover(out, t->mod, t->fn, sv0());
            return;
        case LT_CLASS_TABLE: {
            const LmClass *c = lua_meta_class(t->mod, t->name);
            if (c) {
                lua_meta_class_hover(out, t->mod, c);
            } else {
                SA(out, "```lua\nclass ");
                SV(out, t->name);
                SA(out, "\n```");
            }
            return;
        }
        case LT_ENUM_TABLE: {
            const LmEnum *e = lua_meta_enum(t->mod, t->name);
            if (e) lua_meta_enum_hover(out, t->mod, e);
            return;
        }
        case LT_ENUM_VALUE: {
            const LmEnum *e = lua_meta_enum(t->mod, t->name);
            if (e) {
                StrView value = sv0();
                for (size_t i = 0; i < e->members.len; i++) {
                    if (sv_eq(e->members.items[i].name, t->member)) value = e->members.items[i].value;
                }
                SA(out, "```lua\n");
                SV(out, t->name);
                str_push(out, '.');
                SV(out, t->member);
                if (value.len) {
                    SA(out, " = ");
                    SV(out, value);
                }
                SA(out, "\n```");
                if (e->doc.len) {
                    SA(out, "\n\n");
                    SV(out, e->doc);
                }
                SA(out, "\n\n*member of enum `");
                SV(out, t->name);
                SA(out, "`*");
            }
            return;
        }
        default:
            return;
    }
}

// Hover markdown for `base.name` / `base:name`, "" when the stubs say nothing. Appends.
static void member_type_hover(Str *out, const LuaLspDoc *doc, const LuaType *base, StrView name) {
    const LmMember *m = meta_member(base, name);
    if (m && m->kind == LM_MEMBER_FIELD) {
        SA(out, "```lua\n(field) ");
        SV(out, base->name);
        str_push(out, '.');
        SV(out, name);
        if (m->type.len) {
            SA(out, ": ");
            SV(out, m->type);
        }
        SA(out, "\n```");
        if (m->doc.len) {
            SA(out, "\n\n");
            SV(out, m->doc);
        }
        return;
    }
    const LuaType t = member_of(doc, base, name);
    type_hover(out, &t);
}

typedef struct Candidate {
    const LmModule *mod;
    const LmFunc *func;
    int uses;
} Candidate;

static int candidate_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const Candidate *x = a, *y = b;
    return x->uses > y->uses ? -1 : x->uses < y->uses ? 1 : 0;
}

// How often the file names the class: `.Dual` (a constructor or static call through the module table).
static int owner_uses(const LuaLspDoc *doc, StrView owner) {
    const size_t dot = sv_rfind_char(owner, '.');
    Str tail = STR_INIT;
    str_push(&tail, '.');
    SV(&tail, sub(owner, dot == SV_NPOS ? 0 : dot + 1, SV_NPOS));
    const StrView text = str_view(&doc->text);
    int n = 0;
    for (size_t at = sv_find(text, str_view(&tail), 0); at != SV_NPOS; at = sv_find(text, str_view(&tail), at + 1)) {
        const size_t end = at + tail.len;
        if (end >= text.len || !(isalnum((unsigned char)text.ptr[end]) || text.ptr[end] == '_')) n++;
    }
    str_free(&tail);
    return n;
}

// Hover markdown for `x:name` when x's type is unknown (a parameter, a function's result): the stubs' methods
// named `name`. The one of the class this file mentions most is shown in full (an autodiff script calling
// `m.Dual(...)` means Dual:multiply, not Expr:multiply); the other classes defining it are listed. Appends.
static void stub_method_by_name(Str *out, const LuaLspDoc *doc, StrView name) {
    ARRAY(Candidate) found = ARRAY_INIT;
    size_t *order = modules_in_order(doc);
    for (size_t mi = 0; mi < strmap_len(&doc->modules); mi++) {
        const LmModule *m = *(LmModule **)strmap_value_at(&doc->modules, order[mi]);
        if (!m) continue;
        for (size_t fi = 0; fi < m->funcs.len; fi++) {
            const LmFunc *f = m->funcs.items[fi];
            if (!f->method || !sv_eq(f->name, name)) continue;
            bool dup = false;
            for (size_t k = 0; k < found.len; k++) dup = dup || sv_eq(found.items[k].func->owner, f->owner);
            if (dup) continue;
            const Candidate c = {m, f, owner_uses(doc, f->owner)};
            array_push(&found, c);
        }
    }
    free(order);
    if (found.len) {
        sort_stable(found.items, found.len, sizeof *found.items, candidate_cmp, NULL);
        lua_meta_func_hover(out, found.items[0].mod, found.items[0].func, sv0());
        if (found.len > 1) {
            SA(out, "\n\n*The receiver's type is unknown here; `");
            SV(out, name);
            SA(out, "` is also a method of ");
            const size_t shown = found.len < 9 ? found.len : 9;
            for (size_t i = 1; i < shown; i++) {
                SA(out, i > 1 ? ", `" : "`");
                SV(out, found.items[i].func->owner);
                SA(out, "`");
            }
            if (found.len > shown) str_appendf(out, " and %zu more", found.len - shown);
            SA(out, ".*");
        }
    }
    array_free(&found);
}

// ---- receiver chains in text (completion and signature help on a half-typed line) ----------------------------

// The start of the expression `a.b:c(x)(y).d` that ends at offset `end` (exclusive), or -1. No spaces between
// links; the arguments of calls may hold anything but unbalanced parentheses.
static int chain_start(StrView t, int end, int floor) {
    int i = end;
    while (i > floor) {
        if (t.ptr[i - 1] == ')') {
            int depth = 0, j = i - 1;
            for (; j >= floor; j--) {
                const char c = t.ptr[j];
                if (c == ')') {
                    depth++;
                } else if (c == '(' && --depth == 0) {
                    break;
                }
            }
            if (j < floor) return -1;
            i = j;
            if (i > floor && (t.ptr[i - 1] == ')' || is_word_char(t.ptr[i - 1]))) continue;
            return -1;  // a parenthesised expression
        }
        int s = i;
        while (s > floor && is_word_char(t.ptr[s - 1])) s--;
        if (s == i || !is_ident_start(t.ptr[s])) return -1;
        i = s;
        if (i - 1 > floor && (t.ptr[i - 1] == '.' || t.ptr[i - 1] == ':') && t.ptr[i - 2] != '.') {
            i--;
            continue;
        }
        return i;
    }
    return -1;
}

// Past the parenthesised arguments starting at `open` ('('), or -1.
static int skip_args(StrView t, int open, int end) {
    int depth = 0;
    for (int i = open; i < end; i++) {
        const char c = t.ptr[i];
        if (c == '"' || c == '\'') {
            for (i++; i < end && t.ptr[i] != c; i++) {
                if (t.ptr[i] == '\\') i++;
            }
            continue;
        }
        if (c == '(') {
            depth++;
        } else if (c == ')' && --depth == 0) {
            return i + 1;
        }
    }
    return -1;
}

static const LuaVar *visible_var(const LuaLspDoc *doc, StrView name, int off) {
    const LuaVar *best = NULL;
    for (size_t i = 0; i < doc->parse->vars.len; i++) {
        const LuaVar *v = doc->parse->vars.items[i];
        if (sv_eq(v->name, name) && v->scope_start <= off && off <= doc_scope_end(doc, v) && (!best || v->start > best->start))
            best = v;
    }
    return best;
}

// The type of the chain text[a, b) as seen at offset `at`. `last_colon` (optional): whether its last link is `:`.
static LuaType chain_type(const LuaLspDoc *doc, int a, int b, int at, bool *last_colon) {
    const StrView t = str_view(&doc->text);
    if (last_colon) *last_colon = false;
    int i = a;
    while (i < b && is_word_char(t.ptr[i])) i++;
    const StrView root = sub(t, (size_t)a, (size_t)(i - a));
    LuaType cur = no_type();
    const LuaVar *v = NULL;
    if (sv_eq_cstr(root, "require") && i < b && t.ptr[i] == '(') {
        const int close = skip_args(t, i, b);
        if (close < 0) return no_type();
        const StrView arg = trim(sub(t, (size_t)(i + 1), (size_t)(close - i - 2)));
        if (arg.len < 2 || (arg.ptr[0] != '"' && arg.ptr[0] != '\'') || arg.ptr[arg.len - 1] != arg.ptr[0]) return no_type();
        cur = module_type(doc, sub(arg, 1, arg.len - 2));
        i = close;
    } else if ((v = visible_var(doc, root, at)) != NULL) {
        cur = var_type(doc, v, 0);
    } else {
        cur = global_type(doc, root, 0);
    }
    while (i < b && cur.k != LT_NONE) {
        const char c = t.ptr[i];
        if (c == '.' || c == ':') {
            const int s = ++i;
            while (i < b && is_word_char(t.ptr[i])) i++;
            const StrView name = sub(t, (size_t)s, (size_t)(i - s));
            if (c == ':') {
                const LuaType m = member_of(doc, &cur, name);
                if (i < b && t.ptr[i] == '(') {
                    const int close = skip_args(t, i, b);
                    if (close < 0) return no_type();
                    i = close;
                    cur = return_of(doc, &m);
                } else {
                    cur = m;
                    if (last_colon) *last_colon = true;
                }
            } else {
                cur = member_of(doc, &cur, name);
                if (last_colon) *last_colon = false;
            }
        } else if (c == '(') {
            const int close = skip_args(t, i, b);
            if (close < 0) return no_type();
            i = close;
            cur = return_of(doc, &cur);
        } else {
            return no_type();
        }
    }
    return cur;
}

static const LuaFuncBody *function_of_var(const LuaVar *v) {
    if (v->kind == LP_VAR_LOCAL_FUNCTION && v->decl) return v->decl->func;
    const LuaNode *init = initializer_of(v);
    return init && init->kind == LP_FUNCTION ? init->func : NULL;
}

static void var_hover(Str *out, const LuaLspDoc *doc, const LuaVar *v) {
    Str head = STR_INIT;
    const LuaFuncBody *fn = function_of_var(v);
    const char *attrib = v->attrib == LP_ATTRIB_CONST ? " <const>" : v->attrib == LP_ATTRIB_CLOSE ? " <close>" : "";
    switch (v->kind) {
        case LP_VAR_PARAM:
            SA(&head, "(parameter) ");
            SV(&head, v->name);
            break;
        case LP_VAR_SELF:
            SA(&head, "(self) self");
            break;
        case LP_VAR_FOR:
            SA(&head, "(loop variable) ");
            SV(&head, v->name);
            break;
        default:
            if (fn) {
                SA(&head, "local function ");
                SV(&head, v->name);
                param_list(&head, fn);
            } else {
                SA(&head, "local ");
                SV(&head, v->name);
                SA(&head, attrib);
                Str type = STR_INIT;
                const LuaType vt = var_type(doc, v, 0);
                type_label(&type, &vt);
                if (type.len) {
                    SA(&head, ": ");
                    SV(&head, str_view(&type));
                }
                str_free(&type);
                const LuaNode *init = initializer_of(v);
                if (init) {
                    SA(&head, " = ");
                    one_line(&head, doc_slice(doc, init->start, init->end), 60);
                }
            }
    }
    SA(out, "```lua\n");
    SV(out, str_view(&head));
    SA(out, "\n```");
    str_free(&head);
    const int dl = doc_line_of(doc, v->start);
    Str comment = STR_INIT;
    doc_comment_above(&comment, doc, v->decl && v->kind != LP_VAR_PARAM ? doc_line_of(doc, v->decl->start) : dl);
    if (comment.len) {
        SA(out, "\n\n");
        SV(out, str_view(&comment));
    }
    str_free(&comment);
    str_appendf(out, "\n\n*declared on line %d; %zu read%s", dl + 1, v->reads.len, v->reads.len == 1 ? "" : "s");
    if (v->writes.len) str_appendf(out, ", %zu assignment%s", v->writes.len, v->writes.len == 1 ? "" : "s");
    SA(out, "*");
}

static const LuaMemberDef *find_member(const LuaLspDoc *doc, StrView key) {
    for (size_t i = 0; i < doc->members.len; i++) {
        if (sv_eq(doc->members.items[i].key, key)) return &doc->members.items[i];
    }
    return NULL;
}

// A member defined in this file whose last component is `name` (for a method call on an unknown object).
static const LuaMemberDef *find_member_by_name(const LuaLspDoc *doc, StrView name, bool methods_only) {
    const LuaMemberDef *best = NULL;
    int count = 0;
    for (size_t i = 0; i < doc->members.len; i++) {
        const LuaMemberDef *m = &doc->members.items[i];
        const size_t dot = sv_rfind_char(m->key, '.');
        if (dot == SV_NPOS || !sv_eq(sub(m->key, dot + 1, SV_NPOS), name)) continue;
        if (methods_only && !m->func) continue;
        if (!best) best = m;
        count++;
    }
    return count >= 1 ? best : NULL;
}

static void member_hover(Str *out, const LuaLspDoc *doc, const LuaMemberDef *m, StrView display) {
    SA(out, "```lua\n");
    if (m->func) {
        SA(out, "function ");
        SV(out, display);
        param_list(out, m->func);
    } else if (m->value) {
        SV(out, display);
        SA(out, " = ");
        one_line(out, doc_slice(doc, m->value->start, m->value->end), 60);
    } else {
        SV(out, display);
    }
    SA(out, "\n```");
    Str c = STR_INIT;
    doc_comment_above(&c, doc, m->value && m->value->kind == LP_FUNCTION_STAT ? doc_line_of(doc, m->value->start) : m->line);
    if (c.len) {
        SA(out, "\n\n");
        SV(out, str_view(&c));
    }
    str_free(&c);
    str_appendf(out, "\n\n*defined on line %d*", m->line + 1);
}

// The library entry for a method call `obj:name()` on a value of unknown type.
static const LuaLspApi *method_api(StrView name, bool string_receiver) {
    Str k = STR_INIT;
    SA(&k, "string.");
    SV(&k, name);
    const LuaLspApi *a = find_api(str_view(&k));
    if (!a && !string_receiver) {
        str_clear(&k);
        SA(&k, "file:");
        SV(&k, name);
        a = find_api(str_view(&k));
    }
    str_free(&k);
    return a;
}

static void global_def_hover(Str *out, const LuaLspDoc *doc, StrView name, const LuaNode *def) {
    SA(out, "```lua\n");
    const LuaNode *stat = ctx_parent(doc, def);
    const LuaFuncBody *fn = NULL;
    if (stat && stat->kind == LP_FUNCTION_STAT) fn = stat->func;
    if (stat && stat->kind == LP_ASSIGN) {
        for (size_t i = 0; i < stat->targets.len && i < stat->list.len; i++) {
            if (stat->targets.items[i] == def && stat->list.items[i]->kind == LP_FUNCTION) fn = stat->list.items[i]->func;
        }
    }
    if (fn) {
        SA(out, "function ");
        SV(out, name);
        param_list(out, fn);
    } else {
        SA(out, "(global) ");
        SV(out, name);
    }
    SA(out, "\n```");
    Str c = STR_INIT;
    doc_comment_above(&c, doc, stat ? doc_line_of(doc, stat->start) : doc_line_of(doc, def->start));
    if (c.len) {
        SA(out, "\n\n");
        SV(out, str_view(&c));
    }
    str_free(&c);
    str_appendf(out, "\n\n*global, first set on line %d*", doc_line_of(doc, def->start) + 1);
}

void lua_lsp_hover_init(LuaLspHoverResult *h) { memset(h, 0, sizeof *h); }
void lua_lsp_hover_free(LuaLspHoverResult *h) {
    str_free(&h->text);
    lua_lsp_hover_init(h);
}

void lua_lsp_hover(const LuaLspDoc *doc, int line, int col, LuaLspHoverResult *info) {
    const int off = doc_off(doc, line, col);
    const LuaHit *h = doc_hit_at(doc, off);
    if (!h) return;
    info->range = doc_range(doc, h->start, h->end);
    Str *text = &info->text;
    if (!h->node && h->var) {
        info->found = true;
        var_hover(text, doc, h->var);
        return;
    }
    const LuaNode *n = h->node;
    if (n->kind == LP_NAME) {
        info->found = true;
        if (n->var) {
            var_hover(text, doc, n->var);
            return;
        }
        LuaNode *const *def = global_def(doc, n->text);
        if (def) {
            global_def_hover(text, doc, n->text, *def);
            return;
        }
        const LuaLspApi *a = find_api(n->text);
        if (a) {
            api_hover(text, a);
            return;
        }
        SA(text, "```lua\n(global) ");
        SV(text, n->text);
        SA(text, "\n```");
        if (is_host_global(n->text)) SA(text, "\n\n*provided by the host program*");
        return;
    }
    if (n->kind == LP_FIELD) {
        Str key = STR_INIT;
        const bool chain = chain_key(doc, n, &key);
        if (chain) {
            const LuaMemberDef *m = find_member(doc, str_view(&key));
            if (m) {
                info->found = true;
                Str disp = STR_INIT;
                chain_text(&disp, n);
                member_hover(text, doc, m, str_view(&disp));
                str_free(&disp);
                str_free(&key);
                return;
            }
        }
        // A member of a module documented by a LuaCATS stub, or of a value built from one.
        Str meta = STR_INIT;
        const LuaType base = expr_type(doc, n->a, 0);
        member_type_hover(&meta, doc, &base, n->text);
        if (meta.len) {
            info->found = true;
            SV(text, str_view(&meta));
        } else if (chain && key.ptr[0] != '#') {
            const LuaLspApi *a = find_api(str_view(&key));
            if (a) {
                info->found = true;
                api_hover(text, a);
            }
        }
        str_free(&meta);
        str_free(&key);
        return;
    }
    if (n->kind == LP_CALL && n->method) {
        Str key = STR_INIT;
        if (chain_key(doc, n->a, &key)) {
            str_push(&key, '.');
            SV(&key, n->text);
            const LuaMemberDef *m = find_member(doc, str_view(&key));
            if (m) {
                info->found = true;
                Str disp = STR_INIT;
                chain_text(&disp, n->a);
                str_push(&disp, ':');
                SV(&disp, n->text);
                member_hover(text, doc, m, str_view(&disp));
                str_free(&disp);
                str_free(&key);
                return;
            }
        }
        str_free(&key);
        Str meta = STR_INIT;
        const LuaType base = expr_type(doc, n->a, 0);
        member_type_hover(&meta, doc, &base, n->text);
        if (meta.len) {
            info->found = true;
            SV(text, str_view(&meta));
            str_free(&meta);
            return;
        }
        str_free(&meta);
        const bool str = n->a && (n->a->kind == LP_STRING ||
                                  (n->a->kind == LP_PAREN && n->a->a && n->a->a->kind == LP_STRING));
        const LuaMemberDef *m = str ? NULL : find_member_by_name(doc, n->text, true);
        if (m) {
            info->found = true;
            Str disp = STR_INIT;
            SA(&disp, "?:");
            SV(&disp, n->text);
            member_hover(text, doc, m, str_view(&disp));
            str_free(&disp);
            return;
        }
        if (!str) {
            Str stub = STR_INIT;
            stub_method_by_name(&stub, doc, n->text);
            if (stub.len) {
                info->found = true;
                SV(text, str_view(&stub));
                str_free(&stub);
                return;
            }
            str_free(&stub);
        }
        const LuaLspApi *a = method_api(n->text, str);
        if (a) {
            info->found = true;
            api_hover(text, a);
            if (!str) {
                SA(text, "\n\n*(if the receiver is a ");
                SA(text, a->name[0] == 'f' ? "file" : "string");
                SA(text, ")*");
            }
        }
        return;
    }
    if (n->kind == LP_LABEL || n->kind == LP_GOTO) {
        info->found = true;
        SA(text, "```lua\n::");
        SV(text, n->text);
        SA(text, "::\n```");
    }
}

static LuaLspItemKind kind_for_api(const LuaLspApi *a) {
    if (strcmp(a->kind, "function") == 0) return strchr(a->name, ':') ? LUA_LSP_KIND_METHOD : LUA_LSP_KIND_FUNCTION;
    if (strcmp(a->kind, "table") == 0) return LUA_LSP_KIND_MODULE;
    if (strcmp(a->kind, "number") == 0 || strcmp(a->kind, "string") == 0) return LUA_LSP_KIND_CONSTANT;
    return LUA_LSP_KIND_VALUE;
}

static bool in_comment_or_string(const LuaLspDoc *doc, int off) {
    for (size_t i = 0; i < doc->parse->comments.len; i++) {
        const LuaComment *c = &doc->parse->comments.items[i];
        if (off > c->start && off <= c->end) return true;
    }
    // A string literal: scan the line up to the cursor for an open quote.
    int l = 0, c = 0;
    doc_pos(doc, off, &l, &c);
    const StrView s = doc->lines.items[l];
    char q = 0;
    for (int i = 0; i < c && i < (int)s.len; i++) {
        const char ch = s.ptr[i];
        if (q) {
            if (ch == '\\') {
                i++;
            } else if (ch == q) {
                q = 0;
            }
        } else if (ch == '"' || ch == '\'') {
            q = ch;
        } else if (ch == '-' && i + 1 < (int)s.len && s.ptr[i + 1] == '-') {
            return true;
        }
    }
    return q != 0;
}

void lua_lsp_items_free(LuaLspItemArray *a) {
    for (size_t i = 0; i < a->len; i++) {
        str_free(&a->items[i].label);
        str_free(&a->items[i].insert_text);
        str_free(&a->items[i].detail);
        str_free(&a->items[i].documentation);
    }
    array_free(a);
}

typedef struct Completer {
    LuaLspItemArray *out;
    StrView prefix;
    StrMap seen;
    int start, col;
} Completer;

static void push_item(Completer *cp, StrView label, LuaLspItemKind kind, StrView detail, StrView docs) {
    if (label.len < cp->prefix.len || memcmp(label.ptr, cp->prefix.ptr, cp->prefix.len) != 0) return;
    bool added = false;
    strmap_put(&cp->seen, label, &added);
    if (!added) return;
    LuaLspItem it;
    it.label = str_from(label);
    it.insert_text = str_from(label);
    it.kind = kind;
    it.detail = str_from(detail);
    it.documentation = str_from(docs);
    it.replace_start = cp->start;
    it.replace_end = cp->col;
    array_push(cp->out, it);
}

static int vis_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const LuaVar *x = *(const LuaVar *const *)a, *y = *(const LuaVar *const *)b;
    return x->start > y->start ? -1 : x->start < y->start ? 1 : 0;
}

static void add_lib(Completer *cp, StrView lib, const char *sep) {
    Str pre = STR_INIT;
    SV(&pre, lib);
    SA(&pre, sep);
    size_t count = 0;
    const LuaLspApi *table = LuaLspApiTable(&count);
    for (size_t i = 0; i < count; i++) {
        const LuaLspApi *a = &table[i];
        if (strcmp(a->source, "old") == 0) continue;
        if (strncmp(a->name, pre.ptr, pre.len) != 0) continue;
        const StrView rest = sv_from_cstr(a->name + pre.len);
        if (sv_find_char(rest, '.', 0) != SV_NPOS) continue;
        Str label = STR_INIT;
        api_signature_label(&label, a);
        push_item(cp, rest, kind_for_api(a), str_view(&label), sv_from_cstr(a->doc));
        str_free(&label);
    }
    str_free(&pre);
}

static void complete_meta_members(Completer *cp, const LuaType *rt, bool colon) {
    LmMemberRefs members = ARRAY_INIT;
    lua_meta_members(rt->mod, rt->name, &members);
    // A module of thousands of functions: the doc text alone, not the whole hover, per item.
    const bool brief = members.len > 300;
    for (size_t i = 0; i < members.len; i++) {
        const LmMember *m = members.items[i];
        if (colon && (m->kind != LM_MEMBER_FUNCTION || !m->func->method)) continue;
        switch (m->kind) {
            case LM_MEMBER_FUNCTION: {
                const LmFunc *f = m->func;
                Str detail = STR_INIT;
                lua_meta_signature(&detail, f, sv0());
                if (f->returns.len) {
                    SA(&detail, " -> ");
                    for (size_t r = 0; r < f->returns.len; r++) {
                        if (r) SA(&detail, ", ");
                        if (f->returns.items[r].type.len) {
                            SV(&detail, f->returns.items[r].type);
                        } else {
                            SA(&detail, "any");
                        }
                    }
                }
                Str docs = STR_INIT;
                if (brief) {
                    SV(&docs, f->doc);
                } else {
                    lua_meta_func_hover(&docs, rt->mod, f, sv0());
                }
                push_item(cp, m->name, f->method ? LUA_LSP_KIND_METHOD : LUA_LSP_KIND_FUNCTION, str_view(&detail),
                          str_view(&docs));
                str_free(&detail);
                str_free(&docs);
                break;
            }
            case LM_MEMBER_FIELD:
                push_item(cp, m->name, LUA_LSP_KIND_FIELD, m->type, m->doc);
                break;
            case LM_MEMBER_CLASS: {
                const LmClass *c = lua_meta_class(rt->mod, m->type);
                Str detail = STR_INIT;
                SA(&detail, "class ");
                SV(&detail, m->type);
                push_item(cp, m->name, LUA_LSP_KIND_CLASS, str_view(&detail), c ? c->doc : sv0());
                str_free(&detail);
                break;
            }
            case LM_MEMBER_ENUM: {
                const LmEnum *e = lua_meta_enum(rt->mod, m->type);
                Str detail = STR_INIT;
                SA(&detail, "enum ");
                SV(&detail, m->type);
                push_item(cp, m->name, LUA_LSP_KIND_ENUM, str_view(&detail), e ? e->doc : sv0());
                str_free(&detail);
                break;
            }
        }
    }
    array_free(&members);
}

void lua_lsp_completions(const LuaLspDoc *doc, int line, int col, LuaLspItemArray *out) {
    if (line < 0 || (size_t)line >= doc->lines.len) return;
    const StrView cur = doc->lines.items[line];
    col = col < 0 ? 0 : col > (int)cur.len ? (int)cur.len : col;
    const int off = doc_off(doc, line, col);
    if (in_comment_or_string(doc, off)) return;
    int start = col;
    while (start > 0 && is_word_char(cur.ptr[start - 1])) start--;
    Completer cp;
    cp.out = out;
    cp.prefix = sub(cur, (size_t)start, (size_t)(col - start));
    strmap_init(&cp.seen, 1);
    cp.start = start;
    cp.col = col;

    // Member access: `a.b.` / `a:`
    if (start > 0 && (cur.ptr[start - 1] == '.' || cur.ptr[start - 1] == ':') && !(start > 1 && cur.ptr[start - 2] == '.')) {
        const bool colon = cur.ptr[start - 1] == ':';
        int b = start - 1;
        ARRAY(StrView) parts = ARRAY_INIT;  // last first
        while (b > 0) {
            const int e = b;
            int s = e;
            while (s > 0 && is_word_char(cur.ptr[s - 1])) s--;
            if (s == e || !is_ident_start(cur.ptr[s])) break;
            array_push(&parts, sub(cur, (size_t)s, (size_t)(e - s)));
            b = s;
            if (b > 0 && cur.ptr[b - 1] == '.') {
                b--;
                continue;
            }
            break;
        }
        Str disp = STR_INIT;
        for (size_t i = parts.len; i-- > 0;) {
            if (disp.len) str_push(&disp, '.');
            SV(&disp, parts.items[i]);
        }
        // The root: a local in scope, else a global.
        Str key = STR_INIT;
        if (parts.len) {
            const StrView root = array_last(&parts);
            const LuaVar *best = NULL;
            for (size_t i = 0; i < doc->parse->vars.len; i++) {
                const LuaVar *v = doc->parse->vars.items[i];
                if (sv_eq(v->name, root) && v->scope_start <= off && off <= doc_scope_end(doc, v) &&
                    (!best || v->start > best->start))
                    best = v;
            }
            if (best) {
                doc_var_key(&key, doc, best);
            } else {
                SV(&key, root);
            }
            for (size_t i = parts.len - 1; i-- > 0;) {
                str_push(&key, '.');
                SV(&key, parts.items[i]);
            }
        }
        // Members from a LuaCATS stub: of the module, a class or enum in it, or a value built from one.
        bool typed = false;
        {
            const int ls = doc->line_starts.items[line];
            const int recv_end = ls + start - 1;
            const int recv_start = chain_start(str_view(&doc->text), recv_end, ls);
            const LuaType rt = recv_start < 0 ? no_type() : chain_type(doc, recv_start, recv_end, off, NULL);
            if (rt.k == LT_ENUM_TABLE && !colon) {
                typed = true;
                const LmEnum *e = lua_meta_enum(rt.mod, rt.name);
                if (e) {
                    for (size_t i = 0; i < e->members.len; i++) {
                        const LmEnumMember *kv = &e->members.items[i];
                        Str detail = STR_INIT;
                        SV(&detail, rt.name);
                        str_push(&detail, '.');
                        SV(&detail, kv->name);
                        if (kv->value.len) {
                            SA(&detail, " = ");
                            SV(&detail, kv->value);
                        }
                        push_item(&cp, kv->name, LUA_LSP_KIND_ENUM_MEMBER, str_view(&detail), e->doc);
                        str_free(&detail);
                    }
                }
            } else if (rt.k == LT_VALUE || rt.k == LT_CLASS_TABLE) {
                typed = true;
                complete_meta_members(&cp, &rt, colon);
            }
        }
        // Members this file assigns.
        if (key.len) {
            const StrView k = str_view(&key);
            for (size_t i = 0; i < doc->members.len; i++) {
                const LuaMemberDef *m = &doc->members.items[i];
                if (m->key.len <= k.len + 1 || memcmp(m->key.ptr, k.ptr, k.len) != 0 || m->key.ptr[k.len] != '.') continue;
                const StrView rest = sub(m->key, k.len + 1, SV_NPOS);
                if (sv_find_char(rest, '.', 0) != SV_NPOS) continue;
                if (colon && !m->func) continue;
                Str detail = STR_INIT;
                if (m->func) {
                    SV(&detail, str_view(&disp));
                    SA(&detail, m->method ? ":" : ".");
                    SV(&detail, rest);
                    param_list(&detail, m->func);
                }
                push_item(&cp, rest, m->func ? (m->method ? LUA_LSP_KIND_METHOD : LUA_LSP_KIND_FUNCTION) : LUA_LSP_KIND_FIELD,
                          str_view(&detail), sv0());
                str_free(&detail);
            }
        }
        // Library members.
        if (key.len && key.ptr[0] != '#') add_lib(&cp, str_view(&key), ".");
        if (colon && !typed) {
            // Methods of a string (any value could be one) and, unless a literal, a file.
            add_lib(&cp, SV_LIT("string"), ".");
            add_lib(&cp, SV_LIT("file"), ":");
        }
        str_free(&key);
        str_free(&disp);
        array_free(&parts);
        strmap_free(&cp.seen);
        return;
    }
    if (start > 0 && cur.ptr[start - 1] == '.') {  // `..` concatenation: nothing special
        strmap_free(&cp.seen);
        return;
    }

    // Locals in scope, innermost first.
    ARRAY(const LuaVar *) vis = ARRAY_INIT;
    for (size_t i = 0; i < doc->parse->vars.len; i++) {
        const LuaVar *v = doc->parse->vars.items[i];
        if (v->scope_start <= off && off <= doc_scope_end(doc, v)) array_push(&vis, v);
    }
    sort_like_std(vis.items, vis.len, sizeof *vis.items, vis_cmp, NULL);
    for (size_t i = 0; i < vis.len; i++) {
        const LuaVar *v = vis.items[i];
        const LuaFuncBody *fn = function_of_var(v);
        Str detail = STR_INIT;
        if (fn) {
            SA(&detail, "local function ");
            SV(&detail, v->name);
            param_list(&detail, fn);
        } else {
            SA(&detail, "local ");
            SA(&detail, var_what(v));
        }
        push_item(&cp, v->name, fn ? LUA_LSP_KIND_FUNCTION : LUA_LSP_KIND_VARIABLE, str_view(&detail), sv0());
        str_free(&detail);
    }
    array_free(&vis);
    {
        size_t *order = strmap_sorted_order(&doc->global_defs);
        for (size_t i = 0; i < strmap_len(&doc->global_defs); i++)
            push_item(&cp, strmap_key_at(&doc->global_defs, order[i]), LUA_LSP_KIND_VARIABLE, SV_LIT("global"), sv0());
        free(order);
    }
    for (size_t i = 0; i < sizeof kKeywords / sizeof *kKeywords; i++)
        push_item(&cp, sv_from_cstr(kKeywords[i]), LUA_LSP_KIND_KEYWORD, sv0(), sv0());
    size_t count = 0;
    const LuaLspApi *table = LuaLspApiTable(&count);
    for (size_t i = 0; i < count; i++) {
        const LuaLspApi *a = &table[i];
        if (strcmp(a->source, "old") == 0 || strchr(a->name, '.') || strchr(a->name, ':')) continue;
        Str label = STR_INIT;
        api_signature_label(&label, a);
        push_item(&cp, sv_from_cstr(a->name), kind_for_api(a), str_view(&label), sv_from_cstr(a->doc));
        str_free(&label);
    }
    // Words elsewhere in the file (fields, names in strings) as a last resort.
    if (cp.prefix.len) {
        for (size_t li = 0; li < doc->lines.len; li++) {
            const StrView l = doc->lines.items[li];
            for (size_t i = 0; i < l.len;) {
                if (!is_ident_start(l.ptr[i]) || (i > 0 && is_word_char(l.ptr[i - 1]))) {
                    i++;
                    continue;
                }
                size_t j = i;
                while (j < l.len && is_word_char(l.ptr[j])) j++;
                const bool at_cursor = li == (size_t)line && (int)i == start;
                const StrView w = sub(l, i, j - i);
                if (!at_cursor && !sv_eq(w, cp.prefix) && !lua_parse_is_reserved(w)) push_item(&cp, w, LUA_LSP_KIND_TEXT, sv0(), sv0());
                i = j;
            }
        }
    }
    strmap_free(&cp.seen);
}

// Parameter names out of a signature such as "(s [, i [, j]])" or "(f, ...)".
static void sig_params(StrList *out, StrView sig) {
    const size_t close = sv_rfind_char(sig, ')');
    for (size_t i = 1; i < sig.len && i < close; i++) {
        if (i + 3 <= sig.len && memcmp(sig.ptr + i, "...", 3) == 0) {
            strlist_push_cstr(out, "...");
            i += 2;
            continue;
        }
        if (is_ident_start(sig.ptr[i])) {
            size_t j = i;
            while (j < sig.len && is_word_char(sig.ptr[j])) j++;
            strlist_push(out, sub(sig, i, j - i));
            i = j - 1;
            continue;
        }
        if (sig.ptr[i] == '{' || sig.ptr[i] == '"' || sig.ptr[i] == '\'') {
            // literal option lists such as ("collect") stop being parameter names
            const char closer = sig.ptr[i] == '{' ? '}' : sig.ptr[i];
            const size_t j = sv_find_char(sig, closer, i + 1);
            if (j == SV_NPOS) break;
            strlist_push(out, sub(sig, i, j - i + 1));
            i = j;
        }
    }
}

void lua_lsp_sig_init(LuaLspSigHelp *s) { memset(s, 0, sizeof *s); }
void lua_lsp_sig_free(LuaLspSigHelp *s) {
    str_free(&s->label);
    strlist_free(&s->params);
    str_free(&s->documentation);
    lua_lsp_sig_init(s);
}

typedef struct OpenBracket {
    char c;
    int pos;
    int commas;
} OpenBracket;

static void sig_from_func(LuaLspSigHelp *sh, StrView label_name, const LuaFuncBody *f, StrView docs) {
    sh->found = true;
    str_clear(&sh->label);
    SV(&sh->label, label_name);
    param_list(&sh->label, f);
    for (size_t i = 0; i < f->params.len; i++) {
        if (f->params.items[i]->kind != LP_VAR_SELF) strlist_push(&sh->params, f->params.items[i]->name);
    }
    if (f->vararg) strlist_push_cstr(&sh->params, "...");
    str_clear(&sh->documentation);
    SV(&sh->documentation, docs);
}

static void sig_from_api(LuaLspSigHelp *sh, const LuaLspApi *a) {
    sh->found = true;
    str_clear(&sh->label);
    api_signature_label(&sh->label, a);
    strlist_free(&sh->params);
    sig_params(&sh->params, sv_from_cstr(a->signature));
    str_clear(&sh->documentation);
    SA(&sh->documentation, a->doc);
}

// The doc comment above `line`, as a fresh Str.
static Str comment_above(const LuaLspDoc *doc, int line) {
    Str c = STR_INIT;
    doc_comment_above(&c, doc, line);
    return c;
}

void lua_lsp_signature_at(const LuaLspDoc *doc, int line, int col, LuaLspSigHelp *sh) {
    const int off = doc_off(doc, line, col);
    if (in_comment_or_string(doc, off)) return;
    // Scan forward from a few lines back, tracking open brackets, to find the call the cursor is in.
    // (HEAD's `line - 40` overflowed for a line near INT_MIN: wrapped here, x86's result; and HEAD
    // indexed past the end for a line beyond the document: the last line's start instead.)
    const int back = (int)((unsigned)line - 40u);
    size_t from_line = back > 0 ? (size_t)back : 0;
    if (from_line >= doc->line_starts.len) from_line = doc->line_starts.len - 1;
    const int from = doc->line_starts.items[from_line];
    ARRAY(OpenBracket) stack = ARRAY_INIT;
    const StrView t = str_view(&doc->text);
    for (int i = from; i < off; i++) {
        const char c = t.ptr[i];
        if (c == '"' || c == '\'') {
            int j = i + 1;
            while (j < off && t.ptr[j] != c && t.ptr[j] != '\n') {
                if (t.ptr[j] == '\\') j++;
                j++;
            }
            i = j;
            continue;
        }
        if (c == '-' && i + 1 < off && t.ptr[i + 1] == '-') {
            while (i < off && t.ptr[i] != '\n') i++;
            continue;
        }
        if (c == '(' || c == '{' || c == '[') {
            const OpenBracket o = {c, i, 0};
            array_push(&stack, o);
        } else if (c == ')' || c == '}' || c == ']') {
            const char want = c == ')' ? '(' : c == '}' ? '{' : '[';
            if (stack.len && array_last(&stack).c == want) stack.len--;
        } else if (c == ',' && stack.len) {
            array_last(&stack).commas++;
        }
    }
    if (stack.len == 0 || array_last(&stack).c != '(') {
        array_free(&stack);
        return;
    }
    const OpenBracket o = array_last(&stack);
    array_free(&stack);
    // The callee: a chain like a.b:c right before '('.
    int e = o.pos;
    while (e > 0 && (t.ptr[e - 1] == ' ' || t.ptr[e - 1] == '\t')) e--;
    // A function, method or class constructor from a LuaCATS stub.
    {
        bool colon_call = false;
        const int chain = chain_start(t, e, from);
        const LuaType ct = chain < 0 ? no_type() : chain_type(doc, chain, e, off, &colon_call);
        if (ct.k == LT_FUNC && ct.fn) {
            const LmFunc *f = ct.fn;
            LmParamList ps = ARRAY_INIT;
            if (f->method && !colon_call) {
                LmParam self;
                memset(&self, 0, sizeof self);
                self.name = SV_LIT("self");
                self.type = f->owner;
                array_push(&ps, self);
            }
            for (size_t i = 0; i < f->params.len; i++) array_push(&ps, f->params.items[i]);
            if (!f->method && colon_call && ps.len) array_remove(&ps, 0);
            sh->found = true;
            if (f->owner.len == 0) {
                SV(&sh->label, f->name);
            } else {
                SV(&sh->label, f->owner);
                SA(&sh->label, colon_call ? ":" : ".");
                SV(&sh->label, f->name);
            }
            str_push(&sh->label, '(');
            for (size_t i = 0; i < ps.len; i++) {
                Str p = STR_INIT;
                lua_meta_param_text(&p, &ps.items[i]);
                if (i) SA(&sh->label, ", ");
                SV(&sh->label, str_view(&p));
                strlist_push(&sh->params, str_view(&p));
                str_free(&p);
            }
            str_push(&sh->label, ')');
            if (f->returns.len) {
                SA(&sh->label, " -> ");
                for (size_t r = 0; r < f->returns.len; r++) {
                    if (r) SA(&sh->label, ", ");
                    if (f->returns.items[r].type.len) {
                        SV(&sh->label, f->returns.items[r].type);
                    } else {
                        SA(&sh->label, "any");
                    }
                }
            }
            SV(&sh->documentation, f->doc);
            for (size_t i = 0; i < ps.len; i++) {
                const LmParam *p = &ps.items[i];
                if (p->doc.len) {
                    if (sh->documentation.len) SA(&sh->documentation, "\n\n");
                    SA(&sh->documentation, "`");
                    SV(&sh->documentation, p->name);
                    SA(&sh->documentation, "`: ");
                    SV(&sh->documentation, p->doc);
                }
            }
            array_free(&ps);
            sh->active_param = o.commas;
            return;
        }
        if (ct.k == LT_CLASS_TABLE) {
            const LmClass *c = lua_meta_class(ct.mod, ct.name);
            if (c && c->overloads.len) {
                // The first constructor with room for the argument being typed.
                size_t pick = 0;
                for (size_t k = 0; k < c->overloads.len; k++) {
                    LmParamList ps = ARRAY_INIT;
                    lua_meta_fun_params(c->overloads.items[k], &ps);
                    const bool room = (int)ps.len > o.commas;
                    array_free(&ps);
                    if (room) {
                        pick = k;
                        break;
                    }
                }
                sh->found = true;
                SV(&sh->label, c->name);
                str_push(&sh->label, '(');
                LmParamList ps = ARRAY_INIT;
                lua_meta_fun_params(c->overloads.items[pick], &ps);
                for (size_t i = 0; i < ps.len; i++) {
                    Str p = STR_INIT;
                    lua_meta_param_text(&p, &ps.items[i]);
                    if (i) SA(&sh->label, ", ");
                    SV(&sh->label, str_view(&p));
                    strlist_push(&sh->params, str_view(&p));
                    str_free(&p);
                }
                array_free(&ps);
                str_push(&sh->label, ')');
                SV(&sh->documentation, c->doc);
                if (c->overloads.len > 1) {
                    SA(&sh->documentation, "\n\n**Constructors**\n\n```lua");
                    for (size_t k = 0; k < c->overloads.len; k++) {
                        str_push(&sh->documentation, '\n');
                        SV(&sh->documentation, c->overloads.items[k]);
                    }
                    SA(&sh->documentation, "\n```");
                }
                sh->active_param = o.commas;
                return;
            }
        }
    }
    int s = e;
    while (s > 0 && (is_word_char(t.ptr[s - 1]) || t.ptr[s - 1] == '.' || t.ptr[s - 1] == ':')) s--;
    const StrView callee = sub(t, (size_t)s, (size_t)(e - s));
    if (callee.len == 0 || !is_ident_start(callee.ptr[0]) || lua_parse_is_reserved(callee)) return;
    sh->active_param = o.commas;
    const size_t colon = sv_find_char(callee, ':', 0);
    // Root resolution for a dotted chain.
    const StrView root = sub(callee, 0, sv_find_any(callee, ".:", 0));
    const LuaVar *rv = NULL;
    for (size_t i = 0; i < doc->parse->vars.len; i++) {
        const LuaVar *v = doc->parse->vars.items[i];
        if (sv_eq(v->name, root) && v->scope_start <= off && off <= doc_scope_end(doc, v) && (!rv || v->start > rv->start))
            rv = v;
    }
    Str key = STR_INIT;
    if (rv) {
        doc_var_key(&key, doc, rv);
    } else {
        SV(&key, root);
    }
    SV(&key, sub(callee, root.len, SV_NPOS));
    for (size_t i = 0; i < key.len; i++) {
        if (key.ptr[i] == ':') key.ptr[i] = '.';
    }
    if (colon == SV_NPOS && sv_find_char(callee, '.', 0) == SV_NPOS) {
        if (rv) {
            const LuaFuncBody *f = function_of_var(rv);
            if (f) {
                Str c = comment_above(doc, doc_line_of(doc, rv->decl->start));
                sig_from_func(sh, callee, f, str_view(&c));
                str_free(&c);
            }
            str_free(&key);
            return;
        }
        LuaNode *const *def = global_def(doc, callee);
        if (def) {
            const LuaNode *stat = ctx_parent(doc, *def);
            if (stat && stat->kind == LP_FUNCTION_STAT && stat->func) {
                Str c = comment_above(doc, doc_line_of(doc, stat->start));
                sig_from_func(sh, callee, stat->func, str_view(&c));
                str_free(&c);
                str_free(&key);
                return;
            }
            if (stat && stat->kind == LP_ASSIGN) {
                for (size_t i = 0; i < stat->targets.len && i < stat->list.len; i++) {
                    if (stat->targets.items[i] == *def && stat->list.items[i]->kind == LP_FUNCTION) {
                        sig_from_func(sh, callee, stat->list.items[i]->func, sv0());
                        str_free(&key);
                        return;
                    }
                }
            }
        }
        const LuaLspApi *a = find_api(callee);
        if (a) sig_from_api(sh, a);
        str_free(&key);
        return;
    }
    const LuaMemberDef *m = find_member(doc, str_view(&key));
    str_free(&key);
    if (m) {
        if (m->func) {
            Str c = comment_above(doc, m->line);
            sig_from_func(sh, callee, m->func, str_view(&c));
            str_free(&c);
        }
        return;
    }
    if (!rv && colon == SV_NPOS) {
        const LuaLspApi *a = find_api(callee);
        if (a) sig_from_api(sh, a);
        return;
    }
    if (colon != SV_NPOS) {
        const StrView method = sub(callee, colon + 1, SV_NPOS);
        const LuaMemberDef *mm = find_member_by_name(doc, method, true);
        if (mm) {
            sig_from_func(sh, callee, mm->func, sv0());
            return;
        }
        const LuaLspApi *a = method_api(method, false);
        if (a) {
            sig_from_api(sh, a);
            // The receiver is the first argument of string.x: drop it.
            if (strncmp(a->name, "string.", 7) == 0 && sh->params.len) {
                str_free(&sh->params.items[0]);
                array_remove(&sh->params, 0);
                str_clear(&sh->label);
                SV(&sh->label, callee);
                str_push(&sh->label, '(');
                for (size_t i = 0; i < sh->params.len; i++) {
                    if (i) SA(&sh->label, ", ");
                    SV(&sh->label, str_view(&sh->params.items[i]));
                }
                str_push(&sh->label, ')');
            }
        }
    }
}

// ---- navigation ------------------------------------------------------------------------------------------------

typedef struct Target {
    const LuaVar *var;
    StrView global;           // a global name ("" for none)
    const LuaMemberDef *member;
    const LuaNode *label;     // a Label (from a goto or itself)
    Str member_key;
} Target;

typedef struct LabelFind {
    const LuaFuncBody *f;
    StrView name;
    const LuaNode *best;
} LabelFind;

static void label_find_visit(LuaNode *n, const Ctx *c, void *ud) {
    LabelFind *lf = ud;
    // Prefer the nearest label at or before... any is fine; goto may jump forward.
    if (n->kind == LP_LABEL && c->func == lf->f && sv_eq(n->text, lf->name) && !lf->best) lf->best = n;
}

static const LuaNode *find_label_for(const LuaLspDoc *doc, const LuaNode *gt) {
    const Ctx *c = doc_ctx(doc, gt);
    LabelFind lf = {c ? c->func : NULL, gt->text, NULL};
    walk_root(&doc->parse->chunk, label_find_visit, &lf);
    return lf.best;
}

static Target target_at(const LuaLspDoc *doc, int off) {
    Target t;
    memset(&t, 0, sizeof t);
    const LuaHit *h = doc_hit_at(doc, off);
    if (!h) return t;
    if (h->var) {
        t.var = h->var;
        return t;
    }
    const LuaNode *n = h->node;
    if (!n) return t;
    switch (n->kind) {
        case LP_NAME:
            if (!n->custom_env) t.global = n->text;
            break;
        case LP_FIELD:
            if (chain_key(doc, n, &t.member_key)) t.member = find_member(doc, str_view(&t.member_key));
            break;
        case LP_CALL:
            if (n->method && chain_key(doc, n->a, &t.member_key)) {
                str_push(&t.member_key, '.');
                SV(&t.member_key, n->text);
                t.member = find_member(doc, str_view(&t.member_key));
            }
            break;
        case LP_GOTO:
            t.label = find_label_for(doc, n);
            break;
        case LP_LABEL:
            t.label = n;
            break;
        default:
            break;
    }
    return t;
}

void lua_lsp_definition(const LuaLspDoc *doc, int line, int col, LuaLspRangeArray *out) {
    Target t = target_at(doc, doc_off(doc, line, col));
    if (t.var) {
        array_push(out, doc_range(doc, t.var->start, t.var->end));
    } else if (t.member) {
        array_push(out, doc_range(doc, t.member->name_start, t.member->name_end));
    } else if (t.label) {
        array_push(out, doc_range(doc, t.label->name_start, t.label->name_end));
    } else if (t.global.len) {
        LuaNode *const *def = global_def(doc, t.global);
        if (def) array_push(out, doc_range(doc, (*def)->name_start, (*def)->name_end));
    }
    str_free(&t.member_key);
}

static int node_start_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const LuaNode *x = *(const LuaNode *const *)a, *y = *(const LuaNode *const *)b;
    return x->start < y->start ? -1 : x->start > y->start ? 1 : 0;
}

typedef struct GotoRefs {
    const LuaLspDoc *doc;
    const LuaFuncBody *f;
    const LuaNode *label;
    LuaLspRefArray *out;
} GotoRefs;

static void goto_refs_visit(LuaNode *n, const Ctx *c, void *ud) {
    GotoRefs *g = ud;
    if (n->kind == LP_GOTO && c->func == g->f && sv_eq(n->text, g->label->text)) {
        const LuaLspRef r = {doc_range(g->doc, n->name_start, n->name_end), false};
        array_push(g->out, r);
    }
}

static void push_ref(LuaLspRefArray *out, LuaLspRange range, bool def) {
    const LuaLspRef r = {range, def};
    array_push(out, r);
}

typedef ARRAY(const LuaNode *) ConstNodeList;

// Reads, then writes, of `v`.
static void var_uses(const LuaVar *v, ConstNodeList *uses) {
    for (size_t i = 0; i < v->reads.len; i++) array_push(uses, v->reads.items[i]);
    for (size_t i = 0; i < v->writes.len; i++) array_push(uses, v->writes.items[i]);
}

void lua_lsp_references(const LuaLspDoc *doc, int line, int col, LuaLspRefArray *outp) {
    LuaLspRefArray out = ARRAY_INIT;
    Target t = target_at(doc, doc_off(doc, line, col));
    if (t.var) {
        push_ref(&out, doc_range(doc, t.var->start, t.var->end), true);
        ConstNodeList uses = ARRAY_INIT;
        var_uses(t.var, &uses);
        sort_like_std(uses.items, uses.len, sizeof *uses.items, node_start_cmp, NULL);
        for (size_t i = 0; i < uses.len; i++) push_ref(&out, doc_range(doc, uses.items[i]->name_start, uses.items[i]->name_end), false);
        array_free(&uses);
    } else if (t.label) {
        push_ref(&out, doc_range(doc, t.label->name_start, t.label->name_end), true);
        const Ctx *c = doc_ctx(doc, t.label);
        GotoRefs g = {doc, c ? c->func : NULL, t.label, &out};
        walk_root(&doc->parse->chunk, goto_refs_visit, &g);
    } else if (t.member_key.len) {
        Str k = STR_INIT;
        for (size_t i = 0; i < doc->hits.len; i++) {
            const LuaHit *h = &doc->hits.items[i];
            if (!h->node) continue;
            if (h->node->kind == LP_FIELD && chain_key(doc, h->node, &k) && sv_eq(str_view(&k), str_view(&t.member_key))) {
                push_ref(&out, doc_range(doc, h->start, h->end), t.member && t.member->name_start == h->start);
            } else if (h->node->kind == LP_CALL && h->node->method && chain_key(doc, h->node->a, &k)) {
                str_push(&k, '.');
                SV(&k, h->node->text);
                if (sv_eq(str_view(&k), str_view(&t.member_key))) push_ref(&out, doc_range(doc, h->start, h->end), false);
            }
        }
        str_free(&k);
        // Table-constructor definitions are not hits.
        if (t.member) {
            bool any_def = false;
            for (size_t i = 0; i < out.len; i++) any_def = any_def || out.items[i].is_definition;
            if (!any_def) {
                const LuaLspRef r = {doc_range(doc, t.member->name_start, t.member->name_end), true};
                array_insert(&out, 0, r);
            }
        }
    } else if (t.global.len) {
        LuaNode *const *def = global_def(doc, t.global);
        for (size_t i = 0; i < doc->parse->globals.len; i++) {
            const LuaNode *g = doc->parse->globals.items[i];
            if (!sv_eq(g->text, t.global) || g->custom_env) continue;
            push_ref(&out, doc_range(doc, g->name_start, g->name_end), def && *def == g);
        }
    }
    str_free(&t.member_key);
    for (size_t i = 0; i < out.len; i++) array_push(outp, out.items[i]);
    array_free(&out);
}

void lua_lsp_rename_result_init(LuaLspRenameResult *r) { memset(r, 0, sizeof *r); }
void lua_lsp_rename_result_free(LuaLspRenameResult *r) {
    str_free(&r->placeholder);
    lua_lsp_rename_result_init(r);
}

void lua_lsp_prepare_rename(const LuaLspDoc *doc, int line, int col, LuaLspRenameResult *r) {
    const int off = doc_off(doc, line, col);
    Target t = target_at(doc, off);
    str_free(&t.member_key);
    const LuaHit *h = doc_hit_at(doc, off);
    if (!h) return;
    if ((t.var && t.var->kind != LP_VAR_SELF) || t.label) {
        r->found = true;
        r->range = doc_range(doc, h->start, h->end);
        str_set(&r->placeholder, doc_slice(doc, h->start, h->end));
    }
}

void lua_lsp_edits_free(LuaLspEditArray *a) {
    for (size_t i = 0; i < a->len; i++) str_free(&a->items[i].new_text);
    array_free(a);
}

static void push_edit(LuaLspEditArray *out, LuaLspRange range, StrView text) {
    LuaLspEdit e;
    e.range = range;
    e.new_text = str_from(text);
    array_push(out, e);
}

bool lua_lsp_rename(const LuaLspDoc *doc, int line, int col, StrView new_name, LuaLspEditArray *out, Str *error) {
    Target t = target_at(doc, doc_off(doc, line, col));
    str_free(&t.member_key);
    if (!is_identifier(new_name)) {
        str_clear(error);
        str_push(error, '\'');
        SV(error, new_name);
        SA(error, "' is not a Lua name");
        return false;
    }
    if (t.label) {
        LuaLspRefArray refs = ARRAY_INIT;
        lua_lsp_references(doc, line, col, &refs);
        for (size_t i = 0; i < refs.len; i++) push_edit(out, refs.items[i].range, new_name);
        array_free(&refs);
        return true;
    }
    if (!t.var || t.var->kind == LP_VAR_SELF) {
        str_set(error, SV_LIT("only a local variable, parameter or label can be renamed"));
        return false;
    }
    const LuaVar *v = t.var;
    // Every use must still mean v under the new name: no other variable called new_name may be
    // visible at a use, and no global read of new_name may fall inside v's scope (it would be captured).
    ConstNodeList uses = ARRAY_INIT;
    var_uses(v, &uses);
    bool ok = true;
    for (size_t oi = 0; oi < doc->parse->vars.len && ok; oi++) {
        const LuaVar *o = doc->parse->vars.items[oi];
        if (o == v || !sv_eq(o->name, new_name)) continue;
        for (size_t k = 0; k < uses.len && ok; k++) {
            const LuaNode *u = uses.items[k];
            if (o->scope_start <= u->start && u->start <= doc_scope_end(doc, o) && o->start > v->start) {
                str_clear(error);
                str_push(error, '\'');
                SV(error, new_name);
                str_appendf(error, "' declared on line %d would capture a use of '", doc_line_of(doc, o->start) + 1);
                SV(error, v->name);
                str_push(error, '\'');
                ok = false;
            }
        }
        for (size_t k = 0; k < o->reads.len && ok; k++) {
            const LuaNode *r = o->reads.items[k];
            if (v->scope_start <= r->start && r->start <= doc_scope_end(doc, v) && v->start > o->start) {
                str_clear(error);
                SA(error, "renaming would hide '");
                SV(error, new_name);
                str_appendf(error, "' used on line %d", doc_line_of(doc, r->start) + 1);
                ok = false;
            }
        }
    }
    for (size_t i = 0; i < doc->parse->globals.len && ok; i++) {
        const LuaNode *g = doc->parse->globals.items[i];
        if (sv_eq(g->text, new_name) && v->scope_start <= g->start && g->start <= doc_scope_end(doc, v)) {
            str_clear(error);
            SA(error, "global '");
            SV(error, new_name);
            str_appendf(error, "' used on line %d would become this local", doc_line_of(doc, g->start) + 1);
            ok = false;
        }
    }
    if (ok) {
        push_edit(out, doc_range(doc, v->start, v->end), new_name);
        for (size_t k = 0; k < uses.len; k++) push_edit(out, doc_range(doc, uses.items[k]->name_start, uses.items[k]->name_end), new_name);
    }
    array_free(&uses);
    return ok;
}

// ---- outline / folding -----------------------------------------------------------------------------------------

void lua_lsp_syms_free(LuaLspSymArray *a) {
    for (size_t i = 0; i < a->len; i++) {
        str_free(&a->items[i].name);
        str_free(&a->items[i].detail);
    }
    array_free(a);
}

typedef struct Syms {
    const LuaLspDoc *doc;
    LuaLspSymArray *out;
} Syms;

// Takes `name` and `detail`.
static int sym_add(Syms *sy, Str *name, Str *detail, LuaLspSymKind kind, int a, int b, int sa, int sb, int parent) {
    LuaLspSym s;
    s.name = *name;
    s.detail = *detail;
    *name = (Str)STR_INIT;
    *detail = (Str)STR_INIT;
    s.kind = kind;
    s.range = doc_range(sy->doc, a, b);
    s.sel_range = doc_range(sy->doc, sa, sb);
    s.parent = parent;
    array_push(sy->out, s);
    return (int)sy->out->len - 1;
}

static void sym_block(Syms *sy, const LuaBlock *b, int parent, bool top);

static void sym_table_fields(Syms *sy, const LuaNode *tb, int parent) {
    if (!tb || tb->kind != LP_TABLE) return;
    for (size_t i = 0; i < tb->fields.len; i++) {
        const LuaTableField *tf = &tb->fields.items[i];
        if (tf->kind != LP_FIELD_NAMED || !tf->value) continue;
        const bool fn = tf->value->kind == LP_FUNCTION;
        Str name = str_from(tf->name), detail = STR_INIT;
        if (fn) param_list(&detail, tf->value->func);
        const int idx = sym_add(sy, &name, &detail,
                                fn ? LUA_LSP_SYM_FUNCTION : tf->value->kind == LP_TABLE ? LUA_LSP_SYM_OBJECT : LUA_LSP_SYM_FIELD,
                                tf->start, tf->value->end, tf->name_start, tf->name_end, parent);
        if (fn) {
            sym_block(sy, &tf->value->func->body, idx, false);
        } else {
            sym_table_fields(sy, tf->value, idx);
        }
    }
}

static void sym_block(Syms *sy, const LuaBlock *b, int parent, bool top) {
    for (size_t si = 0; si < b->stats.len; si++) {
        const LuaNode *s = b->stats.items[si];
        switch (s->kind) {
            case LP_FUNCTION_STAT: {
                if (!s->func || s->targets.len == 0) break;
                Str name = STR_INIT;
                chain_text(&name, array_last(&s->targets));
                if (s->method) {
                    const size_t dot = sv_rfind_char(str_view(&name), '.');
                    if (dot != SV_NPOS) name.ptr[dot] = ':';
                }
                const LuaNode *last = array_last(&s->targets);
                const int ns = last->kind == LP_FIELD ? last->name_start : last->start;
                const int ne = last->kind == LP_FIELD ? last->name_end : last->end;
                Str detail = STR_INIT;
                param_list(&detail, s->func);
                const int idx = sym_add(sy, &name, &detail, s->method ? LUA_LSP_SYM_METHOD : LUA_LSP_SYM_FUNCTION, s->start,
                                        s->end, ns, ne, parent);
                sym_block(sy, &s->func->body, idx, false);
                break;
            }
            case LP_LOCAL_FUNCTION: {
                if (!s->func || s->vars.len == 0) break;
                Str name = str_from(s->vars.items[0]->name), detail = STR_INIT;
                param_list(&detail, s->func);
                const int idx = sym_add(sy, &name, &detail, LUA_LSP_SYM_FUNCTION, s->start, s->end, s->vars.items[0]->start,
                                        s->vars.items[0]->end, parent);
                sym_block(sy, &s->func->body, idx, false);
                break;
            }
            case LP_LOCAL:
                for (size_t i = 0; i < s->vars.len; i++) {
                    const LuaVar *v = s->vars.items[i];
                    const LuaNode *init = i < s->list.len ? s->list.items[i] : NULL;
                    const bool fn = init && init->kind == LP_FUNCTION;
                    if (!top && !fn && !(init && init->kind == LP_TABLE)) continue;
                    Str name = str_from(v->name), detail = STR_INIT;
                    if (fn) param_list(&detail, init->func);
                    const int idx = sym_add(sy, &name, &detail,
                                            fn                                  ? LUA_LSP_SYM_FUNCTION
                                            : v->attrib == LP_ATTRIB_CONST      ? LUA_LSP_SYM_CONSTANT
                                            : init && init->kind == LP_TABLE    ? LUA_LSP_SYM_OBJECT
                                                                                : LUA_LSP_SYM_VARIABLE,
                                            s->start, init ? init->end : v->end, v->start, v->end, parent);
                    if (fn) {
                        sym_block(sy, &init->func->body, idx, false);
                    } else {
                        sym_table_fields(sy, init, idx);
                    }
                }
                break;
            case LP_ASSIGN:
                for (size_t i = 0; i < s->targets.len && i < s->list.len; i++) {
                    const LuaNode *tg = s->targets.items[i];
                    const LuaNode *init = s->list.items[i];
                    const bool fn = init->kind == LP_FUNCTION;
                    if (!fn && !(top && (init->kind == LP_TABLE || tg->kind == LP_NAME))) continue;
                    Str name = STR_INIT;
                    chain_text(&name, tg);
                    if (name.len == 0) {
                        str_free(&name);
                        continue;
                    }
                    const int ns = tg->kind == LP_FIELD ? tg->name_start : tg->start;
                    const int ne = tg->kind == LP_FIELD ? tg->name_end : tg->end;
                    Str detail = STR_INIT;
                    if (fn) param_list(&detail, init->func);
                    const int idx = sym_add(sy, &name, &detail,
                                            fn                         ? LUA_LSP_SYM_FUNCTION
                                            : init->kind == LP_TABLE   ? LUA_LSP_SYM_OBJECT
                                                                       : LUA_LSP_SYM_VARIABLE,
                                            s->start, init->end, ns, ne, parent);
                    if (fn) {
                        sym_block(sy, &init->func->body, idx, false);
                    } else {
                        sym_table_fields(sy, init, idx);
                    }
                }
                break;
            case LP_DO:
                sym_block(sy, &s->block, parent, top);
                break;
            default:
                break;
        }
    }
}

void lua_lsp_symbols(const LuaLspDoc *doc, LuaLspSymArray *out) {
    Syms sy = {doc, out};
    sym_block(&sy, &doc->parse->chunk, -1, true);
}

typedef struct Folds {
    const LuaLspDoc *doc;
    LuaLspFoldRangeArray *out;
    IntMap seen;  // (la << 32 | lb) set
} Folds;

static bool fold_seen(Folds *fs, int la, int lb) {
    bool added = false;
    intmap_put(&fs->seen, ((uint64_t)(uint32_t)la << 32) | (uint32_t)lb, &added);
    return !added;
}

static void fold_add(Folds *fs, int a, int b, const char *kind) {
    const int la = doc_line_of(fs->doc, a), lb = doc_line_of(fs->doc, b);
    // Keep the closing line (`end`, `}`) visible.
    if (lb - 1 <= la) return;
    if (fold_seen(fs, la, lb - 1)) return;
    const LuaLspFoldRange f = {la, lb - 1, kind};
    array_push(fs->out, f);
}

static void fold_visit(LuaNode *n, const Ctx *c, void *ud) {
    (void)c;
    Folds *fs = ud;
    switch (n->kind) {
        case LP_FUNCTION:
        case LP_FUNCTION_STAT:
        case LP_LOCAL_FUNCTION:
            if (n->func && n->func->end_kw >= 0) fold_add(fs, n->start, n->func->end_kw, "");
            break;
        case LP_DO:
        case LP_WHILE:
        case LP_NUM_FOR:
        case LP_GEN_FOR:
        case LP_REPEAT:
            fold_add(fs, n->start, n->end - 1, "");
            break;
        case LP_IF:
            for (size_t i = 0; i < n->clauses.len; i++) {
                const int e = i + 1 < n->clauses.len ? n->clauses.items[i + 1].kw : n->end - 1;
                fold_add(fs, n->clauses.items[i].kw, e, "");
            }
            break;
        case LP_TABLE:
            if (n->open >= 0 && n->close >= 0) fold_add(fs, n->open, n->close, "");
            break;
        case LP_CALL:
            if (n->args == LP_ARGS_PARENS && n->open >= 0 && n->close >= 0) fold_add(fs, n->open, n->close, "");
            break;
        case LP_STRING:
            if (n->text.len > 1 && n->text.ptr[0] == '[') fold_add(fs, n->start, n->end, "");
            break;
        default:
            break;
    }
}

static int fold_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const LuaLspFoldRange *x = a, *y = b;
    if (x->start_line != y->start_line) return x->start_line < y->start_line ? -1 : 1;
    return x->end_line > y->end_line ? -1 : x->end_line < y->end_line ? 1 : 0;
}

void lua_lsp_folds(const LuaLspDoc *doc, LuaLspFoldRangeArray *outp) {
    LuaLspFoldRangeArray out = ARRAY_INIT;
    Folds fs;
    fs.doc = doc;
    fs.out = &out;
    intmap_init(&fs.seen, 1);
    walk_root(&doc->parse->chunk, fold_visit, &fs);
    const LuaCommentList *cs = &doc->parse->comments;
    for (size_t k = 0; k < cs->len;) {
        if (cs->items[k].block) {
            const int la = doc_line_of(doc, cs->items[k].start), lb = doc_line_of(doc, cs->items[k].end);
            if (lb > la && !fold_seen(&fs, la, lb)) {
                const LuaLspFoldRange f = {la, lb, "comment"};
                array_push(&out, f);
            }
            k++;
            continue;
        }
        size_t j = k;
        const int la = doc_line_of(doc, cs->items[k].start);
        int prev = la;
        while (j + 1 < cs->len && !cs->items[j + 1].block) {
            const int l2 = doc_line_of(doc, cs->items[j + 1].start);
            if (l2 != prev + 1) break;
            prev = l2;
            j++;
        }
        if (prev > la && !fold_seen(&fs, la, prev)) {
            const LuaLspFoldRange f = {la, prev, "comment"};
            array_push(&out, f);
        }
        k = j + 1;
    }
    intmap_free(&fs.seen);
    sort_like_std(out.items, out.len, sizeof *out.items, fold_cmp, NULL);
    for (size_t i = 0; i < out.len; i++) array_push(outp, out.items[i]);
    array_free(&out);
}

// ---- formatting ------------------------------------------------------------------------------------------------

bool lua_lsp_format(const StrView *lines, size_t n, int width, LuaLspEditArray *edits, Str *error) {
    Str text = STR_INIT;
    for (size_t i = 0; i < n; i++) {
        if (i) str_push(&text, '\n');
        SV(&text, lines[i]);
    }
    LuaFormatOptions o = LUA_FORMAT_OPTIONS_INIT;
    if (width > 0) o.width = width;
    LuaFormatResult r;
    lua_format(str_view(&text), &o, &r);
    if (!r.ok) {
        str_clear(error);
        if (r.error_line > 0) str_appendf(error, "line %d: ", r.error_line);
        SV(error, str_view(&r.error));
        lua_format_result_free(&r);
        str_free(&text);
        return false;
    }
    // The formatter always ends the file with a newline; the lines here
    // carry one only as an empty last line.
    StrView out = str_view(&r.text);
    if (out.len && out.ptr[out.len - 1] == '\n' && (text.len == 0 || text.ptr[text.len - 1] != '\n')) out.len--;
    if (sv_eq(out, str_view(&text))) {
        lua_format_result_free(&r);
        str_free(&text);
        return true;
    }
    // One edit over the lines that changed.
    ARRAY(StrView) b = ARRAY_INIT;
    {
        size_t i = 0;
        while (true) {
            const size_t j = sv_find_char(out, '\n', i);
            if (j == SV_NPOS) {
                array_push(&b, sub(out, i, SV_NPOS));
                break;
            }
            array_push(&b, sub(out, i, j - i));
            i = j + 1;
        }
    }
    size_t pre = 0;
    while (pre < n && pre < b.len && sv_eq(lines[pre], b.items[pre])) pre++;
    size_t suf = 0;
    while (suf < n - pre && suf < b.len - pre && sv_eq(lines[n - 1 - suf], b.items[b.len - 1 - suf])) suf++;
    LuaLspEdit e;
    memset(&e, 0, sizeof e);
    e.range.line = (int)pre;
    e.range.col = 0;
    const size_t a_end = n - suf;
    const size_t b_end = b.len - suf;
    if (a_end < n) {
        e.range.end_line = (int)a_end;
        e.range.end_col = 0;
        for (size_t k = pre; k < b_end; k++) {
            SV(&e.new_text, b.items[k]);
            str_push(&e.new_text, '\n');
        }
    } else {
        e.range.end_line = (int)n - 1;
        e.range.end_col = n ? (int)lines[n - 1].len : 0;  // (no lines: HEAD read lines.back() of an empty vector)
        for (size_t k = pre; k < b_end; k++) {
            if (k > pre) str_push(&e.new_text, '\n');
            SV(&e.new_text, b.items[k]);
        }
        if (pre > 0 && pre == n && b_end > pre) {
            e.range.line = (int)pre - 1;
            e.range.col = (int)lines[pre - 1].len;
            str_insert(&e.new_text, 0, SV_LIT("\n"));
        }
    }
    array_push(edits, e);
    array_free(&b);
    lua_format_result_free(&r);
    str_free(&text);
    return true;
}

void lua_lsp_luac_check(Str *out, StrView text, StrView chunkname) {
    LuaParseResult *r = lua_parse(text);
    if (r->errors.len) lua_parse_format_error(out, chunkname, &r->errors.items[0]);
    lua_parse_result_free(r);
}
