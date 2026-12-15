// Org -> mepml (mepml_convert.h's FromOrg). See mepml_import.h.
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "mepml_convert_format.h"
#include "mepml_doc.h"
#include "mepml_export.h"
#include "mepml_import.h"
#include "mepml_import_internal.h"

static StrView sv_of(const Str *s) { return sv_make(s->ptr, s->len); }
#define SV(lit) sv_from_cstr(lit)
#define NPOS SV_NPOS

typedef struct OrgFootnote {
    Str name, text;
} OrgFootnote;

typedef struct OrgReader {
    ARRAY(OrgFootnote) footnotes;
    MepmlImportOutput out;
    ImSegs pending_caption;
    Str pending_alt;  // #+ATTR_HTML: :alt, for the picture that follows
    bool have_alt;
    bool have_caption;
} OrgReader;

static const Str *footnote_get(const OrgReader *r, StrView name) {
    for (size_t i = 0; i < r->footnotes.len; i++)
        if (sv_eq(sv_of(&r->footnotes.items[i].name), name)) return &r->footnotes.items[i].text;
    return NULL;
}

static void footnote_put(OrgReader *r, StrView name, StrView text) {
    for (size_t i = 0; i < r->footnotes.len; i++) {
        if (sv_eq(sv_of(&r->footnotes.items[i].name), name)) {
            str_set(&r->footnotes.items[i].text, text);
            return;
        }
    }
    OrgFootnote f = {str_from(name), str_from(text)};
    array_push(&r->footnotes, f);
}

static bool starts(StrView s, const char *p) { return sv_starts_with(s, SV(p)); }

// substr(pos, n) with std::string's clamping.
static StrView sub(StrView s, size_t pos, size_t n) {
    if (pos > s.len) pos = s.len;
    if (n > s.len - pos) n = s.len - pos;
    return sv_make(s.ptr + pos, n);
}

static bool org_pre(char c) { return c == 0 || im_is_sp(c) || strchr("-('\"{", c) != NULL; }
static bool org_post(char c) { return c == 0 || im_is_sp(c) || strchr("-.,:!?;'\")}[", c) != NULL; }

static void flush_text(Str *text, const ImFmt *f, ImSegs *segs) {
    if (text->len == 0) return;
    ImSeg *sg = im_segs_push(segs);
    sg->text = *text;
    *text = (Str)STR_INIT;
    im_fmt_copy(&sg->f, f);
}

static ImSeg *push_seg(Str *text, const ImFmt *f, ImSegs *segs, MepmlImportRunKind kind) {
    flush_text(text, f, segs);
    ImSeg *sg = im_segs_push(segs);
    sg->kind = kind;
    return sg;
}

static void org_inl(OrgReader *r, StrView s, size_t b, size_t e, const ImFmt *f, ImSegs *segs, int depth);

static void org_inl_with(OrgReader *r, StrView s, size_t b, size_t e, const ImFmt *f, void (*set)(ImFmt *), ImSegs *segs, int depth) {
    ImFmt inner;
    im_fmt_init(&inner);
    im_fmt_copy(&inner, f);
    set(&inner);
    org_inl(r, s, b, e, &inner, segs, depth);
    im_fmt_free(&inner);
}

static void set_sup(ImFmt *f) { f->sup = true; }
static void set_sub(ImFmt *f) { f->sub = true; }
static void set_b(ImFmt *f) { f->b = true; }
static void set_i(ImFmt *f) { f->i = true; }
static void set_u(ImFmt *f) { f->u = true; }
static void set_s(ImFmt *f) { f->s = true; }

static void org_inl(OrgReader *r, StrView s, size_t b, size_t e, const ImFmt *f, ImSegs *segs, int depth) {
    Str text = STR_INIT;
    size_t i = b;
    while (i < e) {
        const char c = s.ptr[i];
        if (c == '[' && i + 1 < e && s.ptr[i + 1] == '[') {
            const size_t close = sv_find(s, SV("]]"), i);
            if (close != NPOS && close < e) {
                const StrView inner = sv_sub(s, i + 2, close - i - 2);
                const size_t mid = sv_find(inner, SV("]["), 0);
                StrView target = mid == NPOS ? inner : sv_sub(inner, 0, mid);
                const StrView desc = mid == NPOS ? sv_make("", 0) : sv_tail(inner, mid + 2);
                if (starts(target, "file:")) target = sv_tail(target, 5);
                ImFmt lf;
                im_fmt_init(&lf);
                im_fmt_copy(&lf, f);
                str_set(&lf.link, target);
                flush_text(&text, f, segs);
                if (desc.len == 0) {
                    im_segs_push_text(segs, target, &lf);
                } else {
                    Str d = str_from(desc);
                    org_inl(r, sv_of(&d), 0, d.len, &lf, segs, depth + 1);
                    str_free(&d);
                }
                im_fmt_free(&lf);
                i = close + 2;
                continue;
            }
        }
        // x^{sup} / x_{sub} (the braced form; bare x^2 is left as text).
        if ((c == '^' || c == '_') && i + 1 < e && s.ptr[i + 1] == '{') {
            const size_t close = sv_find_char(s, '}', i + 2);
            if (close != NPOS && close < e && close > i + 2) {
                flush_text(&text, f, segs);
                org_inl_with(r, s, i + 2, close, f, c == '^' ? set_sup : set_sub, segs, depth + 1);
                i = close + 1;
                continue;
            }
        }
        if (c == '[' && starts(sub(s, i, 4), "[fn:")) {
            const size_t close = sv_find_char(s, ']', i);
            if (close != NPOS && close < e) {
                const StrView inner = sv_sub(s, i + 4, close - i - 4);
                Str body = STR_INIT;
                if (inner.len > 0 && inner.ptr[0] == ':') str_set(&body, sv_tail(inner, 1));  // [fn::inline note]
                else if (sv_find_char(inner, ':', 0) != NPOS) str_set(&body, sv_tail(inner, sv_find_char(inner, ':', 0) + 1));
                else if (footnote_get(r, inner)) str_set(&body, sv_of(footnote_get(r, inner)));
                if (body.len > 0 && depth < 4) {
                    ImSegs fn = {NULL, 0, 0};
                    org_inl(r, sv_of(&body), 0, body.len, &(ImFmt){0}, &fn, depth + 1);
                    im_coalesce(&fn);
                    Str rendered = STR_INIT;
                    im_render(&fn, &rendered);
                    ImSeg *sg = push_seg(&text, f, segs, MEPML_IMPORT_FOOTNOTE);
                    sg->text = str_from(im_trim(sv_of(&rendered)));
                    str_free(&rendered);
                    im_segs_free(&fn);
                    str_free(&body);
                    i = close + 1;
                    continue;
                }
                str_free(&body);
            }
        }
        if (c == '[' && starts(sub(s, i, 6), "[cite")) {
            const size_t colon = sv_find_char(s, ':', i);
            const size_t close = sv_find_char(s, ']', i);
            if (colon != NPOS && close != NPOS && colon < close && close < e) {
                const bool textual = sv_find(sv_sub(s, i, colon - i), SV("/t"), 0) != NPOS;
                const StrView list = sv_sub(s, colon + 1, close - colon - 1);
                size_t start = 0;
                while (start < list.len) {
                    size_t semi = sv_find_char(list, ';', start);
                    if (semi == NPOS) semi = list.len;
                    const StrView part = im_trim(sv_sub(list, start, semi - start));
                    start = semi + 1;
                    if (!starts(part, "@")) continue;
                    ImSeg *sg = push_seg(&text, f, segs, textual ? MEPML_IMPORT_CITE : MEPML_IMPORT_CITE_P);
                    sg->text = str_from(sv_tail(part, 1));
                }
                i = close + 1;
                continue;
            }
        }
        if (c == '\\' && i + 1 < e && (s.ptr[i + 1] == '(' || s.ptr[i + 1] == '[')) {
            const size_t close = sv_find(s, SV(s.ptr[i + 1] == '(' ? "\\)" : "\\]"), i + 2);
            if (close != NPOS && close < e) {
                ImSeg *sg = push_seg(&text, f, segs, s.ptr[i + 1] == '(' ? MEPML_IMPORT_MATH : MEPML_IMPORT_DISPLAY_MATH);
                sg->text = str_from(sv_sub(s, i + 2, close - i - 2));
                i = close + 2;
                continue;
            }
        }
        if (c == '\\' && i + 1 < e && s.ptr[i + 1] == '\\') {
            push_seg(&text, f, segs, MEPML_IMPORT_BREAK);
            i += 2;
            continue;
        }
        if (c == '$' && i + 1 < e && !im_is_sp(s.ptr[i + 1]) && (i == b || !isalnum((unsigned char)s.ptr[i - 1]))) {
            const bool disp = s.ptr[i + 1] == '$';
            const size_t open = disp ? 2 : 1;
            const size_t close = sv_find(s, SV(disp ? "$$" : "$"), i + open);
            if (close != NPOS && close < e && close > i + open && !im_is_sp(s.ptr[close - 1])) {
                ImSeg *sg = push_seg(&text, f, segs, disp ? MEPML_IMPORT_DISPLAY_MATH : MEPML_IMPORT_MATH);
                sg->text = str_from(sv_sub(s, i + open, close - i - open));
                i = close + open;
                continue;
            }
        }
        if ((c == '^' || c == '_') && i + 1 < e && s.ptr[i + 1] == '{' && i > b && !im_is_sp(s.ptr[i - 1])) {
            const size_t close = sv_find_char(s, '}', i + 2);
            if (close != NPOS && close < e) {
                flush_text(&text, f, segs);
                org_inl_with(r, s, i + 2, close, f, c == '^' ? set_sup : set_sub, segs, depth + 1);
                i = close + 1;
                continue;
            }
        }
        // Org's emphasis rule: the body's first character is anything but
        // whitespace; the doubled marker must be followed by text; `**` and
        // `//` are left alone.
        const bool doubled_ok = (c == '=' || c == '~') && i + 2 < e && !im_is_sp(s.ptr[i + 2]) && s.ptr[i + 2] != c;
        if (strchr("*/_+=~", c) && org_pre(i > b ? s.ptr[i - 1] : 0) && i + 1 < e && !im_is_sp(s.ptr[i + 1]) &&
            (s.ptr[i + 1] != c || doubled_ok)) {
            size_t close = NPOS;
            for (size_t j = i + 1; j < e; ++j) {
                if (s.ptr[j] == c && !im_is_sp(s.ptr[j - 1]) && j > i + 1 && org_post(j + 1 < e ? s.ptr[j + 1] : 0)) {
                    close = j;
                    break;
                }
            }
            if (close != NPOS) {
                if (c == '=' || c == '~') {
                    ImSeg *sg = push_seg(&text, f, segs, MEPML_IMPORT_CODE);
                    sg->text = str_from(sv_sub(s, i + 1, close - i - 1));
                    im_fmt_copy(&sg->f, f);
                } else {
                    flush_text(&text, f, segs);
                    org_inl_with(r, s, i + 1, close, f, c == '*' ? set_b : c == '/' ? set_i : c == '_' ? set_u : set_s, segs, depth + 1);
                }
                i = close + 1;
                continue;
            }
        }
        str_push(&text, c);
        ++i;
    }
    flush_text(&text, f, segs);
    str_free(&text);
}

static void org_inl_of(OrgReader *r, StrView s, ImSegs *segs) { org_inl(r, s, 0, s.len, &(ImFmt){0}, segs, 0); }

static bool is_image_path(StrView p) {
    Str l = STR_INIT;
    im_lower(p, &l);
    static const char *const kExt[] = {".png", ".jpg", ".jpeg", ".gif", ".svg", ".bmp", ".webp"};
    bool yes = false;
    for (size_t i = 0; i < sizeof kExt / sizeof kExt[0] && !yes; i++)
        yes = l.len > strlen(kExt[i]) && sv_ends_with(sv_of(&l), SV(kExt[i]));
    str_free(&l);
    return yes;
}

static void take_caption(OrgReader *r) {
    if (!r->have_caption) return;
    im_caption(&r->out, &r->pending_caption);
    im_segs_clear(&r->pending_caption);
    r->have_caption = false;
}

static void add_block(OrgReader *r, StrView text, MepmlImportBlockKind kind) { mepml_import_add_block(&r->out, text, kind); }

static void metadata(OrgReader *r, Str *line) {
    mepml_import_add_metadata(&r->out, sv_of(line), false);
    str_free(line);
}

static void org_flush(OrgReader *r, StrList *para) {
    if (para->len == 0) return;
    Str text = STR_INIT;
    for (size_t k = 0; k < para->len; k++) {
        if (text.len > 0) str_push(&text, '\n');
        str_append(&text, im_trim(sv_of(&para->items[k])));
    }
    strlist_free(para);
    const StrView t = im_trim(sv_of(&text));
    if (starts(t, "[[") && t.len > 4 && sv_ends_with(t, SV("]]")) && sv_find(t, SV("]]"), 0) == t.len - 2) {
        StrView target = sv_sub(t, 2, t.len - 4);
        const size_t mid = sv_find(target, SV("]["), 0);
        const StrView desc = mid == NPOS ? sv_make("", 0) : sv_tail(target, mid + 2);
        if (mid != NPOS) target = sv_sub(target, 0, mid);
        if (starts(target, "file:")) target = sv_tail(target, 5);
        if (is_image_path(target) || mepml_is_video_path(target)) {
            // (A link to a video on a line of its own is what the Org export writes for \video.)
            const bool decorative = desc.len == 0 && r->have_alt && r->pending_alt.len == 0;
            mepml_import_figure(&r->out, target, desc.len == 0 ? sv_of(&r->pending_alt) : desc, !is_image_path(target), decorative);
            str_clear(&r->pending_alt);
            r->have_alt = false;
            take_caption(r);
            str_free(&text);
            return;
        }
    }
    ImSegs segs = {NULL, 0, 0};
    org_inl_of(r, sv_of(&text), &segs);
    im_paragraph(&r->out, &segs);
    im_segs_free(&segs);
    str_free(&text);
}

// `#+key: value` / `#+key value`: the key lowercased ("" for none).
static void key_of(StrView t, Str *key, Str *value) {
    str_clear(key);
    str_clear(value);
    if (!starts(t, "#+")) return;
    const size_t colon = sv_find_char(t, ':', 0);
    const size_t sp = sv_find_char(t, ' ', 0);
    if (colon == NPOS || (sp != NPOS && sp < colon)) {
        const StrView word = sub(t, 2, sp == NPOS ? NPOS : sp - 2);
        if (sp != NPOS) str_set(value, im_trim(sv_tail(t, sp)));
        im_lower(word, key);
        return;
    }
    str_set(value, im_trim(sv_tail(t, colon + 1)));
    im_lower(sv_sub(t, 2, colon - 2), key);
}

// mep's boxes: a special block of a box kind, or `box_<kind>` ("" for neither).
static StrView org_box(StrView name) {
    if (mepml_find_box_kind(name)) return name;
    if (starts(name, "box_") && mepml_is_box_kind_name(sv_tail(name, 4))) return sv_tail(name, 4);
    return sv_make("", 0);
}

static bool line_blank(const StrList *lines, size_t k) { return im_trim(sv_of(&lines->items[k])).len == 0; }

static bool lower_starts(StrView line, const char *prefix) {
    Str l = STR_INIT;
    im_lower(im_trim(line), &l);
    const bool yes = starts(sv_of(&l), prefix);
    str_free(&l);
    return yes;
}

static size_t org_results(OrgReader *r, const StrList *lines, size_t i) {
    StrList res = STRLIST_INIT;
    size_t k = i + 1;
    bool html = false;
    for (; k < lines->len; ++k) {
        const StrView tk = im_trim(sv_of(&lines->items[k]));
        Str low = STR_INIT;
        im_lower(tk, &low);
        // `:results html`: the HTML itself, in an export block.
        if (res.len == 0 && !html && sv_eq_cstr(sv_of(&low), "#+begin_export html")) {
            html = true;
            for (++k; k < lines->len && !lower_starts(sv_of(&lines->items[k]), "#+end_export"); ++k) strlist_push(&res, sv_of(&lines->items[k]));
            ++k;
            str_free(&low);
            break;
        }
        if (starts(tk, ": ") || sv_eq_cstr(tk, ":")) {
            strlist_push(&res, tk.len > 2 ? sv_tail(tk, 2) : sv_make("", 0));
        } else if (starts(sv_of(&low), "#+begin_example")) {
            for (++k; k < lines->len && !lower_starts(sv_of(&lines->items[k]), "#+end_example"); ++k) strlist_push(&res, sv_of(&lines->items[k]));
        } else if (starts(tk, "[[")) {
            // A picture among the output, kept where it was printed.
            const size_t rb = sv_find_char(tk, ']', 0);
            StrView target = sub(tk, 2, rb == NPOS ? NPOS : rb - 2);
            if (starts(target, "file:")) target = sv_tail(target, 5);
            Str line = str_from_cstr(mepml_is_video_path(target) ? "\\video(" : "\\image(");
            im_paren_esc(target, &line);
            str_push(&line, ')');
            strlist_push(&res, sv_of(&line));
            str_free(&line);
        } else {
            str_free(&low);
            break;
        }
        str_free(&low);
    }
    im_results(&r->out, &res, SV(html ? "html" : ""));
    strlist_free(&res);
    take_caption(r);
    return k - 1;
}

static void org_src(OrgReader *r, StrView value, const StrList *blk) {
    // istringstream >> lang, then getline: the rest.
    size_t a = 0;
    while (a < value.len && isspace((unsigned char)value.ptr[a])) a++;
    size_t z = a;
    while (z < value.len && !isspace((unsigned char)value.ptr[z])) z++;
    const StrView lang = sv_sub(value, a, z - a);
    const StrView rest = z < value.len ? sv_tail(value, z) : sv_make("", 0);
    StrList keys = STRLIST_INIT, values = STRLIST_INIT;
    // :key value :key2 value two
    size_t p = sv_find_char(rest, ':', 0);
    while (p != NPOS) {
        const size_t sp = sv_find_char(rest, ' ', p);
        const StrView k2 = sub(rest, p + 1, sp == NPOS ? NPOS : sp - p - 1);
        const size_t nxt = sv_find(rest, SV(" :"), p + 1);
        const StrView v = sp == NPOS || (nxt != NPOS && sp > nxt) ? sv_make("", 0) : im_trim(sub(rest, sp, nxt == NPOS ? NPOS : nxt - sp));
        if (k2.len > 0) {
            strlist_push(&keys, k2);
            strlist_push(&values, v);
        }
        p = nxt == NPOS ? NPOS : nxt + 1;
    }
    Str code = STR_INIT;
    for (size_t b = 0; b < blk->len; b++) {
        const StrView line = sv_of(&blk->items[b]);
        const StrView tb = im_trim(line);
        if (starts(tb, ",*") || starts(tb, ",#+")) {
            const size_t comma = sv_find_char(line, ',', 0);
            str_append(&code, sv_sub(line, 0, comma));
            str_append(&code, sv_tail(line, comma + 1));
        } else {
            str_append(&code, line);
        }
        str_push(&code, '\n');
    }
    im_code(&r->out, lang, &keys, &values, sv_of(&code));
    take_caption(r);
    str_free(&code);
    strlist_free(&keys);
    strlist_free(&values);
}

static bool markup_closes(const StrList *blk) {
    StrView *v = calloc(blk->len ? blk->len : 1, sizeof *v);
    for (size_t b = 0; b < blk->len; b++) v[b] = sv_of(&blk->items[b]);
    const bool yes = mepml_markup_block_close(v, blk->len, 0) == (int)blk->len - 1;
    free(v);
    return yes;
}

// A #+begin_<kind> block from line i; returns the line it ended on.
static size_t org_block(OrgReader *r, const StrList *lines, size_t i, StrView kind, StrView value, StrList *para) {
    Str end = str_from_cstr("#+end_");
    str_append(&end, kind);
    StrList blk = STRLIST_INIT;
    size_t k = i + 1;
    for (; k < lines->len && !lower_starts(sv_of(&lines->items[k]), str_cstr(&end)); ++k) strlist_push(&blk, sv_of(&lines->items[k]));
    str_free(&end);
    i = k;
    Str lv = STR_INIT;
    im_lower(im_trim(value), &lv);
    if (sv_eq_cstr(kind, "comment") && blk.len > 0 && sv_eq_cstr(im_trim(sv_of(&blk.items[0])), "mepml")) {
        // mep's own entries: mepml source.
        Str src = STR_INIT;
        for (size_t b = 1; b < blk.len; ++b) {
            if (b > 1) str_push(&src, '\n');
            str_append(&src, sv_of(&blk.items[b]));
        }
        add_block(r, sv_of(&src), MEPML_IMPORT_BLOCK_OTHER);
        str_free(&src);
    } else if (sv_eq_cstr(kind, "src")) {
        org_src(r, value, &blk);
    } else if (sv_eq_cstr(kind, "example") || sv_eq_cstr(kind, "verse")) {
        Str code = STR_INIT;
        for (size_t b = 0; b < blk.len; b++) {
            str_append(&code, sv_of(&blk.items[b]));
            str_push(&code, '\n');
        }
        im_code(&r->out, SV(""), NULL, NULL, sv_of(&code));
        str_free(&code);
    } else if (sv_eq_cstr(kind, "export") && sv_eq_cstr(sv_of(&lv), "html") && blk.len > 0 && markup_closes(&blk)) {
        // SVG, or HTML mepml reads as a block of its own: kept as it is.
        Str markup = STR_INIT;
        for (size_t b = 0; b < blk.len; b++) {
            if (markup.len > 0) str_push(&markup, '\n');
            str_append(&markup, sv_of(&blk.items[b]));
        }
        add_block(r, sv_of(&markup), MEPML_IMPORT_BLOCK_FIGURE);
        str_free(&markup);
        take_caption(r);
    } else if (sv_eq_cstr(kind, "export") || sv_eq_cstr(kind, "comment")) {
        // not document text
    } else if (sv_eq_cstr(kind, "abstract")) {
        ARRAY(ImSegs) paras = ARRAY_INIT;
        Str text = STR_INIT;
        for (size_t b = 0; b <= blk.len; b++) {
            const bool done = b == blk.len;
            if (done || im_trim(sv_of(&blk.items[b])).len == 0) {
                if (text.len > 0) {
                    ImSegs p = {NULL, 0, 0};
                    org_inl_of(r, sv_of(&text), &p);
                    array_push(&paras, p);
                }
                str_clear(&text);
            } else {
                if (text.len > 0) str_push(&text, '\n');
                str_append(&text, im_trim(sv_of(&blk.items[b])));
            }
        }
        im_abstract(&r->out, paras.items, paras.len);
        for (size_t p = 0; p < paras.len; p++) im_segs_free(&paras.items[p]);
        array_free(&paras);
        str_free(&text);
    } else if (sv_eq_cstr(kind, "center")) {
        for (size_t b = 0; b < blk.len; b++) strlist_push(para, sv_of(&blk.items[b]));
        org_flush(r, para);
    } else {
        Str text = STR_INIT;
        for (size_t b = 0; b < blk.len; b++) {
            if (text.len > 0) str_push(&text, '\n');
            str_append(&text, im_trim(sv_of(&blk.items[b])));
        }
        ImSegs segs = {NULL, 0, 0};
        org_inl_of(r, sv_of(&text), &segs);
        im_callout(&r->out, sv_eq_cstr(kind, "quote") ? SV("NOTE") : kind, &segs);
        im_segs_free(&segs);
        str_free(&text);
    }
    str_free(&lv);
    strlist_free(&blk);
    return i;
}

static bool is_bullet(StrView l, size_t k0, size_t *dd, bool *numbered) {
    const bool bullet = k0 < l.len && (l.ptr[k0] == '-' || l.ptr[k0] == '+' || (l.ptr[k0] == '*' && k0 > 0)) && k0 + 1 < l.len && l.ptr[k0 + 1] == ' ';
    size_t d = k0;
    while (d < l.len && isdigit((unsigned char)l.ptr[d])) ++d;
    *numbered = d > k0 && d < l.len && (l.ptr[d] == '.' || l.ptr[d] == ')') && d + 1 < l.len && l.ptr[d + 1] == ' ';
    *dd = d;
    return bullet;
}

static size_t first_not_space(StrView l) {
    for (size_t i = 0; i < l.len; i++)
        if (l.ptr[i] != ' ') return i;
    return NPOS;
}

static size_t org_list(OrgReader *r, const StrList *lines, size_t i) {
    ImItems items = {NULL, 0, 0};
    size_t k = i;
    while (k < lines->len && !line_blank(lines, k)) {
        const StrView lk = sv_of(&lines->items[k]);
        const size_t kk = first_not_space(lk);
        size_t dd;
        bool n2;
        const bool b2 = is_bullet(lk, kk, &dd, &n2);
        if (!b2 && !n2) {
            if (items.len == 0 || kk == 0) break;
            Str more = str_from_cstr(" ");
            str_append(&more, im_trim(lk));
            org_inl_of(r, sv_of(&more), &items.items[items.len - 1].segs);
            str_free(&more);
            ++k;
            continue;
        }
        ImItem *it = im_items_push(&items);
        it->indent = (int)kk / 2 * 2;
        it->ordered = n2;
        if (n2) {
            Str num = str_from(sv_sub(lk, kk, dd - kk));
            it->number = atoi(str_cstr(&num));
            str_free(&num);
        }
        StrView text = sub(lk, n2 ? dd + 2 : kk + 2, NPOS);
        if (starts(text, "[ ] ") || starts(text, "[X] ") || starts(text, "[x] ") || starts(text, "[-] ")) {
            it->checkbox = text.ptr[1] == ' ' ? 0 : 1;
            text = sv_tail(text, 4);
        }
        org_inl_of(r, text, &items.items[items.len - 1].segs);
        ++k;
    }
    im_list(&r->out, &items);
    im_items_free(&items);
    return k - 1;
}

static size_t org_table(OrgReader *r, const StrList *lines, size_t i) {
    ImRows rows = {NULL, 0, 0};
    int header = 0;
    size_t k = i;
    for (; k < lines->len && starts(im_trim(sv_of(&lines->items[k])), "|"); ++k) {
        const StrView row = im_trim(sv_of(&lines->items[k]));
        if (starts(row, "|-")) {
            if (header == 0 && rows.len > 0) header = (int)rows.len;
            continue;
        }
        StrView inner = sv_tail(row, 1);
        if (inner.len > 0 && inner.ptr[inner.len - 1] == '|') inner.len--;
        ImRow *cells = im_rows_push(&rows);
        // getline(ss, cell, '|')
        size_t start = 0;
        while (start < inner.len) {
            size_t bar = sv_find_char(inner, '|', start);
            if (bar == NPOS) bar = inner.len;
            org_inl_of(r, im_trim(sv_sub(inner, start, bar - start)), im_row_push(cells));
            start = bar + 1;
        }
    }
    im_table(&r->out, &rows, header, NULL, 0, NULL, sv_make(NULL, 0));
    im_rows_free(&rows);
    take_caption(r);
    return k - 1;
}

static size_t org_math(OrgReader *r, const StrList *lines, size_t i, StrView t) {
    Str tex = STR_INIT;
    const bool env = starts(t, "\\begin{");
    const char *closer = starts(t, "\\[") ? "\\]" : "$$";
    const StrView first = env ? t : sv_tail(t, 2);
    size_t k = i;
    if (env) {
        const size_t rb = sv_find_char(t, '}', 0);
        Str end = str_from_cstr("\\end{");
        str_append(&end, sub(t, 7, rb == NPOS ? NPOS : rb - 7));
        str_push(&end, '}');
        str_set(&tex, t);
        while (sv_find(sv_of(&tex), sv_of(&end), 0) == NPOS && k + 1 < lines->len) {
            str_push(&tex, '\n');
            str_append(&tex, sv_of(&lines->items[++k]));
        }
        str_free(&end);
    } else if (sv_find(first, SV(closer), 0) != NPOS) {
        str_set(&tex, sv_sub(first, 0, sv_find(first, SV(closer), 0)));
    } else {
        str_set(&tex, first);
        while (k + 1 < lines->len) {
            const StrView n = sv_of(&lines->items[++k]);
            const size_t c = sv_find(n, SV(closer), 0);
            str_push(&tex, '\n');
            if (c != NPOS) {
                str_append(&tex, sv_sub(n, 0, c));
                break;
            }
            str_append(&tex, n);
        }
    }
    mepml_import_math(&r->out, sv_of(&tex));
    take_caption(r);
    str_free(&tex);
    return k;
}

static bool upper_eq(StrView t) {
    for (size_t i = 0; i < t.len; i++)
        if ((char)toupper((unsigned char)t.ptr[i]) != t.ptr[i]) return false;
    return true;
}

static void org_read(OrgReader *r, StrView org, Str *result) {
    StrList all = STRLIST_INIT;
    im_split_lines(org, &all);
    // Footnote definitions.
    StrList lines = STRLIST_INIT;
    for (size_t k = 0; k < all.len; ++k) {
        const StrView lk = sv_of(&all.items[k]);
        if (starts(lk, "[fn:")) {
            const size_t close = sv_find_char(lk, ']', 0);
            if (close != NPOS) {
                const StrView name = sv_sub(lk, 4, close - 4);
                Str text = str_from(im_trim(sv_tail(lk, close + 1)));
                while (k + 1 < all.len && im_trim(sv_of(&all.items[k + 1])).len > 0 && !starts(sv_of(&all.items[k + 1]), "[fn:") &&
                       !starts(sv_of(&all.items[k + 1]), "*")) {
                    str_push(&text, ' ');
                    str_append(&text, im_trim(sv_of(&all.items[++k])));
                }
                footnote_put(r, name, sv_of(&text));
                str_free(&text);
                continue;
            }
        }
        strlist_push(&lines, lk);
    }
    strlist_free(&all);

    StrList para = STRLIST_INIT;
    Str key = STR_INIT, value = STR_INIT;
    int org_boxes = 0;  // boxes opened by a #+begin_definition (...) not yet closed
    for (size_t i = 0; i < lines.len; ++i) {
        const StrView l = sv_of(&lines.items[i]);
        const StrView t = im_trim(l);
        if (t.len == 0) {
            org_flush(r, &para);
            continue;
        }
        key_of(t, &key, &value);
        const StrView k = sv_of(&key), v = sv_of(&value);
        if (sv_eq_cstr(k, "title")) {
            org_flush(r, &para);
            Str line = str_from_cstr("//? Title: ");
            str_append(&line, v);
            metadata(r, &line);
            continue;
        }
        if (sv_eq_cstr(k, "author") || sv_eq_cstr(k, "date") || sv_eq_cstr(k, "email") || sv_eq_cstr(k, "subtitle")) {
            org_flush(r, &para);
            Str line = str_from_cstr("//? ");
            str_push(&line, (char)toupper((unsigned char)k.ptr[0]));
            str_append(&line, sv_tail(k, 1));
            str_append_cstr(&line, ": ");
            str_append(&line, v);
            metadata(r, &line);
            continue;
        }
        if (sv_eq_cstr(k, "caption")) {
            org_flush(r, &para);
            im_segs_clear(&r->pending_caption);
            org_inl_of(r, v, &r->pending_caption);
            r->have_caption = true;
            continue;
        }
        if (sv_eq_cstr(k, "language") || sv_eq_cstr(k, "lang")) {
            org_flush(r, &para);
            Str line = str_from_cstr("//? Lang: ");
            str_append(&line, v);
            metadata(r, &line);
            continue;
        }
        // A picture's alternative text, as Org's HTML export takes it:
        // `#+ATTR_HTML: :alt text` (up to the next :property).
        if (sv_eq_cstr(k, "attr_html")) {
            org_flush(r, &para);
            const size_t at = sv_find(v, SV(":alt"), 0);
            if (at != NPOS && (at + 4 == v.len || v.ptr[at + 4] == ' ')) {
                StrView alt = sv_tail(v, at + 4);
                const size_t next = sv_find(alt, SV(" :"), 0);
                if (next != NPOS) alt = sv_sub(alt, 0, next);
                str_set(&r->pending_alt, im_trim(alt));
                r->have_alt = true;
            }
            continue;
        }
        if (sv_eq_cstr(k, "toc")) {
            org_flush(r, &para);
            add_block(r, SV("\\toc"), MEPML_IMPORT_BLOCK_OTHER);
            continue;
        }
        if (sv_eq_cstr(k, "print_bibliography")) {
            org_flush(r, &para);
            add_block(r, SV("\\bibliography"), MEPML_IMPORT_BLOCK_OTHER);
            continue;
        }
        if (sv_eq_cstr(k, "results")) {
            org_flush(r, &para);
            i = org_results(r, &lines, i);
            continue;
        }
        // mep's boxes: special blocks whose content is read on as the
        // document's own blocks. (Org's own blocks first: `#+begin_example`
        // is a literal example, not the example box.)
        const StrView block_name = starts(k, "begin_") ? sv_tail(k, 6) : starts(k, "end_") ? sv_tail(k, 4) : sv_make("", 0);
        if (block_name.len > 0 && !mepml_is_org_block_name(block_name) && org_box(block_name).len > 0) {
            org_flush(r, &para);
            if (k.ptr[0] == 'b') {
                ImSegs segs = {NULL, 0, 0};
                org_inl_of(r, v, &segs);
                im_box_open(&r->out, org_box(block_name), &segs);
                im_segs_free(&segs);
                ++org_boxes;
            } else if (org_boxes > 0) {
                add_block(r, SV(")"), MEPML_IMPORT_BLOCK_OTHER);
                --org_boxes;
            }
            continue;
        }
        if (starts(k, "begin_")) {
            org_flush(r, &para);
            i = org_block(r, &lines, i, sv_tail(k, 6), v, &para);
            continue;
        }
        if (k.len > 0) {
            org_flush(r, &para);
            static const char *const kSkip[] = {"options", "startup", "property", "setupfile", "name", "latex_header", "html_head",
                                                "bibliography", "cite_export", "language", "todo", "tblfm"};
            bool skip = starts(k, "attr_");
            for (size_t s = 0; s < sizeof kSkip / sizeof kSkip[0]; s++) skip = skip || sv_eq_cstr(k, kSkip[s]);
            if (!skip) {
                Str line = str_from_cstr("//? ");
                str_append(&line, k);
                str_append_cstr(&line, ": ");
                str_append(&line, v);
                metadata(r, &line);
            }
            continue;
        }
        // Drawers and planning lines.
        if (sv_eq_cstr(t, ":PROPERTIES:") || sv_eq_cstr(t, ":LOGBOOK:") ||
            (t.len > 2 && t.ptr[0] == ':' && t.ptr[t.len - 1] == ':' && sv_find_char(t, ' ', 0) == NPOS && upper_eq(t))) {
            org_flush(r, &para);
            for (size_t n = i + 1; n < lines.len; ++n)
                if (sv_eq_cstr(im_trim(sv_of(&lines.items[n])), ":END:")) {
                    i = n;
                    break;
                }
            continue;
        }
        if (starts(t, "SCHEDULED:") || starts(t, "DEADLINE:") || starts(t, "CLOSED:")) continue;
        // Comments.
        if (sv_eq_cstr(t, "#") || starts(t, "# ")) {
            org_flush(r, &para);
            Str text = STR_INIT;
            size_t n = i;
            for (; n < lines.len && (sv_eq_cstr(im_trim(sv_of(&lines.items[n])), "#") || starts(im_trim(sv_of(&lines.items[n])), "# ")); ++n) {
                const StrView tn = im_trim(sv_of(&lines.items[n]));
                if (text.len > 0) str_push(&text, '\n');
                if (tn.len > 2) str_append(&text, sv_tail(tn, 2));
            }
            i = n - 1;
            // mep's own marker: the References headline and list that follow
            // are \bibliography.
            if (sv_eq_cstr(sv_of(&text), "mepml:bibliography")) {
                add_block(r, SV("\\bibliography"), MEPML_IMPORT_BLOCK_OTHER);
                size_t m = n;
                if (m < lines.len && starts(sv_of(&lines.items[m]), "* ")) ++m;
                while (m < lines.len && !line_blank(&lines, m)) ++m;
                i = m - 1;
            } else {
                mepml_import_comment(&r->out, sv_of(&text));
            }
            str_free(&text);
            continue;
        }
        // Headlines.
        if (l.ptr[0] == '*') {
            size_t n = 0;
            while (n < l.len && l.ptr[n] == '*') ++n;
            if (n < l.len && l.ptr[n] == ' ') {
                org_flush(r, &para);
                StrView title = im_trim(sv_tail(l, n));
                static const char *const kKw[] = {"TODO ", "DONE ", "NEXT ", "WAITING ", "CANCELLED "};
                for (size_t w = 0; w < sizeof kKw / sizeof kKw[0]; w++)
                    if (starts(title, kKw[w])) title = sv_tail(title, strlen(kKw[w]));
                if (starts(title, "[#") && title.len > 4 && title.ptr[3] == ']') title = im_trim(sv_tail(title, 4));
                // Trailing :tags:
                const size_t sp = sv_rfind_char(title, ' ');
                if (sp != NPOS && title.len > sp + 2 && title.ptr[sp + 1] == ':' && title.ptr[title.len - 1] == ':') title = im_trim(sv_sub(title, 0, sp));
                if (sv_eq_cstr(title, "Footnotes")) continue;
                ImSegs segs = {NULL, 0, 0};
                org_inl_of(r, title, &segs);
                im_heading(&r->out, (int)n, &segs);
                im_segs_free(&segs);
                continue;
            }
        }
        // Tables.
        if (t.ptr[0] == '|') {
            org_flush(r, &para);
            i = org_table(r, &lines, i);
            continue;
        }
        // Display maths.
        if (starts(t, "\\[") || starts(t, "$$") || starts(t, "\\begin{")) {
            org_flush(r, &para);
            i = org_math(r, &lines, i, t);
            continue;
        }
        // Fixed-width lines.
        if (starts(t, ": ") || sv_eq_cstr(t, ":")) {
            org_flush(r, &para);
            Str code = STR_INIT;
            size_t n = i;
            for (; n < lines.len && (starts(im_trim(sv_of(&lines.items[n])), ": ") || sv_eq_cstr(im_trim(sv_of(&lines.items[n])), ":")); ++n) {
                const StrView tn = im_trim(sv_of(&lines.items[n]));
                if (tn.len > 2) str_append(&code, sv_tail(tn, 2));
                str_push(&code, '\n');
            }
            i = n - 1;
            im_code(&r->out, SV(""), NULL, NULL, sv_of(&code));
            str_free(&code);
            continue;
        }
        bool dashes = t.len >= 5;
        for (size_t c = 0; c < t.len && dashes; c++) dashes = t.ptr[c] == '-';
        if (dashes) {
            org_flush(r, &para);
            add_block(r, SV("---"), MEPML_IMPORT_BLOCK_OTHER);
            continue;
        }
        // Lists (a `*` bullet needs indentation, or it is a headline).
        {
            const size_t k0 = first_not_space(l);
            size_t d;
            bool numbered;
            const bool bullet = is_bullet(l, k0, &d, &numbered);
            if (para.len == 0 && (bullet || numbered)) {
                i = org_list(r, &lines, i);
                continue;
            }
        }
        strlist_push(&para, l);
    }
    org_flush(r, &para);
    strlist_free(&para);
    strlist_free(&lines);
    str_free(&key);
    str_free(&value);
    mepml_import_assemble(&r->out, result);
}

void mepml_from_org(StrView org, Str *out) {
    Str text = STR_INIT;
    mepml_convert_strip_notice(org, &text);
    OrgReader r;
    memset(&r, 0, sizeof r);
    org_read(&r, sv_of(&text), out);
    for (size_t i = 0; i < r.footnotes.len; i++) {
        str_free(&r.footnotes.items[i].name);
        str_free(&r.footnotes.items[i].text);
    }
    array_free(&r.footnotes);
    im_segs_free(&r.pending_caption);
    str_free(&r.pending_alt);
    mepml_import_output_free(&r.out);
    str_free(&text);
}
