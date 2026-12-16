#include "dart_lsp_resolve.h"
static StrView strip_nullable(StrView t) {
    if (!t.len) return SV_LIT("");
    t = sv_trim(t);
    while (t.len && t.ptr[t.len - 1] == '?')
        t.len--;
    return t;
}
static StrView element_of(Analyzer *x, StrView type) {
    StrView b = base_name(type);
    IndexedStrings args = type_args(x->arena, type);
    if (sv_eq_cstr(b, "String")) return SV_LIT("String");
    if (sv_eq_cstr(b, "Map"))
        return args.len == 2 ? indexed_concat(x->arena, SV_LIT("MapEntry<"), args.items[0], SV_LIT(", "), args.items[1],
                                              SV_LIT(">"))
                             : SV_LIT("MapEntry");
    if (args.len && (sv_eq_cstr(b, "List") || sv_eq_cstr(b, "Iterable") || sv_eq_cstr(b, "Set") ||
                     sv_eq_cstr(b, "Stream") || sv_eq_cstr(b, "Queue")))
        return args.items[0];
    return SV_LIT("");
}
static StrView index_of(Analyzer *x, StrView type) {
    StrView b = base_name(type);
    IndexedStrings args = type_args(x->arena, type);
    if (sv_eq_cstr(b, "List") && args.len) return args.items[0];
    if (sv_eq_cstr(b, "Map") && args.len == 2) return indexed_concat(x->arena, args.items[1], SV_LIT("?"));
    return sv_eq_cstr(b, "String") ? SV_LIT("String") : SV_LIT("");
}
static bool is_prefix(Analyzer *x, StrView name) {
    Imports imports = x->doc->decls->imports;
    for (size_t i = 0; i < imports.len; i++)
        if (sv_eq(imports.items[i].prefix, name)) return true;
    return false;
}
StrView local_type(Analyzer *x, const Local *l);
static Ty decl_value(const Decl *d, bool call);
static Ty eval(Analyzer *x, int s, int e);
static Ty selectors(Analyzer *x, Ty cur, int k, int e);
static StrView builtin_member_type(Analyzer *x, StrView type, StrView name);
Ty receiver_type(Analyzer *x, int dot);
static Ty prefix_value(Analyzer *x, StrView prefix, StrView name, bool call) {
    Refs hits = prefix_named(x, prefix, name);
    return hits.len ? decl_value(decl_of(hits.items[0]), call) : (Ty){0};
}
StrView local_type(Analyzer *x, const Local *l) {
    if (l->type.len) return l->type;
    if (l->init_s < 0 || ++x->guard > 60) return SV_LIT("");
    const Ty t = eval(x, l->init_s, l->init_e);
    if (t.meta) return SV_LIT("");
    return l->element ? element_of(x, t.name) : t.name;
}

static Ty decl_value(const Decl *d, bool call) {
    Ty t = {0};
    switch (d->kind) {
        case DK_CLASS:
        case DK_MIXIN:
        case DK_ENUM:
        case DK_EXTTYPE:
        case DK_TYPEDEF:
            t.name = d->name;
            t.meta = !call;
            return t;
        case DK_CONSTRUCTOR: t.name = d->container; return t;
        case DK_FUNCTION:
        case DK_METHOD:
        case DK_OPERATOR: t.name = call ? d->type : SV_LIT("Function"); return t;
        default: t.name = d->type; return t;
    }
}

static Ty eval(Analyzer *x, int s, int e) {
    const Doc *doc = x->doc;
    Ty cur = {0};
    if (++x->guard > 200) return cur;
    int k = s;
    while (k < e && is_comment(tok_at(doc, k)))
        k++;
    bool await = false;
    while (k < e && (is_w(tok_at(doc, k), "await") || is_w(tok_at(doc, k), "const") || is_w(tok_at(doc, k), "new"))) {
        if (sv_eq_cstr(tok_at(doc, k).text, "await")) await = true;
        k = next_sig(doc, k);
    }
    if (k >= e) return cur;
    Token t = tok_at(doc, k);
    if (t.kind == TK_STRING) {
        cur.name = SV_LIT("String");
        // Adjacent string pieces and interpolations.
        while (k + 1 < e && (tok_at(doc, k + 1).kind == TK_STRING || tok_at(doc, k + 1).interp))
            k++;
        k++;
    } else if (t.kind == TK_NUMBER) {
        cur.name = sv_find_char(t.text, '.', 0) != SV_NPOS ? SV_LIT("double") : SV_LIT("int");
        k++;
    } else if (is_w(t, "true") || is_w(t, "false")) {
        cur.name = SV_LIT("bool");
        k++;
    } else if (is_w(t, "this")) {
        cur.name = enclosing_type(doc, k);
        k++;
    } else if (is_w(t, "super")) {
        const Decl *td = enclosing_type_decl(doc, k);
        if (td && td->supers.len) cur.name = td->supers.items[0];
        k++;
    } else if (is_p(t, "(") && match_of(doc, k) > k) {
        cur = eval(x, k + 1, match_of(doc, k));
        k = match_of(doc, k) + 1;
    } else if (is_p(t, "[") && match_of(doc, k) > k) {
        cur.name = SV_LIT("List");
        k = match_of(doc, k) + 1;
    } else if (is_p(t, "<")) {
        int j = k, depth = 0;
        for (; j < e; j++) {
            if (is_p(tok_at(doc, j), "<")) depth++;
            if (is_p(tok_at(doc, j), ">")) depth--;
            if (is_p(tok_at(doc, j), ">>")) depth -= 2;
            if (depth <= 0) break;
        }
        StrView args = {0};
        for (int m = k; m <= j && m < e; m++)
            args = indexed_concat(x->arena, args,
                                  sv_eq_cstr(tok_at(doc, m).text, ">>") ? SV_LIT(">>") : tok_at(doc, m).text);
        const int open = j + 1;
        if (open < e && is_p(tok_at(doc, open), "["))
            cur.name = indexed_concat(x->arena, SV_LIT("List"), args);
        else if (open < e && is_p(tok_at(doc, open), "{"))
            cur.name =
                indexed_concat(x->arena, (sv_find_char(args, ',', 0) != SV_NPOS ? SV_LIT("Map") : SV_LIT("Set")), args);
        k = open < e && match_of(doc, open) > open ? match_of(doc, open) + 1 : e;
    } else if (is_p(t, "{") && match_of(doc, k) > k) {
        cur.name = SV_LIT("Map");
        k = match_of(doc, k) + 1;
    } else if (t.kind == TK_IDENT) {
        StrView name = t.text;
        int n = next_sig(doc, k);
        int call = -1;
        if (n < e && is_p(tok_at(doc, n), "<")) {
            // Explicit type arguments of a call: `f<int>(`.
            int j = n, depth = 0;
            for (; j < e; j++) {
                if (is_p(tok_at(doc, j), "<")) depth++;
                if (is_p(tok_at(doc, j), ">")) depth--;
                if (is_p(tok_at(doc, j), ">>")) depth -= 2;
                if (depth <= 0) break;
            }
            if (j + 1 < e && is_p(tok_at(doc, j + 1), "(")) n = j + 1;
        }
        if (n < e && is_p(tok_at(doc, n), "(")) call = n;
        const Local *l = local_at(doc, k, name);
        if (l) {
            cur.name = local_type(x, l);
            if (call >= 0) cur.name.len = 0;
        } else if (is_prefix(x, name)) {
            cur.prefix = name;
        } else {
            // Members of the enclosing type, then top-level declarations.
            Refs refs = {0};
            const StrView self = enclosing_type(doc, k);
            if (self.len) refs = member_named(x, self, name);
            if ((!refs.len)) {
                {
                    Refs list = named(x, name);
                    for (size_t ri = 0; ri < list.len; ri++) {
                        Ref r = list.items[ri];
                        if ((!decl_of(r)->container.len) || is_type_kind(decl_of(r)->kind))
                            arena_push(x->arena, &refs, r);
                    }
                }
            }
            // A type wins over a same-named constructor.
            const Ref *best = NULL;
            {
                Refs list = refs;
                for (size_t ri = 0; ri < list.len; ri++) {
                    Ref r = list.items[ri];
                    if (is_type_kind(decl_of(r)->kind)) {
                        best = &refs.items[ri];
                        break;
                    }
                }
            }
            if (!best && refs.len) best = &refs.items[0];
            if (best) cur = decl_value(decl_of(*best), call >= 0);
        }
        k = call >= 0 && match_of(doc, call) > call ? match_of(doc, call) + 1 : k + 1;
    } else {
        return cur;
    }
    if (await) {
        const StrView b = base_name(cur.name);
        if (sv_eq_cstr(b, "Future") || sv_eq_cstr(b, "FutureOr")) {
            IndexedStrings args = type_args(x->arena, cur.name);
            if (args.len) cur.name = args.items[0];
        }
    }
    return selectors(x, cur, k, e);
}

static Ty selectors(Analyzer *x, Ty cur, int k, int e) {
    const Doc *doc = x->doc;
    while (k < e && ty_ok(cur)) {
        Token t = tok_at(doc, k);
        if (is_comment(t)) {
            k++;
            continue;
        }
        if (is_p(t, "!")) {
            cur.name = strip_nullable(cur.name);
            k++;
            continue;
        }
        if ((is_p(t, ".") || is_p(t, "?.")) && k + 1 < e && tok_at(doc, next_sig(doc, k)).kind == TK_IDENT) {
            const int m = next_sig(doc, k);
            StrView name = tok_at(doc, m).text;
            int n = next_sig(doc, m);
            if (n < e && is_p(tok_at(doc, n), "<")) {
                int j = n, depth = 0;
                for (; j < e; j++) {
                    if (is_p(tok_at(doc, j), "<")) depth++;
                    if (is_p(tok_at(doc, j), ">")) depth--;
                    if (depth <= 0) break;
                }
                if (j + 1 < e && is_p(tok_at(doc, j + 1), "(")) n = j + 1;
            }
            const bool call = n < e && is_p(tok_at(doc, n), "(");
            Ty next = {0};
            if (cur.prefix.len) {
                next = prefix_value(x, cur.prefix, name, call);
            } else {
                const bool meta = cur.meta;
                {
                    Refs list = member_named(x, cur.name, name);
                    for (size_t ri = 0; ri < list.len; ri++) {
                        Ref r = list.items[ri];
                        const Decl *d = decl_of(r);
                        if (meta && !(d->is_static || d->kind == DK_CONSTRUCTOR || d->kind == DK_ENUMVALUE)) continue;
                        if (!meta && (d->kind == DK_CONSTRUCTOR)) continue;
                        next = decl_value(d, call);
                        break;
                    }
                }
                if (!ty_ok(next) && !meta) next.name = builtin_member_type(x, cur.name, name);
            }
            cur = next;
            k = call && match_of(doc, n) > n ? match_of(doc, n) + 1 : m + 1;
            continue;
        }
        if ((is_p(t, "..") || is_p(t, "?.."))) {
            // A cascade keeps its target's type: skip to its end.
            return cur;
        }
        if (is_p(t, "[") && match_of(doc, k) > k) {
            cur.name = index_of(x, cur.name);
            cur.meta = false;
            k = match_of(doc, k) + 1;
            continue;
        }
        if (is_w(t, "as")) {
            StrView type = {0};
            int j = next_sig(doc, k);
            while (j < e &&
                   (tok_at(doc, j).kind == TK_IDENT || is_p(tok_at(doc, j), ".") || is_p(tok_at(doc, j), "?"))) {
                type = indexed_concat(x->arena, type, tok_at(doc, j).text);
                j++;
            }
            cur.name = type;
            cur.meta = false;
            k = j;
            continue;
        }
        break;
    }
    return cur;
}

static StrView builtin_member_type(Analyzer *x, StrView type, StrView name) {
    const StrView b = base_name(type);
    if (sv_eq_cstr(name, "toString")) return SV_LIT("String");
    if (sv_eq_cstr(name, "hashCode")) return SV_LIT("int");
    if (sv_eq_cstr(name, "runtimeType")) return SV_LIT("Type");
    if (sv_eq_cstr(b, "String") &&
        (sv_eq_cstr(name, "length") || sv_eq_cstr(name, "indexOf") || sv_eq_cstr(name, "codeUnitAt")))
        return SV_LIT("int");
    if (sv_eq_cstr(b, "String") &&
        (sv_eq_cstr(name, "toUpperCase") || sv_eq_cstr(name, "toLowerCase") || sv_eq_cstr(name, "trim") ||
         sv_eq_cstr(name, "substring") || sv_eq_cstr(name, "replaceAll") || sv_eq_cstr(name, "padLeft") ||
         sv_eq_cstr(name, "padRight"))) {
        return SV_LIT("String");
    }
    if ((sv_eq_cstr(b, "List") || sv_eq_cstr(b, "Set") || sv_eq_cstr(b, "Iterable") || sv_eq_cstr(b, "Map")) &&
        sv_eq_cstr(name, "length"))
        return SV_LIT("int");
    if ((sv_eq_cstr(b, "List") || sv_eq_cstr(b, "Set") || sv_eq_cstr(b, "Iterable")) &&
        (sv_eq_cstr(name, "first") || sv_eq_cstr(name, "last") || sv_eq_cstr(name, "single"))) {
        return element_of(x, type);
    }
    if ((sv_eq_cstr(b, "List") || sv_eq_cstr(b, "Set") || sv_eq_cstr(b, "Iterable")) && sv_eq_cstr(name, "toList"))
        return indexed_concat(x->arena, indexed_concat(x->arena, SV_LIT("List<"), element_of(x, type)), SV_LIT(">"));
    return SV_LIT("");
}

Ty receiver_type(Analyzer *x, int dot) {
    const Doc *doc = x->doc;
    Ty none = {0};
    if (dot <= 0) return none;
    const bool cascade = is_p(tok_at(doc, dot), "..") || is_p(tok_at(doc, dot), "?..");
    int k = prev_sig(doc, dot);
    int start = -1;
    if (cascade) {
        // The cascade's target: back to where the expression starts, then up to its first `..`.
        int j = k;
        while (j >= 0) {
            Token t = tok_at(doc, j);
            if ((is_p(t, ")") || is_p(t, "]") || is_p(t, "}")) && match_of(doc, j) >= 0 && match_of(doc, j) < j) {
                j = match_of(doc, j) - 1;
                continue;
            }
            if (is_p(t, ";") || is_p(t, "{") || is_p(t, "}") || is_p(t, "(") || is_p(t, "[") || is_p(t, ",") ||
                is_p(t, "=") || is_p(t, "=>") || is_w(t, "return") || is_p(t, ":")) {
                break;
            }
            j--;
        }
        start = j + 1;
        int first = dot;
        for (int m = start; m < dot; m++) {
            if ((is_p(tok_at(doc, m), "..") || is_p(tok_at(doc, m), "?..")) && tok_at(doc, m).kind == TK_PUNCT) {
                first = m;
                break;
            }
            if (match_of(doc, m) > m) m = match_of(doc, m);
        }
        Ty t = eval(x, start, first);
        t.meta = false;
        return t;
    }
    // Back over the chain: names, calls, indexes, `!`, `.`/`?.`.
    while (k >= 0) {
        Token t = tok_at(doc, k);
        if ((is_p(t, ")") || is_p(t, "]")) && match_of(doc, k) >= 0 && match_of(doc, k) < k) {
            const int open = match_of(doc, k);
            const int before = prev_sig(doc, open);
            if (is_p(t, ")") && before >= 0 &&
                (tok_at(doc, before).kind == TK_IDENT || is_p(tok_at(doc, before), ">")) &&
                !is_w(tok_at(doc, before), "return") && !is_w(tok_at(doc, before), "await")) {
                k = before;
                if (is_p(tok_at(doc, k), ">")) {
                    // `f<T>(...)`: back over the type arguments.
                    int depth = 0;
                    while (k >= 0) {
                        if (is_p(tok_at(doc, k), ">")) depth++;
                        if (is_p(tok_at(doc, k), "<")) depth--;
                        if (depth == 0) break;
                        k--;
                    }
                    k = prev_sig(doc, k);
                }
                start = k;
            } else if (is_p(t, "]") && before >= 0 &&
                       (tok_at(doc, before).kind == TK_IDENT || is_p(tok_at(doc, before), ")") ||
                        is_p(tok_at(doc, before), "]") || is_p(tok_at(doc, before), "!"))) {
                k = before;
                continue;
            } else {
                start = open;
                break;
            }
        } else if (t.kind == TK_IDENT || t.kind == TK_STRING || t.kind == TK_NUMBER) {
            start = k;
        } else if (is_p(t, "!")) {
            k = prev_sig(doc, k);
            continue;
        } else {
            break;
        }
        const int p = prev_sig(doc, start);
        if (p >= 0 && (is_p(tok_at(doc, p), ".") || is_p(tok_at(doc, p), "?."))) {
            k = prev_sig(doc, p);
            continue;
        }
        break;
    }
    if (start < 0) return none;
    if (tok_at(doc, start).kind == TK_STRING) {
        Ty s = {0};
        s.name = SV_LIT("String");
        return selectors(x, s, next_sig(doc, start), dot);
    }
    return eval(x, start, dot);
}
