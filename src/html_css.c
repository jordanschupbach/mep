// The CSS half of html_doc.h: selectors (querySelector and the cascade
// share one parser and matcher), declarations, @media, and
// html_compute_styles. Every property map here is a UMap -- the C++ used
// std::unordered_map, and a rule's custom properties resolve in that
// map's order.
#include <ctype.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/sort.h"
#include "html_doc.h"
#include "html_doc_internal.h"

static bool sv_is(StrView s, const char *lit) { return sv_eq_cstr(s, lit); }
static bool str_is(const Str *s, const char *lit) { return sv_eq_cstr(str_view(s), lit); }
static bool is_space_c(char c) { return isspace((unsigned char)c) != 0; }

// ---- an istream's `>> double` (libstdc++ num_get, "C" locale) ---------------

typedef struct IStream {
    StrView s;
    size_t pos;
    bool fail, eof;
} IStream;

// What `stream >> value` does: the sentry (fails on a stream already at
// eof/fail, skips whitespace), then num_get's float scan -- sign, leading
// zeros folded to one, digits, one '.', an exponent only after a digit --
// converted with strtod. A scan strtod does not consume whole stores 0 and
// fails; an infinite result stores +-DBL_MAX and fails. Returns !fail.
static bool ist_double(IStream *st, double *value) {
    if (st->fail || st->eof) {
        st->fail = true;
        return false;
    }
    while (st->pos < st->s.len && html_is_stream_space(st->s.ptr[st->pos])) st->pos++;
    if (st->pos >= st->s.len) {
        st->eof = st->fail = true;
        return false;
    }
    char buf[512];
    size_t n = 0;
    const char *p = st->s.ptr;
    size_t i = st->pos;
    const size_t end = st->s.len;
#define PUSH_C(ch) \
    do {           \
        if (n + 1 < sizeof buf) buf[n++] = (ch); \
    } while (0)
    if (i < end && (p[i] == '+' || p[i] == '-')) PUSH_C(p[i++]);
    bool found_mantissa = false;
    while (i < end && p[i] == '0') {
        if (!found_mantissa) {
            PUSH_C('0');
            found_mantissa = true;
        }
        i++;
    }
    bool found_dec = false, found_sci = false;
    while (i < end) {
        const char c = p[i];
        if (c >= '0' && c <= '9') {
            PUSH_C(c);
            found_mantissa = true;
        } else if (c == '.' && !found_dec && !found_sci) {
            PUSH_C('.');
            found_dec = true;
        } else if ((c == 'e' || c == 'E') && !found_sci && found_mantissa) {
            PUSH_C('e');
            found_sci = true;
            if (++i < end) {
                if (p[i] == '+' || p[i] == '-') PUSH_C(p[i]);
                else continue;
            } else {
                break;
            }
        } else {
            break;
        }
        i++;
    }
#undef PUSH_C
    buf[n] = '\0';
    st->pos = i;
    if (i >= end) st->eof = true;
    char *stop = NULL;
    double v = strtod(buf, &stop);
    if (stop == buf || *stop != '\0') {
        v = 0.0;
        st->fail = true;
    } else if (v > 1.7976931348623157e308) {
        v = 1.7976931348623157e308;
        st->fail = true;
    } else if (v < -1.7976931348623157e308) {
        v = -1.7976931348623157e308;
        st->fail = true;
    }
    *value = v;
    return !st->fail;
}

// ---- selectors ----------------------------------------------------------------

typedef struct CssAttrSel {
    Str name, value;
    char op;
} CssAttrSel;

typedef struct CssPseudo {
    Str name, argument;
} CssPseudo;

typedef struct CssSimpleSelector {
    Str tag;
    Str id;
    StrList classes;
    ARRAY(CssAttrSel) attributes;
    ARRAY(CssPseudo) pseudos;
} CssSimpleSelector;

typedef struct ParsedSelector {
    ARRAY(CssSimpleSelector) parts;  // left-to-right
    ARRAY(char) combinators;          // relation parts[i] -> parts[i + 1]
    int id_count, class_count, tag_count;
    bool valid;
    // 'b'/'a' when the selector targets the last part's ::before/::after
    // pseudo-element (the pseudo itself is stripped from that part's pseudos,
    // so element matching works normally). The cascade routes such a rule's
    // `content` into ComputedStyle::content_before/content_after instead of
    // applying its declarations to the element; querySelector never matches
    // pseudo-element selectors, same as a real browser.
    char pseudo_element;
} ParsedSelector;

typedef struct CssRule {
    Str selector;
    UMap decls;
    size_t source_order;
    // Selector parsed ONCE when the rule is collected. The cascade used to
    // re-run ParseSelector per (node, rule) pair -- ~2000 nodes x ~150 rules
    // = 300k string parses per html_compute_styles, the whole reason a class
    // toggle (opening the nav drawer) took visible fractions of a second.
    ParsedSelector parsed;
} CssRule;

typedef ARRAY(CssRule) CssRuleArray;

// Rules by what their rightmost part requires (its id, else its first class,
// else its tag, else nothing), so an element is only tested against rules it
// could match. A map's value is the first rule of a chain through `next`.
struct HtmlCssRuleCache {
    CssRuleArray rules;
    StrMap by_id, by_class, by_tag;  // -> int
    int any;                         // chain of the rules that require none of them
    int *next;                       // per rule; -1 ends a chain
};

static void simple_free(CssSimpleSelector *s) {
    str_free(&s->tag);
    str_free(&s->id);
    strlist_free(&s->classes);
    for (size_t i = 0; i < s->attributes.len; i++) {
        str_free(&s->attributes.items[i].name);
        str_free(&s->attributes.items[i].value);
    }
    array_free(&s->attributes);
    for (size_t i = 0; i < s->pseudos.len; i++) {
        str_free(&s->pseudos.items[i].name);
        str_free(&s->pseudos.items[i].argument);
    }
    array_free(&s->pseudos);
}

static void selector_free(ParsedSelector *p) {
    for (size_t i = 0; i < p->parts.len; i++) simple_free(&p->parts.items[i]);
    array_free(&p->parts);
    array_free(&p->combinators);
}

void html_css_cache_free(HtmlCssRuleCache *cache) {
    if (!cache) return;
    for (size_t i = 0; i < cache->rules.len; i++) {
        CssRule *r = &cache->rules.items[i];
        str_free(&r->selector);
        umap_free(&r->decls);
        selector_free(&r->parsed);
    }
    array_free(&cache->rules);
    strmap_free(&cache->by_id);
    strmap_free(&cache->by_class);
    strmap_free(&cache->by_tag);
    free(cache->next);
    free(cache);
}

static void index_rules(HtmlCssRuleCache *cache) {
    strmap_init(&cache->by_id, sizeof(int));
    strmap_init(&cache->by_class, sizeof(int));
    strmap_init(&cache->by_tag, sizeof(int));
    cache->any = -1;
    cache->next = xcalloc(cache->rules.len ? cache->rules.len : 1, sizeof(int));
    for (size_t i = 0; i < cache->rules.len; i++) {
        const ParsedSelector *parsed = &cache->rules.items[i].parsed;
        if (!parsed->valid) continue;
        const CssSimpleSelector *last = &parsed->parts.items[parsed->parts.len - 1];
        int *head = &cache->any;
        StrMap *map = last->id.len ? &cache->by_id : last->classes.len ? &cache->by_class : last->tag.len ? &cache->by_tag : NULL;
        if (map) {
            const Str *name = last->id.len ? &last->id : last->classes.len ? &last->classes.items[0] : &last->tag;
            bool added = false;
            head = (int *)strmap_put(map, str_view(name), &added);
            if (added) *head = -1;
        }
        cache->next[i] = *head;
        *head = (int)i;
    }
}

static bool is_css_ident_char(char c) { return isalnum((unsigned char)c) || c == '-' || c == '_'; }

static StrView trim_chars(StrView s, const char *set) {
    size_t a = 0, b = s.len;
    while (a < b && strchr(set, s.ptr[a]) && s.ptr[a]) a++;
    if (a == b) return sv_make(s.ptr + a, 0);
    while (b > a && strchr(set, s.ptr[b - 1]) && s.ptr[b - 1]) b--;
    return sv_make(s.ptr + a, b - a);
}

// Parses into `out` (zeroed by the caller). On a malformed selector it
// stops early with `valid` false, as the C++'s `return out` did.
static void parse_selector(StrView raw, ParsedSelector *out) {
    memset(out, 0, sizeof *out);
    size_t i = 0;
    char pending = 0;
    const char *r = raw.ptr;
#define SPACES(any_out)                                         \
    do {                                                        \
        bool any_ = false;                                      \
        while (i < raw.len && is_space_c(r[i])) {               \
            any_ = true;                                        \
            ++i;                                                \
        }                                                       \
        (any_out) = any_;                                       \
    } while (0)
    bool ignored;
    SPACES(ignored);
    (void)ignored;
    while (i < raw.len) {
        CssSimpleSelector simple;
        memset(&simple, 0, sizeof simple);
        bool has_piece = false;
        if (r[i] == '*') {
            ++i;
            has_piece = true;
        } else if (is_css_ident_char(r[i])) {
            const size_t start = i;
            while (i < raw.len && is_css_ident_char(r[i])) ++i;
            str_set(&simple.tag, sv_make(r + start, i - start));
            out->tag_count++;
            has_piece = true;
        }
        while (i < raw.len) {
            if (r[i] == '#') {
                const size_t start = ++i;
                while (i < raw.len && is_css_ident_char(r[i])) ++i;
                if (start == i) goto fail;
                str_set(&simple.id, sv_make(r + start, i - start));
                out->id_count++;
                has_piece = true;
            } else if (r[i] == '.') {
                const size_t start = ++i;
                while (i < raw.len && is_css_ident_char(r[i])) ++i;
                if (start == i) goto fail;
                strlist_push(&simple.classes, sv_make(r + start, i - start));
                out->class_count++;
                has_piece = true;
            } else if (r[i] == '[') {
                const size_t close = sv_find_char(raw, ']', i + 1);
                if (close == SV_NPOS) goto fail;
                StrView body = sv_make(r + i + 1, close - i - 1);
                body = trim_chars(body, " \t");
                if (body.len == 0) goto fail;
                CssAttrSel attr;
                memset(&attr, 0, sizeof attr);
                // The full attribute-operator set: ~= (word), ^= (prefix),
                // $= (suffix), *= (substring), |= (exact or "value-" prefix),
                // plain = (exact). `a[href^="#"]` is how pages find their own
                // in-page anchor links (the scroll-spy rail idiom).
                size_t op = SV_NPOS;
                static const char *const kTwo[] = {"~=", "^=", "$=", "*=", "|="};
                for (size_t k = 0; k < 5; k++) {
                    op = sv_find(body, sv_from_cstr(kTwo[k]), 0);
                    if (op != SV_NPOS) {
                        attr.op = kTwo[k][0];
                        break;
                    }
                }
                if (op == SV_NPOS) {
                    op = sv_find_char(body, '=', 0);
                    if (op != SV_NPOS) attr.op = '=';
                }
                attr.name = html_lower(sv_make(body.ptr, op == SV_NPOS ? body.len : op));
                if (op != SV_NPOS) {
                    const size_t value_at = op + (attr.op == '=' ? 1 : 2);
                    StrView value = sv_tail(body, value_at);
                    if (value.len >= 2 && (value.ptr[0] == '\'' || value.ptr[0] == '"') && value.ptr[value.len - 1] == value.ptr[0])
                        value = sv_make(value.ptr + 1, value.len - 2);
                    str_set(&attr.value, value);
                }
                if (attr.name.len == 0) {
                    str_free(&attr.name);
                    str_free(&attr.value);
                    goto fail;
                }
                array_push(&simple.attributes, attr);
                out->class_count++;
                has_piece = true;
                i = close + 1;
            } else if (r[i] == ':') {
                ++i;
                if (i < raw.len && r[i] == ':') ++i;  // ::before / ::after pseudo-element syntax
                const size_t name_start = i;
                while (i < raw.len && is_css_ident_char(r[i])) ++i;
                if (name_start == i) goto fail;
                CssPseudo pseudo;
                memset(&pseudo, 0, sizeof pseudo);
                pseudo.name = str_from(sv_make(r + name_start, i - name_start));
                if (i < raw.len && r[i] == '(') {
                    const size_t close = sv_find_char(raw, ')', i + 1);
                    if (close == SV_NPOS) {
                        str_free(&pseudo.name);
                        goto fail;
                    }
                    pseudo.argument = str_from(sv_make(r + i + 1, close - i - 1));
                    i = close + 1;
                }
                array_push(&simple.pseudos, pseudo);
                out->class_count++;
                has_piece = true;
            } else {
                break;
            }
        }
        if (!has_piece) goto fail;
        if (out->parts.len) array_push(&out->combinators, pending ? pending : ' ');
        array_push(&out->parts, simple);
        pending = 0;
        bool had_space;
        SPACES(had_space);
        if (i >= raw.len) break;
        if (r[i] == '>' || r[i] == '+' || r[i] == '~') {
            pending = r[i++];
            SPACES(ignored);
        } else if (had_space) {
            pending = ' ';
        } else {
            return;
        }
        continue;
    fail:
        simple_free(&simple);
        return;
    }
#undef SPACES
    // A trailing (::)before/after on the last compound targets a
    // pseudo-element: record it on the selector and strip it from the part so
    // element matching (matches_simple) sees only real pseudo-classes.
    if (out->parts.len) {
        CssSimpleSelector *last = &array_last(&out->parts);
        for (size_t p = 0; p < last->pseudos.len;) {
            CssPseudo *ps = &last->pseudos.items[p];
            if (str_is(&ps->name, "before") || str_is(&ps->name, "after")) {
                out->pseudo_element = ps->name.ptr[0] == 'b' ? 'b' : 'a';
                str_free(&ps->name);
                str_free(&ps->argument);
                array_remove(&last->pseudos, p);
            } else {
                ++p;
            }
        }
    }
    out->valid = out->parts.len != 0;
}

static bool matches_selector_at(const DomNode *node, const ParsedSelector *selector, int part, const DomNode *scope_root);

// :focus-within -- `node` or anything inside it has focus.
static bool has_focus_within(const DomNode *node) {
    if (node->interaction_focus) return true;
    for (size_t i = 0; i < node->children.len; i++)
        if (has_focus_within(node->children.items[i])) return true;
    return false;
}

static bool is_last_element_child(const DomNode *node) {
    if (!node->parent) return true;
    const DomNodeList *kids = &node->parent->children;
    for (size_t i = kids->len; i-- > 0;)
        if (kids->items[i]->type == DOM_ELEMENT) return kids->items[i] == node;
    return true;
}

static bool has_class(const DomNode *node, StrView want) {
    // Plain scan, no istringstream: this is the hottest call in the whole
    // cascade (every class simple-selector for every node goes through it),
    // and a stream's constructor alone costs more than the entire match.
    const StrView cls = dom_node_class(node);
    if (cls.len == 0 || want.len == 0) return false;
    size_t i = 0;
    while (i < cls.len) {
        while (i < cls.len && is_space_c(cls.ptr[i])) ++i;
        const size_t start = i;
        while (i < cls.len && !is_space_c(cls.ptr[i])) ++i;
        if (i - start == want.len && memcmp(cls.ptr + start, want.ptr, want.len) == 0) return true;
    }
    return false;
}

static int element_index(const DomNode *node, bool same_type) {
    if (!node || !node->parent) return 0;
    int index = 0;
    const DomNodeList *kids = &node->parent->children;
    for (size_t i = 0; i < kids->len; i++) {
        const DomNode *child = kids->items[i];
        if (child->type != DOM_ELEMENT || (same_type && !sv_eq(str_view(&child->tag), str_view(&node->tag)))) continue;
        ++index;
        if (child == node) return index;
    }
    return 0;
}

static int atoi_view(StrView v) {
    Str s = str_from(v);
    const int r = atoi(str_cstr(&s));
    str_free(&s);
    return r;
}

static int wrap_int(long long v) { return (int)(unsigned)(unsigned long long)v; }

static bool nth_matches(StrView raw, int index) {
    Str v = STR_INIT;
    for (size_t i = 0; i < raw.len; i++)
        if (!is_space_c(raw.ptr[i])) str_push(&v, raw.ptr[i]);
    const StrView vv = str_view(&v);
    bool result;
    if (sv_is(vv, "odd")) {
        result = index % 2 == 1;
    } else if (sv_is(vv, "even")) {
        result = index % 2 == 0;
    } else {
        const size_t n = sv_find_char(vv, 'n', 0);
        if (n == SV_NPOS) {
            result = index == atoi(str_cstr(&v));
        } else {
            const int a = n == 0 ? 1 : (sv_is(sv_make(vv.ptr, n), "-") ? -1 : atoi_view(sv_make(vv.ptr, n)));
            const int b = n + 1 == vv.len ? 0 : atoi_view(sv_tail(vv, n + 1));
            // `(index - b) * a` wrapped (the C++ overflowed: UB) as x86 did.
            const int d = wrap_int((long long)index - (long long)b);
            const int prod = wrap_int((long long)d * (long long)a);
            result = a != 0 && prod >= 0 && d % a == 0;
        }
    }
    str_free(&v);
    return result;
}

static bool word_in(StrView words, StrView want) {
    size_t pos = 0;
    StrView w;
    while (html_next_word(words, &pos, &w))
        if (sv_eq(w, want)) return true;
    return false;
}

// `scope_root` is the element a `:scope`-relative query started from (the
// receiver of element.querySelector[All]); `:scope` matches only it. Null in
// the CSS-cascade context, where `:scope` degrades to `:root` (the <html>
// element) as the spec says for a scope-less match.
static bool matches_simple(const DomNode *node, const CssSimpleSelector *simple, const DomNode *scope_root) {
    if (!node || node->type != DOM_ELEMENT) return false;
    const StrView tag = str_view(&node->tag);
    if (simple->tag.len && !sv_eq(tag, str_view(&simple->tag))) return false;
    if (simple->id.len && !sv_eq(dom_node_id(node), str_view(&simple->id))) return false;
    for (size_t i = 0; i < simple->classes.len; i++)
        if (!has_class(node, str_view(&simple->classes.items[i]))) return false;
    for (size_t i = 0; i < simple->attributes.len; i++) {
        const CssAttrSel *attr = &simple->attributes.items[i];
        const Str *have_s = umap_get(&node->attrs, str_view(&attr->name));
        if (!have_s) return false;
        const StrView have = str_view(have_s);
        const StrView want = str_view(&attr->value);
        if (attr->op == '=' && !sv_eq(have, want)) return false;
        if (attr->op == '^' && (want.len == 0 || !sv_starts_with(have, want))) return false;
        if (attr->op == '$' && (want.len == 0 || have.len < want.len || !sv_ends_with(have, want))) return false;
        if (attr->op == '*' && (want.len == 0 || sv_find(have, want, 0) == SV_NPOS)) return false;
        if (attr->op == '|' && !sv_eq(have, want)) {
            Str prefix = str_from(want);
            str_push(&prefix, '-');
            const bool ok = sv_starts_with(have, str_view(&prefix));
            str_free(&prefix);
            if (!ok) return false;
        }
        if (attr->op == '~' && !word_in(have, want)) return false;
    }
    for (size_t pi = 0; pi < simple->pseudos.len; pi++) {
        const StrView name = str_view(&simple->pseudos.items[pi].name);
        const StrView argument = str_view(&simple->pseudos.items[pi].argument);
        if (sv_is(name, "first-child") && element_index(node, false) != 1) return false;
        if (sv_is(name, "last-child")) {
            int index = element_index(node, false), count = 0;
            if (node->parent)
                for (size_t c = 0; c < node->parent->children.len; c++)
                    if (node->parent->children.items[c]->type == DOM_ELEMENT) ++count;
            if (index != count) return false;
        }
        if (sv_is(name, "nth-child") && !nth_matches(argument, element_index(node, false))) return false;
        if (sv_is(name, "nth-of-type") && !nth_matches(argument, element_index(node, true))) return false;
        else if (sv_is(name, "hover")) {
            if (!node->interaction_hover) return false;
        } else if (sv_is(name, "focus") || sv_is(name, "focus-visible")) {
            if (!node->interaction_focus) return false;
        } else if (sv_is(name, "active")) {
            if (!node->interaction_active) return false;
        } else if (sv_is(name, "focus-within")) {
            if (!has_focus_within(node)) return false;
        } else if (sv_is(name, "disabled") || sv_is(name, "enabled")) {
            const bool control = sv_is(tag, "button") || sv_is(tag, "input") || sv_is(tag, "select") || sv_is(tag, "textarea");
            const bool disabled = control && dom_has_attr(node, "disabled");
            if (!control || disabled != sv_is(name, "disabled")) return false;
        } else if (sv_is(name, "checked")) {
            if (!node->form_checked) return false;
        } else if (sv_is(name, "root")) {
            if (!sv_is(tag, "html")) return false;
        } else if (sv_is(name, "only-child")) {
            if (element_index(node, false) != 1 || !is_last_element_child(node)) return false;
        } else if (sv_is(name, "first-of-type")) {
            if (element_index(node, true) != 1) return false;
        } else if (sv_is(name, "empty")) {
            if (node->children.len) return false;
        } else if (sv_is(name, "link") || sv_is(name, "any-link")) {
            if (!sv_is(tag, "a") || !dom_has_attr(node, "href")) return false;
        } else if (sv_is(name, "scope")) {
            if (scope_root ? (node != scope_root) : !sv_is(tag, "html")) return false;
        } else if (sv_is(name, "not")) {
            ParsedSelector inner;
            parse_selector(argument, &inner);
            const bool reject = !inner.valid || matches_selector_at(node, &inner, (int)inner.parts.len - 1, scope_root);
            selector_free(&inner);
            if (reject) return false;
        }
        // One this does not know (:visited, :last-of-type, ...) matches
        // nothing, rather than everything: `button:disabled` must not
        // style every button.
        else if (!sv_is(name, "first-child") && !sv_is(name, "last-child") && !sv_is(name, "nth-child") && !sv_is(name, "nth-of-type"))
            return false;
    }
    return true;
}

static bool matches_selector_at(const DomNode *node, const ParsedSelector *selector, int part, const DomNode *scope_root) {
    if (!matches_simple(node, &selector->parts.items[(size_t)part], scope_root)) return false;
    if (part == 0) return true;
    const char combinator = selector->combinators.items[(size_t)(part - 1)];
    if (combinator == '>') return matches_selector_at(node->parent, selector, part - 1, scope_root);
    if (combinator == ' ') {
        for (const DomNode *ancestor = node->parent; ancestor; ancestor = ancestor->parent)
            if (matches_selector_at(ancestor, selector, part - 1, scope_root)) return true;
        return false;
    }
    if (!node->parent) return false;
    const DomNodeList *siblings = &node->parent->children;
    for (size_t i = 0; i < siblings->len; ++i)
        if (siblings->items[i] == node) {
            if (combinator == '+') {
                while (i > 0) {
                    --i;
                    if (siblings->items[i]->type == DOM_ELEMENT) return matches_selector_at(siblings->items[i], selector, part - 1, scope_root);
                }
                return false;
            }
            while (i > 0) {
                --i;
                if (siblings->items[i]->type == DOM_ELEMENT && matches_selector_at(siblings->items[i], selector, part - 1, scope_root))
                    return true;
            }
            return false;
        }
    return false;
}

// `scope_root` fixes what `:scope` matches for the whole walk (the element the
// query was rooted at); the recursion's own `node` is just the current cursor.
static void collect_selector_matches(const DomNode *scope_root, DomNode *node, const ParsedSelector *selector, DomNodePtrList *out) {
    if (!node) return;
    if (node->type == DOM_ELEMENT && matches_selector_at(node, selector, (int)selector->parts.len - 1, scope_root))
        array_push(out, node);
    for (size_t i = 0; i < node->children.len; i++) collect_selector_matches(scope_root, node->children.items[i], selector, out);
}

// ---- declarations ---------------------------------------------------------------

// Removes CSS `/* ... */` comments. CSS has no line comments, and none of
// the stylesheets this renderer sees embed "/*" inside a string/url(), so a
// plain scan is enough. Load-bearing: a comment anywhere in a <style> block
// (author stylesheets are full of them) otherwise gets glued into the next
// selector's text -- breaking that rule and, worse, throwing off the
// brace-matching for everything after it.
static Str strip_css_comments(StrView css) {
    Str out = STR_INIT;
    str_reserve(&out, css.len);
    for (size_t i = 0; i < css.len;) {
        if (css.ptr[i] == '/' && i + 1 < css.len && css.ptr[i + 1] == '*') {
            const size_t end = sv_find(css, SV_LIT("*/"), i + 2);
            if (end == SV_NPOS) break;
            i = end + 2;
        } else {
            str_push(&out, css.ptr[i++]);
        }
    }
    return out;
}

/**
 * @brief Parses a semicolon-separated "prop: value" declaration block into a property-name-to-value map, lowercasing and trimming both sides.
 * @param out Map of lowercased property names to lowercased, trimmed values (initialised by the caller).
 */
static void parse_declarations(StrView raw_body, UMap *out) {
    Str body_s = strip_css_comments(raw_body);
    const StrView body = str_view(&body_s);
    size_t i = 0;
    const size_t n = body.len;
    while (i < n) {
        const size_t colon = sv_find_char(body, ':', i);
        if (colon == SV_NPOS) break;
        const size_t semi = sv_find_char(body, ';', colon);
        Str prop = html_lower(html_trim_ws(sv_make(body.ptr + i, colon - i)));
        Str val = html_lower(html_trim_ws(sv_make(body.ptr + colon + 1, (semi == SV_NPOS ? n : semi) - colon - 1)));
        // `!important` is not part of the value (left in, "#fff !important"
        // parsed as no color at all -- and HTML email marks most of its
        // declarations so). The flag is kept as a second entry under
        // "!prop", which apply_matching_rules applies after every normal one.
        bool important = false;
        const size_t bang = sv_rfind_char(str_view(&val), '!');
        if (bang != SV_NPOS && sv_is(html_trim_ws(sv_tail(str_view(&val), bang + 1)), "important")) {
            Str trimmed = str_from(html_trim_ws(sv_make(val.ptr, bang)));
            str_free(&val);
            val = trimmed;
            important = true;
        }
        if (prop.len) {
            umap_set(out, str_view(&prop), str_view(&val));
            if (important) {
                Str key = str_from(SV_LIT("!"));
                str_append(&key, str_view(&prop));
                umap_set(out, str_view(&key), str_view(&val));
                str_free(&key);
            }
        }
        str_free(&prop);
        str_free(&val);
        i = (semi == SV_NPOS) ? n : semi + 1;
    }
    str_free(&body_s);
}

static double clamp_d(double v, double lo, double hi) { return (v < lo) ? lo : (hi < v) ? hi : v; }

typedef struct NamedColor {
    const char *name;
    unsigned int rgb;
} NamedColor;

static int hex1(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

// #rgb / #rrggbb / rgb()/rgba() / a small named-color table -- CSS's full
// color grammar (hsl()/currentColor/...) is out of scope; anything this
// doesn't recognize is silently ignored (the property just isn't set),
// same tolerance as an unmatched entity in decode_entities.
/**
 * @brief Parses a CSS color value into RGB(A) components.
 * @return True if `raw` was recognized and `r`/`g`/`b` were set; false otherwise (left untouched).
 */
static bool parse_color(StrView v, unsigned char *r, unsigned char *g, unsigned char *b, unsigned char *a) {
    if (a) *a = 255;
    // Only meaningful where alpha is (a background): elsewhere it would
    // read as black.
    if (sv_is(v, "transparent")) {
        if (!a) return false;
        *r = *g = *b = 0;
        *a = 0;
        return true;
    }
    // rgb(r, g, b) / rgba(r, g, b, alpha) -- the alpha channel matters for
    // shadows and dimming backdrops (`--shadow: rgba(0,0,0,.5)`); callers
    // that pass no `a` slot just get the opaque components.
    if (sv_starts_with(v, SV_LIT("rgb"))) {
        const size_t open = sv_find_char(v, '(', 0), close = sv_rfind_char(v, ')');
        if (open == SV_NPOS || close == SV_NPOS || close <= open) return false;
        Str body = str_from(sv_make(v.ptr + open + 1, close - open - 1));
        for (size_t i = 0; i < body.len; i++)
            if (body.ptr[i] == ',' || body.ptr[i] == '/') body.ptr[i] = ' ';
        IStream parts = {str_view(&body), 0, false, false};
        double rr = 0, gg = 0, bb = 0, aa = 1.0;
        const bool ok = ist_double(&parts, &rr) && ist_double(&parts, &gg) && ist_double(&parts, &bb);
        if (!ok) {
            str_free(&body);
            return false;
        }
        ist_double(&parts, &aa);  // optional; stays 1.0 when absent
        str_free(&body);
        *r = (unsigned char)clamp_d(rr, 0.0, 255.0);
        *g = (unsigned char)clamp_d(gg, 0.0, 255.0);
        *b = (unsigned char)clamp_d(bb, 0.0, 255.0);
        if (a) *a = (unsigned char)(clamp_d(aa, 0.0, 1.0) * 255.0 + 0.5);
        return true;
    }
    if (v.len && v.ptr[0] == '#') {
        const StrView h = sv_tail(v, 1);
        if (h.len == 3) {
            const int rr = hex1(h.ptr[0]), gg = hex1(h.ptr[1]), bb = hex1(h.ptr[2]);
            if (rr < 0 || gg < 0 || bb < 0) return false;
            *r = (unsigned char)(rr * 17);
            *g = (unsigned char)(gg * 17);
            *b = (unsigned char)(bb * 17);
            return true;
        }
        if (h.len == 6) {
            const int rr = hex1(h.ptr[0]) * 16 + hex1(h.ptr[1]);
            const int gg = hex1(h.ptr[2]) * 16 + hex1(h.ptr[3]);
            const int bb = hex1(h.ptr[4]) * 16 + hex1(h.ptr[5]);
            if (rr < 0 || gg < 0 || bb < 0) return false;
            *r = (unsigned char)rr;
            *g = (unsigned char)gg;
            *b = (unsigned char)bb;
            return true;
        }
        return false;
    }
    static const NamedColor kNamed[] = {
        {"black", 0x000000},  {"white", 0xffffff},   {"red", 0xdc3232},    {"green", 0x2e9e4a},
        {"blue", 0x3c78dc},   {"yellow", 0xd7c832},  {"orange", 0xe08a2d}, {"purple", 0x9b5bc8},
        {"gray", 0x888888},   {"grey", 0x888888},    {"pink", 0xe085a8},   {"brown", 0x8a5a3c},
        {"cyan", 0x40c8c8},   {"magenta", 0xc850c8}, {"navy", 0x2a3f8f},   {"teal", 0x2f8f8f},
        {"maroon", 0x8f2a3f}, {"olive", 0x8f8f2a},   {"silver", 0xc0c0c0}, {"lime", 0x60d060},
    };
    for (size_t k = 0; k < sizeof kNamed / sizeof kNamed[0]; k++) {
        if (!sv_is(v, kNamed[k].name)) continue;
        *r = (unsigned char)((kNamed[k].rgb >> 16) & 0xff);
        *g = (unsigned char)((kNamed[k].rgb >> 8) & 0xff);
        *b = (unsigned char)(kNamed[k].rgb & 0xff);
        return true;
    }
    return false;
}

static double strtod_view(StrView v, const char **end_out, const char **start_out) {
    // The C++ ran strtod on c_str(): the value's own buffer, NUL-terminated
    // (an embedded NUL ends the scan there too). Values here always come
    // from a Str, so v.ptr[v.len] is that terminator.
    char *end = NULL;
    const char *start = v.len ? v.ptr : "";
    const double d = strtod(start, &end);
    *end_out = end;
    *start_out = start;
    return d;
}

static bool is_border_style(StrView v) {
    return sv_is(v, "solid") || sv_is(v, "dashed") || sv_is(v, "dotted") || sv_is(v, "double") || sv_is(v, "groove") ||
           sv_is(v, "ridge") || sv_is(v, "inset") || sv_is(v, "outset");
}

// Parses one border side's compound value ("1px solid #d0d7de", "none",
// "border:none", any token order) into `edge`. CSS lets width/style/color
// appear in any order and any subset be omitted; since this renderer only
// ever draws a border as a solid line, the style keyword itself (solid/
// dashed/double/...) is recognized just well enough to detect "none"/
// "hidden" (no border at all) and otherwise ignored. Width defaults to 1px
// if the value has a color/style but no explicit width (mirrors CSS's own
// "medium" default closely enough for this renderer's purposes). Leaves
// `edge` untouched (still absent) if nothing recognizable was found.
static void parse_border_edge(StrView val, HtmlBorderEdge *edge) {
    bool styled = false, zero_width = false;
    edge->width_px = 1.0f;
    size_t pos = 0;
    StrView w;
    while (html_next_word(val, &pos, &w)) {
        Str tok = str_from(w);
        const StrView t = str_view(&tok);
        if (sv_is(t, "none") || sv_is(t, "hidden")) {
            edge->present = false;
            str_free(&tok);
            return;
        }
        char *end = NULL;
        const double num = strtod(str_cstr(&tok), &end);
        if (end != str_cstr(&tok)) {
            edge->width_px = (float)num;
            zero_width = num <= 0.0;
        } else if (sv_is(t, "thin") || sv_is(t, "medium") || sv_is(t, "thick")) {
            edge->width_px = sv_is(t, "thin") ? 1.0f : sv_is(t, "medium") ? 3.0f : 5.0f;
        } else if (sv_is(t, "transparent")) {
            edge->clear = true;
        } else {
            unsigned char r, g, b;
            if (parse_color(t, &r, &g, &b, NULL)) {
                edge->r = r;
                edge->g = g;
                edge->b = b;
                edge->clear = false;
            } else {
                // A style keyword (solid/dashed/double/groove/...) -- not otherwise
                // distinguished, see this function's own header comment.
                styled = styled || is_border_style(t);
            }
        }
        str_free(&tok);
    }
    // As in CSS, a border needs a style to be drawn at all (its default is
    // none: `border: 1px #ccc` shows nothing), and `border: 0` is none.
    edge->styled = styled;
    if (zero_width) edge->width_px = 0.0f;
    edge->present = edge->styled && edge->width_px > 0.0f && !edge->clear;
}

// `allow_negative` is for the properties CSS itself allows below zero
// (transform translations; box lengths like width/padding stay invalid when
// negative, matching the spec, so a page's `-1px` typo can't corrupt layout).
static bool parse_css_length(StrView raw, CssLength *out, bool allow_auto, bool allow_negative) {
    const StrView v = html_trim_ws(raw);
    if (v.len == 0) return false;
    if (allow_auto && sv_is(v, "auto")) {
        memset(out, 0, sizeof *out);
        out->unit = CSS_UNIT_PX;
        out->set = true;
        out->auto_value = true;
        return true;
    }
    // calc() with only px/rem terms constant-folds to a px length right here:
    // in this engine 1rem is always 16 CSS px (layout scales the whole px
    // space by the real root font later, ResolveCssLength in pure_c/ui_html_*.c), so
    // `calc(220px - 2.3rem)` is 183.2px at parse time. Terms in other units
    // (%/em/vw) would need layout context, so such a calc stays unparsed.
    if (sv_starts_with(v, SV_LIT("calc(")) && v.ptr[v.len - 1] == ')') {
        const StrView body = sv_make(v.ptr + 5, v.len - 6);
        float total_px = 0.0f;
        float sign = 1.0f;
        size_t i = 0;
        bool ok = body.len != 0;
        while (ok && i < body.len) {
            while (i < body.len && is_space_c(body.ptr[i])) ++i;
            const size_t start = i;
            while (i < body.len && !is_space_c(body.ptr[i])) ++i;
            const StrView token = sv_make(body.ptr + start, i - start);
            if (token.len == 0) break;
            if (sv_is(token, "+")) continue;
            if (sv_is(token, "-")) {
                sign = -sign;
                continue;
            }
            CssLength term;
            memset(&term, 0, sizeof term);
            Str tok = str_from(token);
            const bool parsed = parse_css_length(str_view(&tok), &term, false, true);
            str_free(&tok);
            if (!parsed || (term.unit != CSS_UNIT_PX && term.unit != CSS_UNIT_REM)) {
                ok = false;
                break;
            }
            total_px += sign * (term.unit == CSS_UNIT_REM ? term.value * 16.0f : term.value);
            sign = 1.0f;
        }
        if (!ok || (total_px < 0.0f && !allow_negative)) return false;
        out->set = true;
        out->auto_value = false;
        out->value = total_px;
        out->unit = CSS_UNIT_PX;
        return true;
    }
    Str vs = str_from(v);  // NUL-terminated, as v (a std::string) was
    char *end = NULL;
    const double value = strtod(str_cstr(&vs), &end);
    if (end == str_cstr(&vs) || (value < 0.0 && !allow_negative)) {
        str_free(&vs);
        return false;
    }
    const StrView suffix = sv_from_cstr(end);  // std::string suffix = end: up to a NUL
    CssUnit unit = CSS_UNIT_PX;
    bool known = true;
    if (suffix.len == 0 || sv_is(suffix, "px")) unit = CSS_UNIT_PX;
    else if (sv_is(suffix, "%")) unit = CSS_UNIT_PERCENT;
    else if (sv_is(suffix, "em")) unit = CSS_UNIT_EM;
    else if (sv_is(suffix, "rem")) unit = CSS_UNIT_REM;
    else if (sv_is(suffix, "vw")) unit = CSS_UNIT_VW;
    else if (sv_is(suffix, "vh")) unit = CSS_UNIT_VH;
    else known = false;
    str_free(&vs);
    if (!known) return false;
    out->set = true;
    out->auto_value = false;
    out->value = (float)value;
    out->unit = unit;
    return true;
}

static void parse_css_edges(StrView raw, CssEdges *edges, bool allow_auto) {
    CssLength values[4];
    size_t count = 0;
    size_t pos = 0;
    StrView w;
    while (html_next_word(raw, &pos, &w) && count < 4) {
        CssLength value;
        memset(&value, 0, sizeof value);
        Str tok = str_from(w);
        const bool ok = parse_css_length(str_view(&tok), &value, allow_auto, false);
        str_free(&tok);
        if (!ok) return;
        values[count++] = value;
    }
    if (count == 0) return;
    edges->top = values[0];
    edges->right = count > 1 ? values[1] : values[0];
    edges->bottom = count > 2 ? values[2] : values[0];
    edges->left = count > 3 ? values[3] : edges->right;
}

static const Str *decl(const UMap *decls, const char *key) { return umap_get(decls, sv_from_cstr(key)); }

static StrView decl_view(const Str *s) { return str_view(s); }

// The 1-4 value box shorthand: which value each edge (top, right,
// bottom, left) takes.
static size_t box_index(size_t n, int edge) {
    if (n == 1) return 0;
    if (n == 2) return (size_t)(edge % 2);
    if (n == 3) return edge == 3 ? 1 : (size_t)edge;
    return (size_t)edge;
}

static bool border_width(StrView v, float *out) {
    if (sv_is(v, "thin")) return *out = 1.0f, true;
    if (sv_is(v, "medium")) return *out = 3.0f, true;
    if (sv_is(v, "thick")) return *out = 5.0f, true;
    CssLength width;
    memset(&width, 0, sizeof width);
    Str s = str_from(v);
    const bool ok = parse_css_length(str_view(&s), &width, false, false);
    str_free(&s);
    if (!ok || width.unit != CSS_UNIT_PX) return false;
    *out = width.value;
    return true;
}

// The words of `v` (an istringstream's `>>` loop), each its own Str.
static void split_words(StrView v, StrList *out) {
    size_t pos = 0;
    StrView w;
    while (html_next_word(v, &pos, &w)) strlist_push(out, w);
}

static bool background_color(StrView value, unsigned char *r, unsigned char *g, unsigned char *b, unsigned char *alpha) {
    if (parse_color(value, r, g, b, alpha)) return true;
    int depth = 0;
    Str tok = STR_INIT;
    bool found = false;
    for (size_t i = 0; i <= value.len; i++) {
        const char c = i < value.len ? value.ptr[i] : ' ';
        if (c == '(') depth++;
        if (c == ')') depth = depth - 1 > 0 ? depth - 1 : 0;
        if (depth == 0 && (c == ' ' || c == '\t' || c == ',')) {
            if (tok.len && parse_color(str_view(&tok), r, g, b, alpha)) {
                found = true;
                break;
            }
            str_clear(&tok);
        } else {
            str_push(&tok, c);
        }
    }
    str_free(&tok);
    return found;
}

// font-family classification: 0 unknown, 1 sans, 2 serif, 3 mono.
static int classify_family(StrView raw) {
    Str name = STR_INIT;
    for (size_t i = 0; i < raw.len; i++)
        if (raw.ptr[i] != '"' && raw.ptr[i] != '\'') str_push(&name, raw.ptr[i]);
    const StrView n = trim_chars(str_view(&name), " \t");
    int kind = 0;
    if (sv_is(n, "monospace") || sv_find(n, SV_LIT("courier"), 0) != SV_NPOS || sv_find(n, SV_LIT("mono"), 0) != SV_NPOS ||
        sv_is(n, "consolas") || sv_is(n, "monaco") || sv_is(n, "menlo") || sv_is(n, "lucida console") ||
        sv_find(n, SV_LIT(" code"), 0) != SV_NPOS)
        kind = 3;
    else if (sv_is(n, "sans-serif") || sv_find(n, SV_LIT("sans"), 0) != SV_NPOS || sv_is(n, "arial") || sv_is(n, "helvetica") ||
             sv_starts_with(n, SV_LIT("helvetica")) || sv_is(n, "verdana") || sv_is(n, "tahoma") || sv_is(n, "segoe ui") ||
             sv_is(n, "roboto") || sv_is(n, "system-ui") || sv_is(n, "-apple-system") || sv_is(n, "trebuchet ms") ||
             sv_is(n, "calibri"))
        kind = 1;
    else if (sv_is(n, "serif") || sv_find(n, SV_LIT("times"), 0) != SV_NPOS || sv_is(n, "georgia") || sv_is(n, "garamond") ||
             sv_is(n, "palatino") || sv_starts_with(n, SV_LIT("palatino")) || sv_is(n, "cambria") || sv_is(n, "baskerville") ||
             sv_is(n, "book antiqua"))
        kind = 2;
    str_free(&name);
    return kind;
}

static bool contains(StrView v, const char *needle) { return sv_find(v, sv_from_cstr(needle), 0) != SV_NPOS; }

static bool wraps(StrView v) { return contains(v, "wrap") && !contains(v, "nowrap"); }

// fn_args for transform: the text between `name` (which ends in '(') and
// the next ')', or "" when absent.
static StrView transform_args(StrView v, const char *name) {
    const size_t p = sv_find(v, sv_from_cstr(name), 0);
    if (p == SV_NPOS) return sv_make("", 0);
    const size_t open = p + strlen(name) - 1;  // `name` includes the '('
    const size_t close = sv_find_char(v, ')', open);
    return close == SV_NPOS ? sv_make("", 0) : sv_make(v.ptr + open + 1, close - open - 1);
}

static bool parse_length_str(StrView v, CssLength *out, bool allow_auto, bool allow_negative) {
    Str s = str_from(v);
    const bool ok = parse_css_length(str_view(&s), out, allow_auto, allow_negative);
    str_free(&s);
    return ok;
}

static void apply_declarations(ComputedStyle *s, const UMap *decls);

static void apply_font_shorthand(ComputedStyle *s, const UMap *decls, StrView font) {
    // The `font` shorthand: [style] [weight] <size>[/<line-height>]
    // <family>, read into whichever longhands the same block leaves out
    // (applied first, so a longhand beside it wins).
    UMap longhands = UMAP_INIT;
    Str family = STR_INIT;
    bool sized = false;
    size_t pos = 0;
    StrView tok;
    while (html_next_word(font, &pos, &tok)) {
        if (sized) {
            if (family.len) str_push(&family, ' ');
            str_append(&family, tok);
        } else if (sv_is(tok, "italic") || sv_is(tok, "oblique")) {
            umap_set(&longhands, SV_LIT("font-style"), tok);
        } else if (sv_is(tok, "bold") || sv_is(tok, "bolder") || sv_is(tok, "lighter") ||
                   (tok.len == 3 && isdigit((unsigned char)tok.ptr[0]) && sv_is(sv_tail(tok, 1), "00"))) {
            umap_set(&longhands, SV_LIT("font-weight"), tok);
        } else if (tok.len && (isdigit((unsigned char)tok.ptr[0]) || tok.ptr[0] == '.')) {
            const size_t slash = sv_find_char(tok, '/', 0);
            umap_set(&longhands, SV_LIT("font-size"), sv_make(tok.ptr, slash == SV_NPOS ? tok.len : slash));
            if (slash != SV_NPOS) umap_set(&longhands, SV_LIT("line-height"), sv_tail(tok, slash + 1));
            sized = true;
        }
    }
    if (family.len) umap_set(&longhands, SV_LIT("font-family"), str_view(&family));
    for (UMapNode *lh = umap_first(&longhands); lh;)
        lh = umap_has(decls, str_view(&lh->key)) ? umap_erase_node(&longhands, lh) : lh->next;
    if (longhands.size) apply_declarations(s, &longhands);
    umap_free(&longhands);
    str_free(&family);
}

/**
 * @brief Applies a parsed CSS declaration map to a ComputedStyle.
 * @param s Style updated in place; only properties present in `decls` (and recognized) are overridden.
 */
static void apply_declarations(ComputedStyle *s, const UMap *decls) {
    const Str *it;
    if ((it = decl(decls, "font"))) apply_font_shorthand(s, decls, decl_view(it));
    unsigned char r = 0, g = 0, b = 0;
    if ((it = decl(decls, "color")) && parse_color(decl_view(it), &r, &g, &b, NULL)) {
        s->has_color = true;
        s->color_r = r;
        s->color_g = g;
        s->color_b = b;
    }
    // The `background` shorthand's color is one token among others
    // ("#fff url(x.png) no-repeat center"): the first that parses as one.
    static const char *const kBackground[] = {"background", "background-color"};
    for (size_t k = 0; k < 2; k++) {
        unsigned char bg_alpha = 255;
        if ((it = decl(decls, kBackground[k])) && background_color(decl_view(it), &r, &g, &b, &bg_alpha)) {
            s->has_bg = true;
            s->bg_r = r;
            s->bg_g = g;
            s->bg_b = b;
            s->bg_a = bg_alpha;
        }
    }
    const char *end;
    const char *start;
    if ((it = decl(decls, "opacity"))) {
        const double v = strtod_view(decl_view(it), &end, &start);
        if (end != start) s->opacity = (float)clamp_d(v, 0.0, 1.0);
    }
    if ((it = decl(decls, "transition"))) {
        // Only `transform <duration>` is modelled (the drawer slide). The
        // duration is the first "<number>s"/"<number>ms" token after the
        // word "transform" in that comma-separated entry.
        const StrView tv = decl_view(it);
        const size_t at = sv_find(tv, SV_LIT("transform"), 0);
        if (at != SV_NPOS) {
            Str tail_s = str_from(sv_tail(tv, at));  // a std::string copy: strtod stops at its NUL
            const char *tail = str_cstr(&tail_s);
            size_t i = 0;
            while (i < tail_s.len) {
                if (isdigit((unsigned char)tail[i]) || tail[i] == '.') {
                    char *e = NULL;
                    const double v = strtod(tail + i, &e);
                    const StrView suffix = sv_from_cstr(e);
                    if (sv_starts_with(suffix, SV_LIT("ms"))) {
                        s->transition_transform_s = (float)(v / 1000.0);
                        break;
                    }
                    if (suffix.len && suffix.ptr[0] == 's') {
                        s->transition_transform_s = (float)v;
                        break;
                    }
                    // A lone '.' parses as nothing: the C++ never advanced
                    // past it and looped forever; step over it instead.
                    i = e == tail + i ? i + 1 : (size_t)(e - tail);
                } else if (tail[i] == ',') {
                    break;  // next transition entry -- transform had no duration
                } else {
                    ++i;
                }
            }
            str_free(&tail_s);
        }
    }
    if ((it = decl(decls, "border"))) {
        parse_border_edge(decl_view(it), &s->border_top);
        s->border_right = s->border_top;
        s->border_bottom = s->border_top;
        s->border_left = s->border_top;
    }
    if ((it = decl(decls, "border-top"))) parse_border_edge(decl_view(it), &s->border_top);
    if ((it = decl(decls, "border-right"))) parse_border_edge(decl_view(it), &s->border_right);
    if ((it = decl(decls, "border-bottom"))) parse_border_edge(decl_view(it), &s->border_bottom);
    if ((it = decl(decls, "border-left"))) parse_border_edge(decl_view(it), &s->border_left);
    HtmlBorderEdge *const edges[4] = {&s->border_top, &s->border_right, &s->border_bottom, &s->border_left};
    if ((it = decl(decls, "border-width"))) {
        StrList vals = STRLIST_INIT;
        split_words(decl_view(it), &vals);
        for (int i = 0; i < 4 && vals.len && vals.len <= 4; ++i)
            border_width(str_view(&vals.items[box_index(vals.len, i)]), &edges[i]->width_px);
        strlist_free(&vals);
    }
    if ((it = decl(decls, "border-style"))) {
        StrList vals = STRLIST_INIT;
        split_words(decl_view(it), &vals);
        for (int i = 0; i < 4 && vals.len && vals.len <= 4; ++i)
            edges[i]->styled = is_border_style(str_view(&vals.items[box_index(vals.len, i)]));
        strlist_free(&vals);
    }
    if ((it = decl(decls, "border-color"))) {
        unsigned char colors[4][3];
        bool clear[4];
        size_t count = 0;
        size_t pos = 0;
        StrView tok;
        while (html_next_word(decl_view(it), &pos, &tok) && count < 4) {
            unsigned char cr = 0, cg = 0, cb = 0;
            const bool is_clear = sv_is(tok, "transparent");
            if (!is_clear && !parse_color(tok, &cr, &cg, &cb, NULL)) {
                count = 0;
                break;
            }
            colors[count][0] = cr;
            colors[count][1] = cg;
            colors[count][2] = cb;
            clear[count] = is_clear;
            count++;
        }
        if (count) {
            for (int i = 0; i < 4; ++i) {
                const size_t k = box_index(count, i);
                edges[i]->r = colors[k][0];
                edges[i]->g = colors[k][1];
                edges[i]->b = colors[k][2];
                edges[i]->clear = clear[k];
            }
        }
    }
    static const char *const kEdgeNames[4] = {"border-top", "border-right", "border-bottom", "border-left"};
    for (int i = 0; i < 4; ++i) {
        HtmlBorderEdge *edge = edges[i];
        char key[32];
        snprintf(key, sizeof key, "%s-width", kEdgeNames[i]);
        if ((it = decl(decls, key))) border_width(decl_view(it), &edge->width_px);
        snprintf(key, sizeof key, "%s-style", kEdgeNames[i]);
        if ((it = decl(decls, key))) edge->styled = is_border_style(decl_view(it));
        snprintf(key, sizeof key, "%s-color", kEdgeNames[i]);
        if ((it = decl(decls, key))) {
            if (str_is(it, "transparent")) {
                edge->clear = true;
            } else if (parse_color(decl_view(it), &r, &g, &b, NULL)) {
                edge->r = r;
                edge->g = g;
                edge->b = b;
                edge->clear = false;
            }
        }
        edge->present = edge->styled && edge->width_px > 0.0f && !edge->clear;
    }
    if ((it = decl(decls, "margin"))) parse_css_edges(decl_view(it), &s->margin, true);
    if ((it = decl(decls, "padding"))) parse_css_edges(decl_view(it), &s->padding, false);
    {
        struct {
            const char *name;
            CssLength *target;
        } const kLengths[] = {
            {"margin-top", &s->margin.top}, {"margin-right", &s->margin.right}, {"margin-bottom", &s->margin.bottom},
            {"margin-left", &s->margin.left}, {"padding-top", &s->padding.top}, {"padding-right", &s->padding.right},
            {"padding-bottom", &s->padding.bottom}, {"padding-left", &s->padding.left}, {"width", &s->width},
            {"height", &s->height}, {"min-width", &s->min_width}, {"min-height", &s->min_height},
            {"max-width", &s->max_width}, {"max-height", &s->max_height},
        };
        for (size_t k = 0; k < sizeof kLengths / sizeof kLengths[0]; k++)
            if ((it = decl(decls, kLengths[k].name)))
                parse_css_length(decl_view(it), kLengths[k].target, strncmp(kLengths[k].name, "margin", 6) == 0, false);
    }
    if ((it = decl(decls, "box-sizing"))) s->border_box = str_is(it, "border-box");
    if ((it = decl(decls, "text-align"))) {
        if (str_is(it, "center")) s->text_align = HTML_ALIGN_CENTER;
        else if (str_is(it, "right") || str_is(it, "end")) s->text_align = HTML_ALIGN_RIGHT;
        else if (str_is(it, "justify")) s->text_align = HTML_ALIGN_JUSTIFY;
        else s->text_align = HTML_ALIGN_LEFT;
    }
    if (decl(decls, "text-align")) s->block_align = HTML_ALIGN_LEFT;
    if ((it = decl(decls, "-mep-block-align"))) {
        s->block_align = str_is(it, "center") ? HTML_ALIGN_CENTER : str_is(it, "right") ? HTML_ALIGN_RIGHT : HTML_ALIGN_LEFT;
    }
    if ((it = decl(decls, "vertical-align"))) {
        if (str_is(it, "top") || str_is(it, "text-top")) s->vertical_align = HTML_VALIGN_TOP;
        else if (str_is(it, "middle")) s->vertical_align = HTML_VALIGN_MIDDLE;
        else if (str_is(it, "bottom") || str_is(it, "text-bottom")) s->vertical_align = HTML_VALIGN_BOTTOM;
        else s->vertical_align = HTML_VALIGN_UNSET;
    }
    if ((it = decl(decls, "white-space"))) {
        if (str_is(it, "pre") || str_is(it, "pre-wrap")) s->white_space = HTML_WS_PRE;
        else if (str_is(it, "nowrap")) s->white_space = HTML_WS_NOWRAP;
        else s->white_space = HTML_WS_NORMAL;
    }
    // `list-style` (shorthand) / `list-style-type`: only the none-vs-marker
    // distinction matters here (the exact bullet glyph is always drawn as
    // "* " -- see the layout pass, pure_c/ui_html_*.c), so any value naming "none" suppresses the
    // marker and any other explicit type restores it. The shorthand can
    // also carry position/image tokens; a bare "none" in it means the type.
    static const char *const kListStyle[] = {"list-style-type", "list-style"};
    for (size_t k = 0; k < 2; k++) {
        if ((it = decl(decls, kListStyle[k]))) {
            Str v = html_lower(decl_view(it));
            s->list_marker_none = contains(str_view(&v), "none");
            str_free(&v);
        }
    }
    if ((it = decl(decls, "letter-spacing"))) parse_css_length(decl_view(it), &s->letter_spacing, false, false);
    if ((it = decl(decls, "line-height"))) {
        const double value = strtod_view(decl_view(it), &end, &start);
        if (end != start && *end == '\0' && value > 0.0) {
            s->line_height_multiplier = (float)value;
            memset(&s->line_height_length, 0, sizeof s->line_height_length);
        } else if (parse_css_length(decl_view(it), &s->line_height_length, false, false)) {
            s->line_height_multiplier = 0.0f;
        }
    }
    if ((it = decl(decls, "font-family"))) {
        Str family_s = html_lower(decl_view(it));
        const StrView family = str_view(&family_s);
        // CSS font-family is an ordered fallback list.  We only ship the
        // three generic faces, so the first entry we can place -- a generic
        // family, or a well-known face of one ("Courier New", Georgia) --
        // picks one; a list of only unknown names lands on sans.
        int kind = 0;
        size_t start_at = 0;
        while (kind == 0 && start_at <= family.len) {
            const size_t comma = sv_find_char(family, ',', start_at);
            kind = classify_family(sv_sub(family, start_at, comma == SV_NPOS ? SV_NPOS : comma - start_at));
            if (comma == SV_NPOS) break;
            start_at = comma + 1;
        }
        s->font_family = kind == 3 ? HTML_FAMILY_MONO : kind == 2 ? HTML_FAMILY_SERIF : HTML_FAMILY_SANS;
        str_free(&family_s);
    }
    if ((it = decl(decls, "font-weight"))) {
        const StrView v = decl_view(it);
        // A numeric weight past 500 matches the bold face (CSS font
        // matching rounds 550 up, there being no semibold to pick).
        const bool numeric = v.len && isdigit((unsigned char)v.ptr[0]);
        const int weight = numeric ? atoi(str_cstr(it)) : 0;
        if (sv_is(v, "bold") || sv_is(v, "bolder") || (numeric && weight > 500)) s->bold = true;
        else if (sv_is(v, "normal") || sv_is(v, "lighter") || (numeric && weight <= 500)) s->bold = false;
    }
    if ((it = decl(decls, "font-style"))) s->italic = str_is(it, "italic") || str_is(it, "oblique");
    static const char *const kDecoration[] = {"text-decoration", "text-decoration-line"};
    for (size_t k = 0; k < 2; k++) {
        if ((it = decl(decls, kDecoration[k]))) {
            if (contains(decl_view(it), "underline")) s->underline = true;
            if (contains(decl_view(it), "line-through")) s->strikethrough = true;
            if (str_is(it, "none")) {
                s->underline = false;
                s->strikethrough = false;
            }
        }
    }
    if ((it = decl(decls, "display"))) {
        // A later `display` declaration REPLACES an earlier one entirely --
        // the ubiquitous "hidden by default, revealed by a media/state rule"
        // pattern is `display:none` in one rule and `display:flex` in a more
        // specific one, so any non-none value must clear display_none, not
        // leave it latched from the earlier layer.
        s->display_none = str_is(it, "none");
        s->flex_container = str_is(it, "flex") || str_is(it, "inline-flex");
        s->inline_block = str_is(it, "inline-block") || str_is(it, "inline-table");
        // Only a table value changes the role: a <td> made inline-block (an
        // email's nav items) is still its row's cell here.
        if (str_is(it, "table") || str_is(it, "inline-table")) s->table_role = HTML_TABLE_TABLE;
        else if (str_is(it, "table-row")) s->table_role = HTML_TABLE_ROW;
        else if (str_is(it, "table-cell")) s->table_role = HTML_TABLE_CELL;
        else if (str_is(it, "table-row-group") || str_is(it, "table-header-group") || str_is(it, "table-footer-group"))
            s->table_role = HTML_TABLE_ROW_GROUP;
        if (str_is(it, "block") || str_is(it, "list-item") || str_is(it, "flex") || str_is(it, "grid") || str_is(it, "table"))
            s->block = true;
        else if (str_is(it, "inline") || str_is(it, "inline-block") || str_is(it, "inline-flex") || str_is(it, "inline-grid"))
            s->block = false;
    }
    if ((it = decl(decls, "flex-direction"))) s->flex_column = contains(decl_view(it), "column");
    if ((it = decl(decls, "flex-flow"))) {
        s->flex_column = contains(decl_view(it), "column");
        s->flex_wrap = wraps(decl_view(it));
    }
    if ((it = decl(decls, "flex-wrap"))) s->flex_wrap = wraps(decl_view(it));
    if ((it = decl(decls, "flex"))) {
        // flex: <grow> [<shrink>] [<basis>] -- only a 100% basis matters here.
        size_t pos = 0;
        StrView w, last = sv_make("", 0);
        while (html_next_word(decl_view(it), &pos, &w)) last = w;
        s->flex_full_basis = sv_is(last, "100%");
    }
    if ((it = decl(decls, "flex-basis"))) s->flex_full_basis = contains(decl_view(it), "100%");
    if ((it = decl(decls, "order"))) s->flex_order = atoi(str_cstr(it));
    if ((it = decl(decls, "inset"))) {
        // inset: <top> [<right> [<bottom> [<left>]]], the margin shorthand's order.
        StrList values = STRLIST_INIT;
        split_words(decl_view(it), &values);
        if (values.len) {
            const StrView top = str_view(&values.items[0]);
            const StrView right = values.len >= 2 ? str_view(&values.items[1]) : top;
            const StrView bottom = values.len >= 3 ? str_view(&values.items[2]) : top;
            const StrView left = values.len >= 4 ? str_view(&values.items[3]) : right;
            parse_css_length(top, &s->pos_top, false, false);
            parse_css_length(right, &s->pos_right, false, false);
            parse_css_length(bottom, &s->pos_bottom, false, false);
            parse_css_length(left, &s->pos_left, false, false);
        }
        strlist_free(&values);
    }
    if ((it = decl(decls, "visibility"))) {
        if (str_is(it, "hidden") || str_is(it, "collapse")) s->visibility_hidden = true;
        else if (str_is(it, "visible")) s->visibility_hidden = false;
    }
    if ((it = decl(decls, "opacity"))) {
        const double value = strtod_view(decl_view(it), &end, &start);
        if (end != start) s->opacity_zero = (*end == '%' ? value / 100.0 : value) < 0.01;
    }
    if ((it = decl(decls, "font-size"))) {
        const StrView v = decl_view(it);
        const double num = strtod_view(v, &end, &start);
        if (end != start) {
            const StrView unit = sv_tail(v, (size_t)(end - start));
            if (contains(unit, "em")) s->font_scale = (float)num;
            else if (contains(unit, "px")) s->font_scale = (float)(num / 16.0);  // 16px is the common CSS default root size
            else if (contains(unit, "pt")) s->font_scale = (float)(num * 4.0 / 3.0 / 16.0);
            else if (sv_is(unit, "%")) s->font_scale *= (float)(num / 100.0);  // of the inherited size
            else if (unit.len == 0 && num == 0.0) s->font_scale = 0.0f;  // font-size:0 -- how email hides the gaps between inline-block columns
        } else {
            static const struct {
                const char *name;
                float scale;
            } kKeywords[] = {{"xx-small", 9.0f / 16.0f}, {"x-small", 10.0f / 16.0f}, {"small", 13.0f / 16.0f}, {"medium", 1.0f},
                             {"large", 18.0f / 16.0f},   {"x-large", 1.5f},         {"xx-large", 2.0f},       {"xxx-large", 3.0f}};
            for (size_t k = 0; k < sizeof kKeywords / sizeof kKeywords[0]; k++)
                if (sv_is(v, kKeywords[k].name)) s->font_scale = kKeywords[k].scale;
            if (sv_is(v, "larger")) s->font_scale *= 1.2f;
            else if (sv_is(v, "smaller")) s->font_scale *= 0.85f;
        }
    }
    if ((it = decl(decls, "max-width"))) {
        const StrView v = decl_view(it);
        const double num = strtod_view(v, &end, &start);
        if (end != start) {
            if (contains(v, "em")) {
                s->has_max_width = true;
                s->max_width_em = (float)num;
            } else if (contains(v, "px")) {
                s->has_max_width = true;
                s->max_width_em = (float)(num / 16.0);  // 16px is the common CSS default root size
            }
            // % and other units aren't supported -- silently ignored, same
            // tolerance as an unrecognized font-size unit just above.
        }
    }
    // Only the common "margin: <v> auto" / "margin: <v> auto <v>" / explicit
    // margin-left:auto + margin-right:auto centering idiom is recognized --
    // detected as "does this declaration's value contain the auto token at
    // all", not a full 1-4-value margin shorthand parse (this renderer has
    // no other margin-left/right support to combine it with anyway). A
    // lone margin-left:auto with no matching margin-right is treated the
    // same as a real centering pair rather than a right-push, a deliberate
    // simplification -- see ComputedStyle::margin_h_auto's own comment.
    static const char *const kMargins[] = {"margin", "margin-left", "margin-right"};
    for (size_t k = 0; k < 3; k++)
        if ((it = decl(decls, kMargins[k])) && contains(decl_view(it), "auto")) s->margin_h_auto = true;
    // Positioning. `position` and its offsets don't inherit, so a plain
    // assignment here (over the Static default walk_and_style seeded) is right.
    if ((it = decl(decls, "position"))) {
        const StrView v = decl_view(it);
        if (contains(v, "fixed")) s->position = CSS_POS_FIXED;
        else if (contains(v, "sticky")) s->position = CSS_POS_STICKY;
        else if (contains(v, "absolute")) s->position = CSS_POS_ABSOLUTE;
        else if (contains(v, "relative")) s->position = CSS_POS_RELATIVE;
        else s->position = CSS_POS_STATIC;
    }
    {
        struct {
            const char *name;
            CssLength *target;
        } const kOffsets[] = {{"top", &s->pos_top}, {"right", &s->pos_right}, {"bottom", &s->pos_bottom}, {"left", &s->pos_left}};
        for (size_t k = 0; k < 4; k++)
            if ((it = decl(decls, kOffsets[k].name))) parse_css_length(decl_view(it), kOffsets[k].target, false, false);
    }
    // Any non-visible overflow (hidden/auto/scroll, on either axis or the
    // shorthand) means "clip this box's content to its bounds" -- all this
    // renderer needs to keep a fixed sidebar's nowrap labels from spilling.
    static const char *const kOverflow[] = {"overflow", "overflow-x", "overflow-y"};
    for (size_t k = 0; k < 3; k++) {
        if ((it = decl(decls, kOverflow[k]))) {
            const StrView v = decl_view(it);
            if (contains(v, "hidden") || contains(v, "auto") || contains(v, "scroll")) s->overflow_clip = true;
        }
    }
    if ((it = decl(decls, "text-overflow")) && contains(decl_view(it), "ellipsis")) s->text_overflow_ellipsis = true;
    if ((it = decl(decls, "border-radius"))) {
        // One radius for all four corners is all that is modelled: differing
        // corners ("24px 24px 0 0", a card's rounded top) take the smallest,
        // a square-ish box rather than a pill.
        CssLength smallest;
        memset(&smallest, 0, sizeof smallest);
        size_t pos = 0;
        StrView tok;
        while (html_next_word(decl_view(it), &pos, &tok) && !sv_is(tok, "/")) {
            CssLength l;
            memset(&l, 0, sizeof l);
            if (!parse_length_str(tok, &l, false, false)) continue;
            if (!smallest.set || (l.unit == smallest.unit && l.value < smallest.value) || l.value == 0.0f) smallest = l;
        }
        if (smallest.set) s->border_radius = smallest;
    }
    if ((it = decl(decls, "box-shadow"))) {
        if (str_is(it, "none")) {
            s->has_shadow = false;
        } else {
            // Minimal `x y blur [spread] color` form: the 3rd length is the
            // blur, the color token is whatever parse_color recognizes
            // (rgba(...) keeps its internal spaces -- tokenize paren-aware).
            StrList toks = STRLIST_INIT;
            Str cur = STR_INIT;
            int depth = 0;
            const StrView v = decl_view(it);
            for (size_t i = 0; i < v.len; i++) {
                const char c = v.ptr[i];
                if (c == '(') depth++;
                if (c == ')') depth--;
                if (is_space_c(c) && depth == 0) {
                    if (cur.len) strlist_push(&toks, str_view(&cur));
                    str_clear(&cur);
                } else {
                    str_push(&cur, c);
                }
            }
            if (cur.len) strlist_push(&toks, str_view(&cur));
            str_free(&cur);
            int length_index = 0;
            for (size_t k = 0; k < toks.len; k++) {
                const StrView tok = str_view(&toks.items[k]);
                unsigned char sr = 0, sg = 0, sb = 0, sa = 255;
                CssLength len;
                memset(&len, 0, sizeof len);
                if (parse_color(tok, &sr, &sg, &sb, &sa)) {
                    s->shadow_r = sr;
                    s->shadow_g = sg;
                    s->shadow_b = sb;
                    s->shadow_a = sa;
                    s->has_shadow = true;
                } else if (parse_css_length(tok, &len, false, /*allow_negative=*/true)) {
                    if (length_index == 2) {
                        s->shadow_blur = len;
                        s->has_shadow = true;
                    }
                    ++length_index;
                }
            }
            strlist_free(&toks);
        }
    }
    if ((it = decl(decls, "align-items"))) s->align_items_center = contains(decl_view(it), "center");
    if ((it = decl(decls, "justify-content"))) s->justify_content_center = contains(decl_view(it), "center");
    if ((it = decl(decls, "text-transform"))) {
        if (str_is(it, "uppercase")) s->text_transform = CSS_TT_UPPER;
        else if (str_is(it, "lowercase")) s->text_transform = CSS_TT_LOWER;
        else if (str_is(it, "capitalize")) s->text_transform = CSS_TT_CAPITALIZE;
        else s->text_transform = CSS_TT_NONE;
    }
    static const char *const kColumns[] = {"column-count", "columns"};
    for (size_t k = 0; k < 2; k++) {
        if ((it = decl(decls, kColumns[k]))) {
            char *e = NULL;
            const long n = strtol(str_cstr(it), &e, 10);
            // `columns` can also carry a width ("columns: 12em 2") -- only a
            // leading integer count is taken; `auto`/width-only resets to 0.
            s->column_count = (e != str_cstr(it) && n >= 1 && n <= 12) ? (int)n : 0;
        }
    }
    if ((it = decl(decls, "inset"))) {
        // Shorthand for top/right/bottom/left, margin-style 1-4 value order.
        // `inset: 0` is the standard full-viewport overlay idiom.
        StrList vals = STRLIST_INIT;
        size_t pos = 0;
        StrView tok;
        while (html_next_word(decl_view(it), &pos, &tok) && vals.len < 4) strlist_push(&vals, tok);
        if (vals.len) {
            const StrView top_v = str_view(&vals.items[0]);
            const StrView right_v = vals.len > 1 ? str_view(&vals.items[1]) : str_view(&vals.items[0]);
            const StrView bottom_v = vals.len > 2 ? str_view(&vals.items[2]) : str_view(&vals.items[0]);
            const StrView left_v = vals.len > 3 ? str_view(&vals.items[3]) : right_v;
            parse_css_length(top_v, &s->pos_top, true, false);
            parse_css_length(right_v, &s->pos_right, true, false);
            parse_css_length(bottom_v, &s->pos_bottom, true, false);
            parse_css_length(left_v, &s->pos_left, true, false);
        }
        strlist_free(&vals);
    }
    // `gap` doubles as the flex-row inter-item gap (the layout pass inserts a
    // spacer between inline-approximated flex items). Single-value gap sets
    // both axes; a two-value gap's SECOND value is the column (inline) gap.
    static const char *const kGap[] = {"gap", "column-gap"};
    for (size_t k = 0; k < 2; k++) {
        if ((it = decl(decls, kGap[k]))) {
            size_t pos = 0;
            StrView w, last = sv_make("", 0);
            while (html_next_word(decl_view(it), &pos, &w)) last = w;
            if (last.len) parse_length_str(last, &s->column_gap, false, false);
        }
    }
    if ((it = decl(decls, "border-collapse"))) s->border_collapse = str_is(it, "collapse");
    // transform: only translate* is modelled (see ComputedStyle). Values are
    // already lower-cased by parse_declarations. Percentages are kept unresolved
    // (they're relative to the element's own box, known only at layout).
    if ((it = decl(decls, "transform")) && !contains(decl_view(it), "none")) {
        const StrView v = decl_view(it);
        const StrView tx = transform_args(v, "translatex(");
        const StrView ty = transform_args(v, "translatey(");
        const StrView tboth = transform_args(v, "translate(");  // translate(x[, y])
        if (tboth.len) {
            const size_t comma = sv_find_char(tboth, ',', 0);
            if (parse_length_str(comma == SV_NPOS ? tboth : sv_make(tboth.ptr, comma), &s->transform_x,
                                 /*allow_auto=*/false, /*allow_negative=*/true))
                s->has_transform = true;
            if (comma != SV_NPOS && parse_length_str(sv_tail(tboth, comma + 1), &s->transform_y,
                                                     /*allow_auto=*/false, /*allow_negative=*/true))
                s->has_transform = true;
        }
        if (tx.len && parse_length_str(tx, &s->transform_x, /*allow_auto=*/false, /*allow_negative=*/true)) s->has_transform = true;
        if (ty.len && parse_length_str(ty, &s->transform_y, /*allow_auto=*/false, /*allow_negative=*/true)) s->has_transform = true;
    }
}

// ---- @media -----------------------------------------------------------------------

// The viewport/features `@media` queries are evaluated against. Set by
// html_set_css_media_context before html_compute_styles runs (editor_html.c re-styles a browser
// pane whenever its width or theme changes). Defaults to a desktop width so a
// page styled before any pane size is known doesn't briefly get its mobile
// layout. `viewport_h` is tracked too for `min-height`/`max-height`.
static float g_media_w = 1280.0f;
static float g_media_h = 800.0f;
static bool g_media_dark = false;
// Bumped whenever the media context actually changes -- part of the
// rule-cache key, since @media gating decides WHICH rules get collected.
static size_t g_css_media_version = 1;

void html_set_css_media_context(float viewport_w, float viewport_h, bool dark) {
    if (g_media_w != viewport_w || g_media_h != viewport_h || g_media_dark != dark) ++g_css_media_version;
    g_media_w = viewport_w;
    g_media_h = viewport_h;
    g_media_dark = dark;
}

static size_t first_not_ws(StrView s) {
    for (size_t i = 0; i < s.len; i++)
        if (!(s.ptr[i] == ' ' || s.ptr[i] == '\t' || s.ptr[i] == '\r' || s.ptr[i] == '\n')) return i;
    return SV_NPOS;
}

// One comma-separated part of a media query list.
static bool media_part_applies(StrView in) {
    Str part_s = str_from(in);
    bool negate = false;
    // word_at_start: `w` right after any leading whitespace, removed (with
    // that whitespace) when present.
    for (int round = 0; round < 2; round++) {
        const char *w = round == 0 ? "not" : "only";
        const StrView part = str_view(&part_s);
        const size_t a = first_not_ws(part);
        const size_t n = strlen(w);
        const bool at = a != SV_NPOS && sv_eq(sv_sub(part, a, n), sv_from_cstr(w));
        if (at) {
            str_erase(&part_s, 0, a + n);
            if (round == 0) negate = true;
            break;
        }
    }
    bool ok = true;
    {
        const StrView part = str_view(&part_s);
        const size_t a = first_not_ws(part);
        if (a != SV_NPOS && part.ptr[a] != '(') {
            size_t b = a;
            while (b < part.len && isalpha((unsigned char)part.ptr[b])) ++b;
            const StrView type = sv_make(part.ptr + a, b - a);
            ok = sv_is(type, "screen") || sv_is(type, "all");
            str_erase(&part_s, 0, b);
        }
    }
    const StrView part = str_view(&part_s);
    for (size_t open = sv_find_char(part, '(', 0); ok && open != SV_NPOS; open = sv_find_char(part, '(', open + 1)) {
        const size_t close = sv_find_char(part, ')', open);
        if (close == SV_NPOS) {
            ok = false;
            break;
        }
        Str feature = STR_INIT;
        for (size_t i = open + 1; i < close; i++)
            if (!is_space_c(part.ptr[i])) str_push(&feature, part.ptr[i]);
        const StrView f = str_view(&feature);
        const size_t colon = sv_find_char(f, ':', 0);
        const StrView name = sv_make(f.ptr, colon == SV_NPOS ? f.len : colon);
        Str value = str_from(colon == SV_NPOS ? sv_make("", 0) : sv_tail(f, colon + 1));
        const StrView vv = str_view(&value);
        if (sv_is(name, "prefers-color-scheme")) ok = sv_is(vv, g_media_dark ? "dark" : "light");
        else if (sv_is(name, "prefers-reduced-motion")) ok = sv_is(vv, "no-preference");
        else if (sv_is(name, "hover") || sv_is(name, "any-hover")) ok = sv_is(vv, "hover");
        else if (sv_is(name, "pointer") || sv_is(name, "any-pointer")) ok = sv_is(vv, "fine");
        else if (sv_is(name, "min-width") || sv_is(name, "max-width") || sv_is(name, "min-height") || sv_is(name, "max-height")) {
            char *end = NULL;
            double px = strtod(str_cstr(&value), &end);
            if (end == str_cstr(&value)) {
                ok = false;
                str_free(&value);
                str_free(&feature);
                break;
            }
            if (strncmp(end, "em", 2) == 0 || strncmp(end, "rem", 3) == 0) px *= 16.0;
            const double have = (double)(contains(name, "width") ? g_media_w : g_media_h);
            ok = sv_eq(sv_sub(name, 0, 3), SV_LIT("min")) ? have >= px : have <= px;
        } else {
            ok = false;
        }
        str_free(&value);
        str_free(&feature);
    }
    str_free(&part_s);
    return negate ? !ok : ok;
}

// Whether an @media prelude ("@media screen and (max-width: 600px)")
// holds for this renderer: a screen, the pane's viewport and colour scheme
// (html_set_css_media_context). A comma list holds when any
// part does; a feature this does not know makes its part fail, so a print
// block never leaks into the page.
static bool media_query_applies(StrView prelude) {
    // prelude.substr(prelude.find("media") + 5): without "media" that is
    // npos + 5 == 4. Past the end the C++ threw std::out_of_range (and
    // crashed the caller, window.matchMedia("") among them); an empty
    // query there instead.
    const size_t at = sv_find(prelude, SV_LIT("media"), 0);
    const size_t from = at == SV_NPOS ? 4 : at + 5;
    Str q_s = html_lower(from <= prelude.len ? sv_tail(prelude, from) : sv_make("", 0));
    const StrView q = str_view(&q_s);
    size_t start = 0;
    bool result = false;
    for (;;) {
        const size_t comma = sv_find_char(q, ',', start);
        if (media_part_applies(sv_sub(q, start, comma == SV_NPOS ? SV_NPOS : comma - start))) {
            result = true;
            break;
        }
        if (comma == SV_NPOS) break;
        start = comma + 1;
    }
    str_free(&q_s);
    return result;
}

bool html_css_eval_media_query(StrView query) { return media_query_applies(query); }

// ---- rule collection ---------------------------------------------------------------

/**
 * @brief Parses a (comment-stripped) CSS block into rules, appended to `rules`, splitting comma-separated selector lists into individual rules and recursing through nested at-rule blocks.
 *
 * Brace-aware, unlike a flat find('{')/find('}') scan: it matches each
 * block's braces so a nested block (a `@media`/`@supports` wrapping other
 * rules, `@keyframes` with per-stop blocks) can't throw off the rules that
 * follow it. A `@media` body is included only when media_query_applies says its
 * condition holds for the current viewport (html_set_css_media_context) -- so a page's
 * mobile `max-width` rules don't fire on a wide pane, nor its desktop
 * `min-width` rules on a narrow one. `@supports`/`@container`/`@layer` bodies
 * are still parsed as if top-level (their conditions are assumed to hold);
 * every other at-rule (`@keyframes`/`@font-face`/`@page`/`@import`/`@charset`)
 * is skipped whole (its declarations aren't ones this renderer applies, and
 * skipping the block keeps the brace matching aligned).
 */
static void collect_css_rules(StrView css, CssRuleArray *rules) {
    size_t i = 0;
    const size_t len = css.len;
    while (i < len) {
        while (i < len && is_space_c(css.ptr[i])) ++i;
        if (i >= len) break;
        const size_t brace = sv_find_char(css, '{', i);
        if (brace == SV_NPOS) break;
        // A statement at-rule (`@import ...;`, `@charset ...;`) ends at a
        // semicolon before any block -- consume it and move on.
        const size_t semi = sv_find_char(css, ';', i);
        if (semi != SV_NPOS && semi < brace) {
            i = semi + 1;
            continue;
        }
        const StrView prelude = sv_make(css.ptr + i, brace - i);
        const size_t pa = first_not_ws(prelude);
        const StrView head = pa == SV_NPOS ? sv_make("", 0) : sv_tail(prelude, pa);
        // Match this block's braces to find its true end (nested blocks and all).
        size_t depth = 1, j = brace + 1;
        for (; j < len && depth > 0; ++j) {
            if (css.ptr[j] == '{') ++depth;
            else if (css.ptr[j] == '}') --depth;
        }
        const size_t body_len = (j > brace + 1) ? (j - 1 - (brace + 1)) : 0;  // exclude the closing '}'
        const StrView body = sv_sub(css, brace + 1, body_len);
        if (head.len && head.ptr[0] == '@') {
            const size_t stop = sv_find_any(head, " \t\r\n({", 1);
            Str keyword = html_lower(sv_sub(head, 1, stop == SV_NPOS ? SV_NPOS : stop - 1));
            const StrView k = str_view(&keyword);
            if (sv_is(k, "media")) {
                if (media_query_applies(head)) collect_css_rules(body, rules);
            } else if (sv_is(k, "supports") || sv_is(k, "container") || sv_is(k, "layer") || sv_is(k, "document") ||
                       sv_is(k, "scope")) {
                collect_css_rules(body, rules);
            }
            // else: keyframes/font-face/page/... -- skipped whole.
            str_free(&keyword);
        } else {
            UMap decls = UMAP_INIT;
            parse_declarations(body, &decls);
            size_t s = 0;
            while (s < head.len) {
                const size_t comma = sv_find_char(head, ',', s);
                const StrView one = sv_make(head.ptr + s, (comma == SV_NPOS ? head.len : comma) - s);
                const size_t a = first_not_ws(one);
                if (a != SV_NPOS) {
                    CssRule rule;
                    memset(&rule, 0, sizeof rule);
                    size_t b = one.len;
                    while (b > a && (one.ptr[b - 1] == ' ' || one.ptr[b - 1] == '\t' || one.ptr[b - 1] == '\r' || one.ptr[b - 1] == '\n'))
                        b--;
                    rule.selector = html_lower(sv_make(one.ptr + a, b - a));
                    umap_assign(&rule.decls, &decls);
                    rule.source_order = rules->len;
                    parse_selector(str_view(&rule.selector), &rule.parsed);
                    array_push(rules, rule);
                }
                if (comma == SV_NPOS) break;
                s = comma + 1;
            }
            umap_free(&decls);
        }
        i = j;
    }
}

/**
 * @brief Recursively collects CSS rules from every <style> element's text content in the subtree rooted at `n`.
 */
static void collect_style_rules(const DomNode *n, CssRuleArray *rules) {
    if (n->type == DOM_ELEMENT && str_is(&n->tag, "style")) {
        Str css = STR_INIT;
        for (size_t i = 0; i < n->children.len; i++) {
            const DomNode *c = n->children.items[i];
            if (c->type == DOM_TEXT) str_append(&css, str_view(&c->text));
        }
        Str stripped = strip_css_comments(str_view(&css));
        collect_css_rules(str_view(&stripped), rules);
        str_free(&stripped);
        str_free(&css);
    }
    for (size_t i = 0; i < n->children.len; i++) collect_style_rules(n->children.items[i], rules);
}

// ---- the cascade ---------------------------------------------------------------------

// Substitutes CSS `var(--name[, fallback])` references in `value` using the
// custom properties in `vars`. Recurses (depth-limited, so a variable that
// refers to itself can't loop) since a variable's value can itself use
// var(). An unresolved reference with no fallback yields the empty string,
// which the property parsers then ignore -- the same "unsupported value is
// silently dropped" tolerance the rest of this file has.
static Str resolve_css_vars(StrView value, const UMap *vars, int depth) {
    if (depth > 16 || sv_find(value, SV_LIT("var("), 0) == SV_NPOS) return str_from(value);
    Str out = STR_INIT;
    size_t i = 0;
    while (i < value.len) {
        const size_t at = sv_find(value, SV_LIT("var("), i);
        if (at == SV_NPOS) {
            str_append(&out, sv_tail(value, i));
            break;
        }
        str_append(&out, sv_make(value.ptr + i, at - i));
        // Find the matching close paren for this var( (values can nest parens).
        size_t j = at + 4, depth_p = 1;
        for (; j < value.len && depth_p > 0; ++j) {
            if (value.ptr[j] == '(') ++depth_p;
            else if (value.ptr[j] == ')') --depth_p;
        }
        const size_t inner_end = (j > 0) ? j - 1 : value.len;  // index of the matching ')'
        const StrView inner = sv_sub(value, at + 4, inner_end - (at + 4));
        const size_t comma = sv_find_char(inner, ',', 0);
        const StrView name = html_trim_ws(sv_make(inner.ptr, comma == SV_NPOS ? inner.len : comma));
        const StrView fallback = comma == SV_NPOS ? sv_make("", 0) : sv_tail(inner, comma + 1);
        const Str *found = umap_get(vars, name);
        Str part = found ? resolve_css_vars(str_view(found), vars, depth + 1) : resolve_css_vars(html_trim_ws(fallback), vars, depth + 1);
        str_append(&out, str_view(&part));
        str_free(&part);
        i = j;
    }
    return out;
}

// Decodes a CSS `content` property value to the literal UTF-8 text it
// produces: strips the surrounding quotes and resolves backslash escapes
// (`\2039` hex-with-optional-trailing-space, `\"` literal). `none`/`normal`/
// unquoted values produce "" -- only plain string content is modelled
// (no counters/attr()/url()).
static Str decode_css_content(StrView raw) {
    StrView v = html_trim_ws(raw);
    Str out = STR_INIT;
    if (v.len < 2 || (v.ptr[0] != '"' && v.ptr[0] != '\'') || v.ptr[v.len - 1] != v.ptr[0]) return out;
    v = sv_make(v.ptr + 1, v.len - 2);
    for (size_t i = 0; i < v.len;) {
        if (v.ptr[i] != '\\') {
            str_push(&out, v.ptr[i++]);
            continue;
        }
        ++i;
        if (i >= v.len) break;
        if (isxdigit((unsigned char)v.ptr[i])) {
            const size_t start = i;
            size_t len = 0;
            while (i < v.len && len < 6 && isxdigit((unsigned char)v.ptr[i])) {
                ++i;
                ++len;
            }
            char digits[8];
            memcpy(digits, v.ptr + start, len);
            digits[len] = '\0';
            const long cp = strtol(digits, NULL, 16);
            if (i < v.len && v.ptr[i] == ' ') ++i;  // an escape may be terminated by one space
            if (cp > 0 && cp < 0x110000 && !(cp >= 0xD800 && cp <= 0xDFFF)) html_push_utf8(&out, cp);
        } else {
            str_push(&out, v.ptr[i++]);  // \" \' \\ and any other escaped literal
        }
    }
    return out;
}

static bool is_custom_key(StrView key) { return key.len >= 2 && key.ptr[0] == '-' && key.ptr[1] == '-'; }

typedef struct CssMatch {
    const CssRule *rule;
} CssMatch;

static int match_cmp(const void *pa, const void *pb, void *ctx) {
    (void)ctx;
    const ParsedSelector *a = &((const CssMatch *)pa)->rule->parsed, *b = &((const CssMatch *)pb)->rule->parsed;
    if (a->id_count != b->id_count) return a->id_count < b->id_count ? -1 : 1;
    if (a->class_count != b->class_count) return a->class_count < b->class_count ? -1 : 1;
    if (a->tag_count != b->tag_count) return a->tag_count < b->tag_count ? -1 : 1;
    const size_t x = ((const CssMatch *)pa)->rule->source_order, y = ((const CssMatch *)pb)->rule->source_order;
    return x < y ? -1 : x > y ? 1 : 0;
}

typedef ARRAY(CssMatch) CssMatchList;

static void collect_chain(const DomNode *n, const HtmlCssRuleCache *cache, const int *head, CssMatchList *matches) {
    for (int i = head ? *head : -1; i >= 0; i = cache->next[i]) {
        // r->parsed was built once when the rule was collected -- matching is
        // pure reads from here on.
        const CssRule *r = &cache->rules.items[i];
        if (matches_selector_at(n, &r->parsed, (int)r->parsed.parts.len - 1, NULL)) {
            CssMatch m = {r};
            array_push(matches, m);
        }
    }
}

// Cascade for one element: gather every matching rule (plus the element's
// inline style) in specificity/source order, then apply. Custom properties
// are handled in two passes so var() resolves against the element's *final*
// variable set: pass 1 folds every `--x` declaration into `vars` (later wins,
// seeded by the inherited `vars` the caller passed in), pass 2 applies the
// normal properties with their var() references substituted. `vars` is
// updated in place so the caller can pass it down to this element's children,
// which is how custom properties inherit.
// `*vars_ptr` enters pointing at the INHERITED custom-property map and is only
// swapped to a private copy (built in `own_vars`) when this element actually
// declares a `--x` of its own -- most elements just share their ancestor's
// map, which is what makes the cascade affordable (the old copy-per-node was
// ~2000 map clones per html_compute_styles).
// Applies to `style` (the ComputedStyle walk_and_style is still building up
// for `n`), not `n->style` directly.
static void apply_matching_rules(const DomNode *n, ComputedStyle *style, const HtmlCssRuleCache *cache, const UMap *inline_decls,
                                 const UMap **vars_ptr, UMap *own_vars) {
    CssMatchList matches = ARRAY_INIT;
    collect_chain(n, cache, &cache->any, &matches);
    collect_chain(n, cache, strmap_get(&cache->by_tag, str_view(&n->tag)), &matches);
    const StrView id = dom_node_id(n);
    if (id.len) collect_chain(n, cache, strmap_get(&cache->by_id, id), &matches);
    const StrView cls = dom_node_class(n);
    for (size_t i = 0; i < cls.len;) {
        while (i < cls.len && is_space_c(cls.ptr[i])) ++i;
        const size_t start = i;
        while (i < cls.len && !is_space_c(cls.ptr[i])) ++i;
        const StrView name = sv_make(cls.ptr + start, i - start);
        // A class written twice must not match its rules twice.
        if (name.len && !word_in(sv_make(cls.ptr, start), name)) collect_chain(n, cache, strmap_get(&cache->by_class, name), &matches);
    }
    sort_stable(matches.items, matches.len, sizeof *matches.items, match_cmp, NULL);
    // Cascade layers, lowest priority first: matched rules (already sorted),
    // then the inline style="" (always wins over any rule). A ::before/
    // ::after rule is NOT a layer on the element itself -- only its `content`
    // is captured, into the pseudo slots (later matches win, same order as
    // the layers). `content: none`/"" clears an earlier match's value.
    ARRAY(const UMap *) layers = ARRAY_INIT;
    array_reserve(&layers, matches.len + 1);
    for (size_t i = 0; i < matches.len; i++) {
        const CssRule *rule = matches.items[i].rule;
        if (rule->parsed.pseudo_element) {
            const Str *content = umap_get(&rule->decls, SV_LIT("content"));
            if (content) {
                Str *slot = rule->parsed.pseudo_element == 'b' ? &style->content_before : &style->content_after;
                Str decoded = decode_css_content(str_view(content));
                str_free(slot);
                *slot = decoded;
            }
            continue;
        }
        array_push(&layers, &rule->decls);
    }
    if (inline_decls->size) array_push(&layers, inline_decls);

    bool has_custom = false;
    for (size_t l = 0; l < layers.len && !has_custom; l++)
        for (UMapNode *e = umap_first(layers.items[l]); e; e = e->next)
            if (is_custom_key(str_view(&e->key))) {
                has_custom = true;
                break;
            }
    if (has_custom) {
        umap_assign(own_vars, *vars_ptr);  // the one copy, only for elements that redefine something
        for (size_t l = 0; l < layers.len; l++)
            for (UMapNode *e = umap_first(layers.items[l]); e; e = e->next)
                if (is_custom_key(str_view(&e->key))) {
                    Str resolved = resolve_css_vars(str_view(&e->value), own_vars, 0);
                    Str *slot = umap_put(own_vars, str_view(&e->key), NULL);
                    str_free(slot);
                    *slot = resolved;
                }
        *vars_ptr = own_vars;
    }
    const UMap *vars = *vars_ptr;

    for (size_t l = 0; l < layers.len; l++) {
        const UMap *decls = layers.items[l];
        // A layer with no var() references applies as-is; only var()-using
        // values are resolved, into a small scratch overlay, sparing a map
        // rebuild per (node, matched rule).
        bool needs_resolve = false, has_custom_keys = false;
        for (UMapNode *e = umap_first(decls); e; e = e->next) {
            if (!is_custom_key(str_view(&e->key)) && sv_find(str_view(&e->value), SV_LIT("var("), 0) != SV_NPOS) {
                needs_resolve = true;
                break;
            }
        }
        for (UMapNode *e = umap_first(decls); e; e = e->next)
            if (is_custom_key(str_view(&e->key))) {
                has_custom_keys = true;
                break;
            }
        if (!needs_resolve && !has_custom_keys) {
            apply_declarations(style, decls);
            continue;
        }
        UMap resolved = UMAP_INIT;
        for (UMapNode *e = umap_first(decls); e; e = e->next) {
            if (is_custom_key(str_view(&e->key))) continue;  // custom property, not a real property
            if (umap_has(&resolved, str_view(&e->key))) continue;
            Str v = sv_find(str_view(&e->value), SV_LIT("var("), 0) != SV_NPOS ? resolve_css_vars(str_view(&e->value), vars, 0)
                                                                              : str_from(str_view(&e->value));
            umap_insert(&resolved, str_view(&e->key), str_view(&v));
            str_free(&v);
        }
        apply_declarations(style, &resolved);
        umap_free(&resolved);
    }
    // `!important` declarations (parse_declarations' "!prop" entries) beat
    // every normal one, so they go last -- in the same layer order, an
    // inline style's own important one still winning over a rule's.
    UMap important = UMAP_INIT;
    for (size_t l = 0; l < layers.len; l++) {
        for (UMapNode *e = umap_first(layers.items[l]); e; e = e->next) {
            const StrView key = str_view(&e->key);
            if (key.len < 2 || key.ptr[0] != '!' || key.ptr[1] == '-') continue;
            Str v = sv_find(str_view(&e->value), SV_LIT("var("), 0) != SV_NPOS ? resolve_css_vars(str_view(&e->value), vars, 0)
                                                                              : str_from(str_view(&e->value));
            Str *slot = umap_put(&important, sv_tail(key, 1), NULL);
            str_free(slot);
            *slot = v;
        }
    }
    if (important.size) apply_declarations(style, &important);
    umap_free(&important);
    array_free(&layers);
    array_free(&matches);
}

// Whether a display-math span is the entirety of its parent block -- the
// shape `<p>$$..$$</p>` that org-mode's HTML export (and every other
// MathJax-targeting page) writes a displayed equation as. Whitespace-only
// text siblings do not count: the export routinely leaves a newline on
// either side of the span.
static bool math_is_only_child(const DomNode *n) {
    if (n->parent == NULL) return true;
    for (size_t i = 0; i < n->parent->children.len; i++) {
        const DomNode *sib = n->parent->children.items[i];
        if (sib == n) continue;
        if (sib->type == DOM_TEXT) {
            if (first_not_ws(str_view(&sib->text)) != SV_NPOS) return false;
            continue;
        }
        return false;
    }
    return true;
}

/**
 * @brief Builds the user-agent default ComputedStyle for a tag, before any CSS rules or inline styles are applied.
 */
static void tag_defaults(StrView tag, ComputedStyle *s) {
    html_style_init(s);
    s->block = true;
    if (sv_is(tag, "table")) s->table_role = HTML_TABLE_TABLE;
    else if (sv_is(tag, "tr")) s->table_role = HTML_TABLE_ROW;
    else if (sv_is(tag, "td") || sv_is(tag, "th")) s->table_role = HTML_TABLE_CELL;
    else if (sv_is(tag, "thead") || sv_is(tag, "tbody") || sv_is(tag, "tfoot")) s->table_role = HTML_TABLE_ROW_GROUP;
    if (sv_is(tag, "p") || sv_is(tag, "blockquote")) {
        s->margin_top_lines = 1;
        s->margin_bottom_lines = 1;
    } else if (tag.len == 2 && tag.ptr[0] == 'h' && tag.ptr[1] >= '1' && tag.ptr[1] <= '6') {
        s->bold = true;
        s->margin_top_lines = 1;
        s->margin_bottom_lines = 1;
        static const float kScales[6] = {2.0f, 1.5f, 1.17f, 1.05f, 0.9f, 0.8f};
        s->font_scale = kScales[tag.ptr[1] - '1'];
    } else if (sv_is(tag, "a")) {
        s->block = false;
        s->has_color = true;
        s->color_r = 90;
        s->color_g = 150;
        s->color_b = 230;
        s->underline = true;
    } else if (sv_is(tag, "b") || sv_is(tag, "strong")) {
        s->block = false;
        s->bold = true;
    } else if (sv_is(tag, "i") || sv_is(tag, "em")) {
        s->block = false;
        s->italic = true;
    } else if (sv_is(tag, "u")) {
        s->block = false;
        s->underline = true;
    } else if (sv_is(tag, "s") || sv_is(tag, "strike") || sv_is(tag, "del")) {
        s->block = false;
        s->strikethrough = true;
    } else if (sv_is(tag, "code") || sv_is(tag, "tt") || sv_is(tag, "kbd") || sv_is(tag, "samp")) {
        s->block = false;
        s->monospace = true;
        s->font_family = HTML_FAMILY_MONO;
    } else if (sv_is(tag, "pre")) {
        s->monospace = true;
        s->font_family = HTML_FAMILY_MONO;
        s->preserve_whitespace = true;
        s->white_space = HTML_WS_PRE;
        s->margin_top_lines = 1;
        s->margin_bottom_lines = 1;
    } else if (sv_is(tag, "ul") || sv_is(tag, "ol")) {
        s->margin_top_lines = 1;
        s->margin_bottom_lines = 1;
        // UA default list indent, expressed as the list's own left padding the
        // way real browsers do (`padding-inline-start`) rather than a
        // hardcoded per-depth step in the layout pass -- so it accumulates
        // linearly through nesting AND a page that sets `padding:0`/`margin:0`
        // on its lists (the standard nav-menu reset) gets no indent at all.
        // HtmlLayoutBlock adds no list indent of its own; the
        // cascade here is the single source of truth. 24px matches the step
        // the layout pass used before.
        s->padding.left.set = true;
        s->padding.left.value = 24.0f;
        s->padding.left.unit = CSS_UNIT_PX;
    } else if (sv_is(tag, "hr")) {
        s->margin_top_lines = 1;
        s->margin_bottom_lines = 1;
    } else if (sv_is(tag, "head") || sv_is(tag, "style") || sv_is(tag, "script") || sv_is(tag, "title") || sv_is(tag, "meta") ||
               sv_is(tag, "link") || sv_is(tag, "#comment")) {
        s->display_none = true;
    } else if (sv_is(tag, "mark")) {
        // Highlighted match text (search results) -- inline, browser-default
        // yellow-on-dark-text look softened to just a color accent.
        s->block = false;
        s->has_color = true;
        s->color_r = 230;
        s->color_g = 170;
        s->color_b = 60;
        s->bold = true;
    } else {
        static const char *const kInline[] = {
            "span", "font", "big", "small", "label", "td", "th", "br", "img", "audio", "video", "input", "button", "select",
            "textarea", "option", "sub", "sup", "abbr", "cite", "q", "time", "var", "dfn", "ins", "wbr", "bdi", "output",
        };
        for (size_t k = 0; k < sizeof kInline / sizeof kInline[0]; k++)
            if (sv_is(tag, kInline[k])) {
                s->block = false;
                return;
            }
        if (sv_is(tag, "math")) {
            // Synthetic tag the math extraction (html_doc.c) inserts for a \(..\)/\[..\]/
            // $..$/$$..$$ span -- inline vs display is per-node (its "display"
            // attr), not a property of the tag itself, so walk_and_style overrides
            // `block`/margins right after this call rather than branching here.
            s->block = false;
        }
    }
    // <li> stays block (the default set above) -- it needs its own line
    // and left margin for HtmlLayoutBlock's (pure_c/ui_html_block.c) marker/indent logic
    // to ever run at all, unlike the genuinely-inline tags just above.
    // Everything else (div, section, article, header, footer, main, nav,
    // table/tr/thead/tbody, and any tag this parser has never heard of)
    // falls through as a plain block container with no extra styling --
    // still shown, just with no special treatment, matching this file's
    // own "unrecognized tag renders as a generic container" tolerance.
}

// An attribute, trimmed of " \t\r\n" and lower-cased ("" when absent).
static Str hint_attr(const DomNode *n, const char *name) {
    const Str *v = dom_attr(n, name);
    if (!v) return (Str)STR_INIT;
    return html_lower(html_trim_ws(str_view(v)));
}

// A legacy color may lack its '#' ("ffffff").
static Str hint_color(Str v) {
    if (v.len == 6 || v.len == 3) {
        bool hex = true;
        for (size_t i = 0; i < v.len; i++)
            if (!strchr("0123456789abcdef", v.ptr[i]) || !v.ptr[i]) hex = false;
        if (hex) str_insert(&v, 0, SV_LIT("#"));
    }
    return v;
}

// "600" -> "600px", "100%" stays; anything else is no length.
static Str hint_length(Str v) {
    Str out = STR_INIT;
    if (v.len == 0) {
        str_free(&v);
        return out;
    }
    char *end = NULL;
    const double d = strtod(str_cstr(&v), &end);
    if (end == str_cstr(&v) || d < 0) {
        str_free(&v);
        return out;
    }
    if (*end == '%') {
        str_set(&out, sv_make(v.ptr, (size_t)(end - v.ptr)));
        str_push(&out, '%');
    } else {
        // static_cast<long>(d): a value past long's range (or NaN) was UB in
        // the C++; x86 gave LONG_MIN, which this keeps.
        const long l = (d >= -9223372036854775808.0 && d < 9223372036854775808.0) ? (long)d : LONG_MIN;
        str_appendf(&out, "%ldpx", l);
    }
    str_free(&v);
    return out;
}

// The CSS a browser derives from an element's presentational attributes
// (HTML's "presentational hints"): the legacy table/font markup that HTML
// email still lays itself out with, since mail clients strip or ignore much
// of real CSS.
static void presentational_hints(const DomNode *n, UMap *h) {
    const StrView tag = str_view(&n->tag);
    if (sv_is(tag, "center")) {
        umap_set(h, SV_LIT("-mep-block-align"), SV_LIT("center"));
        umap_set(h, SV_LIT("text-align"), SV_LIT("center"));
    }
    if (n->attrs.size == 0) return;
    const bool cell = sv_is(tag, "td") || sv_is(tag, "th");
    const bool table_part = sv_is(tag, "table") || sv_is(tag, "tr") || sv_is(tag, "tbody") || sv_is(tag, "thead") || sv_is(tag, "tfoot") || cell;
    Str v;
    if (table_part || sv_is(tag, "body")) {
        v = hint_attr(n, "bgcolor");
        if (v.len) {
            v = hint_color(v);
            umap_set(h, SV_LIT("background-color"), str_view(&v));
        }
        str_free(&v);
    }
    if (sv_is(tag, "table") || cell || sv_is(tag, "img") || sv_is(tag, "col") || sv_is(tag, "hr")) {
        v = hint_length(hint_attr(n, "width"));
        if (v.len && !(sv_is(tag, "img") && v.ptr[v.len - 1] != '%')) umap_set(h, SV_LIT("width"), str_view(&v));
        str_free(&v);
    }
    if (cell || sv_is(tag, "table") || sv_is(tag, "tr")) {
        v = hint_length(hint_attr(n, "height"));
        if (v.len && v.ptr[v.len - 1] != '%') umap_set(h, SV_LIT("min-height"), str_view(&v));
        str_free(&v);
    }
    v = hint_attr(n, "align");
    if (v.len) {
        const StrView a = str_view(&v);
        if (sv_is(tag, "table")) {
            // A table's align places the table, not its text.
            if (sv_is(a, "center")) {
                umap_set(h, SV_LIT("margin-right"), SV_LIT("auto"));
                umap_set(h, SV_LIT("margin-left"), SV_LIT("auto"));
            } else if (sv_is(a, "right")) {
                umap_set(h, SV_LIT("margin-left"), SV_LIT("auto"));
            }
        } else if (table_part || sv_is(tag, "div") || sv_is(tag, "p") || (tag.len == 2 && tag.ptr[0] == 'h' && tag.ptr[1] >= '1' && tag.ptr[1] <= '6')) {
            if (sv_is(a, "center") || sv_is(a, "middle")) {
                umap_set(h, SV_LIT("-mep-block-align"), SV_LIT("center"));
                umap_set(h, SV_LIT("text-align"), SV_LIT("center"));
            } else if (sv_is(a, "right") || sv_is(a, "left") || sv_is(a, "justify")) {
                umap_set(h, SV_LIT("text-align"), a);
            }
            if (sv_is(a, "right")) umap_set(h, SV_LIT("-mep-block-align"), SV_LIT("right"));
        }
    }
    str_free(&v);
    if (table_part && !sv_is(tag, "table")) {
        v = hint_attr(n, "valign");
        if (v.len) umap_set(h, SV_LIT("vertical-align"), str_view(&v));
        str_free(&v);
    }
    if (sv_is(tag, "table")) {
        // border="N": a frame round the table (each cell gets its own in
        // HtmlLayoutTable).
        v = hint_attr(n, "border");
        if (v.len && atoi(str_cstr(&v)) > 0) {
            Str b = str_printf("%dpx solid #808080", atoi(str_cstr(&v)));
            umap_set(h, SV_LIT("border"), str_view(&b));
            str_free(&b);
        }
        str_free(&v);
    }
    if (sv_is(tag, "body")) {
        v = hint_attr(n, "text");
        if (v.len) {
            v = hint_color(v);
            umap_set(h, SV_LIT("color"), str_view(&v));
        }
        str_free(&v);
    }
    if (sv_is(tag, "font")) {
        v = hint_attr(n, "color");
        if (v.len) {
            v = hint_color(v);
            umap_set(h, SV_LIT("color"), str_view(&v));
        }
        str_free(&v);
        v = hint_attr(n, "face");
        if (v.len) umap_set(h, SV_LIT("font-family"), str_view(&v));
        str_free(&v);
        v = hint_attr(n, "size");
        if (v.len) {
            // <font size=1..7>, or relative to the default 3 ("+1", "-2").
            int sz = atoi(str_cstr(&v) + (v.ptr[0] == '+' ? 1 : 0));
            if (v.ptr[0] == '+' || v.ptr[0] == '-') sz = wrap_int((long long)sz + 3);  // the C++'s sz += 3 (UB past INT_MAX)
            static const char *const kSizes[] = {"10px", "13px", "16px", "18px", "24px", "32px", "48px"};
            const int clamped = sz < 1 ? 1 : sz > 7 ? 7 : sz;
            umap_set(h, SV_LIT("font-size"), sv_from_cstr(kSizes[clamped - 1]));
        }
        str_free(&v);
    }
    if (dom_has_attr(n, "hidden")) umap_set(h, SV_LIT("display"), SV_LIT("none"));
}

/**
 * @brief Recursively computes and assigns the ComputedStyle for `n` and its descendants: tag defaults, inheritance from `parent`, matching CSS rules, then the inline style="" attribute, plus list-item nesting/marker bookkeeping.
 */
static void walk_and_style(DomNode *n, const ComputedStyle *parent, const HtmlCssRuleCache *rules, int list_depth, bool in_ordered,
                           const UMap *parent_vars) {
    if (n->type != DOM_ELEMENT) return;
    // Custom properties inherit: this element reads its parent's set and only
    // gets a private copy (inside apply_matching_rules) if it redefines one.
    const UMap *vars_ptr = parent_vars;
    UMap own_vars = UMAP_INIT;
    const StrView tag = str_view(&n->tag);
    ComputedStyle s;
    tag_defaults(tag, &s);
    if (sv_is(tag, "math")) {
        const Str *d = dom_attr(n, "display");
        const bool display = d && str_is(d, "1");
        s.block = display;
        if (display) {
            // Air above and below, like every other block -- except when
            // the span is the whole of its parent paragraph, which is what
            // an org/MathJax export's `<p>$$..$$</p>` always is. There the
            // paragraph's own margins already provide it, and adding these
            // on top (this layout has no general margin collapsing) put
            // four blank lines around every displayed equation.
            const bool alone = math_is_only_child(n);
            s.margin_top_lines = alone ? 0 : 1;
            s.margin_bottom_lines = alone ? 0 : 1;
        }
    }
    if (!s.has_color && parent->has_color) {
        s.has_color = true;
        s.color_r = parent->color_r;
        s.color_g = parent->color_g;
        s.color_b = parent->color_b;
    }
    // font-size inherits in real CSS (a <span>/<button> with no font-size
    // rule of its own renders at its *parent's* computed size, not the
    // root's) -- font_scale == 1.0f here means tag_defaults gave this tag
    // no distinctive size of its own (every tag except h1-h6), so it picks
    // up the cascaded parent value instead of resetting to the root size.
    // A heading's own fixed scale (tag_defaults, above) is left alone --
    // this renderer's `em` is root-relative, not chained parent-relative
    // (apply_declarations' own font-size handling), so re-inheriting on top
    // of an already-distinctive heading scale would double-apply it.
    if (s.font_scale == 1.0f) s.font_scale = parent->font_scale;
    s.bold = s.bold || parent->bold;
    s.italic = s.italic || parent->italic;
    s.underline = s.underline || parent->underline;
    s.strikethrough = s.strikethrough || parent->strikethrough;
    s.monospace = s.monospace || parent->monospace;
    if (!s.monospace) s.font_family = parent->font_family;
    s.text_align = parent->text_align;
    s.block_align = parent->block_align;
    // Alignment that came from an align="" attribute (block_align set: a
    // browser's -webkit-center / -moz-center) stops at a table: the text
    // inside a table nested in <td align="center"> starts left again. CSS
    // text-align is inherited into it as usual.
    if (sv_is(tag, "table") && s.block_align != HTML_ALIGN_LEFT) {
        s.text_align = HTML_ALIGN_LEFT;
        s.block_align = HTML_ALIGN_LEFT;
    }
    s.line_height_multiplier = parent->line_height_multiplier;
    s.line_height_length = parent->line_height_length;
    s.letter_spacing = parent->letter_spacing;
    s.text_transform = parent->text_transform;  // inherits in real CSS (children opt out with `none`)
    if (!sv_is(tag, "pre")) s.white_space = parent->white_space;
    // list-style-type inherits in real CSS: a `list-style: none` on the
    // <ul> reaches its <li> children (and deeper nested lists) unless one
    // re-specifies its own. Seeded from the parent before apply_matching_rules
    // (below) gets a chance to override it for this node.
    s.list_marker_none = parent->list_marker_none;
    s.list_depth = list_depth;
    s.visibility_hidden = parent->visibility_hidden;
    str_set(&s.link_href, str_view(&parent->link_href));
    s.link_node = parent->link_node;
    if (sv_is(tag, "a")) {
        const Str *href = dom_attr(n, "href");
        if (href) {
            str_set(&s.link_href, str_view(href));
            s.link_node = n;
        }
    }

    // Presentational attributes (bgcolor, width, align...) under every
    // stylesheet rule, as in a browser: what HTML email is laid out with.
    UMap hints = UMAP_INIT;
    presentational_hints(n, &hints);
    if (hints.size) apply_declarations(&s, &hints);
    umap_free(&hints);
    UMap inline_decls = UMAP_INIT;
    const Str *style_attr = dom_attr(n, "style");
    if (style_attr) parse_declarations(str_view(style_attr), &inline_decls);
    apply_matching_rules(n, &s, rules, &inline_decls, &vars_ptr, &own_vars);
    umap_free(&inline_decls);
    const UMap *vars = vars_ptr;
    s.preserve_whitespace = s.white_space == HTML_WS_PRE;
    s.faded = parent->faded || s.opacity_zero;
    // Flex items: a ROW-direction flex container's element children flow
    // inline on one line (the `.nav-row` toggle + label idiom); a column
    // container's children keep block stacking. Only the flow direction of
    // flex is approximated -- no grow/shrink/basis sizing. A container with a
    // SINGLE element child is the centering-wrapper idiom (a modal inside a
    // full-screen backdrop) -- that child must stay a block or its whole card
    // collapses into inline text. An item with a 100% basis in a wrapping
    // container fills a line of its own, so it stays a block too.
    if (parent->flex_container && !parent->flex_column && !s.display_none && n->parent && !(parent->flex_wrap && s.flex_full_basis)) {
        int element_kids = 0;
        for (size_t i = 0; i < n->parent->children.len; i++)
            if (n->parent->children.items[i]->type == DOM_ELEMENT) ++element_kids;
        if (element_kids >= 2) {
            // A block-level item (a card, a table) keeps its insides: one
            // box in the row (inline-block), not its text poured into it.
            if (s.block && !s.display_none) s.inline_block = true;
            s.block = false;
        }
    }
    html_style_assign(&n->style, &s);

    const bool is_list_container = sv_is(tag, "ul") || sv_is(tag, "ol");
    const int next_depth = is_list_container ? list_depth + 1 : list_depth;
    const bool next_ordered = is_list_container ? sv_is(tag, "ol") : in_ordered;
    int item_index = 0;
    for (size_t i = 0; i < n->children.len; i++) {
        DomNode *c = n->children.items[i];
        const bool li = is_list_container && c->type == DOM_ELEMENT && str_is(&c->tag, "li");
        if (li) item_index++;
        walk_and_style(c, &s, rules, next_depth, next_ordered, vars);
        if (li) {
            c->style.is_list_item = true;
            c->style.ordered_list_item = next_ordered;
            c->style.list_item_index = item_index;
        }
    }
    if (n->shadow_root) walk_and_style(n->shadow_root, &s, rules, next_depth, next_ordered, vars);
    if (sv_is(tag, "select") && n->form_value.len == 0) {
        DomNode *fallback = NULL;
        for (size_t i = 0; i < n->children.len; i++) {
            DomNode *child = n->children.items[i];
            if (child->type != DOM_ELEMENT || !str_is(&child->tag, "option")) continue;
            if (!fallback) fallback = child;
            if (dom_has_attr(child, "selected")) {
                fallback = child;
                break;
            }
        }
        if (fallback) {
            const Str *value = dom_attr(fallback, "value");
            if (value) {
                str_set(&n->form_value, str_view(value));
            } else {
                for (size_t i = 0; i < fallback->children.len; i++) {
                    const DomNode *text = fallback->children.items[i];
                    if (text->type == DOM_TEXT) str_append(&n->form_value, str_view(&text->text));
                }
            }
        }
    }
    html_style_free(&s);
    umap_free(&own_vars);
}

static void fingerprint(const DomNode *n, size_t *key) {
    if (n->type == DOM_ELEMENT && str_is(&n->tag, "style")) {
        for (size_t ci = 0; ci < n->children.len; ci++) {
            const DomNode *c = n->children.items[ci];
            if (c->type != DOM_TEXT) continue;
            const size_t len = c->text.len;
            const unsigned char *t = (const unsigned char *)str_cstr(&c->text);
            *key = (*key ^ len) * 1099511628211ULL;
            const size_t probe = len < 32 ? len : 32;
            for (size_t i = 0; i < probe; ++i) *key = (*key ^ t[i]) * 1099511628211ULL;
            for (size_t i = len >= 32 ? len - 32 : 0; i < len; ++i) *key = (*key ^ t[i]) * 1099511628211ULL;
        }
    }
    for (size_t i = 0; i < n->children.len; i++) fingerprint(n->children.items[i], key);
}

void html_compute_styles(HtmlDoc *doc) {
    if (!doc->root) return;
    // Rule cache: re-collecting + re-parsing every <style> block per cascade
    // dominated html_compute_styles once selector matching got cheap. The key
    // fingerprints each style text (length + endpoints) plus the @media
    // version, so script-injected styles and media flips rebuild it while the
    // hot path (a class toggle) reuses the parsed rules untouched.
    size_t key = 1469598103934665603ULL ^ (g_css_media_version * 1099511628211ULL);
    fingerprint(doc->root, &key);
    if (!doc->css_rules_cache || doc->css_rules_key != key) {
        HtmlCssRuleCache *cache = xcalloc(1, sizeof *cache);
        collect_style_rules(doc->root, &cache->rules);
        index_rules(cache);
        html_css_cache_free(doc->css_rules_cache);
        doc->css_rules_cache = cache;
        doc->css_rules_key = key;
    }
    const HtmlCssRuleCache *rules = doc->css_rules_cache;
    ComputedStyle root_style;  // no color/bold/italic -- layout falls back to the pane's theme colors
    html_style_init(&root_style);
    const UMap root_vars = UMAP_INIT;  // custom properties cascade down from here
    for (size_t i = 0; i < doc->root->children.len; i++) walk_and_style(doc->root->children.items[i], &root_style, rules, 0, false, &root_vars);
    html_style_free(&root_style);
}

void html_query_selector_all(DomNode *root, StrView selector, DomNodePtrList *out) {
    Str lower = html_lower(selector);
    ParsedSelector parsed;
    parse_selector(str_view(&lower), &parsed);
    // Pseudo-element selectors (::before/::after) never match real elements
    // in querySelector -- they only exist for the cascade's generated content.
    if (root && parsed.valid && !parsed.pseudo_element) collect_selector_matches(root, root, &parsed, out);
    selector_free(&parsed);
    str_free(&lower);
}

DomNode *html_query_selector(DomNode *root, StrView selector) {
    DomNodePtrList matches = {NULL, 0, 0};
    html_query_selector_all(root, selector, &matches);
    DomNode *first = matches.len ? matches.items[0] : NULL;
    array_free(&matches);
    return first;
}
