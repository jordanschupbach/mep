#include "swift_lsp_resolve.h"
const Builtin builtins[] = {
    {"String", "count", "var count: Int", "Int", false},
    {"String", "isEmpty", "var isEmpty: Bool", "Bool", false},
    {"String", "first", "var first: Character?", "Character?", false},
    {"String", "last", "var last: Character?", "Character?", false},
    {"String", "hasPrefix", "func hasPrefix(_ prefix: String) -> Bool", "Bool", true},
    {"String", "hasSuffix", "func hasSuffix(_ suffix: String) -> Bool", "Bool", true},
    {"String", "contains", "func contains(_ other: String) -> Bool", "Bool", true},
    {"String", "lowercased", "func lowercased() -> String", "String", true},
    {"String", "uppercased", "func uppercased() -> String", "String", true},
    {"String", "split",
     "func split(separator: Character, maxSplits: Int = Int.max, omittingEmptySubsequences: Bool = true) -> "
     "[Substring]",
     "[Substring]", true},
    {"String", "replacingOccurrences",
     "func replacingOccurrences(of target: String, with replacement: String) -> String", "String", true},
    {"String", "trimmingCharacters", "func trimmingCharacters(in set: CharacterSet) -> String", "String", true},
    {"String", "append", "mutating func append(_ other: String)", "", true},
    {"String", "removeFirst", "mutating func removeFirst() -> Character", "Character", true},
    {"String", "removeLast", "mutating func removeLast() -> Character", "Character", true},
    {"String", "dropFirst", "func dropFirst(_ k: Int = 1) -> Substring", "Substring", true},
    {"String", "dropLast", "func dropLast(_ k: Int = 1) -> Substring", "Substring", true},
    {"String", "prefix", "func prefix(_ maxLength: Int) -> Substring", "Substring", true},
    {"String", "suffix", "func suffix(_ maxLength: Int) -> Substring", "Substring", true},
    {"String", "firstIndex", "func firstIndex(of element: Character) -> String.Index?", "String.Index?", true},
    {"String", "index", "func index(after i: String.Index) -> String.Index", "String.Index", true},
    {"String", "padding",
     "func padding(toLength newLength: Int, withPad padString: String, startingAt padIndex: Int) -> String", "String",
     true},
    {"String", "utf8", "var utf8: String.UTF8View", "String.UTF8View", false},
    {"Array", "count", "var count: Int", "Int", false},
    {"Array", "isEmpty", "var isEmpty: Bool", "Bool", false},
    {"Array", "first", "var first: Element?", "$E?", false},
    {"Array", "last", "var last: Element?", "$E?", false},
    {"Array", "indices", "var indices: Range<Int>", "Range<Int>", false},
    {"Array", "append", "mutating func append(_ newElement: Element)", "", true},
    {"Array", "insert", "mutating func insert(_ newElement: Element, at i: Int)", "", true},
    {"Array", "remove", "mutating func remove(at index: Int) -> Element", "$E", true},
    {"Array", "removeAll", "mutating func removeAll()", "", true},
    {"Array", "contains", "func contains(_ element: Element) -> Bool", "Bool", true},
    {"Array", "map", "func map<T>(_ transform: (Element) throws -> T) rethrows -> [T]", "", true},
    {"Array", "compactMap", "func compactMap<T>(_ transform: (Element) throws -> T?) rethrows -> [T]", "", true},
    {"Array", "flatMap", "func flatMap<S>(_ transform: (Element) throws -> S) rethrows -> [S.Element]", "", true},
    {"Array", "filter", "func filter(_ isIncluded: (Element) throws -> Bool) rethrows -> [Element]", "$S", true},
    {"Array", "reduce",
     "func reduce<Result>(_ initialResult: Result, _ nextPartialResult: (Result, Element) throws -> Result) rethrows "
     "-> Result",
     "", true},
    {"Array", "sorted", "func sorted() -> [Element]", "$S", true},
    {"Array", "reversed", "func reversed() -> [Element]", "$S", true},
    {"Array", "enumerated", "func enumerated() -> EnumeratedSequence<[Element]>", "", true},
    {"Array", "joined", "func joined(separator: String = \"\") -> String", "String", true},
    {"Array", "firstIndex", "func firstIndex(of element: Element) -> Int?", "Int?", true},
    {"Array", "max", "func max() -> Element?", "$E?", true},
    {"Array", "min", "func min() -> Element?", "$E?", true},
    {"Array", "prefix", "func prefix(_ maxLength: Int) -> ArraySlice<Element>", "$S", true},
    {"Array", "dropFirst", "func dropFirst(_ k: Int = 1) -> ArraySlice<Element>", "$S", true},
    {"Array", "forEach", "func forEach(_ body: (Element) throws -> Void) rethrows", "", true},
    {"Dictionary", "count", "var count: Int", "Int", false},
    {"Dictionary", "isEmpty", "var isEmpty: Bool", "Bool", false},
    {"Dictionary", "keys", "var keys: Dictionary<Key, Value>.Keys", "", false},
    {"Dictionary", "values", "var values: Dictionary<Key, Value>.Values", "", false},
    {"Dictionary", "removeValue", "mutating func removeValue(forKey key: Key) -> Value?", "", true},
    {"Double", "isNaN", "var isNaN: Bool", "Bool", false},
    {"Double", "isInfinite", "var isInfinite: Bool", "Bool", false},
    {"Double", "isFinite", "var isFinite: Bool", "Bool", false},
    {"Double", "magnitude", "var magnitude: Double", "Double", false},
    {"Double", "rounded", "func rounded() -> Double", "Double", true},
    {"Double", "squareRoot", "func squareRoot() -> Double", "Double", true},
    {"Double", "description", "var description: String", "String", false},
    {"Int", "description", "var description: String", "String", false},
    {"Int", "magnitude", "var magnitude: UInt", "UInt", false},
    {"Int", "isMultiple", "func isMultiple(of other: Int) -> Bool", "Bool", true},
    {0}};
Analyzer swift_analyzer(Arena *arena, IndexedWorkspace *w, const IndexedDocument *doc) {
    Analyzer a = {.arena = arena, .doc = doc, .budget = 4000};
    if (doc) arena_push(arena, &a.files, doc->decls);
    size_t *order = strmap_sorted_order(&w->files);
    for (size_t i = 0; i < strmap_len(&w->files); i++) {
        FileDecls *f = *(FileDecls **)strmap_value_at(&w->files, order[i]);
        if (doc && doc->real.len && sv_eq(f->real, doc->real)) continue;
        arena_push(arena, &a.files, f);
    }
    free(order);
    return a;
}
Refs named(Analyzer *x, StrView lname) {
    Refs refs = {0};
    for (size_t j = 0; j < x->files.len; j++) {
        const FileDecls *f = x->files.items[j];
        const DeclIds *ids = strmap_get(&f->by_name, lname);
        if (ids)
            for (size_t i = 0; i < ids->len; i++)
                arena_push(x->arena, &refs, ((Ref){f, ids->items[i]}));
    }
    return refs;
}
StrView unwrap(StrView t) {
    if (!t.len) return SV_LIT("");
    t = sv_trim(t);
    while (t.len && (t.ptr[t.len - 1] == '?' || t.ptr[t.len - 1] == '!'))
        t.len--;
    if (sv_starts_with(t, SV_LIT("Optional<")) && t.ptr[t.len - 1] == '>') t = sv_sub(t, 9, t.len - 10);
    const char *const prefixes[] = {"some ", "any ", "inout ", "__owned "};
    for (size_t i = 0; i < 4; i++) {
        StrView p = sv_from_cstr(prefixes[i]);
        if (sv_starts_with(t, p)) t = sv_tail(t, p.len);
    }
    if (t.len >= 2 && t.ptr[0] == '(' && t.ptr[t.len - 1] == ')' && sv_find_char(t, ',', 0) == SV_NPOS)
        t = sv_trim(sv_sub(t, 1, t.len - 2));
    return t;
}
static StrView element_of(StrView type) {
    StrView t = unwrap(type);
    if (t.len >= 2 && t.ptr[0] == '[' && t.ptr[t.len - 1] == ']') {
        StrView inner = sv_sub(t, 1, t.len - 2);
        int depth = 0;
        for (size_t i = 0; i < inner.len; i++) {
            char c = inner.ptr[i];
            if (c == '[' || c == '(' || c == '<') depth++;
            if (c == ']' || c == ')' || c == '>') depth--;
            if (!depth && c == ':') return sv_trim(sv_tail(inner, i + 1));
        }
        return sv_trim(inner);
    }
    const char *const prefixes[] = {"Array<", "Set<", "ArraySlice<", "ContiguousArray<"};
    for (size_t i = 0; i < 4; i++) {
        StrView p = sv_from_cstr(prefixes[i]);
        if (sv_starts_with(t, p) && t.ptr[t.len - 1] == '>') return sv_trim(sv_sub(t, p.len, t.len - p.len - 1));
    }
    return sv_eq_cstr(t, "String") || sv_eq_cstr(t, "Substring") ? SV_LIT("Character") : SV_LIT("");
}
StrView nominal_of(StrView type) {
    StrView t = unwrap(type);
    if (t.len && t.ptr[0] == '[')
        return !element_of(t).len ? t : sv_find_char(t, ':', 0) != SV_NPOS ? SV_LIT("Dictionary") : SV_LIT("Array");
    return sv_sub(t, 0, sv_find_char(t, '<', 0));
}
static bool is_type_name(Analyzer *x, StrView name) {
    if (!name.len) return false;
    Refs rs = named(x, last_segment(name));
    for (size_t i = 0; i < rs.len; i++)
        if (is_type_kind(decl_of(rs.items[i])->kind)) return true;
    static const char *const lib[] = {
        "String", "Int",   "Double", "Float", "Bool",   "Character", "Array",     "Dictionary", "Set",    "Optional",
        "Int32",  "Int64", "UInt",   "UInt8", "UInt32", "UInt64",    "Substring", "Error",      "Result", "Range",
    };
    for (size_t i = 0; i < sizeof(lib) / sizeof(*lib); i++)
        if (sv_eq_cstr(name, lib[i])) return true;
    return false;
}
Refs type_decls(Analyzer *x, StrView type) {
    Refs out = {0}, rs = named(x, last_segment(type));
    for (size_t i = 0; i < rs.len; i++) {
        Ref r = rs.items[i];
        const Decl *d = decl_of(r);
        if (!is_type_kind(d->kind)) continue;
        if (sv_find_char(type, '.', 0) != SV_NPOS) {
            StrView q = qualified(x->arena, d);
            if (!sv_eq(q, type) && !(q.len > type.len && sv_ends_with(q, type) && q.ptr[q.len - type.len - 1] == '.'))
                continue;
        }
        arena_push(x->arena, &out, r);
    }
    return out;
}
// Follow aliases before direct members and base types after extensions.
static void collect_members(Analyzer *x, StrView input, int depth, StrMap *seen, Refs *out) {
    StrView type = nominal_of(input);
    if (!type.len || depth > 8) return;
    bool added;
    strmap_put(seen, type, &added);
    if (!added) return;
    Refs types = type_decls(x, type);
    for (size_t i = 0; i < types.len; i++) {
        const Decl *d = decl_of(types.items[i]);
        if (d->kind == DK_TYPEALIAS && d->type.len) collect_members(x, d->type, depth + 1, seen, out);
    }
    StrView last = last_segment(type);
    for (size_t i = 0; i < x->files.len; i++) {
        const FileDecls *f = x->files.items[i];
        DeclIds *ids = strmap_get(&f->by_container, last);
        if (ids)
            for (size_t j = 0; j < ids->len; j++) {
                Ref r = {f, ids->items[j]};
                if (decl_of(r)->depth >= 0) arena_push(x->arena, out, r);
            }
    }
    Refs bases = named(x, last);
    for (size_t i = 0; i < bases.len; i++) {
        const Decl *d = decl_of(bases.items[i]);
        if (is_nominal(d->kind) || d->kind == DK_EXTENSION)
            for (size_t j = 0; j < d->inherits.len; j++)
                collect_members(x, d->inherits.items[j], depth + 1, seen, out);
    }
}
Refs members_of(Analyzer *x, StrView type) {
    Refs out = {0};
    StrMap seen;
    strmap_init(&seen, 1);
    collect_members(x, type, 0, &seen, &out);
    strmap_free(&seen);
    return out;
}
Refs members_named(Analyzer *x, StrView type, StrView name) {
    Refs ms = members_of(x, type);
    size_t n = 0;
    for (size_t i = 0; i < ms.len; i++)
        if (sv_eq(decl_of(ms.items[i])->name, name)) ms.items[n++] = ms.items[i];
    ms.len = n;
    return ms;
}
const Builtin *builtin_member(StrView type, StrView name) {
    StrView n = nominal_of(type);
    for (const Builtin *b = builtins; b->type; b++)
        if (sv_eq_cstr(n, b->type) && sv_eq_cstr(name, b->name)) return b;
    return NULL;
}
static StrView builtin_result(Analyzer *x, const Builtin *b, StrView recv) {
    StrView r = sv_from_cstr(b->result);
    if (sv_eq_cstr(r, "$S")) return unwrap(recv);
    if (sv_starts_with(r, SV_LIT("$E"))) {
        StrView e = element_of(recv);
        return e.len ? indexed_concat(x->arena, e, sv_tail(r, 2)) : SV_LIT("");
    }
    return r;
}
static StrView result_of(Analyzer *x, const Decl *d, StrView recv) {
    if (d->kind == DK_CASE) return d->container;
    if (d->kind == DK_INIT) return d->container.len ? d->container : nominal_of(recv);
    if (is_type_kind(d->kind) || d->kind == DK_EXTENSION) return qualified(x->arena, d);
    StrView t = d->type;
    if (sv_eq_cstr(t, "Self") || sv_eq_cstr(t, "Self?") || sv_eq_cstr(t, "Self!"))
        return indexed_concat(x->arena, nominal_of(recv), sv_tail(t, 4));
    return t;
}
static Ty type_of_range(Analyzer *x, int s, int e, int depth);
static bool next_is(const IndexedDocument *doc, int e, int at, const char *punct) {
    int n = next_sig_tok(doc, at);
    return n < e && is_p(doc->toks.items[n], punct) && doc->toks.items[n].line == doc->toks.items[at].line;
}

static int chain_start(Analyzer *x, int end) {
    const IndexedDocument *doc = x->doc;
    int i = end;
    while (i >= 0) {
        Token t = doc->toks.items[(size_t)(i)];
        if (is_p(t, ")") || is_p(t, "]") || is_p(t, "}")) {
            const int o = match_open(doc, i);
            if (o < 0) return i + 1;
            i = o;
            // A call's callee / a subscript's base before the bracket.
            const int p = prev_sig(doc, i);
            if (p >= 0 && doc->toks.items[(size_t)(p)].line == t.line) {
                Token pt = doc->toks.items[(size_t)(p)];
                if (is_name(pt) || is_p(pt, ")") || is_p(pt, "]") || is_p(pt, "}") ||
                    (pt.kind == SWIFT_TOK_KEYWORD && (sv_eq_cstr(pt.text, "self") || sv_eq_cstr(pt.text, "init") ||
                                                      sv_eq_cstr(pt.text, "Self") || sv_eq_cstr(pt.text, "super"))) ||
                    (pt.kind == SWIFT_TOK_OPERATOR &&
                     (sv_eq_cstr(pt.text, "?") || sv_eq_cstr(pt.text, "!") || pt.text.ptr[0] == '>'))) {
                    if (pt.kind == SWIFT_TOK_OPERATOR && pt.text.ptr[0] == '>') {
                        // Generic arguments: T<X>(...)
                        int q = p;
                        int depth = 0;
                        while (q >= 0) {
                            Token gt = doc->toks.items[(size_t)(q)];
                            if (gt.kind == SWIFT_TOK_OPERATOR) {
                                for (size_t index = 0; index < gt.text.len; index++) {
                                    char c = gt.text.ptr[index];
                                    if (c == '>') depth++;
                                    if (c == '<') depth--;
                                }
                                if (depth <= 0) break;
                            }
                            q--;
                        }
                        if (q <= 0) return o;
                        i = q - 1;
                        continue;
                    }
                    i = p;
                    continue;
                }
            }
            return i;
        }
        if (is_name(t) || t.kind == SWIFT_TOK_STRING || t.kind == SWIFT_TOK_NUMBER || t.kind == SWIFT_TOK_POUND ||
            (t.kind == SWIFT_TOK_KEYWORD &&
             (sv_eq_cstr(t.text, "self") || sv_eq_cstr(t.text, "Self") || sv_eq_cstr(t.text, "super") ||
              sv_eq_cstr(t.text, "init") || sv_eq_cstr(t.text, "true") || sv_eq_cstr(t.text, "false") ||
              sv_eq_cstr(t.text, "nil")))) {
            const int p = prev_sig(doc, i);
            if (p >= 0 && is_p(doc->toks.items[(size_t)(p)], ".")) {
                i = p - 1;
                // `.foo` with nothing before it: an implicit member.
                const int pp = i;
                if (pp < 0) return p;
                Token before = doc->toks.items[(size_t)(pp)];
                if (!sig_tok(before)) {
                    // The previous line's chain: `x\n    .foo`.
                    const int q = prev_sig(doc, p);
                    if (q < 0) return p;
                    i = q;
                    continue;
                }
                if (before.kind == SWIFT_TOK_OPERATOR && !sv_eq_cstr(before.text, "?") && !sv_eq_cstr(before.text, "!"))
                    return p;
                if (is_p(before, "(") || is_p(before, "[") || is_p(before, "{") || is_p(before, ",") ||
                    is_p(before, ":"))
                    return p;
                if (before.kind == SWIFT_TOK_KEYWORD && !sv_eq_cstr(before.text, "self") &&
                    !sv_eq_cstr(before.text, "super") && !sv_eq_cstr(before.text, "Self") &&
                    !sv_eq_cstr(before.text, "init")) {
                    return p;
                }
                continue;
            }
            return i;
        }
        if (t.kind == SWIFT_TOK_OPERATOR && (sv_eq_cstr(t.text, "?") || sv_eq_cstr(t.text, "!"))) {
            i--;
            continue;
        }
        if (is_p(t, ".")) {
            i--;
            continue;
        }
        return i + 1;
    }
    return 0;
}

Ty local_type(Analyzer *x, const Local *l, int depth) {
    if (l->type.len) return (Ty){l->type, false};
    if (l->init_s >= l->init_e) return (Ty){0};
    Ty t = type_of_range(x, (int)(l->init_s), (int)(l->init_e), depth + 1);
    if (t.meta) return (Ty){0};
    if (l->unwrap) t.name = unwrap(t.name);
    if (l->element) {
        const StrView e = element_of(t.name);
        t.name = e;
        // xs.enumerated() and friends: unknown element.
    }
    return t;
}

static Ty name_type(Analyzer *x, StrView name, size_t at, bool call, int depth) {
    const IndexedDocument *doc = x->doc;
    if (sv_eq_cstr(name, "self")) {
        const StrView c = enclosing_type(doc, at);
        return (!c.len) ? (Ty){0} : (Ty){c, false};
    }
    if (sv_eq_cstr(name, "Self")) {
        const StrView c = enclosing_type(doc, at);
        return (!c.len) ? (Ty){0} : (Ty){c, true};
    }
    const Local *l = local_at(doc, at, name);
    if (l) {
        if (call) return (Ty){0};
        return local_type(x, l, depth);
    }
    // A member of the enclosing type (implicit self).
    const StrView self = enclosing_type(doc, at);
    if (self.len) {
        {
            Refs list = members_named(x, self, name);
            for (size_t ri = 0; ri < list.len; ri++) {
                Ref r = list.items[ri];
                const Decl *d = decl_of(r);
                if (call != (is_func_kind(d->kind) || d->kind == DK_CASE)) continue;
                const StrView t = result_of(x, d, self);
                if (t.len) return (Ty){t, false};
                if ((d->kind == DK_VAR || d->kind == DK_LET) && r.file == doc->decls && d->init_s < d->init_e) {
                    return type_of_range(x, (int)(d->init_s), (int)(d->init_e), depth + 1);
                }
            }
        }
    }
    if (is_type_name(x, name)) {
        return (Ty){name, !call};
    }
    {
        Refs list = named(x, name);
        for (size_t ri = 0; ri < list.len; ri++) {
            Ref r = list.items[ri];
            const Decl *d = decl_of(r);
            if (d->container.len && d->depth >= 0) continue;
            if (call && is_func_kind(d->kind) && d->type.len) return (Ty){d->type, false};
            if (!call && (d->kind == DK_VAR || d->kind == DK_LET)) {
                if (d->type.len) return (Ty){d->type, false};
                if (r.file == doc->decls && d->init_s < d->init_e) {
                    return type_of_range(x, (int)(d->init_s), (int)(d->init_e), depth + 1);
                }
            }
        }
    }
    return (Ty){0};
}

static Ty member_type(Analyzer *x, Ty recv, StrView name, bool call, int depth) {
    const IndexedDocument *doc = x->doc;
    if (sv_eq_cstr(name, "self")) return recv;
    if (recv.meta && sv_eq_cstr(name, "init")) return (Ty){unwrap(recv.name), false};
    if (recv.meta && sv_eq_cstr(name, "Type")) return recv;
    const Refs ms = members_named(x, recv.name, name);
    {
        Refs list = ms;
        for (size_t ri = 0; ri < list.len; ri++) {
            Ref r = list.items[ri];
            const Decl *d = decl_of(r);
            if (is_type_kind(d->kind)) return (Ty){qualified(x->arena, d), true};
            if (call != (is_func_kind(d->kind) || (d->kind == DK_CASE && d->has_params))) {
                if (!(call && (d->kind == DK_VAR || d->kind == DK_LET))) continue; // a closure property
            }
            if (recv.meta && !(d->is_static || d->kind == DK_CASE || d->kind == DK_INIT)) continue;
            const StrView t = result_of(x, d, recv.name);
            if (t.len) return (Ty){t, false};
            if ((d->kind == DK_VAR || d->kind == DK_LET) && r.file == doc->decls && d->init_s < d->init_e) {
                return type_of_range(x, (int)(d->init_s), (int)(d->init_e), depth + 1);
            }
        }
    }
    if (!recv.meta) {
        const Builtin *b = builtin_member(recv.name, name);
        if (b) {
            const StrView t = builtin_result(x, b, recv.name);
            if (t.len) return (Ty){t, false};
        }
    }
    return (Ty){0};
}

static int skip_effects(Analyzer *x, int s, int e) {
    const IndexedDocument *doc = x->doc;
    while (s < e) {
        Token t = doc->toks.items[(size_t)(s)];
        if (is_kw(t, "try") || is_kw(t, "await") || is_word(t, "consume") || is_word(t, "copy")) {
            s++;
            if (s < e && doc->toks.items[(size_t)(s)].kind == SWIFT_TOK_OPERATOR &&
                (sv_eq_cstr(doc->toks.items[(size_t)(s)].text, "?") ||
                 sv_eq_cstr(doc->toks.items[(size_t)(s)].text, "!"))) {
                s++;
            }
            continue;
        }
        if (!sig_tok(t)) {
            s++;
            continue;
        }
        break;
    }
    return s;
}

static Ty type_of_range(Analyzer *x, int s, int e, int depth) {
    const IndexedDocument *doc = x->doc;
    if (depth > 24 || --x->budget < 0) return (Ty){0};
    s = skip_effects(x, s, e);
    if (s >= e) return (Ty){0};
    Ty cur = {0};
    int i = s;
    Token t0 = doc->toks.items[(size_t)(i)];

    if (is_name(t0) || is_kw(t0, "self") || is_kw(t0, "Self") || is_kw(t0, "super")) {
        const StrView name = unticked(t0.text);
        int j = i;
        // Generic arguments: Array<Int>(...)
        const int n = next_sig_tok(doc, j);
        if (n < e && doc->toks.items[(size_t)(n)].kind == SWIFT_TOK_OPERATOR &&
            sv_eq_cstr(doc->toks.items[(size_t)(n)].text, "<") && is_type_name(x, name)) {
            int depth2 = 0;
            int q = n;
            for (; q < e; q++) {
                Token gt = doc->toks.items[(size_t)(q)];
                if (gt.kind == SWIFT_TOK_OPERATOR) {
                    for (size_t index = 0; index < gt.text.len; index++) {
                        char c = gt.text.ptr[index];
                        if (c == '<') depth2++;
                        if (c == '>') depth2--;
                    }
                    if (depth2 <= 0) break;
                }
            }
            j = q;
        }
        const bool call = next_is(doc, e, j, "(") || (next_is(doc, e, j, "{") && !is_type_name(x, name));
        if (is_kw(t0, "super")) {
            const StrView self = enclosing_type(doc, (size_t)(i));
            {
                Refs list = type_decls(x, self);
                for (size_t ri = 0; ri < list.len; ri++) {
                    Ref r = list.items[ri];
                    if (!(!decl_of(r)->inherits.len)) cur = (Ty){decl_of(r)->inherits.items[0], false};
                }
            }
        } else {
            cur = name_type(x, name, (size_t)(i), call, depth);
            if (call && is_type_name(x, name)) cur = (Ty){name, false};
        }
        i = j + 1;
    } else if (t0.kind == SWIFT_TOK_STRING) {
        cur = (Ty){SV_LIT("String"), false};
        i++;
    } else if (t0.kind == SWIFT_TOK_NUMBER) {
        const StrView v = t0.text;
        const bool hex = sv_starts_with(v, SV_LIT("0x"));
        cur = (Ty){(sv_find_char(v, '.', 0) != SV_NPOS ||
                    (!hex && (sv_find_char(v, 'e', 0) != SV_NPOS || sv_find_char(v, 'E', 0) != SV_NPOS)))
                       ? SV_LIT("Double")
                       : SV_LIT("Int"),
                   false};
        i++;
    } else if (is_kw(t0, "true") || is_kw(t0, "false")) {
        cur = (Ty){SV_LIT("Bool"), false};
        i++;
    } else if (is_p(t0, "[")) {
        const int close = match_close(doc, i);
        // [T]() / [K: V](): an empty collection of that type.
        if (close + 1 < e && is_p(doc->toks.items[(size_t)(close + 1)], "(")) {
            StrView text = {0};
            for (int q = i; q <= close; q++)
                text = indexed_concat(x->arena, text, doc->toks.items[(size_t)(q)].text,
                                      (is_p(doc->toks.items[(size_t)(q)], ":") ? SV_LIT(" ") : SV_LIT("")));
            cur = (Ty){text, false};
            i = match_close(doc, close + 1) + 1;
        } else {
            // An array literal: [first element's type].
            const int fe = next_sig_tok(doc, i);
            if (fe < close) {
                int ee = fe;
                int d = 0;
                for (; ee < close; ee++) {
                    Token item = doc->toks.items[(size_t)(ee)];
                    if (is_p(item, "(") || is_p(item, "[") || is_p(item, "{")) d++;
                    if (is_p(item, ")") || is_p(item, "]") || is_p(item, "}")) d--;
                    if (d == 0 && (is_p(item, ",") || is_p(item, ":"))) break;
                }
                const Ty el = type_of_range(x, fe, ee, depth + 1);
                if (el.name.len && !el.meta)
                    cur = (Ty){indexed_concat(x->arena, indexed_concat(x->arena, SV_LIT("["), el.name), SV_LIT("]")),
                               false};
            }
            i = close + 1;
        }
    } else if (is_p(t0, "(")) {
        const int close = match_close(doc, i);
        cur = type_of_range(x, i + 1, close, depth + 1);
        i = close + 1;
    } else {
        return (Ty){0};
    }
    // Suffixes.
    while (i < e && cur.name.len) {
        Token t = doc->toks.items[(size_t)(i)];
        if (!sig_tok(t)) {
            // A chain continues on the next line with `.member`.
            const int n = next_sig_tok(doc, i - 1);
            if (n < e && is_p(doc->toks.items[(size_t)(n)], ".")) {
                i = n;
                continue;
            }
            break;
        }
        if (is_p(t, ".")) {
            const int n = i + 1;
            if (n >= e) break;
            Token m = doc->toks.items[(size_t)(n)];
            if (!(is_name(m) || m.kind == SWIFT_TOK_KEYWORD || m.kind == SWIFT_TOK_NUMBER)) break;
            const bool call = next_is(doc, e, n, "(") || next_is(doc, e, n, "{");
            cur = member_type(x, cur, unticked(m.text), call, depth);
            i = n + 1;
            continue;
        }
        if (is_p(t, "(") || is_p(t, "{")) {
            i = match_close(doc, i) + 1;
            continue;
        }
        if (is_p(t, "[")) {
            const StrView el = element_of(cur.name);
            Ty sub = {0};
            if (el.len) {
                sub = (Ty){el, false};
            } else {
                {
                    Refs list = members_named(x, cur.name, SV_LIT("subscript"));
                    for (size_t ri = 0; ri < list.len; ri++) {
                        Ref r = list.items[ri];
                        if (!(!decl_of(r)->type.len)) {
                            sub = (Ty){decl_of(r)->type, false};
                            break;
                        }
                    }
                }
            }
            cur = sub;
            i = match_close(doc, i) + 1;
            continue;
        }
        if (t.kind == SWIFT_TOK_OPERATOR && (sv_eq_cstr(t.text, "!") || sv_eq_cstr(t.text, "?"))) {
            cur.name = unwrap(cur.name);
            i++;
            continue;
        }
        if (is_kw(t, "as")) {
            int q = i + 1;
            if (q < e && doc->toks.items[(size_t)(q)].kind == SWIFT_TOK_OPERATOR) q++;
            StrView text = {0};
            for (; q < e && sig_tok(doc->toks.items[(size_t)(q)]); q++)
                text = indexed_concat(x->arena, text, doc->toks.items[(size_t)(q)].text);
            cur = (Ty){text, false};
            break;
        }
        if (t.kind == SWIFT_TOK_OPERATOR && sv_eq_cstr(t.text, "??")) {
            cur.name = unwrap(cur.name);
            break;
        }
        break;
    }
    return cur;
}

Ty receiver_type(Analyzer *x, int dot) {
    const IndexedDocument *doc = x->doc;
    const int end = prev_sig(doc, dot);
    if (end < 0) return (Ty){0};
    // `x\n    .foo`: the newline between is fine, PrevSig skips it.
    const int s = chain_start(x, end);
    if (s > end) return (Ty){0};
    return type_of_range(x, s, end + 1, 0);
}
