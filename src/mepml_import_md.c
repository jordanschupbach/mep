// Markdown -> mepml (mepml_convert.h's FromMarkdown). See mepml_import.h.
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "mepml_convert_format.h"
#include "mepml_doc.h"
#include "mepml_import.h"
#include "mepml_import_internal.h"

static StrView sv_of(const Str *s) { return sv_make(s->ptr, s->len); }
#define SV(lit) sv_from_cstr(lit)

typedef struct KV {
    Str k, v;
} KV;
typedef struct KVs {
    KV *items;
    size_t len, cap;
} KVs;

static const Str *kv_get(const KVs *m, StrView k) {
    for (size_t i = 0; i < m->len; i++)
        if (sv_eq(sv_of(&m->items[i].k), k)) return &m->items[i].v;
    return NULL;
}

static void kv_put(KVs *m, StrView k, StrView v) {
    for (size_t i = 0; i < m->len; i++) {
        if (sv_eq(sv_of(&m->items[i].k), k)) {
            str_set(&m->items[i].v, v);
            return;
        }
    }
    KV e = {str_from(k), str_from(v)};
    array_push(m, e);
}

static void kvs_free(KVs *m) {
    for (size_t i = 0; i < m->len; i++) {
        str_free(&m->items[i].k);
        str_free(&m->items[i].v);
    }
    array_free(m);
}

typedef struct MdReader {
    KVs refs;       // [id]: url (ids lowercased)
    KVs footnotes;  // [^id]: text (raw markdown)
    MepmlImportOutput out;
    Str scratch;  // a reference link's url (see md_parse_link)
} MdReader;

#define NPOS SV_NPOS

static bool starts(StrView s, const char *p) { return sv_starts_with(s, SV(p)); }

// "a.substr(pos, n)" with std::string's clamping (pos <= len).
static StrView sub(StrView s, size_t pos, size_t n) {
    if (pos > s.len) pos = s.len;
    if (n > s.len - pos) n = s.len - pos;
    return sv_make(s.ptr + pos, n);
}

static void link_url(StrView u0, Str *out) {
    StrView u = im_trim(u0);
    size_t sp = NPOS;
    for (size_t i = 0; i < u.len; i++)
        if (u.ptr[i] == ' ' || u.ptr[i] == '\t') {
            sp = i;
            break;
        }
    if (sp != NPOS) u = sv_sub(u, 0, sp);  // drop a "title"
    if (u.len > 1 && u.ptr[0] == '<' && u.ptr[u.len - 1] == '>') u = sv_sub(u, 1, u.len - 2);
    str_set(out, u);
}

// [text](url) or [text][ref] / [ref]: the end index (0 if none).
static size_t md_parse_link(MdReader *r, StrView s, size_t i, size_t e, size_t *tb, size_t *te, size_t *ub, size_t *ue) {
    int depth = 0;
    size_t close = NPOS;
    for (size_t k = i; k < e; ++k) {
        if (s.ptr[k] == '\\') {
            ++k;
            continue;
        }
        if (s.ptr[k] == '[') ++depth;
        if (s.ptr[k] == ']' && --depth == 0) {
            close = k;
            break;
        }
    }
    if (close == NPOS) return 0;
    *tb = i + 1;
    *te = close;
    if (close + 1 < e && s.ptr[close + 1] == '(') {
        int pd = 0;
        for (size_t k = close + 1; k < e; ++k) {
            if (s.ptr[k] == '(') ++pd;
            if (s.ptr[k] == ')' && --pd == 0) {
                *ub = close + 2;
                *ue = k;
                return k + 1;
            }
        }
        return 0;
    }
    StrView id = sub(s, i + 1, close - i - 1);
    size_t end = close + 1;
    if (close + 1 < e && s.ptr[close + 1] == '[') {
        const size_t c2 = sv_find_char(s, ']', close + 1);
        if (c2 != NPOS && c2 < e) {
            if (c2 > close + 2) id = sub(s, close + 2, c2 - close - 2);
            end = c2 + 1;
        }
    }
    Str low = STR_INIT;
    im_lower(id, &low);
    const Str *url = kv_get(&r->refs, sv_of(&low));
    str_free(&low);
    if (!url) return 0;
    // A reference link's url lives in `refs`, not in `s`: handed back
    // through the scratch copy.
    str_set(&r->scratch, sv_of(url));
    *ub = *ue = NPOS;
    return end;
}

typedef struct OpenTag {
    Str name;
    ImFmt f;
} OpenTag;

static void md_inl(MdReader *r, StrView s, size_t b, size_t e, const ImFmt *f_in, ImSegs *segs, int depth);

static void flush_text(Str *text, const ImFmt *f, ImSegs *segs) {
    if (text->len == 0) return;
    ImSeg *sg = im_segs_push(segs);
    sg->text = *text;
    *text = (Str)STR_INIT;
    im_fmt_copy(&sg->f, f);
}

// A seg pushed after the pending text.
static ImSeg *push_seg(Str *text, const ImFmt *f, ImSegs *segs, MepmlImportRunKind kind) {
    flush_text(text, f, segs);
    ImSeg *sg = im_segs_push(segs);
    sg->kind = kind;
    return sg;
}

static bool punct_or(char c, const char *set) { return strchr(set, c) != NULL; }

static void span_style(StrView style, ImFmt *f) {
    size_t start = 0;
    while (start < style.len) {
        size_t end = sv_find_char(style, ';', start);
        if (end == NPOS) end = style.len;
        const StrView decl = sv_sub(style, start, end - start);
        start = end + 1;
        const size_t colon = sv_find_char(decl, ':', 0);
        if (colon == NPOS) continue;
        Str p = STR_INIT;
        im_lower(im_trim(sv_sub(decl, 0, colon)), &p);
        const StrView v = im_trim(sv_tail(decl, colon + 1));
        if (sv_eq_cstr(sv_of(&p), "color")) {
            str_set(&f->color, v);
        } else if (sv_eq_cstr(sv_of(&p), "font-family")) {
            str_set(&f->font, v);
        } else if (sv_eq_cstr(sv_of(&p), "font-size")) {
            Str vs = str_from(v);
            char buf[16];
            snprintf(buf, sizeof buf, "%g", atof(str_cstr(&vs)));
            str_set(&f->size, SV(buf));
            str_free(&vs);
        }
        str_free(&p);
    }
}

static void md_inl(MdReader *r, StrView s, size_t b, size_t e, const ImFmt *f_in, ImSegs *segs, int depth) {
    ImFmt f;
    im_fmt_init(&f);
    im_fmt_copy(&f, f_in);
    Str text = STR_INIT;
    ARRAY(OpenTag) tags = ARRAY_INIT;  // open inline HTML tags
    size_t i = b;
    while (i < e) {
        const char c = s.ptr[i];
        if (c == '\\' && i + 1 < e) {
            if (s.ptr[i + 1] == '\n') {
                push_seg(&text, &f, segs, MEPML_IMPORT_BREAK);
            } else if (ispunct((unsigned char)s.ptr[i + 1])) {
                str_push(&text, s.ptr[i + 1]);
            } else {
                str_push(&text, '\\');
                str_push(&text, s.ptr[i + 1]);
            }
            i += 2;
            continue;
        }
        if (c == '`') {
            size_t n = 0;
            while (i + n < e && s.ptr[i + n] == '`') ++n;
            Str ticks = STR_INIT;
            for (size_t k = 0; k < n; k++) str_push(&ticks, '`');
            const size_t close = sv_find(s, sv_of(&ticks), i + n);
            str_free(&ticks);
            if (close != NPOS && close < e) {
                StrView code = sv_sub(s, i + n, close - i - n);
                if (code.len > 1 && code.ptr[0] == ' ' && code.ptr[code.len - 1] == ' ') code = sv_sub(code, 1, code.len - 2);
                ImSeg *sg = push_seg(&text, &f, segs, MEPML_IMPORT_CODE);
                sg->text = str_from(code);
                for (size_t k = 0; k < sg->text.len; k++)
                    if (sg->text.ptr[k] == '\n') sg->text.ptr[k] = ' ';
                im_fmt_copy(&sg->f, &f);
                i = close + n;
                continue;
            }
        }
        if (c == '$') {
            const bool disp = i + 1 < e && s.ptr[i + 1] == '$';
            const size_t open = disp ? 2 : 1;
            if (i + open < e && !im_is_sp(s.ptr[i + open])) {
                size_t close = sv_find(s, SV(disp ? "$$" : "$"), i + open);
                while (!disp && close != NPOS && close < e &&
                       (im_is_sp(s.ptr[close - 1]) || (close + 1 < e && isdigit((unsigned char)s.ptr[close + 1]))))
                    close = sv_find_char(s, '$', close + 1);
                if (close != NPOS && close < e && close > i + open) {
                    ImSeg *sg = push_seg(&text, &f, segs, disp ? MEPML_IMPORT_DISPLAY_MATH : MEPML_IMPORT_MATH);
                    sg->text = str_from(sv_sub(s, i + open, close - i - open));
                    i = close + open;
                    continue;
                }
            }
        }
        if (c == '!' && i + 1 < e && s.ptr[i + 1] == '[') {
            size_t tb, te, ub, ue;
            const size_t end = md_parse_link(r, s, i + 1, e, &tb, &te, &ub, &ue);
            if (end) {
                ImSeg *sg = push_seg(&text, &f, segs, MEPML_IMPORT_TEXT);
                im_fmt_copy(&sg->f, &f);
                if (ub == NPOS) str_set(&sg->f.link, sv_of(&r->scratch));
                else link_url(sv_sub(s, ub, ue - ub), &sg->f.link);
                sg->text = str_from(sv_sub(s, tb, te - tb));
                if (sg->text.len == 0) str_set(&sg->text, sv_of(&sg->f.link));
                i = end;
                continue;
            }
        }
        if (c == '[') {
            // [^footnote]
            if (i + 1 < e && s.ptr[i + 1] == '^') {
                const size_t close = sv_find_char(s, ']', i);
                if (close != NPOS && close < e) {
                    const StrView id = sv_sub(s, i + 2, close - i - 2);
                    const Str *def = kv_get(&r->footnotes, id);
                    if (def && depth < 4) {
                        ImSegs inner = {NULL, 0, 0};
                        Str d = str_from(sv_of(def));  // (stable while the reader recurses)
                        md_inl(r, sv_of(&d), 0, d.len, &(ImFmt){0}, &inner, depth + 1);
                        im_coalesce(&inner);
                        Str rendered = STR_INIT;
                        im_render(&inner, &rendered);
                        ImSeg *sg = push_seg(&text, &f, segs, MEPML_IMPORT_FOOTNOTE);
                        sg->text = str_from(im_trim(sv_of(&rendered)));
                        str_free(&rendered);
                        im_segs_free(&inner);
                        str_free(&d);
                        i = close + 1;
                        continue;
                    }
                }
            }
            // [@key; @key2] -- pandoc citations
            if (i + 1 < e && s.ptr[i + 1] == '@') {
                const size_t close = sv_find_char(s, ']', i);
                if (close != NPOS && close < e) {
                    const StrView inner = sv_sub(s, i + 1, close - i - 1);
                    bool ok = false;
                    size_t start = 0;
                    while (start < inner.len) {
                        size_t semi = sv_find_char(inner, ';', start);
                        if (semi == NPOS) semi = inner.len;
                        const StrView part = im_trim(sv_sub(inner, start, semi - start));
                        start = semi + 1;
                        if (!starts(part, "@")) continue;
                        size_t k = 1;
                        while (k < part.len && (isalnum((unsigned char)part.ptr[k]) || punct_or(part.ptr[k], "_:.-"))) ++k;
                        ImSeg *sg = push_seg(&text, &f, segs, MEPML_IMPORT_CITE_P);
                        sg->text = str_from(sv_sub(part, 1, k - 1));
                        ok = true;
                    }
                    if (ok) {
                        i = close + 1;
                        continue;
                    }
                }
            }
            size_t tb, te, ub, ue;
            const size_t end = md_parse_link(r, s, i, e, &tb, &te, &ub, &ue);
            if (end) {
                ImFmt lf;
                im_fmt_init(&lf);
                im_fmt_copy(&lf, &f);
                if (ub == NPOS) str_set(&lf.link, sv_of(&r->scratch));
                else link_url(sv_sub(s, ub, ue - ub), &lf.link);
                flush_text(&text, &f, segs);
                md_inl(r, s, tb, te, &lf, segs, depth + 1);
                im_fmt_free(&lf);
                i = end;
                continue;
            }
        }
        if (c == '@' && (i == b || im_is_sp(s.ptr[i - 1])) && i + 1 < e && isalpha((unsigned char)s.ptr[i + 1])) {
            size_t k = i + 1;
            while (k < e && (isalnum((unsigned char)s.ptr[k]) || punct_or(s.ptr[k], "_:-"))) ++k;
            // pandoc's textual citation, `@key says`; not an email. "@x.y"
            // is more likely a handle or domain.
            if (!(k < e && s.ptr[k] == '.' && k + 1 < e && isalnum((unsigned char)s.ptr[k + 1]))) {
                ImSeg *sg = push_seg(&text, &f, segs, MEPML_IMPORT_CITE);
                sg->text = str_from(sv_sub(s, i + 1, k - i - 1));
                i = k;
                continue;
            }
        }
        if (c == '<') {
            const size_t close = sv_find_char(s, '>', i);
            if (close != NPOS && close < e) {
                const StrView inner = sv_sub(s, i + 1, close - i - 1);
                if (starts(inner, "http://") || starts(inner, "https://") || starts(inner, "mailto:")) {
                    ImSeg *sg = push_seg(&text, &f, segs, MEPML_IMPORT_TEXT);
                    sg->text = str_from(inner);
                    im_fmt_copy(&sg->f, &f);
                    str_set(&sg->f.link, inner);
                    i = close + 1;
                    continue;
                }
                if (inner.len > 0 && (isalpha((unsigned char)inner.ptr[0]) || inner.ptr[0] == '/')) {
                    const bool closing = inner.ptr[0] == '/';
                    Str name = STR_INIT;
                    im_lower(closing ? sv_tail(inner, 1) : inner, &name);
                    const size_t sp = sv_find_any(sv_of(&name), " /\t", 0);
                    const StrView attrs = sp == NPOS ? sv_make("", 0) : sub(inner, sp + (closing ? 1 : 0), NPOS);
                    if (sp != NPOS) str_truncate(&name, sp);
                    flush_text(&text, &f, segs);
                    const StrView nm = sv_of(&name);
                    if (sv_eq_cstr(nm, "br")) {
                        push_seg(&text, &f, segs, MEPML_IMPORT_BREAK);
                    } else if (closing) {
                        for (size_t k = tags.len; k-- > 0;) {
                            if (sv_eq(sv_of(&tags.items[k].name), nm)) {
                                im_fmt_copy(&f, &tags.items[k].f);
                                while (tags.len > k) {
                                    OpenTag *t = &tags.items[--tags.len];
                                    str_free(&t->name);
                                    im_fmt_free(&t->f);
                                }
                                break;
                            }
                        }
                    } else {
                        OpenTag t;
                        t.name = str_from(nm);
                        im_fmt_init(&t.f);
                        im_fmt_copy(&t.f, &f);
                        array_push(&tags, t);
                        if (sv_eq_cstr(nm, "u")) f.u = true;
                        else if (sv_eq_cstr(nm, "sup")) f.sup = true;
                        else if (sv_eq_cstr(nm, "sub")) f.sub = true;
                        else if (sv_eq_cstr(nm, "mark")) f.mark = true;
                        else if (sv_eq_cstr(nm, "ins")) f.ins = true;
                        else if (sv_eq_cstr(nm, "del")) f.del = true;
                        else if (sv_eq_cstr(nm, "s") || sv_eq_cstr(nm, "strike")) f.s = true;
                        else if (sv_eq_cstr(nm, "small")) f.small = true;
                        else if (sv_eq_cstr(nm, "big")) f.big = true;
                        else if (sv_eq_cstr(nm, "b") || sv_eq_cstr(nm, "strong")) f.b = true;
                        else if (sv_eq_cstr(nm, "i") || sv_eq_cstr(nm, "em")) f.i = true;
                        else if (sv_eq_cstr(nm, "code") || sv_eq_cstr(nm, "kbd")) f.mono = true;
                        else if (sv_eq_cstr(nm, "span")) {
                            const size_t cl = sv_find(attrs, SV("class=\"mep-"), 0);
                            if (cl != NPOS) {
                                const size_t q = sv_find_char(attrs, '"', cl + 11);
                                const StrView cname = sub(attrs, cl + 11, q - cl - 11);
                                if (mepml_is_box_kind_name(cname)) str_set(&f.cls, cname);
                            }
                            const size_t st = sv_find(attrs, SV("style=\""), 0);
                            if (st != NPOS) {
                                const size_t q = sv_find_char(attrs, '"', st + 7);
                                span_style(sub(attrs, st + 7, q - st - 7), &f);
                            }
                        }
                    }
                    str_free(&name);
                    i = close + 1;
                    continue;
                }
            }
        }
        // pandoc's ^superscript^ and ~subscript~: no spaces inside.
        if ((c == '^' || (c == '~' && (i + 1 >= e || s.ptr[i + 1] != '~'))) && i + 1 < e && !im_is_sp(s.ptr[i + 1])) {
            size_t k = i + 1;
            while (k < e && s.ptr[k] != c && !im_is_sp(s.ptr[k])) k += s.ptr[k] == '\\' ? 2 : 1;
            if (k < e && s.ptr[k] == c && k > i + 1) {
                ImFmt inner;
                im_fmt_init(&inner);
                im_fmt_copy(&inner, &f);
                if (c == '^') inner.sup = true;
                else inner.sub = true;
                flush_text(&text, &f, segs);
                md_inl(r, s, i + 1, k, &inner, segs, depth + 1);
                im_fmt_free(&inner);
                i = k + 1;
                continue;
            }
        }
        // Emphasis: ***, **, __, *, _, ~~, ==
        if (c == '*' || c == '_' || ((c == '~' || c == '=') && i + 1 < e && s.ptr[i + 1] == c)) {
            size_t n = 0;
            while (i + n < e && s.ptr[i + n] == c) ++n;
            const char before = i > b ? s.ptr[i - 1] : ' ';
            const char after = i + n < e ? s.ptr[i + n] : ' ';
            const bool can_open = !im_is_sp(after) && !(c == '_' && isalnum((unsigned char)before));
            if (can_open) {
                const size_t want = (c == '~' || c == '=') ? 2 : (n < 3 ? n : 3);
                size_t j = i + n;
                size_t close = NPOS;
                while (j < e) {
                    if (s.ptr[j] == '\\') {
                        j += 2;
                        continue;
                    }
                    if (s.ptr[j] == '`') {
                        const size_t k = sv_find_char(s, '`', j + 1);
                        j = (k == NPOS || k >= e) ? j + 1 : k + 1;
                        continue;
                    }
                    if (s.ptr[j] == c) {
                        size_t m = 0;
                        while (j + m < e && s.ptr[j + m] == c) ++m;
                        const char pb = s.ptr[j - 1];
                        const char na = j + m < e ? s.ptr[j + m] : ' ';
                        if (m >= want && !im_is_sp(pb) && !(c == '_' && isalnum((unsigned char)na))) {
                            close = j;
                            break;
                        }
                        j += m;
                        continue;
                    }
                    ++j;
                }
                if (close != NPOS) {
                    ImFmt inner;
                    im_fmt_init(&inner);
                    im_fmt_copy(&inner, &f);
                    if (c == '~') inner.s = true;
                    else if (c == '=') inner.mark = true;
                    else if (want == 3) inner.b = inner.i = true;
                    else if (want == 2) inner.b = true;
                    else inner.i = true;
                    flush_text(&text, &f, segs);
                    md_inl(r, s, i + want, close, &inner, segs, depth + 1);
                    im_fmt_free(&inner);
                    i = close + want;
                    continue;
                }
            }
            str_append(&text, sv_sub(s, i, n));
            i += n;
            continue;
        }
        // Bare URLs.
        if (c == 'h' && (starts(sub(s, i, 8), "https://") || starts(sub(s, i, 7), "http://")) &&
            (i == b || im_is_sp(s.ptr[i - 1]) || s.ptr[i - 1] == '(')) {
            size_t k = i;
            while (k < e && !im_is_sp(s.ptr[k]) && s.ptr[k] != '<' && s.ptr[k] != ')') ++k;
            while (k > i && punct_or(s.ptr[k - 1], ".,;:!?")) --k;
            ImSeg *sg = push_seg(&text, &f, segs, MEPML_IMPORT_TEXT);
            sg->text = str_from(sv_sub(s, i, k - i));
            im_fmt_copy(&sg->f, &f);
            str_set(&sg->f.link, sv_sub(s, i, k - i));
            i = k;
            continue;
        }
        str_push(&text, c);
        ++i;
    }
    flush_text(&text, &f, segs);
    for (size_t k = 0; k < tags.len; k++) {
        str_free(&tags.items[k].name);
        im_fmt_free(&tags.items[k].f);
    }
    array_free(&tags);
    str_free(&text);
    im_fmt_free(&f);
}

// Reference links (whose url is not in the text) are rewritten to inline
// links first.
static void md_inl_of(MdReader *r, StrView s, ImSegs *segs) {
    Str t = STR_INIT;
    size_t i = 0;
    while (i < s.len) {
        if (s.ptr[i] == '[') {
            size_t tb, te, ub, ue;
            const size_t end = md_parse_link(r, s, i, s.len, &tb, &te, &ub, &ue);
            if (end && ub == NPOS) {
                str_push(&t, '[');
                str_append(&t, sv_sub(s, tb, te - tb));
                str_append_cstr(&t, "](");
                str_append(&t, sv_of(&r->scratch));
                str_push(&t, ')');
                i = end;
                continue;
            }
        }
        str_push(&t, s.ptr[i++]);
    }
    md_inl(r, sv_of(&t), 0, t.len, &(ImFmt){0}, segs, 0);
    str_free(&t);
}

static void add_block(MdReader *r, StrView text, MepmlImportBlockKind kind) { mepml_import_add_block(&r->out, text, kind); }

static void md_flush(MdReader *r, StrList *para) {
    if (para->len == 0) return;
    Str text = STR_INIT;
    for (size_t k = 0; k < para->len; k++) {
        if (text.len > 0) str_push(&text, '\n');
        str_append(&text, im_trim(sv_of(&para->items[k])));
    }
    strlist_free(para);
    // A paragraph that is one image is a figure.
    const StrView t = im_trim(sv_of(&text));
    if (starts(t, "![")) {
        size_t tb, te, ub, ue;
        const size_t end = md_parse_link(r, t, 1, t.len, &tb, &te, &ub, &ue);
        if (end == t.len && ub != NPOS) {
            Str url = STR_INIT;
            link_url(sv_sub(t, ub, ue - ub), &url);
            mepml_import_figure(&r->out, sv_of(&url), sv_sub(t, tb, te - tb), false, false);
            str_free(&url);
            str_free(&text);
            return;
        }
    }
    ImSegs segs = {NULL, 0, 0};
    // pandoc's table caption: ": caption" or "Table: caption" by the table.
    if (r->out.last == MEPML_IMPORT_BLOCK_TABLE && (starts(t, ": ") || starts(t, "Table: "))) {
        md_inl_of(r, im_trim(sv_tail(t, t.ptr[0] == ':' ? 2 : 7)), &segs);
        im_caption(&r->out, &segs);
    } else if ((r->out.last == MEPML_IMPORT_BLOCK_FIGURE || r->out.last == MEPML_IMPORT_BLOCK_TABLE || r->out.last == MEPML_IMPORT_BLOCK_CODE) &&
               t.len > 2 && ((t.ptr[0] == '*' && t.ptr[t.len - 1] == '*') || (t.ptr[0] == '_' && t.ptr[t.len - 1] == '_'))) {
        // "*Figure 2: caption*" right under a figure or table.
        md_inl_of(r, sv_sub(t, 1, t.len - 2), &segs);
        im_strip_label(&segs);
        im_caption(&r->out, &segs);
    } else {
        md_inl_of(r, sv_of(&text), &segs);
        im_paragraph(&r->out, &segs);
    }
    im_segs_free(&segs);
    str_free(&text);
}

static bool is_hr(StrView l) {
    const StrView t = im_trim(l);
    if (t.len < 3 || !strchr("-*_", t.ptr[0])) return false;
    int n = 0;
    for (size_t i = 0; i < t.len; i++) {
        if (t.ptr[i] == t.ptr[0]) ++n;
        else if (!im_is_sp(t.ptr[i])) return false;
    }
    return n >= 3;
}

static bool list_marker(StrView l, int *indent, bool *ordered, int *number, size_t *content) {
    size_t k = 0;
    while (k < l.len && l.ptr[k] == ' ') ++k;
    *indent = (int)k;
    if (k < l.len && strchr("-*+", l.ptr[k]) && k + 1 < l.len && l.ptr[k + 1] == ' ') {
        *ordered = false;
        *content = k + 2;
        return true;
    }
    size_t d = k;
    while (d < l.len && isdigit((unsigned char)l.ptr[d])) ++d;
    if (d > k && d - k < 10 && d < l.len && (l.ptr[d] == '.' || l.ptr[d] == ')') && d + 1 < l.len && l.ptr[d + 1] == ' ') {
        *ordered = true;
        Str num = str_from(sv_sub(l, k, d - k));
        *number = atoi(str_cstr(&num));
        str_free(&num);
        *content = d + 2;
        return true;
    }
    return false;
}

static bool is_table_sep(StrView l) {
    const StrView t = im_trim(l);
    if (sv_find_char(t, '-', 0) == NPOS || sv_find_char(t, '|', 0) == NPOS) return false;
    for (size_t i = 0; i < t.len; i++)
        if (!strchr("|-: \t", t.ptr[i])) return false;
    return true;
}

static void split_row(StrView l, StrList *cells) {
    StrView t = im_trim(l);
    if (t.len > 0 && t.ptr[0] == '|') t = sv_tail(t, 1);
    if (t.len > 0 && t.ptr[t.len - 1] == '|' && (t.len < 2 || t.ptr[t.len - 2] != '\\')) t.len--;
    Str cur = STR_INIT;
    bool tick = false;
    for (size_t k = 0; k < t.len; ++k) {
        if (t.ptr[k] == '\\' && k + 1 < t.len && t.ptr[k + 1] == '|') {
            str_push(&cur, '|');
            ++k;
            continue;
        }
        if (t.ptr[k] == '`') tick = !tick;
        if (t.ptr[k] == '|' && !tick) {
            strlist_push(cells, im_trim(sv_of(&cur)));
            str_clear(&cur);
        } else {
            str_push(&cur, t.ptr[k]);
        }
    }
    strlist_push(cells, im_trim(sv_of(&cur)));
    str_free(&cur);
}

static size_t first_not_of(StrView s, char c) {
    for (size_t i = 0; i < s.len; i++)
        if (s.ptr[i] != c) return i;
    return NPOS;
}

static bool line_blank(const StrList *lines, size_t k) { return im_trim(sv_of(&lines->items[k])).len == 0; }

// Fenced code from line i; returns the line it ended on.
static size_t md_fenced(MdReader *r, const StrList *lines, size_t i, StrView t) {
    const char fc = t.ptr[0];
    size_t n = 0;
    while (n < t.len && t.ptr[n] == fc) ++n;
    const StrView info = im_trim(sv_tail(t, n));
    Str code = STR_INIT;
    size_t k = i + 1;
    for (; k < lines->len; ++k) {
        const StrView tk = im_trim(sv_of(&lines->items[k]));
        size_t m = 0;
        while (m < tk.len && tk.ptr[m] == fc) ++m;
        if (m >= n && first_not_of(tk, fc) == NPOS) break;
        str_append(&code, sv_of(&lines->items[k]));
        str_push(&code, '\n');
    }
    // Info: `lang`, `lang {k=v}`, `{.lang k=v}`, `{lang, k=v}`.
    Str lang = STR_INIT;
    StrList keys = STRLIST_INIT, values = STRLIST_INIT;
    StrView attrs = sv_make("", 0);
    const size_t brace = sv_find_char(info, '{', 0);
    if (brace != NPOS) {
        str_set(&lang, im_trim(sv_sub(info, 0, brace)));
        const size_t rb = sv_rfind_char(info, '}');
        attrs = sub(info, brace + 1, rb == NPOS ? NPOS : rb - brace - 1);
    } else {
        const size_t sp = sv_find_char(info, ' ', 0);
        str_set(&lang, sp == NPOS ? info : sv_sub(info, 0, sp));
    }
    if (attrs.len > 0) {
        Str cur = STR_INIT;
        StrList parts = STRLIST_INIT;
        char q = 0;
        for (size_t a = 0; a < attrs.len; a++) {
            const char c = attrs.ptr[a];
            if (q) {
                str_push(&cur, c);
                if (c == q) q = 0;
            } else if (c == '"' || c == '\'') {
                q = c;
                str_push(&cur, c);
            } else if (c == ',' || c == ' ') {
                if (im_trim(sv_of(&cur)).len > 0) strlist_push(&parts, im_trim(sv_of(&cur)));
                str_clear(&cur);
            } else {
                str_push(&cur, c);
            }
        }
        if (im_trim(sv_of(&cur)).len > 0) strlist_push(&parts, im_trim(sv_of(&cur)));
        for (size_t p = 0; p < parts.len; p++) {
            const StrView part = sv_of(&parts.items[p]);
            const size_t eq = sv_find_char(part, '=', 0);
            if (eq == NPOS) {
                if (lang.len == 0) str_set(&lang, part.ptr[0] == '.' ? sv_tail(part, 1) : part);
                continue;
            }
            StrView v = sv_tail(part, eq + 1);
            if (v.len >= 2 && (v.ptr[0] == '"' || v.ptr[0] == '\'') && v.ptr[v.len - 1] == v.ptr[0]) v = sv_sub(v, 1, v.len - 2);
            strlist_push(&keys, sv_sub(part, 0, eq));
            strlist_push(&values, v);
        }
        strlist_free(&parts);
        str_free(&cur);
    }
    Str low = STR_INIT;
    im_lower(sv_of(&lang), &low);
    if (sv_eq_cstr(sv_of(&low), "output") && r->out.last == MEPML_IMPORT_BLOCK_CODE) {
        StrList res = STRLIST_INIT;
        im_split_lines(sv_of(&code), &res);
        im_results(&r->out, &res, SV(""));
        strlist_free(&res);
    } else {
        im_code(&r->out, sv_of(&lang), &keys, &values, sv_of(&code));
    }
    str_free(&low);
    strlist_free(&keys);
    strlist_free(&values);
    str_free(&lang);
    str_free(&code);
    return k;
}

// An HTML comment from line i (`text` from after "<!--"); returns the line
// it ended on.
static size_t md_comment(MdReader *r, const StrList *lines, size_t i, StrView t, int *md_boxes) {
    Str acc = str_from(sv_tail(t, 4));
    size_t k = i;
    while (sv_find(sv_of(&acc), SV("-->"), 0) == NPOS && k + 1 < lines->len) {
        str_push(&acc, '\n');
        str_append(&acc, sv_of(&lines->items[++k]));
    }
    i = k;
    const size_t cut = sv_find(sv_of(&acc), SV("-->"), 0);
    Str text = str_from(im_trim(cut == NPOS ? sv_of(&acc) : sv_sub(sv_of(&acc), 0, cut)));
    str_free(&acc);
    const StrView tx = sv_of(&text);
    if (sv_eq_cstr(tx, "mepml:results html")) {
        // An html result: the raw HTML up to the closing marker.
        StrList raw = STRLIST_INIT;
        size_t n = i + 1;
        for (; n < lines->len && !sv_eq_cstr(im_trim(sv_of(&lines->items[n])), "<!-- /mepml:results -->"); ++n) strlist_push(&raw, sv_of(&lines->items[n]));
        i = n;
        im_results(&r->out, &raw, SV("html"));
        strlist_free(&raw);
    } else if (sv_eq_cstr(tx, "mepml:results")) {
        // Output with pictures among it: ```output runs are its text, each
        // ![alt](path) a picture, in order.
        StrList res = STRLIST_INIT;
        bool fenced = false;
        size_t n = i + 1;
        for (; n < lines->len && !sv_eq_cstr(im_trim(sv_of(&lines->items[n])), "<!-- /mepml:results -->"); ++n) {
            const StrView lt = im_trim(sv_of(&lines->items[n]));
            if (fenced) {
                if (sv_eq_cstr(lt, "```")) fenced = false;
                else strlist_push(&res, sv_of(&lines->items[n]));
            } else if (sv_eq_cstr(lt, "```output")) {
                fenced = true;
            } else if (starts(lt, "![") && lt.ptr[lt.len - 1] == ')' && sv_find(lt, SV("]("), 0) != NPOS) {
                size_t rf = NPOS;
                for (size_t p = lt.len - 1; p-- > 0;)
                    if (lt.ptr[p] == ']' && lt.ptr[p + 1] == '(') {
                        rf = p;
                        break;
                    }
                const StrView p = sv_sub(lt, rf + 2, lt.len - rf - 3);
                Str line = str_from_cstr(mepml_is_video_path(p) ? "\\video(" : "\\image(");
                im_paren_esc(p, &line);
                str_push(&line, ')');
                strlist_push(&res, sv_of(&line));
                str_free(&line);
            } else if (starts(lt, "<video") && sv_find(lt, SV(" src=\""), 0) != NPOS) {
                // (A video the block made.)
                const size_t s = sv_find(lt, SV(" src=\""), 0) + 6, e = sv_find_char(lt, '"', s);
                if (e != NPOS) {
                    Str line = str_from_cstr("\\video(");
                    im_paren_esc(sv_sub(lt, s, e - s), &line);
                    str_push(&line, ')');
                    strlist_push(&res, sv_of(&line));
                    str_free(&line);
                }
            }
        }
        i = n;
        im_results(&r->out, &res, SV(""));
        strlist_free(&res);
    } else if (starts(tx, "mepml:box ")) {
        // A box: the title rides in the marker; the bold heading line
        // under it is skipped.
        const StrView rest = im_trim(sv_tail(tx, 10));
        const size_t sp = sv_find_char(rest, ' ', 0);
        const StrView kind = sp == NPOS ? rest : sv_sub(rest, 0, sp);
        const StrView title = sp == NPOS ? sv_make("", 0) : im_trim(sv_tail(rest, sp));
        if (mepml_is_box_kind_name(kind)) {
            ImSegs segs = {NULL, 0, 0};
            md_inl_of(r, title, &segs);
            im_box_open(&r->out, kind, &segs);
            im_segs_free(&segs);
            ++*md_boxes;
            if (i + 1 < lines->len && starts(im_trim(sv_of(&lines->items[i + 1])), "**")) ++i;
        }
    } else if (sv_eq_cstr(tx, "/mepml:box")) {
        if (*md_boxes > 0) {
            add_block(r, SV(")"), MEPML_IMPORT_BLOCK_OTHER);
            --*md_boxes;
        }
    } else if (sv_eq_cstr(tx, "mepml:abstract")) {
        // An abstract: its paragraphs up to the closing marker, less the
        // bold "Abstract" line.
        ARRAY(ImSegs) paras = ARRAY_INIT;
        Str cur = STR_INIT;
        size_t n = i + 1;
        for (; n < lines->len && !sv_eq_cstr(im_trim(sv_of(&lines->items[n])), "<!-- /mepml:abstract -->"); ++n) {
            const StrView lt = im_trim(sv_of(&lines->items[n]));
            if (sv_eq_cstr(lt, "**Abstract**")) continue;
            if (lt.len == 0) {
                if (cur.len > 0) {
                    ImSegs p = {NULL, 0, 0};
                    md_inl_of(r, sv_of(&cur), &p);
                    array_push(&paras, p);
                }
                str_clear(&cur);
            } else {
                if (cur.len > 0) str_push(&cur, '\n');
                str_append(&cur, lt);
            }
        }
        if (cur.len > 0) {
            ImSegs p = {NULL, 0, 0};
            md_inl_of(r, sv_of(&cur), &p);
            array_push(&paras, p);
        }
        i = n;
        im_abstract(&r->out, paras.items, paras.len);
        for (size_t p = 0; p < paras.len; p++) im_segs_free(&paras.items[p]);
        array_free(&paras);
        str_free(&cur);
    } else if (sv_eq_cstr(tx, "mepml:toc") || sv_eq_cstr(tx, "mepml:bibliography")) {
        // \toc / \bibliography stand for the heading and list that follow them.
        add_block(r, SV(sv_eq_cstr(tx, "mepml:toc") ? "\\toc" : "\\bibliography"), MEPML_IMPORT_BLOCK_OTHER);
        size_t n = i + 1;
        while (n < lines->len && line_blank(lines, n)) ++n;
        if (n < lines->len && starts(im_trim(sv_of(&lines->items[n])), "#")) ++n;
        while (n < lines->len && line_blank(lines, n)) ++n;
        while (n < lines->len && !line_blank(lines, n)) ++n;
        i = n - 1;
    } else if (starts(tx, "mepml\n")) {
        add_block(r, im_trim(sv_tail(tx, 6)), MEPML_IMPORT_BLOCK_OTHER);
    } else {
        mepml_import_comment(&r->out, tx);
    }
    str_free(&text);
    return i;
}

static void md_read(MdReader *r, StrView md, Str *result) {
    StrList all = STRLIST_INIT;
    im_split_lines(md, &all);
    // Front matter.
    size_t start = 0;
    if (all.len > 0 && sv_eq_cstr(im_trim(sv_of(&all.items[0])), "---")) {
        for (size_t k = 1; k < all.len; ++k) {
            const StrView tk = im_trim(sv_of(&all.items[k]));
            if (!sv_eq_cstr(tk, "---") && !sv_eq_cstr(tk, "...")) continue;
            for (size_t m = 1; m < k; ++m) {
                const StrView lm = sv_of(&all.items[m]);
                const size_t colon = sv_find_char(lm, ':', 0);
                if (colon == NPOS) continue;
                const StrView key = im_trim(sv_sub(lm, 0, colon));
                StrView val = im_trim(sv_tail(lm, colon + 1));
                if (val.len >= 2 && (val.ptr[0] == '"' || val.ptr[0] == '\'') && val.ptr[val.len - 1] == val.ptr[0]) val = sv_sub(val, 1, val.len - 2);
                if (key.len == 0) continue;
                Str lk = STR_INIT, line = STR_INIT;
                im_lower(key, &lk);
                if (sv_eq_cstr(sv_of(&lk), "title")) {
                    str_append_cstr(&line, "//? Title: ");
                    str_append(&line, val);
                } else if (sv_eq_cstr(sv_of(&lk), "lang") || sv_eq_cstr(sv_of(&lk), "language")) {
                    str_append_cstr(&line, "//? Lang: ");
                    str_append(&line, val);
                } else if (sv_eq_cstr(sv_of(&lk), "author") || sv_eq_cstr(sv_of(&lk), "date")) {
                    Str rest = STR_INIT;
                    im_lower(sv_tail(key, 1), &rest);
                    str_append_cstr(&line, "//? ");
                    str_push(&line, (char)toupper((unsigned char)key.ptr[0]));
                    str_append(&line, sv_of(&rest));
                    str_append_cstr(&line, ": ");
                    str_append(&line, val);
                    str_free(&rest);
                } else {
                    str_append_cstr(&line, "//? Option: ");
                    str_append(&line, key);
                    str_push(&line, '=');
                    if (sv_find_any(val, " ,", 0) != NPOS) {
                        str_push(&line, '"');
                        str_append(&line, val);
                        str_push(&line, '"');
                    } else {
                        str_append(&line, val);
                    }
                }
                mepml_import_add_metadata(&r->out, sv_of(&line), false);
                str_free(&line);
                str_free(&lk);
            }
            start = k + 1;
            break;
        }
    }
    // Reference definitions and footnote bodies.
    StrList lines = STRLIST_INIT;
    for (size_t k = start; k < all.len; ++k) {
        const StrView t = im_trim(sv_of(&all.items[k]));
        if (starts(t, "[^")) {
            const size_t close = sv_find(t, SV("]:"), 0);
            if (close != NPOS) {
                Str text = str_from(im_trim(sv_tail(t, close + 2)));
                while (k + 1 < all.len && (starts(sv_of(&all.items[k + 1]), "    ") || starts(sv_of(&all.items[k + 1]), "\t"))) {
                    str_push(&text, ' ');
                    str_append(&text, im_trim(sv_of(&all.items[++k])));
                }
                kv_put(&r->footnotes, sv_sub(t, 2, close - 2), sv_of(&text));
                str_free(&text);
                continue;
            }
        }
        if (starts(t, "[") && !starts(t, "[^")) {
            const size_t close = sv_find(t, SV("]:"), 0);
            if (close != NPOS && sv_find_char(t, ']', 0) == close) {
                Str id = STR_INIT, url = STR_INIT;
                im_lower(sv_sub(t, 1, close - 1), &id);
                link_url(sv_tail(t, close + 2), &url);
                kv_put(&r->refs, sv_of(&id), sv_of(&url));
                str_free(&id);
                str_free(&url);
                continue;
            }
        }
        strlist_push(&lines, sv_of(&all.items[k]));
    }
    strlist_free(&all);

    StrList para = STRLIST_INIT;
    int md_boxes = 0;  // boxes opened by a <!-- mepml:box --> marker, not yet closed
    for (size_t i = 0; i < lines.len; ++i) {
        const StrView l = sv_of(&lines.items[i]);
        const StrView t = im_trim(l);
        if (t.len == 0) {
            md_flush(r, &para);
            continue;
        }
        const size_t ind = first_not_of(l, ' ');
        // Fenced code.
        if (ind <= 3 && (starts(t, "```") || starts(t, "~~~"))) {
            md_flush(r, &para);
            i = md_fenced(r, &lines, i, t);
            continue;
        }
        // Display maths.
        if (starts(t, "$$")) {
            md_flush(r, &para);
            if (t.len > 4 && sv_ends_with(t, SV("$$"))) {
                mepml_import_math(&r->out, sv_sub(t, 2, t.len - 4));
                continue;
            }
            Str tex = str_from(sv_tail(t, 2));
            size_t k = i + 1;
            for (; k < lines.len; ++k) {
                const size_t close = sv_find(sv_of(&lines.items[k]), SV("$$"), 0);
                str_push(&tex, '\n');
                if (close != NPOS) {
                    str_append(&tex, sv_sub(sv_of(&lines.items[k]), 0, close));
                    break;
                }
                str_append(&tex, sv_of(&lines.items[k]));
            }
            i = k;
            mepml_import_math(&r->out, sv_of(&tex));
            str_free(&tex);
            continue;
        }
        // ATX headings.
        if (ind <= 3 && t.ptr[0] == '#') {
            size_t n = 0;
            while (n < t.len && t.ptr[n] == '#') ++n;
            if (n <= 6 && (n == t.len || t.ptr[n] == ' ')) {
                md_flush(r, &para);
                StrView title = im_trim(sv_tail(t, n));
                while (title.len > 0 && title.ptr[title.len - 1] == '#') title.len--;
                ImSegs segs = {NULL, 0, 0};
                md_inl_of(r, im_trim(title), &segs);
                im_heading(&r->out, (int)n, &segs);
                im_segs_free(&segs);
                continue;
            }
        }
        // Setext headings.
        if (para.len > 0 && ind <= 3 && (first_not_of(t, '=') == NPOS || (first_not_of(t, '-') == NPOS && t.len >= 2))) {
            Str title = STR_INIT;
            for (size_t p = 0; p < para.len; p++) {
                if (title.len > 0) str_push(&title, ' ');
                str_append(&title, im_trim(sv_of(&para.items[p])));
            }
            strlist_free(&para);
            ImSegs segs = {NULL, 0, 0};
            md_inl_of(r, sv_of(&title), &segs);
            im_heading(&r->out, t.ptr[0] == '=' ? 1 : 2, &segs);
            im_segs_free(&segs);
            str_free(&title);
            continue;
        }
        if (is_hr(l)) {
            md_flush(r, &para);
            add_block(r, SV("---"), MEPML_IMPORT_BLOCK_OTHER);
            continue;
        }
        // Block quotes / GitHub alerts.
        if (t.ptr[0] == '>') {
            md_flush(r, &para);
            Str text = STR_INIT;
            size_t k = i;
            for (; k < lines.len && starts(im_trim(sv_of(&lines.items[k])), ">"); ++k) {
                StrView q = sv_tail(im_trim(sv_of(&lines.items[k])), 1);
                if (q.len > 0 && q.ptr[0] == ' ') q = sv_tail(q, 1);
                if (text.len > 0) str_push(&text, '\n');
                str_append(&text, q);
            }
            i = k - 1;
            Str kind = str_from_cstr("NOTE");
            StrView body = sv_of(&text);
            const StrView tt = im_trim(sv_of(&text));
            if (starts(tt, "[!")) {
                const size_t close = sv_find_char(tt, ']', 0);
                im_upper(sub(tt, 2, close == NPOS ? NPOS : close - 2), &kind);
                body = close == NPOS ? tt : sv_tail(tt, close + 1);  // (npos + 1 is 0: the whole)
            }
            ImSegs segs = {NULL, 0, 0};
            md_inl_of(r, im_trim(body), &segs);
            im_callout(&r->out, sv_of(&kind), &segs);
            im_segs_free(&segs);
            str_free(&kind);
            str_free(&text);
            continue;
        }
        // HTML comments.
        if (starts(t, "<!--")) {
            md_flush(r, &para);
            i = md_comment(r, &lines, i, t, &md_boxes);
            continue;
        }
        // Raw HTML blocks.
        if (para.len == 0 && ind <= 3 && t.ptr[0] == '<' && t.len > 1 && isalpha((unsigned char)t.ptr[1])) {
            Str html = STR_INIT;
            size_t k = i;
            for (; k < lines.len && !line_blank(&lines, k); ++k) {
                str_append(&html, sv_of(&lines.items[k]));
                str_push(&html, '\n');
            }
            // SVG, or HTML mepml reads as a block of its own, whose element
            // closes where the Markdown block ends: kept as it is. (A <video>
            // is read back as one, below.)
            Str tag = STR_INIT;
            mepml_markup_block_tag(t, &tag);
            bool kept = false;
            if (tag.len > 0 && !sv_eq_cstr(sv_of(&tag), "video")) {
                StrView *block = calloc(k - i ? k - i : 1, sizeof *block);
                for (size_t b = i; b < k; b++) block[b - i] = sv_of(&lines.items[b]);
                if (mepml_markup_block_close(block, k - i, 0) == (int)(k - i) - 1) {
                    Str markup = STR_INIT;
                    for (size_t b = i; b < k; b++) {
                        if (markup.len > 0) str_push(&markup, '\n');
                        str_append(&markup, sv_of(&lines.items[b]));
                    }
                    add_block(r, sv_of(&markup), MEPML_IMPORT_BLOCK_FIGURE);
                    str_free(&markup);
                    kept = true;
                }
                free(block);
            }
            str_free(&tag);
            i = k - 1;
            if (!kept) {
                Str converted = STR_INIT;
                mepml_from_html(sv_of(&html), &converted);
                StrList cl = STRLIST_INIT;
                im_split_lines(sv_of(&converted), &cl);
                Str cur = STR_INIT;
                for (size_t c = 0; c <= cl.len; c++) {
                    const bool end = c == cl.len;
                    if (end || im_trim(sv_of(&cl.items[c])).len == 0) {
                        if (cur.len > 0) add_block(r, sv_of(&cur), starts(sv_of(&cur), "\\video(") ? MEPML_IMPORT_BLOCK_FIGURE : MEPML_IMPORT_BLOCK_OTHER);
                        str_clear(&cur);
                    } else {
                        if (cur.len > 0) str_push(&cur, '\n');
                        str_append(&cur, sv_of(&cl.items[c]));
                    }
                }
                str_free(&cur);
                strlist_free(&cl);
                str_free(&converted);
            }
            str_free(&html);
            continue;
        }
        // Tables.
        if (sv_find_char(t, '|', 0) != NPOS && i + 1 < lines.len && is_table_sep(sv_of(&lines.items[i + 1]))) {
            md_flush(r, &para);
            ImRows rows = {NULL, 0, 0};
            ARRAY(MepmlImportAlignment) aligns = ARRAY_INIT;
            StrList cells = STRLIST_INIT;
            split_row(sv_of(&lines.items[i + 1]), &cells);
            for (size_t c = 0; c < cells.len; c++) {
                const StrView cs = sv_of(&cells.items[c]);
                const bool left = cs.len > 0 && cs.ptr[0] == ':', right = cs.len > 0 && cs.ptr[cs.len - 1] == ':';
                array_push(&aligns, left && right ? MEPML_IMPORT_ALIGN_CENTER
                                    : right      ? MEPML_IMPORT_ALIGN_RIGHT
                                    : left       ? MEPML_IMPORT_ALIGN_LEFT
                                                 : MEPML_IMPORT_ALIGN_DEFAULT);
            }
            strlist_free(&cells);
            split_row(l, &cells);
            ImRow *head = im_rows_push(&rows);
            for (size_t c = 0; c < cells.len; c++) md_inl_of(r, sv_of(&cells.items[c]), im_row_push(head));
            size_t k = i + 2;
            for (; k < lines.len && !line_blank(&lines, k) && sv_find_char(sv_of(&lines.items[k]), '|', 0) != NPOS; ++k) {
                strlist_free(&cells);
                split_row(sv_of(&lines.items[k]), &cells);
                im_rows_push(&rows);
                for (size_t c = 0; c < cells.len; c++) md_inl_of(r, sv_of(&cells.items[c]), im_row_push(&rows.items[rows.len - 1]));
            }
            i = k - 1;
            im_table(&r->out, &rows, 1, aligns.items, aligns.len, NULL, sv_make(NULL, 0));
            strlist_free(&cells);
            array_free(&aligns);
            im_rows_free(&rows);
            continue;
        }
        // Lists.
        int indent = 0, number = 1;
        bool ordered = false;
        size_t content = 0;
        if (para.len == 0 && list_marker(l, &indent, &ordered, &number, &content)) {
            ImItems items = {NULL, 0, 0};
            size_t k = i;
            while (k < lines.len) {
                int ind2 = 0, num2 = 1;
                bool ord2 = false;
                size_t cont2 = 0;
                const StrView lk = sv_of(&lines.items[k]);
                if (line_blank(&lines, k)) {
                    // A blank line inside a list continues it only when the
                    // next line is another item.
                    if (k + 1 < lines.len && list_marker(sv_of(&lines.items[k + 1]), &ind2, &ord2, &num2, &cont2)) {
                        ++k;
                        continue;
                    }
                    break;
                }
                if (!list_marker(lk, &ind2, &ord2, &num2, &cont2)) {
                    if (items.len == 0 || first_not_of(lk, ' ') < 2) break;
                    Str more = str_from_cstr(" ");
                    str_append(&more, im_trim(lk));
                    md_inl_of(r, sv_of(&more), &items.items[items.len - 1].segs);
                    str_free(&more);
                    ++k;
                    continue;
                }
                ImItem *it = im_items_push(&items);
                it->indent = ind2 / 2 * 2;
                it->ordered = ord2;
                it->number = num2;
                StrView text = sv_tail(lk, cont2);
                if (starts(text, "[ ] ") || starts(text, "[x] ") || starts(text, "[X] ")) {
                    it->checkbox = text.ptr[1] == ' ' ? 0 : 1;
                    text = sv_tail(text, 4);
                }
                md_inl_of(r, text, &items.items[items.len - 1].segs);
                ++k;
            }
            i = k - 1;
            im_list(&r->out, &items);
            im_items_free(&items);
            continue;
        }
        // Indented code (outside a paragraph).
        if (para.len == 0 && starts(l, "    ")) {
            Str code = STR_INIT;
            size_t k = i;
            for (; k < lines.len && (starts(sv_of(&lines.items[k]), "    ") || line_blank(&lines, k)); ++k) {
                if (lines.items[k].len >= 4) str_append(&code, sv_tail(sv_of(&lines.items[k]), 4));
                str_push(&code, '\n');
            }
            i = k - 1;
            im_code(&r->out, SV(""), NULL, NULL, sv_of(&code));
            str_free(&code);
            continue;
        }
        strlist_push(&para, l);
    }
    md_flush(r, &para);
    strlist_free(&para);
    strlist_free(&lines);
    mepml_import_assemble(&r->out, result);
}

void mepml_from_markdown(StrView md, Str *out) {
    Str text = STR_INIT;
    mepml_convert_strip_notice(md, &text);
    MdReader r;
    memset(&r, 0, sizeof r);
    md_read(&r, sv_of(&text), out);
    kvs_free(&r.refs);
    kvs_free(&r.footnotes);
    str_free(&r.scratch);
    mepml_import_output_free(&r.out);
    str_free(&text);
}
