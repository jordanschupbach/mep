// LuaCATS meta stubs for mep-lua-lsp: see lua_lsp_meta.h.
#include "lua_lsp_meta.h"

#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/thread.h"
#include "json.h"

// ---- strings --------------------------------------------------------------------------------------------------

static bool is_word(char c) { return isalnum((unsigned char)c) || c == '_'; }

static StrView trim(StrView s) {
    size_t a = 0, b = s.len;
    while (a < b && isspace((unsigned char)s.ptr[a])) a++;
    while (b > a && isspace((unsigned char)s.ptr[b - 1])) b--;
    return sv_make(s.ptr + a, b - a);
}

// std::string::substr(pos, n): `pos` may be the length (an empty view), never more.
static StrView sub(StrView s, size_t pos, size_t n) {
    if (pos > s.len) pos = s.len;
    if (n > s.len - pos) n = s.len - pos;
    return sv_make(s.ptr + pos, n);
}

static bool starts_at(StrView s, size_t i, const char *lit) {
    const size_t n = strlen(lit);
    return i <= s.len && s.len - i >= n && memcmp(s.ptr + i, lit, n) == 0;
}

static void skip_spaces(StrView s, size_t *i) {
    while (*i < s.len && (s.ptr[*i] == ' ' || s.ptr[*i] == '\t')) (*i)++;
}

// The index of the bracket closing the one at `open`, or SV_NPOS. Counts every
// kind of bracket together, which is enough for type expressions.
static size_t matching(StrView s, size_t open) {
    int depth = 0;
    for (size_t i = open; i < s.len; i++) {
        const char c = s.ptr[i];
        if (c == '(' || c == '[' || c == '{' || c == '<') {
            depth++;
        } else if (c == ')' || c == ']' || c == '}' || c == '>') {
            if (--depth == 0) return i;
        }
    }
    return SV_NPOS;
}

static StrView ar_dup(Arena *ar, StrView s) { return sv_make(arena_strndup(ar, s.ptr ? s.ptr : "", s.len), s.len); }

// Grows an arena-backed list (the old storage stays in the arena until it is freed).
static void *ar_grow(Arena *ar, void *items, size_t *cap, size_t need, size_t elem) {
    if (need <= *cap) return items;
    size_t nc = *cap ? *cap * 2 : 4;
    while (nc < need) nc *= 2;
    void *n = arena_alloc(ar, xmul(nc, elem));
    if (*cap) memcpy(n, items, *cap * elem);
    *cap = nc;
    return n;
}
#define AR_PUSH(ar, a, v) \
    ((a)->items = ar_grow((ar), (a)->items, &(a)->cap, (a)->len + 1, sizeof *(a)->items), (a)->items[(a)->len++] = (v))

static void read_type(Str *out, StrView s, size_t *i);

// One alternative of a type: a name, `fun(...): R`, `{...}`, `(...)`, a literal, with `<...>`, `[]` and `?` after.
// Appends it to `out` (which it leaves alone when there is none).
static bool read_atom(StrView s, size_t *ip, Str *out) {
    size_t i = *ip;
    skip_spaces(s, &i);
    *ip = i;
    if (i >= s.len) return false;
    const size_t start = i;
    if (starts_at(s, i, "fun(")) {
        const size_t close = matching(s, i + 3);
        if (close == SV_NPOS) return false;
        Str atom = STR_INIT;
        str_append(&atom, sub(s, i, close + 1 - i));
        i = close + 1;
        size_t k = i;
        skip_spaces(s, &k);
        if (k < s.len && s.ptr[k] == ':') {
            k++;
            Str ret = STR_INIT;
            read_type(&ret, s, &k);
            if (ret.len) {
                str_append_cstr(&atom, ": ");
                str_append(&atom, str_view(&ret));
                i = k;
            }
            str_free(&ret);
        }
        str_append(out, str_view(&atom));
        str_free(&atom);
        *ip = i;
        return true;
    }
    if (s.ptr[i] == '(' || s.ptr[i] == '{') {
        const size_t close = matching(s, i);
        if (close == SV_NPOS) return false;
        i = close + 1;
    } else if (s.ptr[i] == '"' || s.ptr[i] == '\'' || s.ptr[i] == '`') {
        const size_t close = sv_find_char(s, s.ptr[i], i + 1);
        if (close == SV_NPOS) return false;
        i = close + 1;
    } else if (starts_at(s, i, "...")) {
        i += 3;
    } else {
        while (i < s.len && (is_word(s.ptr[i]) || s.ptr[i] == '.' || s.ptr[i] == '-')) i++;
        if (i == start) return false;
    }
    for (;;) {
        if (i < s.len && s.ptr[i] == '<') {
            const size_t close = matching(s, i);
            if (close == SV_NPOS) break;
            i = close + 1;
        } else if (starts_at(s, i, "[]")) {
            i += 2;
        } else if (i < s.len && s.ptr[i] == '?') {
            i++;
        } else {
            break;
        }
    }
    str_append(out, sub(s, start, i - start));
    *ip = i;
    return true;
}

// Appends the type at *i ("" when there is none).
static void read_type(Str *out, StrView s, size_t *i) {
    Str t = STR_INIT;
    if (read_atom(s, i, &t)) {
        for (;;) {
            size_t k = *i;
            skip_spaces(s, &k);
            if (k >= s.len || s.ptr[k] != '|') break;
            k++;
            Str next = STR_INIT;
            const bool ok = read_atom(s, &k, &next);
            if (ok) {
                str_push(&t, '|');
                str_append(&t, str_view(&next));
            }
            str_free(&next);
            if (!ok) break;
            *i = k;
        }
        str_append(out, str_view(&t));
    }
    str_free(&t);
}

// Top-level comma-separated pieces of s[a, b), trimmed.
static void split_top(StrView s, size_t a, size_t b, LmStrList *out) {
    int depth = 0;
    size_t from = a;
    const size_t before = out->len;
    for (size_t i = a; i < b; i++) {
        const char c = s.ptr[i];
        if (c == '(' || c == '[' || c == '{' || c == '<') {
            depth++;
        } else if (c == ')' || c == ']' || c == '}' || c == '>') {
            depth--;
        } else if (c == ',' && depth == 0) {
            array_push(out, trim(sub(s, from, i - from)));
            from = i + 1;
        }
    }
    const StrView last = trim(sub(s, from, b - from));
    if (last.len || out->len > before) array_push(out, last);
}

typedef ARRAY(Str) StrArr;

// The doc lines joined by '\n', blank lines at either end trimmed.
static StrView join(Arena *ar, const LmStrList *v) {
    Str out = STR_INIT;
    for (size_t i = 0; i < v->len; i++) {
        if (out.len) str_push(&out, '\n');
        str_append(&out, v->items[i]);
    }
    // Trim blank lines at either end.
    while (out.len && out.ptr[out.len - 1] == '\n') out.len--;
    size_t a = 0;
    while (a < out.len && out.ptr[a] == '\n') a++;
    const StrView r = ar_dup(ar, sv_make(out.ptr ? out.ptr + a : "", out.len - a));
    str_free(&out);
    return r;
}

// ---- the stub parser --------------------------------------------------------------------------------------------

typedef struct Pending {
    LmStrList doc;  // views into the text
    LmParamList params;
    LmReturnList returns;
    LmStrList overloads;
    StrView cls, enm, type;
    bool deprecated;
} Pending;

typedef struct MetaParser {
    LmModule *m;
    Arena *ar;
    Pending p;              // its lists are malloc'd, reset per line
    StrView current_class;
    StrMap path_type;       // "datamunge.Dual" (as written) -> StrView type
    StrView enum_open;      // the enum whose table is being read ("" for none)
} MetaParser;

static void pending_reset(Pending *p) {
    array_free(&p->doc);
    array_free(&p->params);
    array_free(&p->returns);
    array_free(&p->overloads);
    p->cls = p->enm = p->type = sv_make("", 0);
    p->deprecated = false;
}

static LmClass *class_get_or_add(LmModule *m, StrView name) {
    bool added = false;
    LmClass **slot = strmap_put(&m->classes, name, &added);
    if (added) *slot = arena_calloc(&m->arena, 1, sizeof(LmClass));
    return *slot;
}
static LmEnum *enum_get_or_add(LmModule *m, StrView name) {
    bool added = false;
    LmEnum **slot = strmap_put(&m->enums, name, &added);
    if (added) *slot = arena_calloc(&m->arena, 1, sizeof(LmEnum));
    return *slot;
}
static void add_member(LmModule *m, StrView owner, LmMember mm) {
    bool added = false;
    LmMemberList **slot = strmap_put(&m->members, owner, &added);
    if (added) *slot = arena_calloc(&m->arena, 1, sizeof(LmMemberList));
    AR_PUSH(&m->arena, *slot, mm);
}

static StrView type_of_path(const MetaParser *ps, StrView path) {
    const StrView *t = strmap_get(&ps->path_type, path);
    return t ? *t : path;
}

// "# doc" / "doc" after a type: trimmed, a leading '#' dropped.
static StrView doc_after(StrView body, size_t i) {
    StrView d = trim(sub(body, i, SV_NPOS));
    if (d.len && d.ptr[0] == '#') d = trim(sub(d, 1, SV_NPOS));
    return d;
}

// The type at body[*i], copied into the module's arena.
static StrView arena_type(MetaParser *ps, StrView body, size_t *i) {
    Str t = STR_INIT;
    read_type(&t, body, i);
    const StrView r = ar_dup(ps->ar, str_view(&t));
    str_free(&t);
    return r;
}

static void annotation(MetaParser *ps, StrView body, int line_no) {
    LmModule *m = ps->m;
    if (body.len == 0 || body.ptr[0] != '@') {
        StrView d = body;
        if (d.len && d.ptr[0] == ' ') d = sub(d, 1, SV_NPOS);
        array_push(&ps->p.doc, d);
        return;
    }
    size_t i = 1;
    while (i < body.len && is_word(body.ptr[i])) i++;
    const StrView tag = sub(body, 1, i - 1);
    skip_spaces(body, &i);
    if (sv_eq_cstr(tag, "meta")) {
        m->meta_name = ar_dup(ps->ar, trim(sub(body, i, SV_NPOS)));
    } else if (sv_eq_cstr(tag, "class")) {
        if (i < body.len && body.ptr[i] == '(') {  // (exact) / (partial)
            const size_t c = sv_find_char(body, ')', i);
            i = c == SV_NPOS ? body.len : c + 1;
            skip_spaces(body, &i);
        }
        const size_t s = i;
        while (i < body.len && (is_word(body.ptr[i]) || body.ptr[i] == '.')) i++;
        const StrView name0 = sub(body, s, i - s);
        if (name0.len == 0) return;
        const StrView name = ar_dup(ps->ar, name0);
        LmClass *c = class_get_or_add(m, name);
        c->name = name;
        if (c->doc.len == 0) c->doc = join(ps->ar, &ps->p.doc);
        c->line = line_no;
        skip_spaces(body, &i);
        if (i < body.len && body.ptr[i] == ':') {
            LmStrList bases = ARRAY_INIT;
            split_top(body, i + 1, body.len, &bases);
            for (size_t k = 0; k < bases.len; k++) {
                if (bases.items[k].len) AR_PUSH(ps->ar, &c->bases, ar_dup(ps->ar, bases.items[k]));
            }
            array_free(&bases);
        }
        ps->p.cls = name;
        ps->current_class = name;
    } else if (sv_eq_cstr(tag, "enum")) {
        if (i < body.len && body.ptr[i] == '(') {
            const size_t c = sv_find_char(body, ')', i);
            i = c == SV_NPOS ? body.len : c + 1;
            skip_spaces(body, &i);
        }
        const size_t s = i;
        while (i < body.len && (is_word(body.ptr[i]) || body.ptr[i] == '.')) i++;
        const StrView name0 = sub(body, s, i - s);
        if (name0.len == 0) return;
        const StrView name = ar_dup(ps->ar, name0);
        LmEnum *e = enum_get_or_add(m, name);
        e->name = name;
        e->doc = join(ps->ar, &ps->p.doc);
        e->line = line_no;
        ps->p.enm = name;
    } else if (sv_eq_cstr(tag, "field")) {
        if (ps->current_class.len == 0) return;
        static const char *const scopes[] = {"public ", "private ", "protected ", "package "};
        for (size_t k = 0; k < 4; k++) {
            if (starts_at(body, i, scopes[k])) {
                i += strlen(scopes[k]);
                skip_spaces(body, &i);
            }
        }
        const size_t s = i;
        while (i < body.len && is_word(body.ptr[i])) i++;
        LmField f;
        f.name = sub(body, s, i - s);
        if (f.name.len == 0) return;  // [key] fields: not modelled
        f.name = ar_dup(ps->ar, f.name);
        if (i < body.len && body.ptr[i] == '?') i++;
        f.type = arena_type(ps, body, &i);
        f.doc = ar_dup(ps->ar, doc_after(body, i));
        AR_PUSH(ps->ar, &class_get_or_add(m, ps->current_class)->fields, f);
        LmMember mm = {LM_MEMBER_FIELD, f.name, f.type, f.doc, NULL};
        add_member(m, ps->current_class, mm);
    } else if (sv_eq_cstr(tag, "param")) {
        LmParam prm;
        memset(&prm, 0, sizeof prm);
        const size_t s = i;
        if (starts_at(body, i, "...")) {
            i += 3;
        } else {
            while (i < body.len && is_word(body.ptr[i])) i++;
        }
        prm.name = sub(body, s, i - s);
        if (prm.name.len == 0) return;
        prm.name = ar_dup(ps->ar, prm.name);
        if (i < body.len && body.ptr[i] == '?') {
            prm.optional = true;
            i++;
        }
        prm.type = arena_type(ps, body, &i);
        if (prm.type.len && prm.type.ptr[prm.type.len - 1] == '?' && sv_find_char(prm.type, '|', 0) == SV_NPOS) {
            // `x integer?` is optional too.
            prm.optional = true;
        }
        prm.doc = ar_dup(ps->ar, doc_after(body, i));
        array_push(&ps->p.params, prm);
    } else if (sv_eq_cstr(tag, "return")) {
        LmReturn r;
        memset(&r, 0, sizeof r);
        r.type = arena_type(ps, body, &i);
        const StrView rest = trim(sub(body, i, SV_NPOS));
        const size_t hash = sv_find_char(rest, '#', 0);
        if (hash != SV_NPOS) {
            r.name = ar_dup(ps->ar, trim(sub(rest, 0, hash)));
            r.doc = ar_dup(ps->ar, trim(sub(rest, hash + 1, SV_NPOS)));
        } else {
            r.doc = ar_dup(ps->ar, rest);
        }
        array_push(&ps->p.returns, r);
    } else if (sv_eq_cstr(tag, "overload")) {
        const StrView o = trim(sub(body, i, SV_NPOS));
        if (o.len) {
            const StrView oc = ar_dup(ps->ar, o);
            if (ps->p.cls.len) {
                AR_PUSH(ps->ar, &class_get_or_add(m, ps->p.cls)->overloads, oc);
            } else {
                array_push(&ps->p.overloads, oc);
            }
        }
    } else if (sv_eq_cstr(tag, "type")) {
        ps->p.type = arena_type(ps, body, &i);
    } else if (sv_eq_cstr(tag, "deprecated")) {
        ps->p.deprecated = true;
    }
    // @alias, @see, @nodiscard, @generic, @async, @diagnostic, ...: not needed for hover.
}

static void add_function(MetaParser *ps, StrView path, bool method_sep, StrView args, int line_no) {
    LmModule *m = ps->m;
    StrView owner_path = sv_make("", 0), name;
    const size_t cut = sv_find_any(path, ".:", 0) == SV_NPOS ? SV_NPOS : (size_t)0;
    size_t last = SV_NPOS;
    if (cut != SV_NPOS) {
        for (size_t k = path.len; k-- > 0;) {
            if (path.ptr[k] == '.' || path.ptr[k] == ':') {
                last = k;
                break;
            }
        }
    }
    if (last == SV_NPOS) {
        name = path;
    } else {
        owner_path = sub(path, 0, last);
        name = sub(path, last + 1, SV_NPOS);
    }
    LmFunc *f = arena_calloc(ps->ar, 1, sizeof *f);
    f->owner = owner_path.len == 0 ? sv_make("", 0) : ar_dup(ps->ar, type_of_path(ps, owner_path));
    f->name = ar_dup(ps->ar, name);
    f->method = method_sep;
    f->doc = join(ps->ar, &ps->p.doc);
    for (size_t k = 0; k < ps->p.returns.len; k++) AR_PUSH(ps->ar, &f->returns, ps->p.returns.items[k]);
    for (size_t k = 0; k < ps->p.overloads.len; k++) AR_PUSH(ps->ar, &f->overloads, ps->p.overloads.items[k]);
    f->deprecated = ps->p.deprecated;
    f->line = line_no;
    LmStrList pieces = ARRAY_INIT;
    split_top(args, 0, args.len, &pieces);
    for (size_t k = 0; k < pieces.len; k++) {
        const StrView a = pieces.items[k];
        if (a.len == 0) continue;
        LmParam prm;
        memset(&prm, 0, sizeof prm);
        prm.name = ar_dup(ps->ar, a);
        for (size_t q = 0; q < ps->p.params.len; q++) {
            if (sv_eq(ps->p.params.items[q].name, a)) prm = ps->p.params.items[q];
        }
        AR_PUSH(ps->ar, &f->params, prm);
    }
    array_free(&pieces);
    LmMember mm = {LM_MEMBER_FUNCTION, f->name, sv_make("", 0), sv_make("", 0), f};
    add_member(m, f->owner, mm);
    AR_PUSH(ps->ar, &m->funcs, f);
}

// Reads a path such as a.b.c or a.b:c at s[*i]; false when s has none there.
static bool read_path(StrView s, size_t *ip, StrView *path, bool *method) {
    const size_t start = *ip;
    size_t i = start;
    *method = false;
    for (;;) {
        const size_t w = i;
        while (i < s.len && is_word(s.ptr[i])) i++;
        if (i == w || isdigit((unsigned char)s.ptr[w])) {
            *ip = start;
            return false;
        }
        if (i < s.len && (s.ptr[i] == '.' || s.ptr[i] == ':') && i + 1 < s.len && is_word(s.ptr[i + 1]) && !*method) {
            if (s.ptr[i] == ':') *method = true;
            i++;
            continue;
        }
        break;
    }
    *path = sub(s, start, i - start);
    *ip = i;
    return true;
}

static void enum_line(MetaParser *ps, StrView line);

static void code(MetaParser *ps, StrView line, int line_no) {
    LmModule *m = ps->m;
    size_t i = 0;
    bool local = false;
    if (starts_at(line, 0, "local ")) {
        local = true;
        i = 6;
        skip_spaces(line, &i);
    }
    if (starts_at(line, i, "function ")) {
        i += 9;
        skip_spaces(line, &i);
        StrView path;
        bool method = false;
        if (!read_path(line, &i, &path, &method)) return;
        skip_spaces(line, &i);
        if (i >= line.len || line.ptr[i] != '(') return;
        const size_t close = sv_find_char(line, ')', i);
        if (close == SV_NPOS) return;
        if (local) return;  // a local helper function: not part of the module
        add_function(ps, path, method, sub(line, i + 1, close - i - 1), line_no);
        return;
    }
    if (starts_at(line, 0, "return ")) {
        const StrView what = trim(sub(line, 7, SV_NPOS));
        if (m->root_type.len == 0 && what.len) {
            const StrView *t = strmap_get(&ps->path_type, what);
            if (t) {
                m->root_type = *t;
            } else if (strmap_has(&m->classes, what)) {
                m->root_type = ar_dup(ps->ar, what);
            }
        }
        return;
    }
    StrView path;
    bool method = false;
    if (!read_path(line, &i, &path, &method) || method) return;
    skip_spaces(line, &i);
    if (i >= line.len || line.ptr[i] != '=' || (i + 1 < line.len && line.ptr[i + 1] == '=')) return;
    i++;
    skip_spaces(line, &i);
    const StrView value = sub(line, i, SV_NPOS);
    if (starts_at(value, 0, "function") && (value.len == 8 || !is_word(value.ptr[8]))) {
        const size_t open = sv_find_char(value, '(', 0);
        const size_t close = sv_find_char(value, ')', open == SV_NPOS ? 0 : open);
        if (open != SV_NPOS && close != SV_NPOS && !local)
            add_function(ps, path, false, sub(value, open + 1, close - open - 1), line_no);
        return;
    }
    const size_t dot = sv_rfind_char(path, '.');
    const StrView owner = dot == SV_NPOS ? sv_make("", 0) : type_of_path(ps, sub(path, 0, dot));
    const StrView name = dot == SV_NPOS ? path : sub(path, dot + 1, SV_NPOS);
    if (ps->p.cls.len) {
        bool added = false;
        StrView *slot = strmap_put(&ps->path_type, path, &added);
        *slot = ps->p.cls;
        if (!local && dot != SV_NPOS) {
            LmMember mm = {LM_MEMBER_CLASS, ar_dup(ps->ar, name), ps->p.cls, sv_make("", 0), NULL};
            add_member(m, owner, mm);
        }
        return;
    }
    if (ps->p.enm.len) {
        bool added = false;
        StrView *slot = strmap_put(&ps->path_type, path, &added);
        *slot = ps->p.enm;
        if (!local && dot != SV_NPOS) {
            LmMember mm = {LM_MEMBER_ENUM, ar_dup(ps->ar, name), ps->p.enm, sv_make("", 0), NULL};
            add_member(m, owner, mm);
        }
        if (value.len && value.ptr[0] == '{') {
            ps->enum_open = ps->p.enm;
            enum_line(ps, sub(value, 1, SV_NPOS));
        }
        return;
    }
    if (local || dot == SV_NPOS) return;
    // A plain value: a field of its owner.
    LmMember mm = {LM_MEMBER_FIELD, ar_dup(ps->ar, name), sv_make("", 0), join(ps->ar, &ps->p.doc), NULL};
    if (ps->p.type.len) {
        mm.type = ps->p.type;
    } else if (value.len && (value.ptr[0] == '"' || value.ptr[0] == '\'' || value.ptr[0] == '[')) {
        mm.type = SV_LIT("string");
    } else if (value.len && (isdigit((unsigned char)value.ptr[0]) || value.ptr[0] == '-')) {
        mm.type = SV_LIT("number");
    } else if (starts_at(value, 0, "true") || starts_at(value, 0, "false")) {
        mm.type = SV_LIT("boolean");
    } else if (value.len && value.ptr[0] == '{') {
        mm.type = SV_LIT("table");
    }
    add_member(m, owner, mm);
}

// `Name = value,` entries of an enum table, up to its closing brace.
static void enum_line(MetaParser *ps, StrView line) {
    LmEnum *e = enum_get_or_add(ps->m, ps->enum_open);
    size_t i = 0;
    while (i < line.len) {
        skip_spaces(line, &i);
        if (i >= line.len) break;
        if (line.ptr[i] == '}') {
            ps->enum_open = sv_make("", 0);
            return;
        }
        if (starts_at(line, i, "--")) break;
        StrView key;
        if (line.ptr[i] == '[') {
            const size_t close = sv_find_char(line, ']', i);
            if (close == SV_NPOS) break;
            key = trim(sub(line, i + 1, close - i - 1));
            if (key.len >= 2 && (key.ptr[0] == '"' || key.ptr[0] == '\'')) key = sub(key, 1, key.len - 2);
            i = close + 1;
        } else {
            const size_t s = i;
            while (i < line.len && is_word(line.ptr[i])) i++;
            key = sub(line, s, i - s);
            if (key.len == 0) {
                i++;
                continue;
            }
        }
        skip_spaces(line, &i);
        StrView value = sv_make("", 0);
        if (i < line.len && line.ptr[i] == '=') {
            i++;
            const size_t s = i;
            int depth = 0;
            while (i < line.len) {
                const char c = line.ptr[i];
                if (c == '{' || c == '(') {
                    depth++;
                } else if (c == ')') {
                    depth--;
                } else if (c == '}') {
                    if (depth == 0) break;
                    depth--;
                } else if ((c == ',' || c == ';') && depth == 0) {
                    break;
                }
                i++;
            }
            value = trim(sub(line, s, i - s));
        }
        if (key.len) {
            const LmEnumMember em = {ar_dup(ps->ar, key), ar_dup(ps->ar, value)};
            AR_PUSH(ps->ar, &e->members, em);
        }
        if (i < line.len && (line.ptr[i] == ',' || line.ptr[i] == ';')) i++;
    }
}

static void meta_run(MetaParser *ps, StrView text) {
    LmModule *m = ps->m;
    int line_no = -1;
    size_t pos = 0;
    // std::getline: '\n'-separated, a last line without one included, nothing after a final '\n'.
    while (pos < text.len) {
        size_t nl = sv_find_char(text, '\n', pos);
        StrView raw = nl == SV_NPOS ? sub(text, pos, SV_NPOS) : sub(text, pos, nl - pos);
        pos = nl == SV_NPOS ? text.len : nl + 1;
        line_no++;
        if (raw.len && raw.ptr[raw.len - 1] == '\r') raw.len--;
        const StrView line = trim(raw);
        if (ps->enum_open.len) {
            enum_line(ps, line);
            continue;
        }
        if (starts_at(line, 0, "---") && (line.len == 3 || line.ptr[3] != '-')) {
            annotation(ps, sub(line, 3, SV_NPOS), line_no);
            continue;
        }
        if (line.len == 0 || starts_at(line, 0, "--")) {
            pending_reset(&ps->p);
            ps->current_class = sv_make("", 0);
            continue;
        }
        code(ps, line, line_no);
        pending_reset(&ps->p);
        ps->current_class = sv_make("", 0);
    }
    if (m->root_type.len == 0) {
        if (strmap_has(&m->classes, m->meta_name)) m->root_type = m->meta_name;
    }
}

// ---- the module -----------------------------------------------------------------------------------------------

static Once g_once = ONCE_INIT;
static Mutex g_mutex;
static void init_mutex(void) { mutex_init(&g_mutex); }
static void lock(void) {
    once_run(&g_once, init_mutex);
    mutex_lock(&g_mutex);
}
static void unlock(void) { mutex_unlock(&g_mutex); }

LmModule *lua_meta_parse(StrView text, StrView path) {
    LmModule *m = xcalloc(1, sizeof *m);
    arena_init(&m->arena);
    strmap_init(&m->classes, sizeof(LmClass *));
    strmap_init(&m->enums, sizeof(LmEnum *));
    strmap_init(&m->members, sizeof(LmMemberList *));
    m->refs = 1;
    m->path = ar_dup(&m->arena, path);
    m->meta_name = m->root_type = sv_make("", 0);
    MetaParser ps;
    memset(&ps, 0, sizeof ps);
    ps.m = m;
    ps.ar = &m->arena;
    strmap_init(&ps.path_type, sizeof(StrView));
    // Pending views into `text` (docs) are copied when kept: give them a stable home first.
    const StrView own = ar_dup(&m->arena, text);
    meta_run(&ps, own);
    pending_reset(&ps.p);
    strmap_free(&ps.path_type);
    return m;
}

void lua_meta_module_ref(LmModule *m) {
    lock();
    m->refs++;
    unlock();
}

void lua_meta_module_unref(LmModule *m) {
    if (!m) return;
    lock();
    const int left = --m->refs;
    unlock();
    if (left > 0) return;
    strmap_free(&m->classes);
    strmap_free(&m->enums);
    strmap_free(&m->members);
    arena_free(&m->arena);
    free(m);
}

const LmClass *lua_meta_class(const LmModule *m, StrView name) {
    LmClass *const *c = strmap_get(&m->classes, name);
    return c ? *c : NULL;
}

const LmEnum *lua_meta_enum(const LmModule *m, StrView name) {
    LmEnum *const *e = strmap_get(&m->enums, name);
    return e ? *e : NULL;
}

bool lua_meta_has_members(const LmModule *m, StrView type) { return strmap_has(&m->members, type); }

// The types a member lookup visits: `type`, then its bases breadth-first, at most 64, each once.
// `visit` returns true to stop.
typedef bool (*TypeVisit)(const LmMemberList *own, void *ctx);

static void walk_types(const LmModule *m, StrView type, TypeVisit visit, void *ctx) {
    LmStrList queue = ARRAY_INIT;
    StrMap seen;
    strmap_init(&seen, 1);
    array_push(&queue, type);
    for (size_t q = 0; q < queue.len && q < 64; q++) {
        const StrView t = queue.items[q];
        bool added = false;
        strmap_put(&seen, t, &added);
        if (!added) continue;
        LmMemberList *const *own = strmap_get(&m->members, t);
        if (own && visit(*own, ctx)) break;
        const LmClass *c = lua_meta_class(m, t);
        if (c) {
            for (size_t i = 0; i < c->bases.len; i++) array_push(&queue, c->bases.items[i]);
        }
    }
    strmap_free(&seen);
    array_free(&queue);
}

typedef struct MembersCtx {
    StrMap seen_names;
    LmMemberRefs *out;
} MembersCtx;

static bool members_visit(const LmMemberList *own, void *vctx) {
    MembersCtx *c = vctx;
    for (size_t i = 0; i < own->len; i++) {
        bool added = false;
        strmap_put(&c->seen_names, own->items[i].name, &added);
        if (added) array_push(c->out, &own->items[i]);
    }
    return false;
}

void lua_meta_members(const LmModule *m, StrView type, LmMemberRefs *out) {
    MembersCtx c;
    strmap_init(&c.seen_names, 1);
    c.out = out;
    walk_types(m, type, members_visit, &c);
    strmap_free(&c.seen_names);
}

typedef struct MemberCtx {
    StrView name;
    const LmMember *found;
} MemberCtx;

static bool member_visit(const LmMemberList *own, void *vctx) {
    MemberCtx *c = vctx;
    for (size_t i = 0; i < own->len; i++) {
        if (sv_eq(own->items[i].name, c->name)) {
            c->found = &own->items[i];
            return true;
        }
    }
    return false;
}

const LmMember *lua_meta_member(const LmModule *m, StrView type, StrView name) {
    MemberCtx c = {name, NULL};
    walk_types(m, type, member_visit, &c);
    return c.found;
}

// ---- files -----------------------------------------------------------------------------------------------------

// A regular file's modification time and size (what std::filesystem's last_write_time/file_size need).
static bool file_stamp(const char *path, long long *stamp) {
    if (!fs_is_file(path)) return false;
    int64_t ns = 0;
    uint64_t size = 0;
    if (!fs_mtime_ns(path, &ns) || !fs_file_size(path, &size)) return false;
    *stamp = (long long)ns ^ ((long long)size << 1);
    return true;
}

// JSON with // and /* */ comments and trailing commas (".luarc.jsonc") as plain JSON.
static void strip_jsonc(Str *out, StrView s) {
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        if (c == '"') {
            const size_t start = i;
            for (i++; i < s.len && s.ptr[i] != '"'; i++) {
                if (s.ptr[i] == '\\') i++;
            }
            str_append(out, sub(s, start, i - start + 1));
            continue;
        }
        if (c == '/' && i + 1 < s.len && s.ptr[i + 1] == '/') {
            while (i < s.len && s.ptr[i] != '\n') i++;
            str_push(out, '\n');
            continue;
        }
        if (c == '/' && i + 1 < s.len && s.ptr[i + 1] == '*') {
            const size_t e = sv_find(s, SV_LIT("*/"), i + 2);
            i = e == SV_NPOS ? s.len : e + 1;
            continue;
        }
        if (c == ',') {
            size_t j = i + 1;
            while (j < s.len && isspace((unsigned char)s.ptr[j])) j++;
            if (j < s.len && (s.ptr[j] == '}' || s.ptr[j] == ']')) continue;
        }
        str_push(out, c);
    }
}

static void expand_home(Str *out, StrView p) {
    if (p.len >= 1 && p.ptr[0] == '~' && (p.len == 1 || p.ptr[1] == '/')) {
        const char *home = getenv("HOME");
        if (home) {
            str_append_cstr(out, home);
            str_append(out, sub(p, 1, SV_NPOS));
            return;
        }
    }
    str_append(out, p);
}

// std::filesystem::path::parent_path on a '/'-separated path (libstdc++'s): the text before
// the last component and the separators in front of it; a path that is all root is its own
// parent, and the parent of "/a" (or "//a") is "/". Appends to `out`.
static void parent_path(Str *out, StrView p) {
    size_t root = 0;
    while (root < p.len && p.ptr[root] == '/') root++;
    if (root == p.len) {  // no relative part
        str_append(out, p);
        return;
    }
    size_t k;
    if (p.ptr[p.len - 1] == '/') {
        k = p.len;  // the last component is the empty name after a trailing '/'
    } else {
        k = p.len;
        while (k > 0 && p.ptr[k - 1] != '/') k--;
        if (k == 0) return;  // a single name: no parent
    }
    while (k > root && p.ptr[k - 1] == '/') k--;
    str_append(out, sv_make(p.ptr, k == root && root ? 1 : k));  // the root directory alone: "/"
}

typedef struct CachedLuarc {
    long long stamp;
    StrList libs;
} CachedLuarc;

typedef struct CachedStub {
    long long stamp;
    LmModule *module;  // null: not a meta file
} CachedStub;

static StrMap g_luarcs;  // path -> CachedLuarc
static StrMap g_stubs;   // path -> CachedStub
static bool g_maps_ready;

static void maps_ready(void) {
    if (g_maps_ready) return;
    strmap_init(&g_luarcs, sizeof(CachedLuarc));
    strmap_init(&g_stubs, sizeof(CachedStub));
    g_maps_ready = true;
}

static void luarc_take(const JsonValue *arr, StrView dir, StrList *out) {
    if (!arr || arr->type != JSON_ARRAY) return;
    for (size_t i = 0; i < arr->len; i++) {
        const JsonValue *e = &arr->items[i];
        if (e->type != JSON_STRING) continue;
        const StrView raw = str_view(&e->string);
        if (raw.len == 0 || raw.ptr[0] == '$') continue;  // ${3rd}/..., ${addons}: lua-language-server's own
        Str p = STR_INIT;
        expand_home(&p, raw);
        Str fp = STR_INIT;
        if (path_is_absolute(str_view(&p))) {
            str_append(&fp, str_view(&p));
        } else {
            fp = path_join(dir, str_view(&p));
        }
        path_lexically_normal(&fp);
        strlist_push(out, str_view(&fp));
        str_free(&fp);
        str_free(&p);
    }
}

static const JsonValue *jget(const JsonValue *v, const char *key) {
    if (!v || v->type != JSON_OBJECT) return NULL;
    return json_object_get(v, sv_from_cstr(key));
}

static void luarc_libraries(const char *luarc, StrList *out) {
    Str text = STR_INIT;
    if (!fs_read_file(luarc, &text)) {
        str_free(&text);
        return;
    }
    Str plain = STR_INIT;
    strip_jsonc(&plain, str_view(&text));
    JsonValue j;
    json_init(&j);
    if (json_parse(str_view(&plain), &j) && j.type == JSON_OBJECT) {
        Str dir = STR_INIT;
        parent_path(&dir, sv_from_cstr(luarc));
        luarc_take(jget(&j, "workspace.library"), str_view(&dir), out);
        luarc_take(jget(&j, "Lua.workspace.library"), str_view(&dir), out);
        luarc_take(jget(jget(&j, "workspace"), "library"), str_view(&dir), out);
        luarc_take(jget(jget(jget(&j, "Lua"), "workspace"), "library"), str_view(&dir), out);
        str_free(&dir);
    }
    json_free(&j);
    str_free(&plain);
    str_free(&text);
}

static void strlist_append_all(StrList *out, const StrList *in) {
    for (size_t i = 0; i < in->len; i++) strlist_push(out, str_view(&in->items[i]));
}

void lua_meta_library_dirs(StrView doc_path, StrList *out) {
    const char *env = getenv("MEP_LUA_LIBRARY");
    if (env) {
#if defined(_WIN32)
        const char sep = ';';
#else
        const char sep = ':';
#endif
        Str cur = STR_INIT;
        for (const char *p = env;; p++) {
            if (*p == sep || *p == 0) {
                if (cur.len) {
                    Str e = STR_INIT;
                    expand_home(&e, str_view(&cur));
                    strlist_push(out, str_view(&e));
                    str_free(&e);
                }
                str_clear(&cur);
                if (*p == 0) break;
            } else {
                str_push(&cur, *p);
            }
        }
        str_free(&cur);
    }
    if (doc_path.len == 0) return;
    Str dir = STR_INIT;
    parent_path(&dir, doc_path);
    for (int depth = 0; depth < 64 && dir.len; depth++) {
        static const char *const names[] = {".luarc.json", ".luarc.jsonc"};
        for (size_t k = 0; k < 2; k++) {
            Str f = path_join(str_view(&dir), sv_from_cstr(names[k]));
            long long stamp = 0;
            if (!file_stamp(str_cstr(&f), &stamp)) {
                str_free(&f);
                continue;
            }
            StrList libs = STRLIST_INIT;
            lock();
            maps_ready();
            CachedLuarc *c = strmap_get(&g_luarcs, str_view(&f));
            if (c && c->stamp == stamp) {
                strlist_append_all(&libs, &c->libs);
            } else {
                luarc_libraries(str_cstr(&f), &libs);
                bool added = false;
                c = strmap_put(&g_luarcs, str_view(&f), &added);
                if (!added) strlist_free(&c->libs);
                c->stamp = stamp;
                memset(&c->libs, 0, sizeof c->libs);
                strlist_append_all(&c->libs, &libs);
            }
            unlock();
            strlist_append_all(out, &libs);
            strlist_free(&libs);
            str_free(&f);
            str_free(&dir);
            return;  // the nearest one wins, as lua-language-server's workspace root does
        }
        Str up = STR_INIT;
        parent_path(&up, str_view(&dir));
        const bool same = sv_eq(str_view(&up), str_view(&dir));
        str_free(&dir);
        dir = up;
        if (same) break;
    }
    str_free(&dir);
}

// Whether one of the first 20 lines (within the first 4096 bytes) says ---@meta.
static bool declares_meta(StrView text) {
    const StrView head = sub(text, 0, 4096);
    size_t pos = 0;
    for (int k = 0; k < 20 && pos < head.len; k++) {
        const size_t nl = sv_find_char(head, '\n', pos);
        const StrView l = nl == SV_NPOS ? sub(head, pos, SV_NPOS) : sub(head, pos, nl - pos);
        pos = nl == SV_NPOS ? head.len : nl + 1;
        if (starts_at(trim(l), 0, "---@meta")) return true;
    }
    return false;
}

LmModule *lua_meta_find(const StrList *dirs, StrView name) {
    if (name.len == 0) return NULL;
    Str rel = STR_INIT;
    for (size_t i = 0; i < name.len; i++) {
        const char c = name.ptr[i];
        if (c == '.') {
            str_push(&rel, '/');
        } else if (is_word(c) || c == '-') {
            str_push(&rel, c);
        } else {
            str_free(&rel);
            return NULL;  // no "..", no absolute paths
        }
    }
    LmModule *found = NULL;
    for (size_t d = 0; d < dirs->len && !found; d++) {
        for (int k = 0; k < 2 && !found; k++) {
            Str cand = STR_INIT;
            str_append(&cand, str_view(&dirs->items[d]));
            str_push(&cand, '/');
            str_append(&cand, str_view(&rel));
            str_append_cstr(&cand, k == 0 ? ".lua" : "/init.lua");
            long long stamp = 0;
            if (!file_stamp(str_cstr(&cand), &stamp)) {
                str_free(&cand);
                continue;
            }
            bool cached = false;
            lock();
            maps_ready();
            CachedStub *c = strmap_get(&g_stubs, str_view(&cand));
            if (c && c->stamp == stamp) {
                cached = true;
                if (c->module) {
                    c->module->refs++;
                    found = c->module;
                }
            }
            unlock();
            if (cached) {
                str_free(&cand);
                continue;
            }
            Str text = STR_INIT;
            if (!fs_read_file(str_cstr(&cand), &text)) {
                str_free(&text);
                str_free(&cand);
                continue;
            }
            // Only a declared meta file: an ordinary Lua module is code, not documentation.
            LmModule *mod = declares_meta(str_view(&text)) ? lua_meta_parse(str_view(&text), str_view(&cand)) : NULL;
            str_free(&text);
            lock();
            bool added = false;
            c = strmap_put(&g_stubs, str_view(&cand), &added);
            LmModule *old = added ? NULL : c->module;
            c->stamp = stamp;
            c->module = mod;
            if (mod) {
                mod->refs++;  // lua_meta_parse's reference is the cache's; this one is returned
                found = mod;
            }
            unlock();
            if (old) lua_meta_module_unref(old);
            str_free(&cand);
        }
    }
    str_free(&rel);
    return found;
}

// ---- rendering -------------------------------------------------------------------------------------------------

StrView lua_meta_class_of_type_view(StrView type) {
    const StrView t = trim(type);
    // A union: the first alternative that is not nil.
    int depth = 0;
    size_t from = 0;
    for (size_t i = 0; i <= t.len; i++) {
        bool cut = i == t.len;
        if (!cut) {
            const char c = t.ptr[i];
            if (c == '(' || c == '[' || c == '{' || c == '<') {
                depth++;
            } else if (c == ')' || c == ']' || c == '}' || c == '>') {
                depth--;
            } else if (c == '|' && depth == 0) {
                cut = true;
            }
        }
        if (!cut) continue;
        StrView a = trim(sub(t, from, i - from));
        from = i + 1;
        while (a.len && a.ptr[a.len - 1] == '?') a.len--;
        if (a.len == 0 || sv_eq_cstr(a, "nil")) continue;
        for (size_t k = 0; k < a.len; k++) {
            if (!is_word(a.ptr[k]) && a.ptr[k] != '.') return sv_make("", 0);
        }
        return a;
    }
    return sv_make("", 0);
}

void lua_meta_class_of_type(Str *out, StrView type) { str_append(out, lua_meta_class_of_type_view(type)); }

void lua_meta_param_text(Str *out, const LmParam *p) {
    str_append(out, p->name);
    if (p->optional && !sv_eq_cstr(p->name, "...")) str_push(out, '?');
    if (p->type.len) {
        StrView t = p->type;
        if (p->optional && t.len > 1 && t.ptr[t.len - 1] == '?' && sv_find_char(t, '|', 0) == SV_NPOS) t.len--;
        str_append_cstr(out, ": ");
        str_append(out, t);
    }
}

static void returns_text(Str *out, const LmReturnList *rs) {
    for (size_t i = 0; i < rs->len; i++) {
        if (i) str_append_cstr(out, ", ");
        if (rs->items[i].type.len) {
            str_append(out, rs->items[i].type);
        } else {
            str_append_cstr(out, "any");
        }
    }
}

static void footer(Str *out, const LmModule *m) {
    const StrView file = path_basename(m->path);
    str_append_cstr(out, "\n\n*");
    if (m->meta_name.len == 0) {
        str_append(out, file);
    } else {
        str_push(out, '`');
        str_append(out, m->meta_name);
        str_push(out, '`');
    }
    str_append_cstr(out, " (LuaCATS stub");
    if (m->meta_name.len) {
        str_push(out, ' ');
        str_append(out, file);
    }
    str_append_cstr(out, ")*");
}

void lua_meta_signature(Str *out, const LmFunc *f, StrView display) {
    if (display.len) {
        str_append(out, display);
    } else {
        if (f->owner.len) {
            str_append(out, f->owner);
            str_push(out, f->method ? ':' : '.');
        }
        str_append(out, f->name);
    }
    str_push(out, '(');
    for (size_t i = 0; i < f->params.len; i++) {
        if (i) str_append_cstr(out, ", ");
        lua_meta_param_text(out, &f->params.items[i]);
    }
    str_push(out, ')');
}

void lua_meta_func_hover(Str *out, const LmModule *m, const LmFunc *f, StrView display) {
    str_append_cstr(out, "```lua\nfunction ");
    lua_meta_signature(out, f, display);
    if (f->returns.len) {
        str_append_cstr(out, " -> ");
        returns_text(out, &f->returns);
    }
    str_append_cstr(out, "\n```");
    if (f->deprecated) str_append_cstr(out, "\n\n**Deprecated.**");
    if (f->doc.len) {
        str_append_cstr(out, "\n\n");
        str_append(out, f->doc);
    }
    bool param_docs = false, return_docs = false;
    for (size_t i = 0; i < f->params.len; i++) param_docs = param_docs || f->params.items[i].doc.len;
    for (size_t i = 0; i < f->returns.len; i++) return_docs = return_docs || f->returns.items[i].doc.len;
    if (param_docs) {
        str_append_cstr(out, "\n\n**Parameters**\n");
        for (size_t i = 0; i < f->params.len; i++) {
            const LmParam *p = &f->params.items[i];
            str_append_cstr(out, "\n- `");
            str_append(out, p->name);
            str_push(out, '`');
            if (p->type.len) {
                str_append_cstr(out, " `");
                str_append(out, p->type);
                str_push(out, '`');
            }
            if (p->optional) str_append_cstr(out, " *(optional)*");
            if (p->doc.len) {
                str_append_cstr(out, ": ");
                str_append(out, p->doc);
            }
        }
    }
    if (return_docs) {
        str_append_cstr(out, "\n\n**Returns**\n");
        for (size_t i = 0; i < f->returns.len; i++) {
            const LmReturn *r = &f->returns.items[i];
            str_append_cstr(out, "\n- `");
            if (r->type.len) {
                str_append(out, r->type);
            } else {
                str_append_cstr(out, "any");
            }
            str_push(out, '`');
            if (r->name.len) {
                str_push(out, ' ');
                str_append(out, r->name);
            }
            if (r->doc.len) {
                str_append_cstr(out, ": ");
                str_append(out, r->doc);
            }
        }
    }
    if (f->overloads.len) {
        str_append_cstr(out, "\n\n**Overloads**\n\n```lua");
        for (size_t i = 0; i < f->overloads.len; i++) {
            str_push(out, '\n');
            str_append(out, f->overloads.items[i]);
        }
        str_append_cstr(out, "\n```");
    }
    footer(out, m);
}

void lua_meta_fun_params(StrView fun, LmParamList *out) {
    const size_t open = sv_find_char(fun, '(', 0);
    if (open == SV_NPOS) return;
    const size_t close = matching(fun, open);
    if (close == SV_NPOS) return;
    LmStrList pieces = ARRAY_INIT;
    split_top(fun, open + 1, close, &pieces);
    for (size_t i = 0; i < pieces.len; i++) {
        const StrView piece = pieces.items[i];
        if (piece.len == 0) continue;
        LmParam p;
        memset(&p, 0, sizeof p);
        const size_t colon = sv_find_char(piece, ':', 0);
        p.name = trim(sub(piece, 0, colon));
        if (colon != SV_NPOS) p.type = trim(sub(piece, colon + 1, SV_NPOS));
        if (p.name.len && p.name.ptr[p.name.len - 1] == '?') {
            p.optional = true;
            p.name.len--;
        }
        array_push(out, p);
    }
    array_free(&pieces);
}

void lua_meta_fun_return(Str *out, StrView fun) {
    const size_t open = sv_find_char(fun, '(', 0);
    if (open == SV_NPOS) return;
    const size_t close = matching(fun, open);
    if (close == SV_NPOS) return;
    size_t i = close + 1;
    skip_spaces(fun, &i);
    if (i >= fun.len || fun.ptr[i] != ':') return;
    i++;
    read_type(out, fun, &i);
}

void lua_meta_class_hover(Str *out, const LmModule *m, const LmClass *c) {
    str_append_cstr(out, "```lua\nclass ");
    str_append(out, c->name);
    for (size_t i = 0; i < c->bases.len; i++) {
        str_append_cstr(out, i ? ", " : " : ");
        str_append(out, c->bases.items[i]);
    }
    str_append_cstr(out, "\n```");
    if (c->doc.len) {
        str_append_cstr(out, "\n\n");
        str_append(out, c->doc);
    }
    if (c->overloads.len) {
        str_append_cstr(out, "\n\n**Constructors**\n\n```lua");
        for (size_t k = 0; k < c->overloads.len; k++) {
            str_push(out, '\n');
            str_append(out, c->name);
            str_push(out, '(');
            LmParamList ps = ARRAY_INIT;
            lua_meta_fun_params(c->overloads.items[k], &ps);
            for (size_t i = 0; i < ps.len; i++) {
                if (i) str_append_cstr(out, ", ");
                lua_meta_param_text(out, &ps.items[i]);
            }
            array_free(&ps);
            str_push(out, ')');
        }
        str_append_cstr(out, "\n```");
    }
    // Fields and methods, inherited ones included.
    Str fields = STR_INIT, methods = STR_INIT, statics = STR_INIT;
    LmMemberRefs all = ARRAY_INIT;
    lua_meta_members(m, c->name, &all);
    for (size_t i = 0; i < all.len; i++) {
        const LmMember *mm = all.items[i];
        if (mm->kind == LM_MEMBER_FIELD) {
            str_append_cstr(&fields, "\n- `");
            str_append(&fields, mm->name);
            str_push(&fields, '`');
            if (mm->type.len) {
                str_append_cstr(&fields, " `");
                str_append(&fields, mm->type);
                str_push(&fields, '`');
            }
            if (mm->doc.len) {
                str_append_cstr(&fields, ": ");
                str_append(&fields, mm->doc);
            }
        } else if (mm->kind == LM_MEMBER_FUNCTION) {
            Str *dst = mm->func->method ? &methods : &statics;
            if (dst->len) str_append_cstr(dst, ", ");
            str_push(dst, '`');
            str_append(dst, mm->name);
            str_push(dst, '`');
        }
    }
    array_free(&all);
    if (fields.len) {
        str_append_cstr(out, "\n\n**Fields**\n");
        str_append(out, str_view(&fields));
    }
    if (methods.len) {
        str_append_cstr(out, "\n\n**Methods:** ");
        str_append(out, str_view(&methods));
    }
    if (statics.len) {
        str_append_cstr(out, "\n\n**Static functions:** ");
        str_append(out, str_view(&statics));
    }
    str_free(&fields);
    str_free(&methods);
    str_free(&statics);
    footer(out, m);
}

void lua_meta_enum_hover(Str *out, const LmModule *m, const LmEnum *e) {
    str_append_cstr(out, "```lua\nenum ");
    str_append(out, e->name);
    str_append_cstr(out, "\n```");
    if (e->doc.len) {
        str_append_cstr(out, "\n\n");
        str_append(out, e->doc);
    }
    if (e->members.len) {
        str_append_cstr(out, "\n\n```lua");
        for (size_t i = 0; i < e->members.len; i++) {
            str_push(out, '\n');
            str_append(out, e->members.items[i].name);
            if (e->members.items[i].value.len) {
                str_append_cstr(out, " = ");
                str_append(out, e->members.items[i].value);
            }
        }
        str_append_cstr(out, "\n```");
    }
    footer(out, m);
}
