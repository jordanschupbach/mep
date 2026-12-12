// Style sheets in exports, and the generated content (table of contents,
// bibliography, captions) the editor draws: part of mepml_doc.h's
// implementation (C_MIGRATION_PLAN.md: was mepml_doc.cpp).

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/str.h"
#include "mepml_doc.h"
#include "mepml_doc_internal.h"

static StrView sv_str(const Str *s) { return sv_make(str_cstr(s), s->len); }

// ---------------------------------------------------------------------------
// Style sheets in exports

void mepml_user_style_sheet_path(Str *out) {
    Str config = STR_INIT;
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg) {
        str_append_cstr(&config, xdg);
    } else {
        const char *home = getenv("HOME");
        if (home && *home) {
            str_append_cstr(&config, home);
            str_append_cstr(&config, "/.config");
        }
    }
    if (config.len) {
        str_append(out, sv_str(&config));
        str_append_cstr(out, "/mep/mepml.mepss");
    }
    str_free(&config);
}

static void load_sheet(MepmlDocument *doc, StrView path, const MepmlReader *read) {
    StrList lines = STRLIST_INIT;
    if (path.len == 0 || !read || !read->fn || !read->fn(read->ctx, path, &lines)) {
        strlist_free(&lines);
        return;
    }
    Str text = STR_INIT;
    for (size_t i = 0; i < lines.len; i++) {
        str_append(&text, sv_str(&lines.items[i]));
        str_push(&text, '\n');
    }
    const MepmlSheet *sheet = mepml_style_parse(sv_str(&text), path);
    array_push(&doc->sheets, sheet);
    str_free(&text);
    strlist_free(&lines);
}

void mepml_load_style_sheets(MepmlDocument *doc, StrView file, const MepmlReader *read) {
    for (size_t i = 0; i < doc->sheets.len; i++) mepml_sheet_release(doc->sheets.items[i]);
    doc->sheets.len = 0;
    Str user = STR_INIT;
    mepml_user_style_sheet_path(&user);
    load_sheet(doc, sv_str(&user), read);
    str_free(&user);
    for (size_t i = 0; i < doc->styles.len; i++) {
        const MepmlStyleRef *ref = &doc->styles.items[i];
        Str path = STR_INIT;
        mepml_resolve_path(ref->base.len == 0 ? file : sv_str(&ref->base), sv_str(&ref->path), &path);
        load_sheet(doc, sv_str(&path), read);
        str_free(&path);
    }
}

void mepml_inline_style_sheets(const MepmlDocument *doc, StrList *out) {
    for (size_t i = 0; i < doc->blocks.len; i++) {
        const MepmlBlock *b = &doc->blocks.items[i];
        if (b->kind == MEPML_BLOCK_RAW && mepml__lower_eq(mepml__trim(sv_str(&b->lang)), "style") &&
            mepml__trim(sv_str(&b->code)).len != 0)
            strlist_push(out, sv_str(&b->code));
    }
}

static bool strlist_has(const StrList *l, StrView s) {
    for (size_t i = 0; i < l->len; i++)
        if (sv_eq(sv_str(&l->items[i]), s)) return true;
    return false;
}

static void class_walk(const MepmlInlines *ins, StrList *out) {
    for (size_t i = 0; i < ins->len; i++) {
        const MepmlInline *x = &ins->items[i];
        if (x->kind == MEPML_INLINE_CLASS && mepml_is_box_kind_name(sv_str(&x->arg)) && !strlist_has(out, sv_str(&x->arg)))
            strlist_push(out, sv_str(&x->arg));
        class_walk(&x->children, out);
    }
}

void mepml_class_names(const MepmlDocument *doc, StrList *out) {
    StrList found = STRLIST_INIT;
    for (size_t i = 0; i < doc->blocks.len; i++) {
        const MepmlBlock *b = &doc->blocks.items[i];
        class_walk(&b->inlines, &found);
        class_walk(&b->caption_inlines, &found);
        for (size_t k = 0; k < b->items.len; k++) class_walk(&b->items.items[k].content, &found);
        for (size_t r = 0; r < b->rows.len; r++)
            for (size_t c = 0; c < b->rows.items[r].len; c++) class_walk(&b->rows.items[r].items[c].content, &found);
    }
    for (size_t i = 0; i < found.len; i++) strlist_push(out, sv_str(&found.items[i]));
    strlist_free(&found);
}

void mepml_export_media(const MepmlDocument *doc, StrList *out) {
    StrList tags = STRLIST_INIT;
    for (size_t i = 0; i < doc->export_tags.len; i++) strlist_push(&tags, sv_str(&doc->export_tags.items[i]));
    if (tags.len == 0) strlist_push_cstr(&tags, "html");
    if (strlist_has(&tags, SV_LIT("html")))
        strlist_push_cstr(&tags, "screen");
    else if (strlist_has(&tags, SV_LIT("tex")) || strlist_has(&tags, SV_LIT("docx")) || strlist_has(&tags, SV_LIT("odt")) ||
             strlist_has(&tags, SV_LIT("rtf")))
        strlist_push_cstr(&tags, "print");
    for (size_t i = 0; i < tags.len; i++) strlist_push(out, sv_str(&tags.items[i]));
    strlist_free(&tags);
}

// The two cascades an export compares: mep's built-in look alone, and
// with the sheets the document is exported with over it.
typedef struct ExportCascades {
    MepmlCascade base, full;
} ExportCascades;

static void export_cascades_init(ExportCascades *cs, const MepmlDocument *doc) {
    mepml_cascade_init(&cs->base);
    mepml_cascade_init(&cs->full);
    const MepmlSheet *builtin = mepml_style_default_sheet();
    mepml_cascade_add_sheet(&cs->base, builtin);
    mepml_cascade_add_sheet(&cs->full, builtin);
    for (size_t i = 0; i < doc->sheets.len; i++) mepml_cascade_add_sheet(&cs->full, doc->sheets.items[i]);
    StrList media = STRLIST_INIT;
    mepml_export_media(doc, &media);
    for (size_t i = 0; i < media.len; i++) {
        strlist_push(&cs->base.media, sv_str(&media.items[i]));
        strlist_push(&cs->full.media, sv_str(&media.items[i]));
    }
    strlist_free(&media);
}

static void export_cascades_free(ExportCascades *cs) {
    mepml_cascade_free(&cs->base);
    mepml_cascade_free(&cs->full);
}

// The style of the last of `chain`, each element inside the one before.
// *st is initialized here.
static void cascade_of(const MepmlCascade *c, const MepmlElement *const *chain, size_t n, MepmlComputed *st) {
    mepml_computed_init(st);
    for (size_t i = 1; i <= n; i++) {
        MepmlComputed next;
        mepml_cascade_compute(c, chain, i, st, &next);
        mepml_computed_free(st);
        *st = next;
    }
}

static void hex_of(uint32_t rgb, Str *out) {
    char buf[16];
    snprintf(buf, sizeof(buf), "#%06x", (unsigned)(rgb & 0xffffffu));
    str_append_cstr(out, buf);
}

// A sheet colour as an export writes it: a theme() colour is its fallback
// (an export has no colour scheme), and one with neither is "".
static void export_hex(const MepmlColor *c, Str *out) {
    if (c->kind == MEPML_COLOR_RGB || (c->kind == MEPML_COLOR_THEME && c->has_fallback)) hex_of(c->rgb, out);
}
static bool export_hex_empty(const MepmlColor *c) {
    return !(c->kind == MEPML_COLOR_RGB || (c->kind == MEPML_COLOR_THEME && c->has_fallback));
}

static float clampf(float v, float lo, float hi) { return v < lo ? lo : hi < v ? hi : v; }
static double clampd(double v, double lo, double hi) { return v < lo ? lo : hi < v ? hi : v; }

// The same over white paper: a fade() blended, nothing at all white.
static void export_hex_on_paper(const MepmlColor *c, Str *out) {
    if (export_hex_empty(c)) {
        str_append_cstr(out, "#ffffff");
        return;
    }
    const float a = clampf(c->alpha, 0.0f, 1.0f);
    uint32_t v_out = 0;
    for (int shift = 16; shift >= 0; shift -= 8) {
        const float v = (float)((c->rgb >> shift) & 0xffu);
        v_out |= (uint32_t)lroundf(v * a + 255.0f * (1.0f - a)) << shift;
    }
    hex_of(v_out, out);
}

void mepml_export_box_look(const MepmlDocument *doc, StrView kind, MepmlBoxLook *out) {
    const MepmlBoxKind *k = mepml_find_box_kind(kind);
    str_clear(&out->label);
    mepml_box_label(kind, &out->label);
    str_set(&out->color, sv_from_cstr(k ? k->color : "#2c7fb8"));
    str_set(&out->tint, sv_from_cstr(k ? k->tint : "#eef5fb"));
    str_set(&out->end, sv_from_cstr(sv_eq_cstr(kind, "proof") ? "∎" : ""));
    if (doc->sheets.len == 0) return;
    // Only what the sheets change: the rest stays exactly the built-in look.
    ExportCascades cs;
    export_cascades_init(&cs, doc);
    MepmlElement root, box, label, end;
    mepml_element_make(&root, SV_LIT("document"));
    mepml_element_make_attr(&box, SV_LIT("box"), SV_LIT("kind"), kind);
    mepml_element_part(&box, SV_LIT("label"), &label);
    mepml_element_part(&box, SV_LIT("end"), &end);
    const MepmlElement *cb[2] = {&root, &box};
    const MepmlElement *cl[3] = {&root, &box, &label};
    const MepmlElement *ce[3] = {&root, &box, &end};
    MepmlComputed fb, bb, fl, bl, fe, be;
    cascade_of(&cs.full, cb, 2, &fb);
    cascade_of(&cs.base, cb, 2, &bb);
    cascade_of(&cs.full, cl, 3, &fl);
    cascade_of(&cs.base, cl, 3, &bl);
    cascade_of(&cs.full, ce, 3, &fe);
    cascade_of(&cs.base, ce, 3, &be);
    if (fl.has_content && !sv_eq(sv_str(&fl.content), sv_str(&bl.content))) {
        str_clear(&out->label);
        mepml_style_expand_content(sv_str(&fl.content), SV_LIT(""), kind, SV_LIT(""), &out->label);
    }
    if (!mepml_color_equal(&fl.color, &bl.color) && !export_hex_empty(&fl.color)) {
        str_clear(&out->color);
        export_hex(&fl.color, &out->color);
    }
    if (!mepml_color_equal(&fb.background, &bb.background)) {
        str_clear(&out->tint);
        export_hex_on_paper(&fb.background, &out->tint);
    }
    if (fe.has_content != be.has_content || !sv_eq(sv_str(&fe.content), sv_str(&be.content))) {
        if (fe.has_content) str_set(&out->end, sv_str(&fe.content));
        else str_clear(&out->end);
    }
    mepml_computed_free(&fb);
    mepml_computed_free(&bb);
    mepml_computed_free(&fl);
    mepml_computed_free(&bl);
    mepml_computed_free(&fe);
    mepml_computed_free(&be);
    mepml_element_free(&root);
    mepml_element_free(&box);
    mepml_element_free(&label);
    mepml_element_free(&end);
    export_cascades_free(&cs);
}

void mepml_export_class_look(const MepmlDocument *doc, StrView name, MepmlClassLook *out) {
    if (doc->sheets.len == 0) return;
    ExportCascades cs;
    export_cascades_init(&cs, doc);
    MepmlElement d, p, s;
    mepml_element_make(&d, SV_LIT("document"));
    mepml_element_make(&p, SV_LIT("paragraph"));
    mepml_element_make_attr(&s, SV_LIT("span"), SV_LIT("class"), name);
    const MepmlElement *chain[3] = {&d, &p, &s};
    MepmlComputed st;
    cascade_of(&cs.full, chain, 3, &st);
    if (st.has_color) export_hex(&st.color, &out->color);
    out->bold = st.bold;
    out->italic = st.italic;
    mepml_computed_free(&st);
    mepml_element_free(&d);
    mepml_element_free(&p);
    mepml_element_free(&s);
    export_cascades_free(&cs);
}

void mepml_export_look_for(const MepmlDocument *doc, const MepmlElement *chain, size_t n, MepmlExportTextLook *out) {
    ExportCascades cs;
    export_cascades_init(&cs, doc);
    MepmlElement d;
    mepml_element_make(&d, SV_LIT("document"));
    const MepmlElement **full = xmalloc((n + 1) * sizeof *full);
    full[0] = &d;
    for (size_t i = 0; i < n; i++) full[i + 1] = &chain[i];
    MepmlComputed st;
    cascade_of(&cs.full, full, n + 1, &st);
    if (st.has_color) export_hex(&st.color, &out->color);
    out->bold = st.bold;
    out->italic = st.italic;
    out->underline = st.underline;
    out->font_size = st.font_size;
    mepml_computed_free(&st);
    free(full);
    mepml_element_free(&d);
    export_cascades_free(&cs);
}

// The styler's memo of the changes it has worked out, by the chain's key.
typedef struct KnownChange {
    Str color;
    int bold, italic;
} KnownChange;

struct MepmlExportTextStyler {
    bool active;
    ExportCascades cascades;
    MepmlElements chain;
    StrMap known;  // key -> KnownChange
};

MepmlExportTextStyler *mepml_export_text_styler_new(const MepmlDocument *doc) {
    MepmlExportTextStyler *s = xcalloc(1, sizeof *s);
    s->active = doc->sheets.len != 0;
    if (s->active) {
        export_cascades_init(&s->cascades, doc);
        strmap_init(&s->known, sizeof(KnownChange));
    }
    return s;
}

static void styler_clear_chain(MepmlExportTextStyler *s) {
    for (size_t i = 0; i < s->chain.len; i++) mepml_element_free(&s->chain.items[i]);
    s->chain.len = 0;
}

void mepml_export_text_styler_free(MepmlExportTextStyler *s) {
    if (!s) return;
    if (s->active) {
        export_cascades_free(&s->cascades);
        for (size_t i = 0; i < strmap_len(&s->known); i++) str_free(&((KnownChange *)strmap_value_at(&s->known, i))->color);
        strmap_free(&s->known);
    }
    mepml_elements_free(&s->chain);
    free(s);
}

bool mepml_export_text_styler_active(const MepmlExportTextStyler *s) { return s && s->active; }

static void styler_here(MepmlExportTextStyler *s, MepmlStyleChange *ch) {
    if (s->chain.len < 2) return;
    Str key = STR_INIT;
    for (size_t i = 0; i < s->chain.len; i++) {
        const MepmlElement *e = &s->chain.items[i];
        str_append(&key, sv_str(&e->name));
        for (size_t k = 0; k < e->attrs.len; k++) {
            str_push(&key, '[');
            str_append(&key, sv_str(&e->attrs.items[k].name));
            str_push(&key, '=');
            str_append(&key, sv_str(&e->attrs.items[k].value));
            str_push(&key, ']');
        }
        str_push(&key, '>');
    }
    const KnownChange *known = strmap_get(&s->known, sv_str(&key));
    if (known) {
        str_set(&ch->color, sv_str(&known->color));
        ch->bold = known->bold;
        ch->italic = known->italic;
        str_free(&key);
        return;
    }
    const size_t n = s->chain.len;
    const MepmlElement **path = xmalloc(n * sizeof *path);
    for (size_t i = 0; i < n; i++) path[i] = &s->chain.items[i];
    MepmlComputed full, base, up;
    cascade_of(&s->cascades.full, path, n, &full);
    cascade_of(&s->cascades.base, path, n, &base);
    cascade_of(&s->cascades.full, path, n - 1, &up);
    Str fc = STR_INIT, bc = STR_INIT, uc = STR_INIT;
    if (full.has_color) export_hex(&full.color, &fc);
    if (base.has_color) export_hex(&base.color, &bc);
    if (up.has_color) export_hex(&up.color, &uc);
    if (!sv_eq(sv_str(&fc), sv_str(&bc)) && !sv_eq(sv_str(&fc), sv_str(&uc)) && fc.len != 0)
        str_set(&ch->color, sv_tail(sv_str(&fc), 1));
    if (full.bold != base.bold && full.bold != up.bold) ch->bold = full.bold ? 1 : 0;
    if (full.italic != base.italic && full.italic != up.italic) ch->italic = full.italic ? 1 : 0;
    KnownChange *slot = strmap_put(&s->known, sv_str(&key), NULL);
    slot->color = str_from(sv_str(&ch->color));
    slot->bold = ch->bold;
    slot->italic = ch->italic;
    str_free(&fc);
    str_free(&bc);
    str_free(&uc);
    mepml_computed_free(&full);
    mepml_computed_free(&base);
    mepml_computed_free(&up);
    free(path);
    str_free(&key);
}

void mepml_export_text_styler_for_block(MepmlExportTextStyler *s, const MepmlBlock *b, MepmlStyleChange *out) {
    if (!s->active) return;
    styler_clear_chain(s);
    MepmlElement *d = array_push_zeroed(&s->chain, 1);
    mepml_element_make(d, SV_LIT("document"));
    MepmlElement *e = array_push_zeroed(&s->chain, 1);
    mepml_element_for_block(b, e);
    styler_here(s, out);
}

void mepml_export_text_styler_enter(MepmlExportTextStyler *s, const MepmlInline *x, MepmlStyleChange *out) {
    if (!s->active) return;
    if (s->chain.len == 0) {
        MepmlElement *d = array_push_zeroed(&s->chain, 1);
        mepml_element_make(d, SV_LIT("document"));
        MepmlElement *p = array_push_zeroed(&s->chain, 1);
        mepml_element_make(p, SV_LIT("paragraph"));
    }
    MepmlElement *e = array_push_zeroed(&s->chain, 1);
    mepml_element_for_inline(x, e);
    styler_here(s, out);
}

void mepml_export_text_styler_leave(MepmlExportTextStyler *s) {
    if (s->active && s->chain.len > 2) mepml_element_free(&s->chain.items[--s->chain.len]);
}

// --- The sheets as CSS.

static StrView css_trim(StrView s) {
    size_t a = 0, z = s.len;
    while (a < z && (s.ptr[a] == ' ' || s.ptr[a] == '\t')) ++a;
    while (z > a && (s.ptr[z - 1] == ' ' || s.ptr[z - 1] == '\t')) --z;
    return sv_make(s.ptr + a, z - a);
}

// `name(` ... `)` spanning all of `text`: what is inside the parentheses.
static bool css_call(StrView text, const char *name, StrView *inside) {
    const size_t head = strlen(name) + 1;
    if (text.len <= head || memcmp(text.ptr, name, head - 1) != 0 || text.ptr[head - 1] != '(' || text.ptr[text.len - 1] != ')')
        return false;
    int depth = 0;
    for (size_t i = head - 1; i < text.len; ++i) {
        if (text.ptr[i] == '(') ++depth;
        else if (text.ptr[i] == ')' && --depth == 0 && i + 1 != text.len) return false;
    }
    *inside = sv_make(text.ptr + head, text.len - head - 1);
    return true;
}

// The top-level comma of `text` (outside parentheses), SV_NPOS for none.
static size_t css_comma(StrView text) {
    int depth = 0;
    for (size_t i = 0; i < text.len; ++i) {
        if (text.ptr[i] == '(') ++depth;
        else if (text.ptr[i] == ')') --depth;
        else if (text.ptr[i] == ',' && depth == 0) return i;
    }
    return SV_NPOS;
}

static bool sv_eq_lit(StrView a, const char *b) { return sv_eq(a, sv_from_cstr(b)); }

// A sheet's colour value as CSS: theme() is its fallback, fade() a
// color-mix with nothing, var() itself. False for a colour CSS has no
// way to say (a theme() without a fallback). *out is replaced only on
// success.
static bool css_color(StrView value_in, Str *out) {
    const StrView value = css_trim(value_in);
    Str low = STR_INIT;
    mepml__lower(value, &low);
    StrView inside;
    bool ok = false;
    if (sv_eq_lit(sv_str(&low), "none") || sv_eq_lit(sv_str(&low), "transparent")) {
        str_set(out, SV_LIT("transparent"));
        ok = true;
    } else if (sv_eq_lit(sv_str(&low), "inherit") || sv_eq_lit(sv_str(&low), "initial")) {
        str_set(out, sv_str(&low));
        ok = true;
    } else if (css_call(value, "theme", &inside)) {
        const size_t comma = css_comma(inside);
        ok = comma != SV_NPOS && css_color(sv_tail(inside, comma + 1), out);
    } else if (css_call(value, "fade", &inside)) {
        const size_t comma = css_comma(inside);
        Str colour = STR_INIT;
        if (comma != SV_NPOS && css_color(sv_sub(inside, 0, comma), &colour)) {
            Str num = str_from(css_trim(sv_tail(inside, comma + 1)));  // (NUL-terminated, as c_str())
            const double a = clampd(atof(str_cstr(&num)), 0.0, 1.0);
            str_free(&num);
            // A literal colour fades to rgba(), which every CSS engine draws
            // (mep's own browser pane included); a var() needs color-mix.
            MepmlColor lit;
            mepml_color_init(&lit);
            if (colour.len == 7 && colour.ptr[0] == '#' && mepml_style_parse_color_value(sv_str(&colour), &lit) &&
                lit.kind == MEPML_COLOR_RGB) {
                char buf[64];
                snprintf(buf, sizeof(buf), "rgba(%u, %u, %u, %.3g)", (unsigned)((lit.rgb >> 16) & 0xffu),
                         (unsigned)((lit.rgb >> 8) & 0xffu), (unsigned)(lit.rgb & 0xffu), a);
                str_set(out, sv_from_cstr(buf));
            } else {
                char pct[32];
                snprintf(pct, sizeof(pct), "%g", a * 100.0);
                Str o = STR_INIT;
                str_append_cstr(&o, "color-mix(in srgb, ");
                str_append(&o, sv_str(&colour));
                str_push(&o, ' ');
                str_append_cstr(&o, pct);
                str_append_cstr(&o, "%, transparent)");
                str_set(out, sv_str(&o));
                str_free(&o);
            }
            mepml_color_free(&lit);
            ok = true;
        }
        str_free(&colour);
    } else if (css_call(value, "var", &inside)) {
        const size_t comma = css_comma(inside);
        Str fallback = STR_INIT;
        if (comma == SV_NPOS || css_color(sv_tail(inside, comma + 1), &fallback)) {
            Str o = STR_INIT;
            str_append_cstr(&o, "var(");
            str_append(&o, css_trim(comma == SV_NPOS ? inside : sv_sub(inside, 0, comma)));
            if (comma != SV_NPOS) {
                str_append_cstr(&o, ", ");
                str_append(&o, sv_str(&fallback));
            }
            str_push(&o, ')');
            str_set(out, sv_str(&o));
            str_free(&o);
            ok = true;
        }
        str_free(&fallback);
    } else {
        MepmlColor c;
        mepml_color_init(&c);
        if (mepml_style_parse_color_value(value, &c) && c.kind == MEPML_COLOR_RGB) {
            if (c.alpha == 1.0f) {
                str_clear(out);
                hex_of(c.rgb, out);
                // The page's own palette is custom properties, so a reader's dark
                // theme (<html data-theme="dark">) can swap it: a sheet colour that
                // is one of those (the default sheet's fallbacks are) is written
                // as the property, and follows the theme too.
                static const char *const kPalette[][2] = {
                    {"#1f2328", "var(--fg)"},   {"#59636e", "var(--muted)"},   {"#0b5cad", "var(--link)"},
                    {"#d1d9e0", "var(--rule)"}, {"#c62828", "var(--missing)"}, {"#2f7d32", "var(--ins)"},
                    {"#fff3a3", "var(--mark)"},
                };
                for (size_t k = 0; k < sizeof kPalette / sizeof kPalette[0]; k++)
                    if (sv_eq_lit(sv_str(out), kPalette[k][0])) str_set(out, sv_from_cstr(kPalette[k][1]));
            } else {
                char buf[64];
                snprintf(buf, sizeof(buf), "rgba(%u, %u, %u, %.3g)", (unsigned)((c.rgb >> 16) & 0xffu),
                         (unsigned)((c.rgb >> 8) & 0xffu), (unsigned)(c.rgb & 0xffu), (double)c.alpha);
                str_set(out, sv_from_cstr(buf));
            }
            ok = true;
        }
        mepml_color_free(&c);
    }
    str_free(&low);
    return ok;
}

// What a sheet's selector selects in mepml_to_html's markup, as a CSS
// selector. False when the page has nothing for it (a `::markup`, a
// `:state`, an element the export leaves out).
typedef struct CssTarget {
    Str selector;
    bool pseudo;  // ends in a pseudo-element (which can take `content`)
    bool marker;  // ... a list marker's
    bool box;     // the subject is a box (or a callout) itself
    bool rule;    // ... a rule, drawn as a border
    bool table;   // ... a table: its `background` is the hue of its header and stripes
    bool chip;    // ... a kind chip (a code block's language): a `background` makes it a chip
} CssTarget;

// The attributes of a compound this element understands, taken as it goes.
typedef struct CssAttr {
    StrView name;
    StrView value;  // "\x01": present, any value
    bool taken;
} CssAttr;
typedef struct CssAttrs {
    CssAttr *items;
    size_t len;
    size_t cap;
} CssAttrs;

static bool css_take(CssAttrs *attrs, const char *name, Str *value) {
    for (size_t i = 0; i < attrs->len; i++) {
        if (!attrs->items[i].taken && sv_eq_lit(attrs->items[i].name, name)) {
            str_set(value, attrs->items[i].value);
            attrs->items[i].taken = true;
            return true;
        }
    }
    return false;
}

static bool css_name_ok(StrView v) {
    if (v.len == 0) return false;
    for (size_t i = 0; i < v.len; i++) {
        const char ch = v.ptr[i];
        if (!(isalnum((unsigned char)ch) || ch == '-' || ch == '_')) return false;
    }
    return true;
}

static bool css_selector_for_(const MepmlSelector *sel, CssTarget *out, Str *css, Str *one, Str *v, Str *tail, CssAttrs *attrs) {
    for (size_t i = 0; i < sel->compounds.len; ++i) {
        const MepmlCompound *c = &sel->compounds.items[i];
        const bool subject = i + 1 == sel->compounds.len;
        const StrView part = subject ? sv_str(&sel->part) : SV_LIT("");
        attrs->len = 0;
        for (size_t k = 0; k < c->attrs.len; k++) {
            const MepmlAttrSelector *a = &c->attrs.items[k];
            if (a->name.len != 0 && a->name.ptr[0] == ':') return false;  // a state: an export has none
            for (size_t j = 0; j < attrs->len; j++)
                if (sv_eq(attrs->items[j].name, sv_str(&a->name))) return false;
            CssAttr ca = {sv_str(&a->name), a->has_value ? sv_str(&a->value) : SV_LIT("\x01"), false};
            array_push(attrs, ca);
        }
        str_clear(one);
        str_clear(v);
        str_clear(tail);
        const StrView n = sv_str(&c->name);
        if (n.len == 0) str_set(one, SV_LIT("*"));
        else if (sv_eq_lit(n, "document")) str_set(one, SV_LIT("body"));
        else if (sv_eq_lit(n, "heading")) {
            // (A deck's slide titles are its slides' first headings, set as
            // <h2 class="slide-title"> whatever their level: level 1's.)
            if (css_take(attrs, "level", v)) {
                if (v->len != 1 || v->ptr[0] < '1' || v->ptr[0] > '6') return false;
                // (The deck's title page has the document's title in an <h1>.)
                if (sv_eq_lit(sv_str(v), "1")) {
                    str_set(one, SV_LIT(":is(h1:not(.title), h2.slide-title):not(.title-slide > h1)"));
                } else {
                    str_set(one, SV_LIT("h"));
                    str_append(one, sv_str(v));
                    str_append_cstr(one, ":not(.title):not(.slide-title)");
                }
            } else {
                str_set(one, SV_LIT(":is(h1, h2, h3, h4, h5, h6):not(.title):not(.title-slide > h1)"));
            }
        } else if (sv_eq_lit(n, "paragraph")) str_set(one, SV_LIT("p"));
        else if (sv_eq_lit(n, "span")) str_set(one, SV_LIT("span"));
        else if (sv_eq_lit(n, "bold")) str_set(one, SV_LIT("strong"));
        else if (sv_eq_lit(n, "italic")) str_set(one, SV_LIT("em"));
        else if (sv_eq_lit(n, "underline")) str_set(one, SV_LIT("u"));
        else if (sv_eq_lit(n, "superscript")) str_set(one, SV_LIT("sup:not(.fnref)"));
        else if (sv_eq_lit(n, "subscript")) str_set(one, SV_LIT("sub"));
        else if (sv_eq_lit(n, "small")) str_set(one, SV_LIT("small"));
        else if (sv_eq_lit(n, "big")) str_set(one, SV_LIT(".big"));
        else if (sv_eq_lit(n, "mono")) str_set(one, SV_LIT(".mono"));
        else if (sv_eq_lit(n, "highlight")) str_set(one, SV_LIT("mark"));
        else if (sv_eq_lit(n, "strike")) str_set(one, SV_LIT("s"));
        else if (sv_eq_lit(n, "insert")) str_set(one, SV_LIT("ins"));
        else if (sv_eq_lit(n, "delete")) str_set(one, SV_LIT("del"));
        else if (sv_eq_lit(n, "verbatim")) str_set(one, SV_LIT(":not(pre) > code"));
        else if (sv_eq_lit(n, "link")) str_set(one, SV_LIT("a:not(.cite)"));
        else if (sv_eq_lit(n, "cite")) str_set(one, css_take(attrs, "missing", v) ? SV_LIT(".cite-missing") : SV_LIT("a.cite"));
        else if (sv_eq_lit(n, "footnote")) str_set(one, SV_LIT(".footnotes li"));
        else if (sv_eq_lit(n, "math")) str_set(one, SV_LIT("mjx-container"));
        else if (sv_eq_lit(n, "math-block")) str_set(one, SV_LIT(".math-display"));
        else if (sv_eq_lit(n, "callout")) {
            str_set(one, SV_LIT(".callout"));
            if (css_take(attrs, "kind", v)) {
                if (!css_name_ok(sv_str(v))) return false;
                str_set(one, SV_LIT(".callout-"));
                str_append(one, sv_str(v));
            }
            if (sv_eq_lit(part, "label")) str_set(tail, SV_LIT(" .callout-title"));
            if (subject && part.len == 0) out->box = true;  // (its accent is the page's `--c` too)
        } else if (sv_eq_lit(n, "abstract")) {
            str_set(one, SV_LIT(".abstract"));
            if (sv_eq_lit(part, "label")) str_set(tail, SV_LIT(" .abstract-title"));
        } else if (sv_eq_lit(n, "slide")) {
            str_set(one, SV_LIT("section.slide"));
            if (css_take(attrs, "number", v)) {
                if (!css_name_ok(sv_str(v))) return false;
                str_set(one, SV_LIT("#slide-"));
                str_append(one, sv_str(v));
            }
            if (css_take(attrs, "title", v)) str_append_cstr(one, ".title-slide");  // the title page
            if (sv_eq_lit(part, "title")) str_set(tail, SV_LIT(" .slide-title"));
        } else if (sv_eq_lit(n, "box")) {
            str_set(one, SV_LIT(".mbox"));
            if (css_take(attrs, "kind", v)) {
                if (!css_name_ok(sv_str(v))) return false;
                str_set(one, SV_LIT(".mbox-"));
                str_append(one, sv_str(v));
            }
            if (sv_eq_lit(part, "label")) str_set(tail, SV_LIT(" .mbox-label"));
            else if (sv_eq_lit(part, "title")) str_set(tail, SV_LIT(" .mbox-name"));
            else if (sv_eq_lit(part, "end")) str_set(tail, SV_LIT("::after"));
            if (subject && part.len == 0) out->box = true;
        } else if (sv_eq_lit(n, "list")) str_set(one, SV_LIT(":is(ul, ol)"));
        else if (sv_eq_lit(n, "list-item")) {
            // (A marker's rule is for bullets unless it says `[ordered]`: the
            // default sheet leaves a numbered item its number.)
            str_set(one, css_take(attrs, "ordered", v) ? SV_LIT("ol > li")
                         : sv_eq_lit(part, "marker")    ? SV_LIT("ul > li")
                                                        : SV_LIT("li"));
            if (css_take(attrs, "checked", v)) {
                if (sv_eq_lit(sv_str(v), "true")) str_append_cstr(one, ":has(> input:checked)");
                else if (sv_eq_lit(sv_str(v), "false")) str_append_cstr(one, ":has(> input:not(:checked))");
                else if (sv_eq_lit(sv_str(v), "\x01")) str_append_cstr(one, ":has(> input)");
                else return false;
            }
            if (sv_eq_lit(part, "marker")) str_set(tail, SV_LIT("::marker"));
        } else if (sv_eq_lit(n, "table")) {
            str_set(one, SV_LIT("table"));
            if (subject && part.len == 0) out->table = true;
        } else if (sv_eq_lit(n, "table-cell")) str_set(one, css_take(attrs, "header", v) ? SV_LIT("th") : SV_LIT("td"));
        else if (sv_eq_lit(n, "code")) {
            str_set(one, SV_LIT("figure.code pre:not(.results)"));
            if (css_take(attrs, "lang", v)) {
                if (!css_name_ok(sv_str(v))) return false;
                str_set(one, SV_LIT("figure.code pre:has(> code.language-"));
                str_append(one, sv_str(v));
                str_push(one, ')');
            }
            if (sv_eq_lit(part, "label")) {
                str_set(one, SV_LIT("figure.code figcaption.lang"));
                str_set(tail, SV_LIT(" "));  // (taken: the chip is its own element)
                if (subject) out->chip = true;
            }
        } else if (sv_eq_lit(n, "results")) str_set(one, SV_LIT(".results"));
        else if (sv_eq_lit(n, "image")) str_set(one, SV_LIT("img"));
        else if (sv_eq_lit(n, "video")) str_set(one, SV_LIT("video"));
        else if (sv_eq_lit(n, "caption")) str_set(one, SV_LIT(":is(.caption, figcaption:not(.lang))"));
        else if (sv_eq_lit(n, "rule")) {
            str_set(one, SV_LIT("hr"));
            if (subject) out->rule = true;
        } else if (sv_eq_lit(n, "toc")) {
            str_set(one, SV_LIT("nav.toc"));
            if (sv_eq_lit(part, "title")) str_set(tail, SV_LIT(" h2"));
        } else if (sv_eq_lit(n, "bibliography")) {
            str_set(one, SV_LIT("section.bibliography"));
            if (sv_eq_lit(part, "title")) str_set(tail, SV_LIT(" h2"));
        } else if (sv_eq_lit(n, "meta")) {
            if (!css_take(attrs, "key", v)) return false;
            if (sv_eq_lit(sv_str(v), "title")) str_set(one, SV_LIT(":is(h1.title, .title-slide > h1)"));
            else if (sv_eq_lit(sv_str(v), "subtitle")) str_set(one, SV_LIT(".subtitle"));
            else if (sv_eq_lit(sv_str(v), "author")) str_set(one, SV_LIT(".author"));
            else if (sv_eq_lit(sv_str(v), "date")) str_set(one, SV_LIT(".date"));
            else return false;
        } else {
            return false;
        }
        // A class (`.name`, `\\class(name, ...)`): the page's `mep-name`.
        if (css_take(attrs, "class", v)) {
            if (!css_name_ok(sv_str(v))) return false;
            if (sv_eq_lit(sv_str(one), "*")) str_clear(one);
            str_append_cstr(one, ".mep-");
            str_append(one, sv_str(v));
        }
        for (size_t k = 0; k < attrs->len; k++)
            if (!attrs->items[k].taken) return false;  // an attribute the markup does not carry
        if (part.len != 0 && tail->len == 0) return false;  // a part the markup has no element for
        if (sv_eq_lit(sv_str(tail), " ")) str_clear(tail);
        str_append_cstr(css, i == 0 ? "" : c->child ? " > " : " ");
        str_append(css, sv_str(one));
        str_append(css, sv_str(tail));
        if (subject && tail->len != 0 && tail->ptr[0] == ':') {
            out->pseudo = true;
            out->marker = sv_eq_lit(sv_str(tail), "::marker");
        }
    }
    // Under :root, so a sheet's rule outranks the page's own for the same
    // markup, as a later sheet does in the cascade.
    str_set(&out->selector, SV_LIT(":root "));
    str_append(&out->selector, sv_str(css));
    return true;
}

static bool css_selector_for(const MepmlSelector *sel, CssTarget *out) {
    Str css = STR_INIT, one = STR_INIT, v = STR_INIT, tail = STR_INIT;
    CssAttrs attrs = {NULL, 0, 0};
    const bool ok = css_selector_for_(sel, out, &css, &one, &v, &tail, &attrs);
    free(attrs.items);
    str_free(&css);
    str_free(&one);
    str_free(&v);
    str_free(&tail);
    return ok;
}

static bool ends_with_lit(StrView s, const char *lit) { return sv_ends_with(s, sv_from_cstr(lit)); }

// One declaration of a sheet as CSS, appended to *out (which is empty);
// nothing for one CSS cannot say here.
static void css_declaration_for(const MepmlDeclaration *d, const CssTarget *target, Str *out) {
    const StrView p = sv_str(&d->property);
    const StrView value = css_trim(sv_str(&d->value));
    Str low_s = STR_INIT;
    mepml__lower(value, &low_s);
    const StrView low = sv_str(&low_s);
    const bool keyword = sv_eq_lit(low, "inherit") || sv_eq_lit(low, "initial");
    Str v = STR_INIT;
    if (sv_starts_with(p, SV_LIT("--"))) {
        // A custom property: a colour where it is one, else as written if
        // CSS reads it the same way. A box's accent is the page's `--c`.
        bool ok = true;
        if (!css_color(value, &v)) {
            if (sv_find(value, SV_LIT("theme("), 0) != SV_NPOS || sv_find(value, SV_LIT("fade("), 0) != SV_NPOS) ok = false;
            else str_set(&v, value);
        }
        if (ok) {
            str_append(out, p);
            str_append_cstr(out, ": ");
            str_append(out, sv_str(&v));
            str_push(out, ';');
            if (target->box && sv_eq_lit(p, "--accent")) {
                str_append_cstr(out, " --c: ");
                str_append(out, sv_str(&v));
                str_push(out, ';');
            }
        }
    } else if (sv_eq_lit(p, "color") || sv_eq_lit(p, "background") || sv_eq_lit(p, "text-decoration-color") ||
               sv_eq_lit(p, "border-color") || sv_eq_lit(p, "border-left-color")) {
        if (css_color(value, &v)) {
            if (sv_eq_lit(p, "color") && sv_eq_lit(sv_str(&v), "transparent"))
                str_set(&v, SV_LIT("inherit"));  // (`none`: the text's own colour)
            // An outline is the three sides the left rule is not; a rule's
            // colour is its line's.
            if (sv_eq_lit(p, "border-color")) {
                str_append_cstr(out, "border-top-color: ");
                str_append(out, sv_str(&v));
                str_append_cstr(out, "; border-right-color: ");
                str_append(out, sv_str(&v));
                str_append_cstr(out, "; border-bottom-color: ");
                str_append(out, sv_str(&v));
                str_push(out, ';');
            } else if (sv_eq_lit(p, "color") && target->rule) {
                str_append_cstr(out, "color: ");
                str_append(out, sv_str(&v));
                str_append_cstr(out, "; border-color: ");
                str_append(out, sv_str(&v));
                str_push(out, ';');
            } else if (sv_eq_lit(p, "background") && target->table) {
                // A table's `background` is what its header and stripes are shades
                // of (rendering.md §7), not a fill: written as those tints, on its
                // cells (see mepml_export_sheet_css, which moves the rule onto them).
            } else if (sv_eq_lit(p, "background") && target->chip) {
                // A kind chip with a background is a chip: lettered in the page's
                // paper colour, padded, rounded (as the editor draws it).
                str_append_cstr(out, "background: ");
                str_append(out, sv_str(&v));
                str_append_cstr(out, "; color: var(--bg); display: inline-block; padding: .05em .55em; border-radius: 3px;");
            } else {
                str_append(out, p);
                str_append_cstr(out, ": ");
                str_append(out, sv_str(&v));
                str_push(out, ';');
            }
        }
    } else if (sv_eq_lit(p, "font-weight") || sv_eq_lit(p, "font-style") || sv_eq_lit(p, "text-align") ||
               sv_eq_lit(p, "vertical-align")) {
        str_append(out, p);
        str_append_cstr(out, ": ");
        str_append(out, low);
        str_push(out, ';');
    } else if (sv_eq_lit(p, "text-decoration")) {
        if (keyword) {
            str_append_cstr(out, "text-decoration-line: ");
            str_append(out, low);
            str_push(out, ';');
        } else {
            Str lines = STR_INIT;
            bool none = false;
            size_t k = 0;
            while (k < low.len) {
                // (Words as an istringstream reads them: between isspace runs.)
                while (k < low.len && isspace((unsigned char)low.ptr[k])) ++k;
                if (k >= low.len) break;
                size_t e = k;
                while (e < low.len && !isspace((unsigned char)low.ptr[e])) ++e;
                const StrView w = sv_make(low.ptr + k, e - k);
                k = e;
                if (sv_eq_lit(w, "none")) {
                    none = true;
                    break;
                }
                if (sv_eq_lit(w, "underline") || sv_eq_lit(w, "line-through")) {
                    if (lines.len) str_push(&lines, ' ');
                    str_append(&lines, w);
                }
            }
            if (none) {
                str_append_cstr(out, "text-decoration-line: none;");
            } else if (lines.len) {
                str_append_cstr(out, "text-decoration-line: ");
                str_append(out, sv_str(&lines));
                str_push(out, ';');
            }
            str_free(&lines);
        }
    } else if (sv_eq_lit(p, "font-size")) {
        str_append_cstr(out, "font-size: ");
        str_append(out, low);
        if (keyword || (low.len > 2 && (ends_with_lit(low, "pt") || ends_with_lit(low, "em")))) str_push(out, ';');
        else str_append_cstr(out, "em;");
    } else if (sv_eq_lit(p, "font-family")) {
        if (keyword) {
            str_append_cstr(out, "font-family: ");
            str_append(out, low);
            str_push(out, ';');
        } else {
            Str list = STR_INIT, name = STR_INIT, ln = STR_INIT;
            StrView rest = value;
            while (rest.len != 0) {
                const size_t comma = css_comma(rest);
                str_set(&name, css_trim(comma == SV_NPOS ? rest : sv_sub(rest, 0, comma)));
                rest = comma == SV_NPOS ? SV_LIT("") : sv_tail(rest, comma + 1);
                if (name.len == 0) continue;
                str_clear(&ln);
                mepml__lower(sv_str(&name), &ln);
                if (sv_eq_lit(sv_str(&ln), "serif")) str_set(&name, SV_LIT("serif"));
                else if (sv_eq_lit(sv_str(&ln), "sans")) str_set(&name, SV_LIT("sans-serif"));
                else if (sv_eq_lit(sv_str(&ln), "mono")) str_set(&name, SV_LIT("monospace"));
                else if (sv_eq_lit(sv_str(&ln), "body")) str_set(&name, SV_LIT("inherit"));
                else if (name.ptr[0] != '"' && name.ptr[0] != '\'') {
                    str_insert(&name, 0, SV_LIT("\""));
                    str_push(&name, '"');
                }
                if (list.len) str_append_cstr(&list, ", ");
                str_append(&list, sv_str(&name));
            }
            if (list.len) {
                str_append_cstr(out, "font-family: ");
                str_append(out, sv_str(&list));
                str_push(out, ';');
            }
            str_free(&list);
            str_free(&name);
            str_free(&ln);
        }
    } else if (sv_eq_lit(p, "content")) {
        // Only a pseudo-element takes generated text in CSS; a label that
        // is an element of the page has its text written into the page.
        if (!target->pseudo) {
            // nothing
        } else if (sv_eq_lit(low, "none")) {
            if (!target->marker) str_append_cstr(out, "content: none;");
        } else {
            Str text_in = STR_INIT;
            str_append_cstr(&text_in, "x { content: ");
            str_append(&text_in, value);
            str_append_cstr(&text_in, " }");
            MepmlSheet *sheet = mepml_style_parse(sv_str(&text_in), SV_LIT(""));
            MepmlCascade one;
            mepml_cascade_init(&one);
            mepml_cascade_add_sheet(&one, sheet);
            mepml_sheet_release(sheet);
            MepmlElement x;
            mepml_element_make(&x, SV_LIT("x"));
            const MepmlElement *path[1] = {&x};
            MepmlComputed parent, st;
            mepml_computed_init(&parent);
            mepml_cascade_compute(&one, path, 1, &parent, &st);
            if (st.has_content) {
                Str text = STR_INIT;
                str_push(&text, '"');
                Str content = str_from(sv_str(&st.content));
                if (target->marker) str_push(&content, ' ');
                for (size_t i = 0; i < content.len; i++) {
                    const char ch = content.ptr[i];
                    if (ch == '"' || ch == '\\') str_push(&text, '\\');
                    str_push(&text, ch);
                }
                str_append_cstr(out, "content: ");
                str_append(out, sv_str(&text));
                str_append_cstr(out, "\";");
                str_free(&content);
                str_free(&text);
            }
            mepml_computed_free(&st);
            mepml_computed_free(&parent);
            mepml_element_free(&x);
            mepml_cascade_free(&one);
            str_free(&text_in);
        }
    }
    str_free(&v);
    str_free(&low_s);
}

void mepml_export_sheet_css(const MepmlDocument *doc, Str *out) {
    MepmlCascade media;
    mepml_cascade_init(&media);
    mepml_export_media(doc, &media.media);
    // The default sheet first -- the page's look IS the sheet's, as the
    // editor's is, so a document, its HTML export and the editor's view of
    // that export agree -- then the document's sheets over it.
    Str css = STR_INIT, body = STR_INIT, cells = STR_INIT, one = STR_INIT;
    for (size_t si = 0; si <= doc->sheets.len; si++) {
        const MepmlSheet *sheet = si == 0 ? mepml_style_default_sheet() : doc->sheets.items[si - 1];
        if (!sheet) continue;
        for (size_t ri = 0; ri < sheet->rules.len; ri++) {
            const MepmlRule *rule = &sheet->rules.items[ri];
            if (!mepml_cascade_media_applies(&media, rule->media.items, rule->media.len)) continue;
            // Each selector on its own: what one can take (`content`, a
            // box's `--c`) another of the same rule may not.
            for (size_t k = 0; k < rule->selectors.len; k++) {
                CssTarget target;
                memset(&target, 0, sizeof target);
                if (!css_selector_for(&rule->selectors.items[k], &target)) {
                    str_free(&target.selector);
                    continue;
                }
                str_clear(&body);
                str_clear(&cells);
                for (size_t di = 0; di < rule->declarations.len; di++) {
                    const MepmlDeclaration *d = &rule->declarations.items[di];
                    if (target.table && sv_eq_lit(sv_str(&d->property), "background")) {
                        // The hue of the table's header and stripes: the
                        // header cells tinted with it, every other body row
                        // more faintly (the editor's own two strengths).
                        MepmlColor c;
                        mepml_color_init(&c);
                        if (!mepml_style_parse_color_value(css_trim(sv_str(&d->value)), &c) || export_hex_empty(&c)) {
                            mepml_color_free(&c);
                            continue;
                        }
                        char th[96], td[96];
                        const unsigned r = (c.rgb >> 16) & 0xffu, g = (c.rgb >> 8) & 0xffu, b = c.rgb & 0xffu;
                        snprintf(th, sizeof(th), "%s th { background: rgba(%u, %u, %u, 0.12); }\n", str_cstr(&target.selector), r, g, b);
                        snprintf(td, sizeof(td), "%s tbody tr:nth-child(even) > td { background: rgba(%u, %u, %u, 0.05); }\n",
                                 str_cstr(&target.selector), r, g, b);
                        str_append_cstr(&cells, th);
                        str_append_cstr(&cells, td);
                        mepml_color_free(&c);
                        continue;
                    }
                    str_clear(&one);
                    css_declaration_for(d, &target, &one);
                    if (one.len) {
                        str_push(&body, ' ');
                        str_append(&body, sv_str(&one));
                    }
                }
                if (body.len) {
                    str_append(&css, sv_str(&target.selector));
                    str_append_cstr(&css, " {");
                    str_append(&css, sv_str(&body));
                    str_append_cstr(&css, " }\n");
                }
                str_append(&css, sv_str(&cells));
                str_free(&target.selector);
            }
        }
    }
    if (css.len) {
        str_append_cstr(out, "/* From the style sheets: mep's default look, then the document's own. */\n");
        str_append(out, sv_str(&css));
    }
    str_free(&css);
    str_free(&body);
    str_free(&cells);
    str_free(&one);
    mepml_cascade_free(&media);
}

// ---------------------------------------------------------------------------
// Generated content: table of contents, bibliography

static int cols_of(StrView s) {
    int n = 0;
    for (size_t i = 0; i < s.len; i++)
        if (((unsigned char)s.ptr[i] & 0xC0) != 0x80) ++n;
    return n;
}
// Byte offset of display column `col` in `s` (s.len past the end).
static size_t col_byte(StrView s, int col) {
    int n = 0;
    for (size_t i = 0; i < s.len; ++i) {
        if (((unsigned char)s.ptr[i] & 0xC0) != 0x80) {
            if (n == col) return i;
            ++n;
        }
    }
    return s.len;
}

void mepml_inline_plain_text(const MepmlInlines *ins, Str *out) {
    Str o = STR_INIT;
    for (size_t i = 0; i < ins->len; i++) {
        const MepmlInline *x = &ins->items[i];
        if (x->kind == MEPML_INLINE_TEXT || x->kind == MEPML_INLINE_VERBATIM || x->kind == MEPML_INLINE_MATH)
            str_append(&o, sv_str(&x->text));
        else if (x->kind != MEPML_INLINE_COMMENT && x->kind != MEPML_INLINE_FOOTNOTE)
            mepml_inline_plain_text(&x->children, &o);
    }
    str_append(out, mepml__trim(sv_str(&o)));
    str_free(&o);
}

static StrView bib_field(const MepmlCitation *c, const char *n) {
    const Str *v = mepml_fields_get(&c->fields, sv_from_cstr(n));
    return v ? sv_str(v) : SV_LIT("");
}

void mepml_bib_entry(const MepmlCitation *c, MepmlBibEntryParts *e) {
    Str lead = STR_INIT, title = STR_INIT, rest = STR_INIT;
    str_append(&lead, bib_field(c, "author").len == 0 ? sv_str(&c->key) : bib_field(c, "author"));
    if (bib_field(c, "year").len != 0) {
        str_append_cstr(&lead, " (");
        str_append(&lead, bib_field(c, "year"));
        str_push(&lead, ')');
    }
    str_append_cstr(&lead, ". ");
    str_append(&title, bib_field(c, "title"));
    static const char *const extras[] = {"journal", "booktitle", "publisher", "volume", "pages"};
    for (size_t i = 0; i < sizeof extras / sizeof extras[0]; i++)
        if (bib_field(c, extras[i]).len != 0) {
            str_append_cstr(&rest, ", ");
            str_append(&rest, bib_field(c, extras[i]));
        }
    if (bib_field(c, "doi").len != 0) {
        str_append_cstr(&rest, ". doi:");
        str_append(&rest, bib_field(c, "doi"));
    }
    if (bib_field(c, "url").len != 0) {
        str_append_cstr(&rest, ". ");
        str_append(&rest, bib_field(c, "url"));
    }
    str_push(&rest, '.');
    if (title.len == 0) {
        if (sv_eq_lit(sv_str(&rest), ".")) {
            // Nothing after the author and year: the lead's own full stop ends it.
            str_clear(&rest);
            str_truncate(&lead, lead.len - 1);
        } else if (sv_starts_with(sv_str(&rest), SV_LIT(", "))) {
            str_erase(&rest, 0, 2);
        }
    }
    str_append(&e->lead, sv_str(&lead));
    str_append(&e->title, sv_str(&title));
    str_append(&e->rest, sv_str(&rest));
    str_free(&lead);
    str_free(&title);
    str_free(&rest);
}

static void push_span(MepmlRenderedLine *l, int from, int to, uint32_t style, int heading_level) {
    MepmlRenderedSpan s;
    memset(&s, 0, sizeof s);
    s.col_start = from;
    s.col_end = to;
    s.style = style;
    s.heading_level = heading_level;
    array_push(&l->spans, s);
}

// *l (taken) is moved onto the end of *out.
static void push_line(MepmlRenderedLines *out, MepmlRenderedLine *l) {
    array_push(out, *l);
    mepml_rendered_line_init(l);
}

// (int arithmetic that wraps rather than overflows, as HEAD's did on x86-64.)
static int wrap_sub(int a, int b) { return (int)(unsigned)((unsigned)a - (unsigned)b); }

void mepml_render_toc(const MepmlDocument *doc, int width, MepmlRenderedLines *out) {
    MepmlRenderedLine title;
    mepml_rendered_line_init(&title);
    str_set(&title.text, SV_LIT("Contents"));
    push_span(&title, 0, (int)title.text.len, MEPML_STYLE_HEADING | MEPML_STYLE_BOLD, 2);
    push_line(out, &title);
    bool any = false;
    Str indent = STR_INIT, name = STR_INIT;
    for (size_t i = 0; i < doc->blocks.len; i++) {
        const MepmlBlock *b = &doc->blocks.items[i];
        if (b->kind != MEPML_BLOCK_HEADING || b->origin.len != 0) continue;
        any = true;
        MepmlRenderedLine l;
        mepml_rendered_line_init(&l);
        // (A level below 1 would have asked HEAD for a string of SIZE_MAX-ish
        // blanks, which throws; none is indented instead.)
        str_clear(&indent);
        for (int k = 0; k < 2 * (b->level - 1); k++) str_push(&indent, ' ');
        str_clear(&name);
        mepml_inline_plain_text(&b->inlines, &name);
        if (name.len == 0) str_set(&name, SV_LIT("(untitled)"));
        int room = wrap_sub(wrap_sub(width, 2), cols_of(sv_str(&indent)));
        if (room < 4) room = 4;
        if (cols_of(sv_str(&name)) > room) {
            str_truncate(&name, col_byte(sv_str(&name), room - 3));
            str_append_cstr(&name, "...");
        }
        str_append_cstr(&l.text, "  ");
        str_append(&l.text, sv_str(&indent));
        str_append(&l.text, sv_str(&name));
        const int from = (int)(2 + indent.len);
        push_span(&l, from, (int)l.text.len, MEPML_STYLE_HEADING | MEPML_STYLE_LINK, b->level);
        l.target_line = b->line_start;
        push_line(out, &l);
    }
    str_free(&indent);
    str_free(&name);
    if (!any) {
        MepmlRenderedLine l;
        mepml_rendered_line_init(&l);
        str_set(&l.text, SV_LIT("  (no headings yet)"));
        push_span(&l, 0, (int)l.text.len, MEPML_STYLE_COMMENT, 0);
        push_line(out, &l);
    }
}

typedef struct BibWord {
    Str text;
    size_t italic;  // leading bytes of `text` set in italics
} BibWord;
typedef struct BibWords {
    BibWord *items;
    size_t len;
    size_t cap;
} BibWords;

static void bib_split(BibWords *words, StrView s, bool italic) {
    size_t k = 0;
    while (k < s.len) {
        const size_t e2 = sv_find_char(s, ' ', k);
        const StrView w = e2 == SV_NPOS ? sv_tail(s, k) : sv_sub(s, k, e2 - k);
        if (w.len != 0) {
            BibWord bw = {str_from(w), italic ? w.len : 0};
            array_push(words, bw);
        }
        if (e2 == SV_NPOS) break;
        k = e2 + 1;
    }
}

void mepml_render_bibliography(const MepmlDocument *doc, int width, MepmlRenderedLines *out) {
    MepmlRenderedLine title;
    mepml_rendered_line_init(&title);
    str_set(&title.text, SV_LIT("References"));
    push_span(&title, 0, (int)title.text.len, MEPML_STYLE_HEADING | MEPML_STYLE_BOLD, 2);
    push_line(out, &title);
    if (doc->cite_order.len == 0) {
        MepmlRenderedLine l;
        mepml_rendered_line_init(&l);
        str_set(&l.text, SV_LIT("  (nothing cited yet)"));
        push_span(&l, 0, (int)l.text.len, MEPML_STYLE_COMMENT, 0);
        push_line(out, &l);
        return;
    }
    int n = 0;
    for (size_t ki = 0; ki < doc->cite_order.len; ki++) {
        const StrView key = sv_str(&doc->cite_order.items[ki]);
        // (HEAD's citations.at() threw for a key with no citation, which
        // the parser never leaves in cite_order; such a key is an empty
        // citation here.)
        MepmlBibEntryParts e = {STR_INIT, STR_INIT, STR_INIT};
        const MepmlCitation *cit = mepml_document_citation(doc, key);
        if (cit) {
            mepml_bib_entry(cit, &e);
        } else {
            MepmlCitation empty;
            mepml_citation_init(&empty);
            str_set(&empty.key, key);
            mepml_bib_entry(&empty, &e);
            mepml_citation_free(&empty);
        }
        char num[32];
        snprintf(num, sizeof num, "[%d] ", ++n);
        // The entry as words, each tagged with whether it is title text,
        // then greedily filled into lines with a hanging indent.
        BibWords words = {NULL, 0, 0};
        bib_split(&words, sv_str(&e.lead), false);
        bib_split(&words, sv_str(&e.title), true);
        // What follows the title (", The Computer Journal.") starts with
        // its punctuation, which stays glued to the title's last word
        // rather than beginning a line of its own.
        const size_t rest_at = words.len;
        bib_split(&words, sv_str(&e.rest), false);
        if (rest_at > 0 && rest_at < words.len && e.rest.len != 0 && e.rest.ptr[0] != ' ') {
            str_append(&words.items[rest_at - 1].text, sv_str(&words.items[rest_at].text));
            str_free(&words.items[rest_at].text);
            array_remove(&words, rest_at);
        }
        Str hang = STR_INIT;
        for (int k = 0; k < cols_of(sv_from_cstr(num)) + 2; k++) str_push(&hang, ' ');
        MepmlRenderedLine line;
        mepml_rendered_line_init(&line);
        str_append_cstr(&line.text, "  ");
        str_append_cstr(&line.text, num);
        push_span(&line, 2, (int)line.text.len, MEPML_STYLE_CITE, 0);
        int line_cols = cols_of(sv_str(&line.text));
        bool first_on_line = true;
        for (size_t wi = 0; wi < words.len; wi++) {
            const BibWord *w = &words.items[wi];
            const int need = cols_of(sv_str(&w->text)) + (first_on_line ? 0 : 1);
            const bool italic = w->italic > 0;
            if (!first_on_line && line_cols + need > width) {
                push_line(out, &line);
                str_set(&line.text, sv_str(&hang));
                line_cols = cols_of(sv_str(&hang));
                first_on_line = true;
            }
            if (!first_on_line) {
                // The space between two title words is title too, so the
                // italic run doesn't break at every gap.
                const size_t at = line.text.len;
                str_push(&line.text, ' ');
                if (italic && line.spans.len != 0 && (array_last(&line.spans).style & MEPML_STYLE_ITALIC) &&
                    array_last(&line.spans).col_end == (int)at)
                    array_last(&line.spans).col_end = (int)line.text.len;
                ++line_cols;
            }
            const int from = (int)line.text.len;
            str_append(&line.text, sv_str(&w->text));
            line_cols += cols_of(sv_str(&w->text));
            if (italic) {
                const int to = from + (int)w->italic;
                if (line.spans.len != 0 && (array_last(&line.spans).style & MEPML_STYLE_ITALIC) &&
                    array_last(&line.spans).col_end == from)
                    array_last(&line.spans).col_end = to;
                else
                    push_span(&line, from, to, MEPML_STYLE_ITALIC, 0);
            }
            first_on_line = false;
        }
        push_line(out, &line);
        str_free(&hang);
        for (size_t wi = 0; wi < words.len; wi++) str_free(&words.items[wi].text);
        free(words.items);
        mepml_bib_entry_parts_free(&e);
    }
}

// A run of text in one style, and a word made of such runs (a word can
// change style midway: "*bold*," is two runs, one word).
typedef struct StyledPiece {
    Str text;
    uint32_t style;
} StyledPiece;
typedef struct StyledWord {
    StyledPiece *items;
    size_t len;
    size_t cap;
} StyledWord;
typedef struct StyledWords {
    StyledWord *items;
    size_t len;
    size_t cap;
} StyledWords;

static void styled_words_free(StyledWords *w) {
    for (size_t i = 0; i < w->len; i++) {
        for (size_t k = 0; k < w->items[i].len; k++) str_free(&w->items[i].items[k].text);
        free(w->items[i].items);
    }
    free(w->items);
}

// (mepml_doc_highlight.c's: an inline kind's own style flag.)
static uint32_t flag_for(MepmlInlineKind k) {
    switch (k) {
        case MEPML_INLINE_BOLD: return MEPML_STYLE_BOLD;
        case MEPML_INLINE_ITALIC: return MEPML_STYLE_ITALIC;
        case MEPML_INLINE_UNDERLINE: return MEPML_STYLE_UNDERLINE;
        case MEPML_INLINE_SUPERSCRIPT: return MEPML_STYLE_SUPER;
        case MEPML_INLINE_SUBSCRIPT: return MEPML_STYLE_SUB;
        case MEPML_INLINE_SMALL: return MEPML_STYLE_SMALL;
        case MEPML_INLINE_BIG: return MEPML_STYLE_BIG;
        case MEPML_INLINE_MONO: return MEPML_STYLE_MONO;
        case MEPML_INLINE_HIGHLIGHT: return MEPML_STYLE_HIGHLIGHT;
        case MEPML_INLINE_STRIKE: return MEPML_STYLE_STRIKE;
        case MEPML_INLINE_INSERT: return MEPML_STYLE_INSERT;
        case MEPML_INLINE_DELETE: return MEPML_STYLE_DELETE;
        case MEPML_INLINE_VERBATIM:
        case MEPML_INLINE_RAW: return MEPML_STYLE_VERBATIM;
        case MEPML_INLINE_LINK: return MEPML_STYLE_LINK;
        case MEPML_INLINE_MATH: return MEPML_STYLE_MATH;
        case MEPML_INLINE_COMMENT: return MEPML_STYLE_COMMENT;
        case MEPML_INLINE_FOOTNOTE: return MEPML_STYLE_FOOTNOTE;
        case MEPML_INLINE_CITE:
        case MEPML_INLINE_CITEP: return MEPML_STYLE_CITE;
        case MEPML_INLINE_TEXT:
        case MEPML_INLINE_FONT:
        case MEPML_INLINE_FONT_SIZE:
        case MEPML_INLINE_COLOR:
        case MEPML_INLINE_CLASS:
        case MEPML_INLINE_COMMAND:
        default: return 0;
    }
}

// (mepml_doc_highlight.c's: a footnote's number in superscript digits.
// HEAD indexed its table with any character of the number, a `-` too;
// footnote numbers are never negative, and a non-digit adds nothing here.)
static void super_number(int n, Str *out) {
    static const char *const kSuperDigits[] = {"⁰", "¹", "²", "³", "⁴", "⁵", "⁶", "⁷", "⁸", "⁹"};
    char d[16];
    snprintf(d, sizeof d, "%d", n);
    for (const char *c = d; *c; c++)
        if (*c >= '0' && *c <= '9') str_append_cstr(out, kSuperDigits[*c - '0']);
}

static void emit_words(StrView text, uint32_t st, StyledWords *words, bool *space_before) {
    size_t k = 0;
    while (k < text.len) {
        if (text.ptr[k] == ' ' || text.ptr[k] == '\t' || text.ptr[k] == '\n') {
            *space_before = true;
            ++k;
            continue;
        }
        size_t e = k;
        while (e < text.len && text.ptr[e] != ' ' && text.ptr[e] != '\t' && text.ptr[e] != '\n') ++e;
        if (*space_before || words->len == 0) (void)array_push_zeroed(words, 1);
        *space_before = false;
        StyledWord *w = &array_last(words);
        if (w->len != 0 && array_last(w).style == st) {
            str_append(&array_last(w).text, sv_make(text.ptr + k, e - k));
        } else {
            StyledPiece p = {str_from(sv_make(text.ptr + k, e - k)), st};
            array_push(w, p);
        }
        k = e;
    }
}

// Inline content flattened to styled text, split into words at blanks.
static void flatten_inlines(const MepmlDocument *doc, const MepmlInlines *ins, uint32_t style, StyledWords *words,
                            bool *space_before) {
    for (size_t i = 0; i < ins->len; i++) {
        const MepmlInline *x = &ins->items[i];
        const uint32_t st = style | flag_for(x->kind);
        switch (x->kind) {
            case MEPML_INLINE_TEXT: emit_words(sv_str(&x->text), style, words, space_before); break;
            case MEPML_INLINE_VERBATIM:
            case MEPML_INLINE_MATH:
            case MEPML_INLINE_RAW: emit_words(sv_str(&x->text), st, words, space_before); break;
            case MEPML_INLINE_COMMAND: {
                Str t = STR_INIT;
                str_push(&t, '\\');
                str_append(&t, sv_str(&x->arg));
                str_push(&t, '(');
                str_append(&t, sv_str(&x->text));
                str_push(&t, ')');
                emit_words(sv_str(&t), style, words, space_before);
                str_free(&t);
                break;
            }
            case MEPML_INLINE_CITE:
            case MEPML_INLINE_CITEP: {
                Str t = STR_INIT;
                if (mepml_document_citation(doc, sv_str(&x->text))) {
                    mepml_cite_label(doc, sv_str(&x->text), x->kind == MEPML_INLINE_CITEP, &t);
                } else {
                    str_append_cstr(&t, "[?");
                    str_append(&t, sv_str(&x->text));
                    str_push(&t, ']');
                }
                emit_words(sv_str(&t), st, words, space_before);
                str_free(&t);
                break;
            }
            case MEPML_INLINE_FOOTNOTE: {
                Str t = STR_INIT;
                super_number(x->number, &t);
                emit_words(sv_str(&t), style, words, space_before);
                str_free(&t);
                break;
            }
            case MEPML_INLINE_COMMENT: break;
            case MEPML_INLINE_BOLD:
            case MEPML_INLINE_ITALIC:
            case MEPML_INLINE_UNDERLINE:
            case MEPML_INLINE_SUPERSCRIPT:
            case MEPML_INLINE_SUBSCRIPT:
            case MEPML_INLINE_SMALL:
            case MEPML_INLINE_BIG:
            case MEPML_INLINE_MONO:
            case MEPML_INLINE_HIGHLIGHT:
            case MEPML_INLINE_STRIKE:
            case MEPML_INLINE_INSERT:
            case MEPML_INLINE_DELETE:
            case MEPML_INLINE_LINK:
            case MEPML_INLINE_FONT:
            case MEPML_INLINE_FONT_SIZE:
            case MEPML_INLINE_COLOR:
            case MEPML_INLINE_CLASS:
            default: flatten_inlines(doc, &x->children, st, words, space_before); break;
        }
    }
}

static int word_cols(const StyledWord *w) {
    int c = 0;
    for (size_t i = 0; i < w->len; i++) c += cols_of(sv_str(&w->items[i].text));
    return c;
}

static void fill_finish(MepmlRenderedLine *line, int *cols, int width, bool center, MepmlRenderedLines *out) {
    if (line->text.len == 0) return;
    if (center && *cols < width) {
        const int pad = (width - *cols) / 2;
        Str blanks = STR_INIT;
        for (int i = 0; i < pad; i++) str_push(&blanks, ' ');
        str_insert(&line->text, 0, sv_str(&blanks));
        str_free(&blanks);
        for (size_t i = 0; i < line->spans.len; i++) {
            line->spans.items[i].col_start += pad;
            line->spans.items[i].col_end += pad;
        }
    }
    push_line(out, line);
    *cols = 0;
}

// Words filled greedily into lines of at most `width` columns (a word
// longer than that gets a line of its own), each centred when `center`.
static void fill_words(const StyledWords *words, int width, bool center, MepmlRenderedLines *out) {
    MepmlRenderedLine line;
    mepml_rendered_line_init(&line);
    int cols = 0;
    for (size_t wi = 0; wi < words->len; wi++) {
        const StyledWord *w = &words->items[wi];
        const int wc = word_cols(w);
        if (cols > 0 && cols + 1 + wc > width) fill_finish(&line, &cols, width, center, out);
        if (cols > 0) {
            str_push(&line.text, ' ');
            ++cols;
            // A space between two runs of one style belongs to them (an
            // underline or highlight stays unbroken across it).
            if (line.spans.len != 0 && array_last(&line.spans).col_end == (int)line.text.len - 1 &&
                array_last(&line.spans).style == w->items[0].style)
                array_last(&line.spans).col_end++;
        }
        for (size_t pi = 0; pi < w->len; pi++) {
            const StyledPiece *p = &w->items[pi];
            const int from = (int)line.text.len;
            str_append(&line.text, sv_str(&p->text));
            const int to = (int)line.text.len;
            if (p->style == 0) continue;
            if (line.spans.len != 0 && array_last(&line.spans).style == p->style && array_last(&line.spans).col_end == from)
                array_last(&line.spans).col_end = to;
            else
                push_span(&line, from, to, p->style, 0);
        }
        cols += wc;
    }
    fill_finish(&line, &cols, width, center, out);
    mepml_rendered_line_free(&line);
}

void mepml_render_caption(const MepmlDocument *doc, const MepmlBlock *b, StrView label, int width, bool center,
                          MepmlRenderedLines *out) {
    StyledWords words = {NULL, 0, 0};
    bool space = true;
    if (label.len != 0) {
        // "Figure 1:" as one or two words of its own style.
        MepmlInline lead;
        mepml_inline_init(&lead);
        str_set(&lead.text, label);
        str_push(&lead.text, ':');
        const MepmlInlines one = {&lead, 1, 1};
        flatten_inlines(doc, &one, MEPML_STYLE_DIRECTIVE | MEPML_STYLE_BOLD, &words, &space);
        mepml_inline_free(&lead);
        space = true;
    }
    flatten_inlines(doc, &b->caption_inlines, MEPML_STYLE_ITALIC, &words, &space);
    fill_words(&words, width > 8 ? width : 8, center, out);
    styled_words_free(&words);
}

void mepml_render_alt_text(StrView alt, int width, bool center, MepmlRenderedLines *out) {
    StyledWords words = {NULL, 0, 0};
    bool space = true;
    MepmlInline text;
    mepml_inline_init(&text);
    str_set(&text.text, alt);
    const MepmlInlines one = {&text, 1, 1};
    MepmlDocument doc;
    mepml_document_init(&doc);
    flatten_inlines(&doc, &one, MEPML_STYLE_COMMENT | MEPML_STYLE_ITALIC, &words, &space);
    mepml_document_free(&doc);
    mepml_inline_free(&text);
    fill_words(&words, width > 8 ? width : 8, center, out);
    styled_words_free(&words);
}

// ---------------------------------------------------------------------------

void mepml_link_target(StrView arg, Str *out) {
    if (!sv_starts_with(arg, SV_LIT("file:"))) {
        str_append(out, arg);
        return;
    }
    StrView path = sv_tail(arg, 5);
    // `file:///abs` and `file://localhost/abs` are real URIs: the browser-
    // readable `file:///abs` form keeps them openable from any page.
    if (sv_starts_with(path, SV_LIT("//"))) {
        path = sv_tail(path, 2);
        const size_t slash = sv_find_char(path, '/', 0);
        if (slash != SV_NPOS && slash > 0) path = sv_tail(path, slash);
        str_append_cstr(out, "file://");
        str_append(out, path);
        return;
    }
    str_append(out, path);
}
