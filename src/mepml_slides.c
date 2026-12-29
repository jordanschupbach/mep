// PowerPoint (.pptx) and LibreOffice Impress (.odp) exports of a mepml
// document's slides (mepml_slides.h: mepml_write_pptx, mepml_write_odp).
//
// Both are built from one format-neutral model: each \slide becomes a
// DeckSlide of text, table and picture items, laid out once on a 16:9 page
// (Layout) -- a title across the top, the items stacked below it, or text
// beside a single picture -- with font sizes shrunk until the estimated
// content fits. The two writers only turn the placed shapes into their own
// XML. A title slide comes first when the header has a Title, Subtitle or
// Author. Maths is set as each format's own: a display equation is an
// Office equation (OMML) in the .pptx and a formula object (MathML) in the
// .odp; inline maths is an equation in the .pptx and, since an Impress
// text box cannot hold a formula, typeset text in the .odp. A .pptx reader
// that does not know Office equations gets that same text (math_markup.h).

#include "mepml_slides.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/sort.h"
#include "math_markup.h"
#include "zip_archive.h"

static MepmlMathPictureFn g_math_fn = NULL;
static void *g_math_ctx = NULL;

void mepml_set_math_picture_renderer(MepmlMathPictureFn fn, void *ctx) {
    g_math_fn = fn;
    g_math_ctx = ctx;
}

// --- Small helpers ----------------------------------------------------------------

static StrView V(const Str *s) { return str_view(s); }
static void app(Str *o, const char *s) { str_append_cstr(o, s); }
static void appv(Str *o, StrView v) { str_append(o, v); }
static void apps(Str *o, const Str *s) { str_append(o, str_view(s)); }
static void appl(Str *o, long v) { str_appendf(o, "%ld", v); }
static bool eq(const Str *s, const char *lit) { return sv_eq_cstr(str_view(s), lit); }
// std::max / std::min on doubles: the first argument unless the second
// compares greater (smaller) -- so a NaN second argument gives the first.
static double dmax(double a, double b) { return a < b ? b : a; }
static double dmin(double a, double b) { return b < a ? b : a; }
static long lmax(long a, long b) { return a < b ? b : a; }
static long lmin(long a, long b) { return b < a ? b : a; }
static int imax(int a, int b) { return a < b ? b : a; }

// --- The deck ------------------------------------------------------------------

typedef struct Run {
    Str text;
    bool bold, italic, underline, strike, mono, super, sub;
    Str color;  // RRGGBB, "" for the default
    Str link;
    Str tex;  // inline maths: its TeX (`text` is its plain-text spelling)
    bool serif;  // maths set as text: in a serif, as maths is
    // Set where a style sheet (or an inner element of its own colour or
    // weight) has had its say: an outer element's change leaves it alone.
    bool color_set, bold_set, italic_set;
} Run;

typedef struct Runs {
    Run *items;
    size_t len, cap;
} Runs;

static void run_free(Run *r) {
    str_free(&r->text);
    str_free(&r->color);
    str_free(&r->link);
    str_free(&r->tex);
}
// *dst (not initialized) becomes a deep copy of *src.
static void run_copy(Run *dst, const Run *src) {
    *dst = *src;
    dst->text = str_from(V(&src->text));
    dst->color = str_from(V(&src->color));
    dst->link = str_from(V(&src->link));
    dst->tex = str_from(V(&src->tex));
}
static void runs_free(Runs *l) {
    for (size_t i = 0; i < l->len; i++) run_free(&l->items[i]);
    array_free(l);
}
static void runs_append_copy(Runs *dst, const Runs *src) {
    for (size_t i = 0; i < src->len; i++) {
        Run r;
        run_copy(&r, &src->items[i]);
        array_push(dst, r);
    }
}
static Runs runs_dup(const Runs *src) {
    Runs out = ARRAY_INIT;
    runs_append_copy(&out, src);
    return out;
}
static Run plain(StrView text) {
    Run r;
    memset(&r, 0, sizeof r);
    r.text = str_from(text);
    return r;
}

typedef enum ParaKind {
    PK_BODY,
    PK_BULLET,
    PK_NUMBER,
    PK_HEADING,
    PK_CODE,
    PK_RESULT,
    PK_CAPTION,
    PK_MATH,
    PK_NOTE,
    PK_CALLOUT,
    PK_TITLE,
    PK_SUBTITLE,
    PK_BYLINE
} ParaKind;

typedef struct Para {
    ParaKind kind;
    Runs runs;
    int level;   // list depth
    int number;  // PK_NUMBER
} Para;

typedef struct Paras {
    Para *items;
    size_t len, cap;
} Paras;

// A paragraph of `kind` holding `runs` (taken).
static Para para_make(ParaKind kind, Runs runs) {
    Para p;
    p.kind = kind;
    p.runs = runs;
    p.level = 0;
    p.number = 1;
    return p;
}
static void para_free(Para *p) { runs_free(&p->runs); }
static Para para_dup(const Para *p) {
    Para o = *p;
    o.runs = runs_dup(&p->runs);
    return o;
}
static void paras_free(Paras *l) {
    for (size_t i = 0; i < l->len; i++) para_free(&l->items[i]);
    array_free(l);
}
static Paras paras_dup(const Paras *l) {
    Paras o = ARRAY_INIT;
    for (size_t i = 0; i < l->len; i++) {
        Para p = para_dup(&l->items[i]);
        array_push(&o, p);
    }
    return o;
}

// Output: a code block's results, set apart from its code (Code).
// Formula: one paragraph whose inline maths needs two dimensions, set as a
// formula of its own (text and maths together) in an Impress deck -- see
// split_formula_paragraphs.
typedef enum ItemKind { IK_TEXT, IK_CODE, IK_OUTPUT, IK_TABLE, IK_IMAGE, IK_MATH, IK_FORMULA } ItemKind;

typedef struct Cells {
    Runs *items;
    size_t len, cap;
} Cells;

typedef struct Item {
    ItemKind kind;
    Paras paras;  // Text, Code
    struct {
        Cells *items;
        size_t len, cap;
    } rows;  // Table: rows of cells of runs
    int header_rows;
    Str bytes, ext, alt;  // Image
    int px_w, px_h;
    Runs caption;  // Table, Image
    Str tex;       // Math: a display equation's TeX
} Item;

typedef struct Items {
    Item *items;
    size_t len, cap;
} Items;

static Item item_make(ItemKind kind) {
    Item it;
    memset(&it, 0, sizeof it);
    it.kind = kind;
    return it;
}
static void item_free(Item *it) {
    paras_free(&it->paras);
    for (size_t r = 0; r < it->rows.len; r++) {
        Cells *c = &it->rows.items[r];
        for (size_t k = 0; k < c->len; k++) runs_free(&c->items[k]);
        array_free(c);
    }
    array_free(&it->rows);
    str_free(&it->bytes);
    str_free(&it->ext);
    str_free(&it->alt);
    runs_free(&it->caption);
    str_free(&it->tex);
}
static void items_free(Items *l) {
    for (size_t i = 0; i < l->len; i++) item_free(&l->items[i]);
    array_free(l);
}

typedef struct DeckSlide {
    Runs title;
    Items items;
} DeckSlide;

typedef struct Deck {
    Str title, subtitle, author, date;
    struct {
        DeckSlide *items;
        size_t len, cap;
    } slides;
} Deck;

static void deck_free(Deck *d) {
    str_free(&d->title);
    str_free(&d->subtitle);
    str_free(&d->author);
    str_free(&d->date);
    for (size_t i = 0; i < d->slides.len; i++) {
        runs_free(&d->slides.items[i].title);
        items_free(&d->slides.items[i].items);
    }
    array_free(&d->slides);
}

// The whole file at `path` (up to an embedded NUL in the path, as the
// stream opened it), false when it cannot be opened.
static bool read_binary(StrView path, Str *out) {
    Str p = str_from(path);
    FILE *f = fopen(str_cstr(&p), "rb");
    str_free(&p);
    if (!f) return false;
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) str_append_n(out, buf, n);
    fclose(f);
    return true;
}

static void resolve_rel(StrView base_dir, StrView path, Str *out) {
    if (path.len == 0 || path.ptr[0] == '/' || base_dir.len == 0) {
        appv(out, path);
        return;
    }
    StrView p = path;
    while (sv_starts_with(p, SV_LIT("./"))) p = sv_tail(p, 2);
    appv(out, base_dir);
    str_push(out, '/');
    appv(out, p);
}

// Pixel size from a PNG or JPEG header; false for anything else.
static bool image_size(const Str *bs, int *w, int *h, Str *ext) {
    const unsigned char *b = (const unsigned char *)bs->ptr;  // only read below `size`
    const size_t size = bs->len;
#define U8(i) ((unsigned)b[(i)])
    if (size > 24 && memcmp(b + 1, "PNG", 3) == 0) {
        *w = (int)(U8(16) << 24 | U8(17) << 16 | U8(18) << 8 | U8(19));
        *h = (int)(U8(20) << 24 | U8(21) << 16 | U8(22) << 8 | U8(23));
        str_set(ext, SV_LIT("png"));
        return true;
    }
    if (size > 4 && U8(0) == 0xFF && U8(1) == 0xD8) {
        size_t i = 2;
        while (i + 9 < size) {
            if (U8(i) != 0xFF) return false;
            const unsigned marker = U8(i + 1);
            const size_t len = (size_t)(U8(i + 2) << 8 | U8(i + 3));
            if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC) {
                *h = (int)(U8(i + 5) << 8 | U8(i + 6));
                *w = (int)(U8(i + 7) << 8 | U8(i + 8));
                str_set(ext, SV_LIT("jpeg"));
                return true;
            }
            i += 2 + len;
        }
    }
#undef U8
    return false;
}

static void hex6(uint32_t rgb, Str *out) {
    static const char *d = "0123456789ABCDEF";
    char s[6];
    for (int k = 5; k >= 0; --k, rgb >>= 4) s[k] = d[rgb & 0xF];
    str_append_n(out, s, 6);
}

// Line breaks inside a paragraph's text read as spaces.
static void unwrap(StrView t, Str *o) {
    bool nl = false;
    for (size_t i = 0; i < t.len; i++) {
        const char c = t.ptr[i];
        if (c == '\n' || c == '\r') {
            // (Even a text that is nothing but the break: between `*bold*`
            // and `$maths$` on the next line, it is the only space there.)
            if (o->len == 0 || o->ptr[o->len - 1] != ' ') str_push(o, ' ');
            nl = true;
            continue;
        }
        if (nl && (c == ' ' || c == '\t')) continue;
        nl = false;
        str_push(o, c);
    }
}

typedef struct Builder {
    const MepmlDocument *doc;
    StrView base_dir;
    struct {
        Runs *items;
        size_t len, cap;
    } notes;  // this slide's footnotes, set below its content
    MepmlExportTextStyler *styler;
} Builder;

static void builder_runs(Builder *bd, const MepmlInlines *ins, const Run *style, Runs *out);

// What the document's style sheets change of an element's runs
// (out[from..]): its colour, weight and slant, where nothing inside it
// has already said its own.
static void apply_sheet(const MepmlInline *x, const MepmlStyleChange *ch, size_t from, Runs *out) {
    const bool own_color = x->kind == MEPML_INLINE_COLOR || x->kind == MEPML_INLINE_INSERT || x->kind == MEPML_INLINE_DELETE ||
                           x->kind == MEPML_INLINE_HIGHLIGHT || x->kind == MEPML_INLINE_LINK;
    for (size_t i = from; i < out->len; ++i) {
        Run *r = &out->items[i];
        if (!r->color_set && ch->color.len > 0) str_set(&r->color, V(&ch->color));
        if (ch->color.len > 0 || own_color) r->color_set = true;
        if (!r->bold_set && ch->bold >= 0) r->bold = ch->bold == 1;
        if (ch->bold >= 0 || x->kind == MEPML_INLINE_BOLD) r->bold_set = true;
        if (!r->italic_set && ch->italic >= 0) r->italic = ch->italic == 1;
        if (ch->italic >= 0 || x->kind == MEPML_INLINE_ITALIC) r->italic_set = true;
    }
}

static void builder_runs1(Builder *bd, const MepmlInline *x, const Run *style, Runs *out) {
    Run s;
    run_copy(&s, style);
    bool pushed = false;
    switch (x->kind) {
        case MEPML_INLINE_TEXT: {
            str_clear(&s.text);
            unwrap(V(&x->text), &s.text);
            // (A space ending the run before already separates them.)
            if (out->len > 0) {
                const Str *prev = &array_last(out).text;
                if (prev->len > 0 && prev->ptr[prev->len - 1] == ' ') {
                    size_t k = 0;
                    while (k < s.text.len && s.text.ptr[k] == ' ') k++;
                    str_erase(&s.text, 0, k);
                }
            }
            if (s.text.len > 0) {
                array_push(out, s);
                pushed = true;
            }
            break;
        }
        case MEPML_INLINE_BOLD: s.bold = true; builder_runs(bd, &x->children, &s, out); break;
        case MEPML_INLINE_ITALIC: s.italic = true; builder_runs(bd, &x->children, &s, out); break;
        case MEPML_INLINE_UNDERLINE: s.underline = true; builder_runs(bd, &x->children, &s, out); break;
        case MEPML_INLINE_SUPERSCRIPT: s.super = true; builder_runs(bd, &x->children, &s, out); break;
        case MEPML_INLINE_SUBSCRIPT: s.sub = true; builder_runs(bd, &x->children, &s, out); break;
        case MEPML_INLINE_MONO: s.mono = true; builder_runs(bd, &x->children, &s, out); break;
        case MEPML_INLINE_STRIKE: s.strike = true; builder_runs(bd, &x->children, &s, out); break;
        case MEPML_INLINE_HIGHLIGHT:
            s.bold = true;
            str_set(&s.color, SV_LIT("9A6700"));
            builder_runs(bd, &x->children, &s, out);
            break;
        case MEPML_INLINE_INSERT:
            s.underline = true;
            str_set(&s.color, SV_LIT("2F7D32"));
            builder_runs(bd, &x->children, &s, out);
            break;
        case MEPML_INLINE_DELETE:
            s.strike = true;
            str_set(&s.color, SV_LIT("C62828"));
            builder_runs(bd, &x->children, &s, out);
            break;
        case MEPML_INLINE_SMALL:
        case MEPML_INLINE_BIG:
        case MEPML_INLINE_FONT:
        case MEPML_INLINE_CLASS:
        case MEPML_INLINE_FONT_SIZE: builder_runs(bd, &x->children, &s, out); break;
        case MEPML_INLINE_COLOR: {
            uint32_t rgb = 0;
            if (mepml_parse_color(V(&x->arg), &rgb)) {
                str_clear(&s.color);
                hex6(rgb, &s.color);
            }
            builder_runs(bd, &x->children, &s, out);
            break;
        }
        case MEPML_INLINE_VERBATIM:
            s.mono = true;
            str_set(&s.text, V(&x->text));
            array_push(out, s);
            pushed = true;
            break;
        case MEPML_INLINE_LINK:
            str_clear(&s.link);
            mepml_link_target(V(&x->arg), &s.link);
            if (s.color.len == 0) str_set(&s.color, SV_LIT("0B5CAD"));
            s.underline = true;
            if (x->children.len == 0) {
                str_set(&s.text, V(&x->arg));
                array_push(out, s);
                pushed = true;
            } else {
                builder_runs(bd, &x->children, &s, out);
            }
            break;
        case MEPML_INLINE_FOOTNOTE: {
            s.super = true;
            str_clear(&s.text);
            str_appendf(&s.text, "%d", x->number);
            array_push(out, s);
            pushed = true;
            Runs note = ARRAY_INIT;
            Str t = STR_INIT;
            str_appendf(&t, "%d ", x->number);
            Run first = plain(V(&t));
            str_free(&t);
            array_push(&note, first);
            Run none;
            memset(&none, 0, sizeof none);
            builder_runs(bd, &x->children, &none, &note);
            array_push(&bd->notes, note);
            break;
        }
        case MEPML_INLINE_CITE:
        case MEPML_INLINE_CITEP:
            str_clear(&s.text);
            mepml_cite_label(bd->doc, V(&x->text), x->kind == MEPML_INLINE_CITEP, &s.text);
            array_push(out, s);
            pushed = true;
            break;
        case MEPML_INLINE_MATH: {
            str_set(&s.tex, V(&x->text));
            Str pt = tex_to_plain_text(V(&x->text));
            str_free(&s.text);
            s.text = pt;
            array_push(out, s);
            pushed = true;
            break;
        }
        case MEPML_INLINE_COMMENT:
        // A deck is built for both .pptx and .odp, so there is no one
        // markup a \raw could be written in: it is left out.
        case MEPML_INLINE_RAW: break;
        case MEPML_INLINE_COMMAND:  // no \define: as written
            str_clear(&s.text);
            str_push(&s.text, '\\');
            apps(&s.text, &x->arg);
            str_push(&s.text, '(');
            apps(&s.text, &x->text);
            str_push(&s.text, ')');
            array_push(out, s);
            pushed = true;
            break;
    }
    if (!pushed) run_free(&s);
}

static void builder_runs(Builder *bd, const MepmlInlines *ins, const Run *style, Runs *out) {
    for (size_t i = 0; i < ins->len; i++) {
        const MepmlInline *x = &ins->items[i];
        if (mepml_export_text_styler_active(bd->styler) && x->kind != MEPML_INLINE_TEXT) {
            MepmlStyleChange ch;
            mepml_style_change_init(&ch);
            mepml_export_text_styler_enter(bd->styler, x, &ch);
            const size_t from = out->len;
            builder_runs1(bd, x, style, out);
            mepml_export_text_styler_leave(bd->styler);
            apply_sheet(x, &ch, from, out);
            str_free(&ch.color);
        } else {
            builder_runs1(bd, x, style, out);
        }
    }
}
static Runs builder_runs_of(Builder *bd, const MepmlInlines *ins) {
    Runs out = ARRAY_INIT;
    Run none;
    memset(&none, 0, sizeof none);
    builder_runs(bd, ins, &none, &out);
    return out;
}

// The text item at the end of `items`, started if the last one is not.
static Paras *text_item(Items *items) {
    if (items->len == 0 || array_last(items).kind != IK_TEXT) {
        Item it = item_make(IK_TEXT);
        array_push(items, it);
    }
    return &array_last(items).paras;
}
static void push_para(Items *items, Para p) { array_push(text_item(items), p); }

static Runs builder_caption(Builder *bd, const MepmlBlock *b, StrView label) {
    Runs c = ARRAY_INIT;
    if (b->caption_inlines.len == 0) return c;
    if (label.len > 0) {
        Run l;
        memset(&l, 0, sizeof l);
        l.bold = true;
        appv(&l.text, label);
        app(&l.text, ": ");
        array_push(&c, l);
    }
    Run none;
    memset(&none, 0, sizeof none);
    builder_runs(bd, &b->caption_inlines, &none, &c);
    return c;
}

// `caption` is taken.
static void builder_picture(Builder *bd, Items *items, StrView path, StrView alt, Runs caption) {
    Item im = item_make(IK_IMAGE);
    Str full = STR_INIT;
    resolve_rel(bd->base_dir, path, &full);
    const bool ok = read_binary(V(&full), &im.bytes) && image_size(&im.bytes, &im.px_w, &im.px_h, &im.ext) && im.px_w > 0 &&
                    im.px_h > 0;
    str_free(&full);
    if (!ok) {
        item_free(&im);
        runs_free(&caption);
        Runs r = ARRAY_INIT;
        Str t = str_from_cstr("[picture not found: ");
        appv(&t, path);
        app(&t, "]");
        Run p = plain(V(&t));
        str_free(&t);
        array_push(&r, p);
        push_para(items, para_make(PK_CAPTION, r));
        return;
    }
    str_set(&im.alt, alt);
    im.caption = caption;
    array_push(items, im);
}

static int cmp_int(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const int x = *(const int *)a, y = *(const int *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

// The lines of `text` as std::getline reads them: split at '\n', a last
// line without one kept when it is not empty.
static void each_line(StrView text, ParaKind kind, Item *code, Item *output) {
    size_t i = 0;
    while (i < text.len) {
        size_t j = i;
        while (j < text.len && text.ptr[j] != '\n') j++;
        Run r;
        memset(&r, 0, sizeof r);
        r.mono = true;
        r.text = str_from(sv_make(text.ptr + i, j - i));
        if (kind == PK_RESULT) str_set(&r.color, SV_LIT("57606A"));
        Runs rs = ARRAY_INIT;
        array_push(&rs, r);
        array_push(&(kind == PK_RESULT ? output : code)->paras, para_make(kind, rs));
        i = j + 1;
    }
}

static void builder_add_block(Builder *bd, const MepmlBlock *b, StrView label, Items *items) {
    switch (b->kind) {
        case MEPML_BLOCK_PARAGRAPH: push_para(items, para_make(PK_BODY, builder_runs_of(bd, &b->inlines))); break;
        case MEPML_BLOCK_HEADING: push_para(items, para_make(PK_HEADING, builder_runs_of(bd, &b->inlines))); break;
        case MEPML_BLOCK_LIST: {
            MepmlInts indents = {NULL, 0, 0};
            for (size_t k = 0; k < b->items.len; k++) array_push(&indents, b->items.items[k].indent);
            sort_like_std(indents.items, indents.len, sizeof(int), cmp_int, NULL);
            size_t u = 0;
            for (size_t k = 0; k < indents.len; k++)
                if (u == 0 || indents.items[u - 1] != indents.items[k]) indents.items[u++] = indents.items[k];
            indents.len = u;
            for (size_t k = 0; k < b->items.len; k++) {
                const MepmlListItem *it = &b->items.items[k];
                Runs rs = ARRAY_INIT;
                Para p = para_make(it->ordered ? PK_NUMBER : PK_BULLET, rs);
                p.level = (int)sort_lower_bound(indents.items, indents.len, sizeof(int), &it->indent, cmp_int, NULL);
                p.number = it->number;
                if (it->checkbox >= 0) {
                    Run c = plain(sv_from_cstr(it->checkbox ? "☑ " : "☐ "));
                    array_push(&p.runs, c);
                }
                Run none;
                memset(&none, 0, sizeof none);
                builder_runs(bd, &it->content, &none, &p.runs);
                push_para(items, p);
            }
            free(indents.items);
            break;
        }
        case MEPML_BLOCK_MATH_BLOCK: {
            Item m = item_make(IK_MATH);
            m.tex = str_from(V(&b->code));
            array_push(items, m);
            Runs cap = builder_caption(bd, b, label);
            if (cap.len > 0) push_para(items, para_make(PK_CAPTION, cap));
            else runs_free(&cap);
            break;
        }
        case MEPML_BLOCK_CODE: {
            bool show_code = true, show_results = true;
            mepml_code_exports(bd->doc, b, &show_code, &show_results, SV_LIT("both"));
            // The code and its results: two boxes, the results under the
            // code (DrawPane's cards, as a deck can show them).
            Item code = item_make(IK_CODE), output = item_make(IK_OUTPUT);
            if (show_code) each_line(V(&b->code), PK_CODE, &code, &output);
            StrList figures = STRLIST_INIT;
            // Markdown results are blocks of their own; HTML ones have
            // no place on a slide but their words.
            if (b->result_line_start >= 0 && show_results && !eq(&b->result_format, "markdown")) {
                Str text = STR_INIT;
                for (size_t k = 0; k < b->result_lines.len; k++) {
                    const StrView line = V(&b->result_lines.items[k]);
                    Str img = STR_INIT;
                    if (b->result_format.len == 0 && mepml_result_image_path(line, &img, NULL)) {
                        strlist_push(&figures, V(&img));
                    } else if (!eq(&b->result_format, "html")) {
                        appv(&text, line);
                        str_push(&text, '\n');
                    }
                    str_free(&img);
                }
                if (eq(&b->result_format, "html")) str_set(&text, SV_LIT("[HTML output]\n"));
                while (text.len > 0 && text.ptr[text.len - 1] == '\n') str_truncate(&text, text.len - 1);
                if (text.len > 0) each_line(V(&text), PK_RESULT, &code, &output);
                str_free(&text);
            }
            if (code.paras.len > 0) array_push(items, code);
            else item_free(&code);
            if (output.paras.len > 0) array_push(items, output);
            else item_free(&output);
            Runs cap = builder_caption(bd, b, label);
            for (size_t k = 0; k < figures.len; ++k)
                builder_picture(bd, items, V(&figures.items[k]), V(&b->alt), k + 1 == figures.len ? runs_dup(&cap) : (Runs)ARRAY_INIT);
            if (figures.len == 0 && cap.len > 0) push_para(items, para_make(PK_CAPTION, runs_dup(&cap)));
            runs_free(&cap);
            strlist_free(&figures);
            break;
        }
        case MEPML_BLOCK_IMAGE: builder_picture(bd, items, V(&b->value), V(&b->alt), builder_caption(bd, b, label)); break;
        case MEPML_BLOCK_VIDEO: {
            // (A deck cannot play it: the file is named where it goes.)
            Str t = str_from_cstr("[video: ");
            apps(&t, &b->value);
            app(&t, "]");
            Runs rs = ARRAY_INIT;
            Run r = plain(V(&t));
            str_free(&t);
            array_push(&rs, r);
            push_para(items, para_make(PK_CAPTION, rs));
            break;
        }
        case MEPML_BLOCK_SVG:
        case MEPML_BLOCK_HTML: {
            // Markup a deck cannot hold: what it shows, in words -- its
            // \alttext -- and its caption.
            if (b->alt.len > 0) {
                Str t = str_from_cstr("[");
                apps(&t, &b->alt);
                app(&t, "]");
                Runs rs = ARRAY_INIT;
                Run r = plain(V(&t));
                str_free(&t);
                array_push(&rs, r);
                push_para(items, para_make(PK_CAPTION, rs));
            }
            Runs cap = builder_caption(bd, b, label);
            if (cap.len > 0) push_para(items, para_make(PK_CAPTION, cap));
            else runs_free(&cap);
            break;
        }
        case MEPML_BLOCK_TABLE: {
            Item t = item_make(IK_TABLE);
            t.header_rows = b->header_rows;
            for (size_t r = 0; r < b->rows.len; r++) {
                Cells cells = ARRAY_INIT;
                for (size_t c = 0; c < b->rows.items[r].len; c++) {
                    Runs rs = builder_runs_of(bd, &b->rows.items[r].items[c].content);
                    array_push(&cells, rs);
                }
                array_push(&t.rows, cells);
            }
            t.caption = builder_caption(bd, b, label);
            if (t.rows.len > 0) array_push(items, t);
            else item_free(&t);
            break;
        }
        case MEPML_BLOCK_ABSTRACT: {
            MepmlInlinesList paras = {NULL, 0, 0};
            mepml_abstract_paragraphs(b, &paras);
            for (size_t k = 0; k < paras.len; k++) push_para(items, para_make(PK_BODY, builder_runs_of(bd, &paras.items[k])));
            mepml_inlines_list_free(&paras);
            break;
        }
        case MEPML_BLOCK_BOX_BEGIN: {
            // A deck has no box: the heading in the box's colour, bold.
            const MepmlBoxKind *k = mepml_find_box_kind(V(&b->keyword));
            Run kind_run;
            memset(&kind_run, 0, sizeof kind_run);
            kind_run.bold = true;
            // (Its label and colour are the style sheets' where they say.)
            MepmlBoxLook look;
            memset(&look, 0, sizeof look);
            mepml_export_box_look(bd->doc, V(&b->keyword), &look);
            // (HEAD's substr(1) would throw on an empty colour; a built-in
            // kind's always has its '#'.)
            if (k) str_set(&kind_run.color, look.color.len > 0 ? sv_tail(V(&look.color), 1) : SV_LIT(""));
            else str_set(&kind_run.color, SV_LIT("2C7FB8"));
            apps(&kind_run.text, &look.label);
            app(&kind_run.text, b->caption_inlines.len == 0 ? "" : ": ");
            mepml_box_look_free(&look);
            Runs rs = ARRAY_INIT;
            array_push(&rs, kind_run);
            Para p = para_make(PK_BODY, rs);
            Run title_style;
            memset(&title_style, 0, sizeof title_style);
            title_style.bold = true;
            if (b->caption_inlines.len > 0) builder_runs(bd, &b->caption_inlines, &title_style, &p.runs);
            push_para(items, p);
            if (b->inlines.len > 0) push_para(items, para_make(PK_BODY, builder_runs_of(bd, &b->inlines)));
            break;
        }
        case MEPML_BLOCK_BIBLIOGRAPHY: {
            int n = 0;
            for (size_t q = 0; q < bd->doc->cite_order.len; q++) {
                const StrView key = V(&bd->doc->cite_order.items[q]);
                const MepmlCitation *c = mepml_document_citation(bd->doc, key);
                MepmlCitation missing;
                // (HEAD's citations.at() would throw for a key with no
                // citation; the parser never leaves one in cite_order.)
                mepml_citation_init(&missing);
                if (!c) {
                    str_set(&missing.key, key);
                    c = &missing;
                }
                MepmlBibEntryParts e;
                memset(&e, 0, sizeof e);
                mepml_bib_entry(c, &e);
                mepml_citation_free(&missing);
                Str t = STR_INIT;
                str_appendf(&t, "[%d] ", ++n);
                apps(&t, &e.lead);
                Runs rs = ARRAY_INIT;
                Run lead = plain(V(&t));
                str_free(&t);
                array_push(&rs, lead);
                Para p = para_make(PK_BODY, rs);
                if (e.title.len > 0) {
                    Run tr = plain(V(&e.title));
                    tr.italic = true;
                    array_push(&p.runs, tr);
                }
                Run rest = plain(V(&e.rest));
                array_push(&p.runs, rest);
                mepml_bib_entry_parts_free(&e);
                push_para(items, p);
            }
            break;
        }
        case MEPML_BLOCK_CALLOUT:  // (a comment: the author's own note)
        case MEPML_BLOCK_COMMENT:
        case MEPML_BLOCK_META:
        case MEPML_BLOCK_IMPORT:
        case MEPML_BLOCK_CITATION:
        case MEPML_BLOCK_RULE:
        case MEPML_BLOCK_TABLE_OF_CONTENTS:
        case MEPML_BLOCK_SLIDE_BEGIN:
        case MEPML_BLOCK_SLIDE_END:
        case MEPML_BLOCK_BOX_END:
        case MEPML_BLOCK_LAYOUT_BEGIN:  // (a picture beside text is set in two columns anyway: Layout)
        case MEPML_BLOCK_LAYOUT_END:
        case MEPML_BLOCK_DEFINE:
        case MEPML_BLOCK_RAW: break;  // see builder_runs: no markup of its own
        case MEPML_BLOCK_COMMAND: {
            Runs rs = ARRAY_INIT;
            Run r = plain(V(&b->text));
            array_push(&rs, r);
            push_para(items, para_make(PK_BODY, rs));
            break;
        }
    }
}

static void builder_build(Builder *bd, Deck *d) {
    memset(d, 0, sizeof *d);
    str_set(&d->title, V(&bd->doc->title));
    mepml_meta_value(bd->doc, SV_LIT("subtitle"), &d->subtitle);
    mepml_meta_value(bd->doc, SV_LIT("author"), &d->author);
    mepml_meta_value(bd->doc, SV_LIT("date"), &d->date);
    StrList labels = STRLIST_INIT;
    mepml_block_labels(bd->doc, &labels);
    MepmlBools hidden = {NULL, 0, 0};
    mepml_export_hidden(bd->doc, &hidden);
    MepmlSlides slides = {NULL, 0, 0};
    mepml_slides(bd->doc, 0, &slides);
    for (size_t si = 0; si < slides.len; si++) {
        const MepmlSlide *sl = &slides.items[si];
        DeckSlide s;
        memset(&s, 0, sizeof s);
        for (size_t k = 0; k < bd->notes.len; k++) runs_free(&bd->notes.items[k]);
        bd->notes.len = 0;
        bool titled = false;
        for (size_t i = sl->first_block; i < sl->last_block; ++i) {
            const MepmlBlock *b = &bd->doc->blocks.items[i];
            if (hidden.items[i]) continue;
            if (!titled && b->kind == MEPML_BLOCK_HEADING) {
                runs_free(&s.title);
                s.title = builder_runs_of(bd, &b->inlines);
                titled = true;
                continue;
            }
            builder_add_block(bd, b, V(&labels.items[i]), &s.items);
        }
        for (size_t k = 0; k < bd->notes.len; k++) push_para(&s.items, para_make(PK_NOTE, bd->notes.items[k]));
        bd->notes.len = 0;
        array_push(&d->slides, s);
    }
    mepml_slides_free(&slides);
    free(hidden.items);
    strlist_free(&labels);
}

// --- Layout ---------------------------------------------------------------------
//
// In EMU (914400 to the inch) on a 13.333 x 7.5 in page. Heights are
// estimates -- no fonts are measured -- from a character's typical width.

#define kEmuIn 914400L
static const long kPageW = 12192000, kPageH = 6858000;
#define kMarginX (kEmuIn * 55 / 100)
#define kGap (kEmuIn * 12 / 100)
// A code block's results are marked by a bar this wide down their left
// edge, in the theme's accent1 (the editor's own output cards are set
// apart from the code the same way: another ground, no border).
#define kOutputBarW (kEmuIn * 5 / 100)
static const char *const kOutputAccent = "6B8AFD";

static double base_pt(ParaKind k) {
    switch (k) {
        case PK_HEADING: return 24;
        case PK_CODE:
        case PK_RESULT: return 15;
        case PK_CAPTION: return 14;
        case PK_NOTE: return 12;
        case PK_MATH: return 22;
        case PK_TITLE: return 40;
        case PK_SUBTITLE: return 24;
        case PK_BYLINE: return 20;
        default: return 22;
    }
}
static const double kTablePt = 16, kSlideTitlePt = 32;

static int chars_of(const Runs *runs) {
    int n = 0;
    for (size_t i = 0; i < runs->len; i++) {
        const Str *t = &runs->items[i].text;
        for (size_t k = 0; k < t->len; k++) n += ((unsigned char)t->ptr[k] & 0xC0) != 0x80;
    }
    return n;
}

// Height of `text` characters at `pt` in a box `width` wide.
static long text_height(int chars, double pt, bool mono, long width, double spacing) {
    const double char_in = pt / 72.0 * (mono ? 0.6 : 0.5);
    const double line_chars = dmax(1.0, ((double)width / kEmuIn - 0.2) / char_in);
    const double lines = dmax(1.0, ceil(chars / line_chars));
    return (long)((lines * pt * 1.2 + pt * spacing) / 72.0 * kEmuIn);
}

static bool mono_kind(ParaKind k) { return k == PK_CODE || k == PK_RESULT; }

// Space above a paragraph, in ems: list items sit closer together.
static double para_spacing(ParaKind k) {
    if (mono_kind(k)) return 0.0;
    return k == PK_BULLET || k == PK_NUMBER ? 0.15 : 0.35;
}

static long paras_height(const Paras *ps, long width, double scale) {
    long h = kEmuIn / 10;  // insets
    for (size_t i = 0; i < ps->len; i++) {
        const Para *p = &ps->items[i];
        h += text_height(chars_of(&p->runs) + 3 * p->level, base_pt(p->kind) * scale, mono_kind(p->kind), width,
                         para_spacing(p->kind));
    }
    return h;
}

static double sans_em(StrView text, bool bold, bool italic, bool mono);

typedef struct Longs {
    long *items;
    size_t len, cap;
} Longs;

// Column widths of a table, from its cells' widest text -- measured in the
// face the cells are set in, header rows bold, so that a header like
// "Estimate" is not a hair too narrow and broken over two lines (which
// makes the table taller than it was placed for).
static Longs table_columns(const Item *t, long width, double scale) {
    size_t cols = 0;
    for (size_t r = 0; r < t->rows.len; r++)
        if (t->rows.items[r].len > cols) cols = t->rows.items[r].len;
    double *want = xmalloc((cols ? cols : 1) * sizeof(double));
    for (size_t c = 0; c < cols; c++) want[c] = 1.0;
    for (size_t r = 0; r < t->rows.len; ++r) {
        const bool head = (int)r < t->header_rows;
        for (size_t c = 0; c < t->rows.items[r].len; ++c) {
            double em = 0;
            const Runs *cell = &t->rows.items[r].items[c];
            for (size_t k = 0; k < cell->len; k++) {
                const Run *run = &cell->items[k];
                em += sans_em(V(&run->text), run->bold || head, run->italic, run->mono);
            }
            want[c] = dmax(want[c], em);
        }
    }
    const double em_emu = kTablePt * scale / 72.0 * kEmuIn;
    double natural = 0;
    // (The cell's own margins, 0.15 in, and a little slack.)
    for (size_t c = 0; c < cols; c++) natural += want[c] = want[c] * em_emu + kEmuIn * 0.25;
    const double k = dmin(1.0, (double)width / natural);
    Longs out = ARRAY_INIT;
    for (size_t c = 0; c < cols; c++) array_push(&out, (long)(want[c] * k));
    free(want);
    return out;
}

static long table_height(const Item *t, long width, double scale) {
    Longs cols = table_columns(t, width, scale);
    long h = 0;
    for (size_t r = 0; r < t->rows.len; r++) {
        const Cells *row = &t->rows.items[r];
        long rh = 0;
        for (size_t c = 0; c < row->len && c < cols.len; ++c)
            rh = lmax(rh, text_height(chars_of(&row->items[c]), kTablePt * scale, false, cols.items[c], 0.0));
        h += rh + kEmuIn / 10;
    }
    array_free(&cols);
    return h;
}

// A display equation's type scale: the slide's, or smaller when the
// equation would be wider than the box.
static double math_scale(StrView tex, long width, double scale) {
    double wem = 0, hem = 0;
    tex_math_extent(tex, true, &wem, &hem, NULL);
    const double pt = base_pt(PK_MATH) * scale;
    const double width_in = wem * pt / 72.0, avail = (double)width / kEmuIn - 0.3;
    return width_in > avail && width_in > 0 ? scale * avail / width_in : scale;
}

static long math_height(StrView tex, long width, double scale) {
    double wem = 0, hem = 0;
    tex_math_extent(tex, true, &wem, &hem, NULL);
    const double pt = base_pt(PK_MATH) * math_scale(tex, width, scale);
    return (long)((hem * pt + pt * 0.5) / 72.0 * kEmuIn) + kEmuIn / 10;
}

// --- A paragraph as a formula ------------------------------------------------------
//
// Impress text cannot hold a formula, so a paragraph whose inline maths
// needs two dimensions (tex_needs_layout) becomes one formula object: its
// words and its maths set together by LibreOffice Math, from a StarMath
// annotation (the only way to give a formula's text the body's face).
// Formulas do not wrap, so the lines are broken here, from the real
// advance widths of that face; and since Impress stretches a formula to
// its frame, the frame is sized from the same measurements.

// Liberation Sans advance widths, in thousandths of an em, for U+0020..U+007E
// then U+00A0..U+00FF (regular, bold, italic, bold italic) -- the face
// Impress sets a formula's sans text in (tools: src/gfx/truetype.h).
static const unsigned short kSansWidths[4][191] = {
    {277, 277, 354, 556, 556, 889, 666, 190, 333, 333, 389, 583, 277, 333, 277, 277, 556, 556, 556, 556, 556, 556, 556, 556,
     556, 556, 277, 277, 583, 583, 583, 556, 1015, 666, 666, 722, 722, 666, 610, 777, 722, 277, 500, 666, 556, 833, 722, 777,
     666, 777, 722, 666, 610, 722, 666, 943, 666, 666, 610, 277, 277, 277, 469, 556, 333, 556, 556, 500, 556, 556, 277, 556,
     556, 222, 222, 500, 222, 833, 556, 556, 556, 556, 333, 500, 277, 556, 500, 722, 500, 500, 500, 333, 259, 333, 583, 277,
     333, 556, 556, 556, 556, 259, 556, 333, 736, 370, 556, 583, 333, 736, 552, 399, 548, 333, 333, 333, 576, 537, 333, 333,
     333, 365, 556, 833, 833, 833, 610, 666, 666, 666, 666, 666, 666, 1000, 722, 666, 666, 666, 666, 277, 277, 277, 277, 722,
     722, 777, 777, 777, 777, 777, 583, 777, 722, 722, 722, 722, 666, 666, 610, 556, 556, 556, 556, 556, 556, 889, 500, 556,
     556, 556, 556, 277, 277, 277, 277, 556, 556, 556, 556, 556, 556, 556, 548, 610, 556, 556, 556, 556, 500, 556, 500},  // regular
    {277, 333, 474, 556, 556, 889, 722, 237, 333, 333, 389, 583, 277, 333, 277, 277, 556, 556, 556, 556, 556, 556, 556, 556,
     556, 556, 333, 333, 583, 583, 583, 610, 975, 722, 722, 722, 722, 666, 610, 777, 722, 277, 556, 722, 610, 833, 722, 777,
     666, 777, 722, 666, 610, 722, 666, 943, 666, 666, 610, 333, 277, 333, 583, 556, 333, 556, 610, 556, 610, 556, 333, 610,
     610, 277, 277, 556, 277, 889, 610, 610, 610, 610, 389, 556, 333, 610, 556, 777, 556, 556, 500, 389, 279, 389, 583, 277,
     333, 556, 556, 556, 556, 279, 556, 333, 736, 370, 556, 583, 333, 736, 552, 399, 548, 333, 333, 333, 576, 556, 333, 333,
     333, 365, 556, 833, 833, 833, 610, 722, 722, 722, 722, 722, 722, 1000, 722, 666, 666, 666, 666, 277, 277, 277, 277, 722,
     722, 777, 777, 777, 777, 777, 583, 777, 722, 722, 722, 722, 666, 666, 610, 556, 556, 556, 556, 556, 556, 889, 556, 556,
     556, 556, 556, 277, 277, 277, 277, 610, 610, 610, 610, 610, 610, 610, 548, 610, 610, 610, 610, 610, 556, 610, 556},  // bold
    {277, 277, 354, 556, 556, 889, 666, 190, 333, 333, 389, 583, 277, 333, 277, 277, 556, 556, 556, 556, 556, 556, 556, 556,
     556, 556, 277, 277, 583, 583, 583, 556, 1015, 666, 666, 722, 722, 666, 610, 777, 722, 277, 500, 666, 556, 833, 722, 777,
     666, 777, 722, 666, 610, 722, 666, 943, 666, 666, 610, 277, 277, 277, 469, 556, 333, 556, 556, 500, 556, 556, 277, 556,
     556, 222, 222, 500, 222, 833, 556, 556, 556, 556, 333, 500, 277, 556, 500, 722, 500, 500, 500, 333, 259, 333, 583, 277,
     333, 556, 556, 556, 556, 259, 556, 333, 736, 370, 556, 583, 333, 736, 552, 399, 548, 333, 333, 333, 576, 537, 333, 333,
     333, 365, 556, 833, 833, 833, 610, 666, 666, 666, 666, 666, 666, 1000, 722, 666, 666, 666, 666, 277, 277, 277, 277, 722,
     722, 777, 777, 777, 777, 777, 583, 777, 722, 722, 722, 722, 666, 666, 610, 556, 556, 556, 556, 556, 556, 889, 500, 556,
     556, 556, 556, 277, 277, 277, 277, 556, 556, 556, 556, 556, 556, 556, 548, 610, 556, 556, 556, 556, 500, 556, 500},  // italic
    {277, 333, 474, 556, 556, 889, 722, 237, 333, 333, 389, 583, 277, 333, 277, 277, 556, 556, 556, 556, 556, 556, 556, 556,
     556, 556, 333, 333, 583, 583, 583, 610, 975, 722, 722, 722, 722, 666, 610, 777, 722, 277, 556, 722, 610, 833, 722, 777,
     666, 777, 722, 666, 610, 722, 666, 943, 666, 666, 610, 333, 277, 333, 583, 556, 333, 556, 610, 556, 610, 556, 333, 610,
     610, 277, 277, 556, 277, 889, 610, 610, 610, 610, 389, 556, 333, 610, 556, 777, 556, 556, 500, 389, 279, 389, 583, 277,
     333, 556, 556, 556, 556, 279, 556, 333, 736, 370, 556, 583, 333, 736, 552, 399, 548, 333, 333, 333, 576, 556, 333, 333,
     333, 365, 556, 833, 833, 833, 610, 722, 722, 722, 722, 722, 722, 1000, 722, 666, 666, 666, 666, 277, 277, 277, 277, 722,
     722, 777, 777, 777, 777, 777, 583, 777, 722, 722, 722, 722, 666, 666, 610, 556, 556, 556, 556, 556, 556, 889, 556, 556,
     556, 556, 556, 277, 277, 277, 277, 610, 610, 610, 610, 610, 610, 610, 548, 610, 610, 610, 610, 610, 556, 610, 556},  // bolditalic
};

// A run of `text`'s width in ems of the formula's text face (Liberation
// Sans; Liberation Mono for code).
static double sans_em(StrView text, bool bold, bool italic, bool mono) {
    const unsigned short *w = kSansWidths[(bold ? 1 : 0) + (italic ? 2 : 0)];
    double em = 0;
    for (size_t i = 0; i < text.len;) {
        const unsigned char c = (unsigned char)text.ptr[i];
        int cp = c, len = 1;
        if (c >= 0xF0) {
            cp = c & 0x07;
            len = 4;
        } else if (c >= 0xE0) {
            cp = c & 0x0F;
            len = 3;
        } else if (c >= 0xC0) {
            cp = c & 0x1F;
            len = 2;
        }
        for (int k = 1; k < len && i + (size_t)k < text.len; ++k) cp = cp << 6 | ((unsigned char)text.ptr[i + (size_t)k] & 0x3F);
        i += (size_t)len;
        if (mono) em += 0.6;
        else if (cp >= 0x20 && cp <= 0x7E) em += w[cp - 0x20] / 1000.0;
        else if (cp >= 0xA0 && cp <= 0xFF) em += w[95 + cp - 0xA0] / 1000.0;
        else em += 0.6;
    }
    return em;
}

// One unbreakable piece of a formula paragraph: a word of text (with the
// space after it) or a whole inline expression. Sizes in ems.
// Heights are split at the baseline the line's text sits on, so a line
// holding a superscript and a subscript is as tall as both.
typedef struct FormulaUnit {
    Run style;  // a word's run (`text` is the word), or the maths' (`tex`)
    double w, asc, desc;
} FormulaUnit;
typedef struct FormulaLine {
    struct {
        FormulaUnit *items;
        size_t len, cap;
    } units;
    double w, asc, desc;
} FormulaLine;
typedef struct FormulaLines {
    FormulaLine *items;
    size_t len, cap;
} FormulaLines;
static double line_h(const FormulaLine *l) { return l->asc + l->desc; }
static void formula_lines_free(FormulaLines *ls) {
    for (size_t i = 0; i < ls->len; i++) {
        for (size_t k = 0; k < ls->items[i].units.len; k++) run_free(&ls->items[i].units.items[k].style);
        array_free(&ls->items[i].units);
    }
    array_free(ls);
}
static const double kFormulaTextEm = 1.11;     // a line of text, as LibreOffice Math sets it
static const double kFormulaTextAscEm = 0.8;   // (math_markup.c's Extent::kAsc)
static const double kFormulaWidthScale = 1.03;  // LibreOffice Math's width for an em of ours (measured)

// Prose in StarMath: quoted, its quotes and backslashes escaped.
static void star_math_quote(StrView text, Str *o) {
    str_push(o, '"');
    for (size_t i = 0; i < text.len; i++) {
        const char c = text.ptr[i];
        if (c == '"' || c == '\\') str_push(o, '\\');
        str_push(o, c);
    }
    str_push(o, '"');
}
static const double kFormulaLineGapEm = 0.17;  // (measured)

// A paragraph's runs as the styles its text box would give them.
static Runs para_runs(const Para *p) {
    Runs runs = ARRAY_INIT;
    for (size_t i = 0; i < p->runs.len; i++) {
        Run r;
        run_copy(&r, &p->runs.items[i]);
        if (p->kind == PK_HEADING || p->kind == PK_TITLE) r.bold = true;
        if ((p->kind == PK_CAPTION || p->kind == PK_NOTE) && r.color.len == 0) str_set(&r.color, SV_LIT("59636E"));
        if (p->kind == PK_CAPTION && !r.bold) r.italic = true;
        if (mono_kind(p->kind)) r.mono = true;
        array_push(&runs, r);
    }
    return runs;
}

// Breaks `p` into lines at most `avail_em` wide.
static FormulaLines formula_lines(const Para *p, double avail_em) {
    struct {
        FormulaUnit *items;
        size_t len, cap;
    } units = ARRAY_INIT;
    Runs runs = para_runs(p);
    for (size_t q = 0; q < runs.len; q++) {
        const Run *r = &runs.items[q];
        if (r->tex.len > 0) {
            FormulaUnit u;
            memset(&u, 0, sizeof u);
            run_copy(&u.style, r);
            double h = 0;
            tex_math_extent(V(&r->tex), false, &u.w, &h, &u.asc);
            u.desc = h - u.asc;
            array_push(&units, u);
            continue;
        }
        size_t i = 0;
        const StrView t = V(&r->text);
        while (i < t.len) {
            size_t j = sv_find_char(t, ' ', i);
            if (j == SV_NPOS) {
                j = t.len;
            } else {
                while (j < t.len && t.ptr[j] == ' ') j++;
            }
            FormulaUnit u;
            memset(&u, 0, sizeof u);
            run_copy(&u.style, r);
            str_set(&u.style.text, sv_make(t.ptr + i, j - i));
            u.w = sans_em(V(&u.style.text), r->bold, r->italic, r->mono);
            u.asc = kFormulaTextAscEm;
            u.desc = kFormulaTextEm - kFormulaTextAscEm;
            array_push(&units, u);
            i = j;
        }
    }
    runs_free(&runs);
    FormulaLines lines = ARRAY_INIT;
    (void)array_push_zeroed(&lines, 1);
    for (size_t k = 0; k < units.len; k++) {
        FormulaUnit *u = &units.items[k];
        if (array_last(&lines).units.len > 0 && array_last(&lines).w + u->w > avail_em) (void)array_push_zeroed(&lines, 1);
        FormulaLine *l = &array_last(&lines);
        l->w += u->w;
        l->asc = dmax(l->asc, u->asc);
        l->desc = dmax(l->desc, u->desc);
        array_push(&l->units, *u);
    }
    array_free(&units);
    return lines;
}

// Where a formula paragraph's text starts, and how wide it may be: past
// the frame's padding (as a text box's), and a list item's label.
static const long kFormulaPadX = 90000, kFormulaPadY = 46800;  // 0.25 cm, 0.13 cm
static long formula_indent(const Para *p) {
    const bool list = p->kind == PK_BULLET || p->kind == PK_NUMBER;
    return kFormulaPadX + (list ? 324000L * p->level + 288000L : 0);  // odp_list_styles: 0.9 cm a level, 0.8 cm label
}

// A formula paragraph's lines at the slide's type scale, and its height.
static FormulaLines formula_para_lines(const Para *p, long width, double scale) {
    const double pt = base_pt(p->kind) * scale;
    const double avail = (double)(width - formula_indent(p) - kFormulaPadX) / kEmuIn * 72.0 / pt;
    return formula_lines(p, dmax(4.0, avail));
}
static double formula_lines_height_em(const FormulaLines *lines) {
    double h = 0;
    for (size_t i = 0; i < lines->len; i++) h += line_h(&lines->items[i]);
    return h + kFormulaLineGapEm * (double)(lines->len - 1);
}
static long formula_para_height(const Para *p, long width, double scale) {
    const double pt = base_pt(p->kind) * scale;
    FormulaLines lines = formula_para_lines(p, width, scale);
    const double em = formula_lines_height_em(&lines) + para_spacing(p->kind);
    formula_lines_free(&lines);
    return (long)(em * pt / 72.0 * kEmuIn) + 2 * kFormulaPadY;
}

static long caption_height(const Runs *cap, long width, double scale) {
    return cap->len == 0 ? 0 : text_height(chars_of(cap), base_pt(PK_CAPTION) * scale, false, width, 0.2) + kEmuIn / 20;
}

typedef enum ShapeKind { SK_TEXT, SK_CODE, SK_OUTPUT, SK_TABLE, SK_IMAGE, SK_CAPTION, SK_MATH, SK_FORMULA } ShapeKind;

typedef struct Shape {
    ShapeKind kind;
    long x, y, w, h;
    Paras paras;        // Text, Code, Caption (owned)
    const Item *item;   // Table, Image
    double scale;       // font sizes
    bool center;
    Str tex;  // Math
} Shape;

typedef struct Shapes {
    Shape *items;
    size_t len, cap;
} Shapes;

static Shape shape_make(void) {
    Shape s;
    memset(&s, 0, sizeof s);
    s.scale = 1.0;
    return s;
}
static void shape_free(Shape *s) {
    paras_free(&s->paras);
    str_free(&s->tex);
}
static void shapes_free(Shapes *l) {
    for (size_t i = 0; i < l->len; i++) shape_free(&l->items[i]);
    array_free(l);
}
// A caption shape's one paragraph: a copy of `cap`.
static void caption_para(Shape *c, const Runs *cap) { array_push(&c->paras, para_make(PK_CAPTION, runs_dup(cap))); }

// The space after items[i]: less between code and its results, which
// belong together.
static long gap_after(const Item *items, size_t n, size_t i) {
    return items[i].kind == IK_CODE && i + 1 < n && items[i + 1].kind == IK_OUTPUT ? kGap / 2 : kGap;
}

static long fixed_height(const Item *items, size_t n, long w, double s) {
    const long min_image = kEmuIn;
    long total = 0;
    for (size_t i = 0; i < n; ++i) {
        const Item *it = &items[i];
        if (it->kind == IK_TEXT || it->kind == IK_CODE || it->kind == IK_OUTPUT) total += paras_height(&it->paras, w, s);
        else if (it->kind == IK_TABLE) total += table_height(it, w, s) + caption_height(&it->caption, w, s);
        else if (it->kind == IK_MATH) total += math_height(V(&it->tex), w, s);
        else if (it->kind == IK_FORMULA) total += formula_para_height(&it->paras.items[0], w, s);
        else total += min_image + caption_height(&it->caption, w, s);
        total += gap_after(items, n, i);
    }
    return total;
}

// Places `items` in the box (x, y, w, h), shrinking fonts until they fit.
static void stack(const Item *items, size_t n, long x, long y, long w, long h, Shapes *out) {
    const long min_image = kEmuIn;
    double scale = 1.0;
    while (scale > 0.3 && fixed_height(items, n, w, scale) > h) scale -= 0.025;
    // What is left goes to the pictures, each at most its full-width height.
    long images = 0, spare = h - fixed_height(items, n, w, scale);
    for (size_t i = 0; i < n; i++) images += items[i].kind == IK_IMAGE;
    long cy = y;
    for (size_t i = 0; i < n; ++i) {
        const Item *it = &items[i];
        // A table's caption goes above it, as in the Beamer deck and the
        // HTML slideshow; a picture's below.
        const bool caption_above = it->kind == IK_TABLE && it->caption.len > 0;
        if (caption_above) {
            Shape c = shape_make();
            c.kind = SK_CAPTION;
            c.scale = scale;
            c.x = x;
            c.w = w;
            c.y = cy;
            c.h = caption_height(&it->caption, w, scale);
            c.center = true;
            caption_para(&c, &it->caption);
            array_push(out, c);
            cy += c.h;
        }
        Shape s = shape_make();
        s.scale = scale;
        s.x = x;
        s.w = w;
        s.y = cy;
        switch (it->kind) {
            case IK_TEXT:
            case IK_CODE:
            case IK_OUTPUT:
                s.kind = it->kind == IK_CODE ? SK_CODE : it->kind == IK_OUTPUT ? SK_OUTPUT : SK_TEXT;
                s.paras = paras_dup(&it->paras);
                s.h = paras_height(&it->paras, w, scale);
                break;
            case IK_FORMULA:
                s.kind = SK_FORMULA;
                s.paras = paras_dup(&it->paras);
                s.h = formula_para_height(&it->paras.items[0], w, scale);
                break;
            case IK_MATH:
                s.kind = SK_MATH;
                s.tex = str_from(V(&it->tex));
                s.scale = math_scale(V(&it->tex), w, scale);
                s.h = math_height(V(&it->tex), w, scale);
                break;
            case IK_TABLE: {
                s.kind = SK_TABLE;
                s.item = it;
                Longs cols = table_columns(it, w, scale);
                long tw = 0;
                for (size_t c = 0; c < cols.len; c++) tw += cols.items[c];
                array_free(&cols);
                s.w = tw;
                s.x = x + (w - tw) / 2;
                s.h = table_height(it, w, scale);
                break;
            }
            case IK_IMAGE: {
                s.kind = SK_IMAGE;
                s.item = it;
                const long full = (long)((double)w * it->px_h / it->px_w);
                long ih = lmin(full, min_image + lmax(0L, spare) / lmax(1L, images));
                ih = lmax(lmin(ih, full), lmin(full, kEmuIn / 2));
                s.h = ih;
                s.w = (long)((double)ih * it->px_w / it->px_h);
                s.x = x + (w - s.w) / 2;
                break;
            }
        }
        array_push(out, s);
        cy += s.h;
        if (it->caption.len > 0 && it->kind == IK_IMAGE) {
            Shape c = shape_make();
            c.kind = SK_CAPTION;
            c.scale = scale;
            c.x = x;
            c.w = w;
            c.y = cy;
            c.h = caption_height(&it->caption, w, scale);
            c.center = true;
            caption_para(&c, &it->caption);
            array_push(out, c);
            cy += c.h;
        }
        cy += gap_after(items, n, i);
    }
    // Still too tall at the smallest type: squeeze the boxes into the page
    // (the text boxes shrink their own text to fit -- normAutofit,
    // shrink-to-fit -- in the programs that open them).
    const long bottom = y + h;
    for (size_t i = 0; i < out->len; i++) {
        Shape *s = &out->items[i];
        if (s->y + s->h > bottom && s->kind != SK_IMAGE) {
            s->y = lmin(s->y, bottom - kEmuIn / 3);
            s->h = bottom - s->y;
        }
    }
}

typedef struct PlacedSlides {
    Shapes *items;
    size_t len, cap;
} PlacedSlides;

static void placed_free(PlacedSlides *l) {
    for (size_t i = 0; i < l->len; i++) shapes_free(&l->items[i]);
    array_free(l);
}

static Shapes layout_slide(const DeckSlide *s) {
    Shapes p = ARRAY_INIT;
    long top = kEmuIn / 2;
    if (s->title.len > 0) {
        Shape t = shape_make();
        t.kind = SK_TEXT;
        t.x = kMarginX;
        t.y = kEmuIn * 3 / 10;
        t.w = kPageW - 2 * kMarginX;
        t.h = kEmuIn * 95 / 100;
        array_push(&t.paras, para_make(PK_TITLE, runs_dup(&s->title)));
        // A long title steps down in size to stay on one line (down to
        // 22 pt): a second line would run into the slide's content.
        double title_em = 0;
        for (size_t i = 0; i < s->title.len; i++) {
            const Run *r = &s->title.items[i];
            title_em += sans_em(V(&r->text), true, r->italic, r->mono);
        }
        // (Measured in Liberation Sans; the face a reader substitutes is
        // often a little wider, and the box has its insets.)
        const double fit_pt = ((double)t.w / kEmuIn - 0.25) * 72.0 / dmax(1.0, title_em * 1.08);
        t.scale = dmax(22.0, dmin(kSlideTitlePt, fit_pt)) / base_pt(PK_TITLE);
        array_push(&p, t);
        top = kEmuIn * 135 / 100;
    }
    const long x = kMarginX, w = kPageW - 2 * kMarginX, h = kPageH - top - kEmuIn * 4 / 10;
    // One picture beside text (and no table): two columns, the picture
    // on the right -- unless it is so wide it wants the whole width.
    int images = 0, tables = 0, texts = 0;
    const Item *picture = NULL;
    for (size_t i = 0; i < s->items.len; i++) {
        const Item *it = &s->items.items[i];
        if (it->kind == IK_IMAGE) {
            ++images;
            picture = it;
        } else if (it->kind == IK_TABLE) {
            ++tables;
        } else {
            ++texts;
        }
    }
    // (HEAD's int `px_h * 16` wraps for a picture over 2^27 pixels high, as
    // x86 multiplies; the same wrap here.)
    if (images == 1 && tables == 0 && texts > 0 && picture->px_w < (int)((unsigned)picture->px_h * 16u) / 10) {
        const long left_w = w * 55 / 100, right_w = w - left_w - kGap * 2;
        // (Only text is left of the picture, and text shapes keep copies
        // of their paragraphs, so `left` only borrows the items.)
        Item *left = xmalloc((s->items.len ? s->items.len : 1) * sizeof(Item));
        size_t nl = 0;
        for (size_t i = 0; i < s->items.len; i++)
            if (&s->items.items[i] != picture) left[nl++] = s->items.items[i];
        stack(left, nl, x, top, left_w, h, &p);
        free(left);
        const long cap = caption_height(&picture->caption, right_w, 1.0);
        long ih = lmin(h - cap, (long)((double)right_w * picture->px_h / picture->px_w));
        Shape im = shape_make();
        im.kind = SK_IMAGE;
        im.item = picture;
        im.h = ih;
        im.w = (long)((double)ih * picture->px_w / picture->px_h);
        im.x = x + left_w + kGap * 2 + (right_w - im.w) / 2;
        im.y = top + (h - ih - cap) / 2;
        array_push(&p, im);
        if (cap > 0) {
            Shape c = shape_make();
            c.kind = SK_CAPTION;
            c.x = x + left_w + kGap * 2;
            c.w = right_w;
            c.y = im.y + ih;
            c.h = cap;
            c.center = true;
            caption_para(&c, &picture->caption);
            array_push(&p, c);
        }
        return p;
    }
    stack(s->items.items, s->items.len, x, top, w, h, &p);
    return p;
}

static void title_add(Shapes *p, long *y, ParaKind kind, const Str *text, long h) {
    if (text->len == 0) return;
    Shape s = shape_make();
    s.kind = SK_TEXT;
    s.x = kMarginX;
    s.w = kPageW - 2 * kMarginX;
    s.y = *y;
    s.h = h;
    s.center = true;
    Run r = plain(V(text));
    r.bold = kind == PK_TITLE;
    if (kind != PK_TITLE) str_set(&r.color, SV_LIT("59636E"));
    Runs rs = ARRAY_INIT;
    array_push(&rs, r);
    array_push(&s.paras, para_make(kind, rs));
    array_push(p, s);
    *y += h;
}

static Shapes layout_title(const Deck *d) {
    Shapes p = ARRAY_INIT;
    long y = kEmuIn * 22 / 10;
    title_add(&p, &y, PK_TITLE, &d->title, kEmuIn * 12 / 10);
    title_add(&p, &y, PK_SUBTITLE, &d->subtitle, kEmuIn * 8 / 10);
    y += kEmuIn / 4;
    title_add(&p, &y, PK_BYLINE, &d->author, kEmuIn * 5 / 10);
    title_add(&p, &y, PK_BYLINE, &d->date, kEmuIn * 5 / 10);
    return p;
}

// Impress only: each paragraph whose inline maths needs two dimensions
// comes out of its text box to be a formula of its own (see above).
static bool needs_formula(const Para *p) {
    if (mono_kind(p->kind) || p->kind == PK_TITLE) return false;
    for (size_t i = 0; i < p->runs.len; i++)
        if (p->runs.items[i].tex.len > 0 && tex_needs_layout(V(&p->runs.items[i].tex))) return true;
    return false;
}
static void split_formula_paragraphs(Deck *d) {
    for (size_t si = 0; si < d->slides.len; si++) {
        DeckSlide *s = &d->slides.items[si];
        Items items = ARRAY_INIT;
        for (size_t i = 0; i < s->items.len; i++) {
            Item *it = &s->items.items[i];
            if (it->kind != IK_TEXT) {
                array_push(&items, *it);
                continue;
            }
            Item text = item_make(IK_TEXT);
            for (size_t k = 0; k < it->paras.len; k++) {
                Para p = it->paras.items[k];
                if (!needs_formula(&p)) {
                    array_push(&text.paras, p);
                    continue;
                }
                if (text.paras.len > 0) array_push(&items, text);
                else item_free(&text);
                text = item_make(IK_TEXT);
                Item f = item_make(IK_FORMULA);
                array_push(&f.paras, p);
                array_push(&items, f);
            }
            if (text.paras.len > 0) array_push(&items, text);
            else item_free(&text);
            // (Its paragraphs moved: only the list itself is left.)
            array_free(&it->paras);
            item_free(it);
        }
        array_free(&s->items);
        s->items = items;
    }
}

static PlacedSlides layout(const Deck *d) {
    PlacedSlides out = ARRAY_INIT;
    if (d->title.len > 0 || d->subtitle.len > 0 || d->author.len > 0) {
        Shapes t = layout_title(d);
        array_push(&out, t);
    }
    for (size_t i = 0; i < d->slides.len; i++) {
        Shapes s = layout_slide(&d->slides.items[i]);
        array_push(&out, s);
    }
    return out;
}

// --- XML helpers ---------------------------------------------------------------------

static void x_esc(Str *o, StrView s) {
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        switch (c) {
            case '&': app(o, "&amp;"); break;
            case '<': app(o, "&lt;"); break;
            case '>': app(o, "&gt;"); break;
            case '"': app(o, "&quot;"); break;
            default:
                // XML 1.0 has no place for other control characters.
                if ((unsigned char)c < 0x20 && c != '\t' && c != '\n') break;
                str_push(o, c);
        }
    }
}

// Inline maths as ordinary runs: its typeset text, in the run's own style.
static Runs math_runs(const Run *r) {
    Runs out = ARRAY_INIT;
    TexTextRunList ms = tex_to_text_runs(V(&r->tex));
    for (size_t i = 0; i < ms.len; i++) {
        const TexTextRun *m = &ms.items[i];
        Run x;
        run_copy(&x, r);
        str_clear(&x.tex);
        str_set(&x.text, V(&m->text));
        x.italic = m->italic;
        x.bold = r->bold || m->bold;
        x.super = r->super || m->script > 0;
        x.sub = !x.super && (r->sub || m->script < 0);
        x.serif = true;
        array_push(&out, x);
    }
    tex_text_runs_free(&ms);
    return out;
}

// --- PowerPoint ---------------------------------------------------------------------------

static const char *const kPNs =
    "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
    "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" "
    "xmlns:p=\"http://schemas.openxmlformats.org/presentationml/2006/main\"";
static const char *const kXmlHead = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";
// A slide's equations: Office Math inside PowerPoint 2010's a14:m, behind
// markup compatibility's AlternateContent.
static const char *const kMathNs =
    "xmlns:mc=\"http://schemas.openxmlformats.org/markup-compatibility/2006\" "
    "xmlns:a14=\"http://schemas.microsoft.com/office/drawing/2010/main\" "
    "xmlns:m=\"http://schemas.openxmlformats.org/officeDocument/2006/math\"";
static const char *const kRelNs = "http://schemas.openxmlformats.org/officeDocument/2006/relationships/";

static const char *const kGroupProps =
    "<p:nvGrpSpPr><p:cNvPr id=\"1\" name=\"\"/><p:cNvGrpSpPr/><p:nvPr/></p:nvGrpSpPr>"
    "<p:grpSpPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"0\" cy=\"0\"/><a:chOff x=\"0\" y=\"0\"/><a:chExt cx=\"0\" cy=\"0\"/></a:xfrm></p:grpSpPr>";

typedef struct NamedBytes {
    Str a, b;
} NamedBytes;
typedef struct NamedBytesList {
    NamedBytes *items;
    size_t len, cap;
} NamedBytesList;
static void nbl_push(NamedBytesList *l, StrView a, StrView b) {
    NamedBytes nb = {str_from(a), str_from(b)};
    array_push(l, nb);
}
static void nbl_free(NamedBytesList *l) {
    for (size_t i = 0; i < l->len; i++) {
        str_free(&l->items[i].a);
        str_free(&l->items[i].b);
    }
    array_free(l);
}

typedef struct PptxSlideWriter {
    NamedBytesList rels;   // (type, target) from rId2 on
    NamedBytesList media;  // (zip name, bytes)
    StrMap link_ids;       // link -> its relationship's number
    int next_id;
    int *image_counter;
} PptxSlideWriter;

// Appends the new relationship's id.
static void pw_rel(PptxSlideWriter *w, StrView type, StrView target, Str *id) {
    nbl_push(&w->rels, type, target);
    str_appendf(id, "rId%zu", w->rels.len + 1);  // rId1 is the layout
}

static void lround_num(Str *o, double v) { appl(o, lround(v)); }

static void pw_run_xml(PptxSlideWriter *w, const Run *r, double pt, Str *o) {
    Str a = STR_INIT;
    app(&a, " lang=\"en-US\" sz=\"");
    lround_num(&a, pt * 100);
    app(&a, "\"");
    if (r->bold) app(&a, " b=\"1\"");
    if (r->italic) app(&a, " i=\"1\"");
    if (r->underline) app(&a, " u=\"sng\"");
    if (r->strike) app(&a, " strike=\"sngStrike\"");
    if (r->super) app(&a, " baseline=\"30000\"");
    if (r->sub) app(&a, " baseline=\"-25000\"");
    Str inner = STR_INIT;
    if (r->color.len > 0) {
        app(&inner, "<a:solidFill><a:srgbClr val=\"");
        apps(&inner, &r->color);
        app(&inner, "\"/></a:solidFill>");
    }
    // Every run names its face: a reader may carry a monospaced run's
    // face on into the runs after it (LibreOffice does).
    app(&inner, r->mono ? "<a:latin typeface=\"Consolas\"/><a:cs typeface=\"Consolas\"/>"
                        : "<a:latin typeface=\"+mn-lt\"/><a:cs typeface=\"+mn-cs\"/>");
    if (r->link.len > 0) {
        Str id = STR_INIT;
        const Str *known = strmap_get(&w->link_ids, V(&r->link));
        if (known) {
            apps(&id, known);
        } else {
            pw_rel(w, SV_LIT("hyperlink"), V(&r->link), &id);
            Str *slot = strmap_put(&w->link_ids, V(&r->link), NULL);
            *slot = str_from(V(&id));
        }
        app(&inner, "<a:hlinkClick r:id=\"");
        apps(&inner, &id);
        app(&inner, "\"/>");
        str_free(&id);
    }
    app(o, "<a:r><a:rPr");
    apps(o, &a);
    app(o, ">");
    apps(o, &inner);
    app(o, "</a:rPr><a:t>");
    x_esc(o, V(&r->text));
    app(o, "</a:t></a:r>");
    str_free(&a);
    str_free(&inner);
}

// Every run of an equation names Cambria Math, as PowerPoint's own do.
static void omml_run_props(double pt, Str *o) {
    app(o, "<a:rPr lang=\"en-US\" sz=\"");
    lround_num(o, pt * 100);
    app(o, "\"><a:latin typeface=\"Cambria Math\"/><a:cs typeface=\"Cambria Math\"/></a:rPr>");
}
static void omml(StrView tex, double pt, Str *o) {
    Str props = STR_INIT;
    omml_run_props(pt, &props);
    Str m = tex_to_omml(tex, V(&props));
    apps(o, &m);
    str_free(&m);
    str_free(&props);
}

static void pw_runs_as_math_text(PptxSlideWriter *w, const Run *r, double pt, Str *o) {
    Runs ms = math_runs(r);
    for (size_t i = 0; i < ms.len; i++) pw_run_xml(w, &ms.items[i], pt, o);
    runs_free(&ms);
}

// A display equation's paragraph: an Office equation when `math`, else
// the text it reads as (the shape's fallback).
static void pw_math_para_xml(PptxSlideWriter *w, StrView tex, double scale, bool math, Str *o) {
    const double pt = base_pt(PK_MATH) * scale;
    app(o, "<a:p><a:pPr algn=\"ctr\"><a:buNone/></a:pPr>");
    if (math) {
        app(o, "<a14:m><m:oMathPara><m:oMathParaPr><m:jc m:val=\"centerGroup\"/></m:oMathParaPr>");
        omml(tex, pt, o);
        app(o, "</m:oMathPara></a14:m>");
    } else {
        Run r;
        memset(&r, 0, sizeof r);
        r.tex = str_from(tex);
        pw_runs_as_math_text(w, &r, pt, o);
        run_free(&r);
    }
    app(o, "<a:endParaRPr lang=\"en-US\" sz=\"");
    lround_num(o, pt * 100);
    app(o, "\"/></a:p>");
}

// `math`: inline maths as Office equations rather than as text.
static void pw_para_xml(PptxSlideWriter *w, const Para *p, double scale, bool center, bool math, Str *o) {
    const double pt = base_pt(p->kind) * scale;
    Str ppr = STR_INIT;
    // A number ("10.") needs a wider hang than a bullet, or it runs
    // into its text.
    const long indent = p->kind == PK_NUMBER ? kEmuIn * 2 / 5 : kEmuIn * 3 / 10;
    if (p->kind == PK_BULLET || p->kind == PK_NUMBER) {
        app(&ppr, " marL=\"");
        appl(&ppr, indent * (p->level + 1));
        app(&ppr, "\" indent=\"-");
        appl(&ppr, indent);
        app(&ppr, "\"");
    } else if (center || p->kind == PK_MATH || p->kind == PK_CAPTION) {
        app(&ppr, " algn=\"ctr\"");
    }
    Str inner = STR_INIT;
    if (!mono_kind(p->kind) && p->kind != PK_TITLE) {
        app(&inner, "<a:spcBef><a:spcPts val=\"");
        lround_num(&inner, pt * 100 * para_spacing(p->kind));
        app(&inner, "\"/></a:spcBef>");
    }
    if (p->kind == PK_BULLET) {
        app(&inner, "<a:buFont typeface=\"Arial\"/><a:buChar char=\"");
        app(&inner, p->level % 2 ? "–" : "•");
        app(&inner, "\"/>");
    } else if (p->kind == PK_NUMBER) {
        app(&inner, "<a:buAutoNum type=\"arabicPeriod\" startAt=\"");
        appl(&inner, imax(1, p->number));
        app(&inner, "\"/>");
    } else {
        app(&inner, "<a:buNone/>");
    }
    app(o, "<a:p><a:pPr");
    apps(o, &ppr);
    app(o, ">");
    apps(o, &inner);
    app(o, "</a:pPr>");
    str_free(&ppr);
    str_free(&inner);
    for (size_t i = 0; i < p->runs.len; i++) {
        Run r;
        run_copy(&r, &p->runs.items[i]);
        if (p->kind == PK_HEADING || p->kind == PK_TITLE) r.bold = true;
        if (p->kind == PK_CAPTION || p->kind == PK_NOTE) {
            if (r.color.len == 0) str_set(&r.color, SV_LIT("59636E"));
        }
        if (p->kind == PK_CAPTION && !r.bold) r.italic = true;
        if (mono_kind(p->kind)) r.mono = true;
        if (r.tex.len > 0) {
            if (math) {
                app(o, "<a14:m>");
                omml(V(&r.tex), pt, o);
                app(o, "</a14:m>");
            } else {
                pw_runs_as_math_text(w, &r, pt, o);
            }
            run_free(&r);
            continue;
        }
        pw_run_xml(w, &r, pt, o);
        run_free(&r);
    }
    app(o, "<a:endParaRPr lang=\"en-US\" sz=\"");
    lround_num(o, pt * 100);
    app(o, "\"/></a:p>");
}

static void xfrm(const Shape *s, const char *ns, Str *o) {
    str_appendf(o, "<%s:xfrm><a:off x=\"%ld\" y=\"%ld\"/><a:ext cx=\"%ld\" cy=\"%ld\"/></%s:xfrm>", ns, s->x, s->y, s->w, s->h,
                ns);
}

static bool has_math(const Shape *s) {
    if (s->kind == SK_MATH) return true;
    for (size_t i = 0; i < s->paras.len; i++)
        for (size_t k = 0; k < s->paras.items[i].runs.len; k++)
            if (s->paras.items[i].runs.items[k].tex.len > 0) return true;
    return false;
}

static void pw_text_shape(PptxSlideWriter *w, const Shape *s, bool math, Str *o);
static void pw_picture_xml(PptxSlideWriter *w, const Shape *s, StrView bytes, StrView ext, StrView alt, Str *o);

// A shape holding maths twice over: with Office equations for the
// readers that know them (a14), and with its maths as text for the rest.
// A display equation's fallback is a picture of it when there is a
// renderer (as PowerPoint's own is), centred in the shape's box.
static void pw_math_text_shape(PptxSlideWriter *w, const Shape *s, Str *o) {
    const int id = w->next_id;
    Str with = STR_INIT;
    pw_text_shape(w, s, true, &with);
    w->next_id = id;
    Str fallback = STR_INIT;
    MepmlMathPicture pic = {STR_INIT, 0, 0};
    if (s->kind == SK_MATH && g_math_fn && g_math_fn(g_math_ctx, V(&s->tex), true, base_pt(PK_MATH) * s->scale, &pic) &&
        pic.png.len > 0 && pic.width_pt > 0) {
        Shape f = *s;
        f.w = (long)(pic.width_pt / 72.0 * kEmuIn);
        f.h = (long)(pic.height_pt / 72.0 * kEmuIn);
        if (f.w > s->w) {
            f.h = f.h * s->w / f.w;
            f.w = s->w;
        }
        f.x = s->x + (s->w - f.w) / 2;
        f.y = s->y + lmax(0L, (s->h - f.h) / 2);
        pw_picture_xml(w, &f, V(&pic.png), SV_LIT("png"), V(&s->tex), &fallback);
    } else {
        pw_text_shape(w, s, false, &fallback);
    }
    str_free(&pic.png);
    app(o, "<mc:AlternateContent><mc:Choice Requires=\"a14\">");
    apps(o, &with);
    app(o, "</mc:Choice><mc:Fallback>");
    apps(o, &fallback);
    app(o, "</mc:Fallback></mc:AlternateContent>");
    str_free(&with);
    str_free(&fallback);
}

// A code block's results: a bar in the accent colour down their left
// edge, the text inset past it (pw_text_shape).
static void pw_output_bar(PptxSlideWriter *w, const Shape *s, Str *o) {
    const int id = w->next_id++;
    Shape bar = *s;
    bar.w = kOutputBarW;
    str_appendf(o, "<p:sp><p:nvSpPr><p:cNvPr id=\"%d\" name=\"Output bar %d\"/><p:cNvSpPr/><p:nvPr/></p:nvSpPr><p:spPr>", id, id);
    xfrm(&bar, "a", o);
    app(o, "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom><a:solidFill><a:srgbClr val=\"");
    app(o, kOutputAccent);
    app(o, "\"/></a:solidFill><a:ln><a:noFill/></a:ln></p:spPr></p:sp>");
}

static void pw_text_shape(PptxSlideWriter *w, const Shape *s, bool math, Str *o) {
    const int id = w->next_id++;
    const bool code = s->kind == SK_CODE, output = s->kind == SK_OUTPUT;
    const char *fill = code     ? "<a:solidFill><a:srgbClr val=\"F6F8FA\"/></a:solidFill><a:ln w=\"9525\"><a:solidFill><a:srgbClr val=\"D0D7DE\"/></a:solidFill></a:ln>"
                       : output ? "<a:noFill/><a:ln><a:noFill/></a:ln>"
                                : "<a:noFill/>";
    str_appendf(o, "<p:sp><p:nvSpPr><p:cNvPr id=\"%d\" name=\"%s%d\"/><p:cNvSpPr txBox=\"1\"/><p:nvPr/></p:nvSpPr><p:spPr>", id,
                code ? "Code " : output ? "Output " : "Text ", id);
    xfrm(s, "a", o);
    app(o, "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom>");
    app(o, fill);
    app(o, "</p:spPr>");
    app(o, "<p:txBody><a:bodyPr wrap=\"square\" lIns=\"");
    if (output) appl(o, kOutputBarW + 137160);
    else app(o, "91440");
    app(o, "\" tIns=\"45720\" rIns=\"91440\" bIns=\"45720\" anchor=\"");
    app(o, s->paras.len == 1 && s->paras.items[0].kind == PK_TITLE ? "b" : "t");
    app(o, "\"><a:normAutofit/></a:bodyPr><a:lstStyle/>");
    if (s->kind == SK_MATH) pw_math_para_xml(w, V(&s->tex), s->scale, math, o);
    for (size_t i = 0; i < s->paras.len; i++) pw_para_xml(w, &s->paras.items[i], s->scale, s->center, math, o);
    app(o, "</p:txBody></p:sp>");
}

static void pw_picture_xml(PptxSlideWriter *w, const Shape *s, StrView bytes, StrView ext, StrView alt, Str *o) {
    const int id = w->next_id++;
    Str name = STR_INIT;
    str_appendf(&name, "image%d.", ++*w->image_counter);
    appv(&name, ext);
    Str zip_name = str_from_cstr("ppt/media/");
    apps(&zip_name, &name);
    nbl_push(&w->media, V(&zip_name), bytes);
    str_free(&zip_name);
    Str target = str_from_cstr("../media/");
    apps(&target, &name);
    Str rid = STR_INIT;
    pw_rel(w, SV_LIT("image"), V(&target), &rid);
    str_free(&target);
    str_free(&name);
    str_appendf(o, "<p:pic><p:nvPicPr><p:cNvPr id=\"%d\" name=\"Picture %d\" descr=\"", id, id);
    x_esc(o, alt);
    app(o, "\"/><p:cNvPicPr><a:picLocks noChangeAspect=\"1\"/></p:cNvPicPr><p:nvPr/></p:nvPicPr><p:blipFill><a:blip r:embed=\"");
    apps(o, &rid);
    app(o, "\"/><a:stretch><a:fillRect/></a:stretch></p:blipFill><p:spPr>");
    xfrm(s, "a", o);
    app(o, "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></p:spPr></p:pic>");
    str_free(&rid);
}

static void pw_image_shape(PptxSlideWriter *w, const Shape *s, Str *o) {
    pw_picture_xml(w, s, V(&s->item->bytes), V(&s->item->ext), V(&s->item->alt), o);
}

static void pw_table_shape(PptxSlideWriter *w, const Shape *s, Str *o) {
    const int id = w->next_id++;
    const Item *t = s->item;
    Longs cols = table_columns(t, s->w + 1, s->scale);
    str_appendf(o,
                "<p:graphicFrame><p:nvGraphicFramePr><p:cNvPr id=\"%d\" name=\"Table %d\"/><p:cNvGraphicFramePr><a:graphicFrameLocks "
                "noGrp=\"1\"/></p:cNvGraphicFramePr><p:nvPr/></p:nvGraphicFramePr>",
                id, id);
    xfrm(s, "p", o);
    app(o, "<a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/table\"><a:tbl><a:tblPr firstRow=\"");
    app(o, t->header_rows > 0 ? "1" : "0");
    app(o, "\"/><a:tblGrid>");
    for (size_t c = 0; c < cols.len; c++) str_appendf(o, "<a:gridCol w=\"%ld\"/>", cols.items[c]);
    app(o, "</a:tblGrid>");
    const long row_h = s->h / lmax(1, (long)t->rows.len);
    const char *line = "w=\"6350\"><a:solidFill><a:srgbClr val=\"BFC5CC\"/></a:solidFill>";
    for (size_t r = 0; r < t->rows.len; ++r) {
        const bool head = (int)r < t->header_rows;
        str_appendf(o, "<a:tr h=\"%ld\">", row_h);
        for (size_t c = 0; c < cols.len; ++c) {
            Runs rs = ARRAY_INIT;
            if (c < t->rows.items[r].len) rs = runs_dup(&t->rows.items[r].items[c]);
            Para p = para_make(PK_BODY, rs);
            for (size_t k = 0; k < p.runs.len; k++) p.runs.items[k].bold = p.runs.items[k].bold || head;
            Str para = STR_INIT;
            pw_para_xml(w, &p, kTablePt / base_pt(PK_BODY) * s->scale, false, false, &para);
            para_free(&p);
            // No space before a cell's only paragraph.
            const size_t sb = sv_find(V(&para), SV_LIT("<a:spcBef>"), 0);
            if (sb != SV_NPOS) str_erase(&para, sb, sv_find(V(&para), SV_LIT("</a:spcBef>"), 0) + 11 - sb);
            app(o, "<a:tc><a:txBody><a:bodyPr/><a:lstStyle/>");
            apps(o, &para);
            app(o, "</a:txBody><a:tcPr marL=\"68580\" marR=\"68580\" marT=\"34290\" marB=\"34290\">");
            str_free(&para);
            static const char *const sides[] = {"lnL", "lnR", "lnT", "lnB"};
            for (int k = 0; k < 4; k++) str_appendf(o, "<a:%s %s</a:%s>", sides[k], line, sides[k]);
            app(o, head ? "<a:solidFill><a:srgbClr val=\"E8EDF5\"/></a:solidFill>" : "<a:noFill/>");
            app(o, "</a:tcPr></a:tc>");
        }
        app(o, "</a:tr>");
    }
    app(o, "</a:tbl></a:graphicData></a:graphic></p:graphicFrame>");
    array_free(&cols);
}

static void pw_slide(PptxSlideWriter *w, const Shapes *ps, Str *o) {
    Str shapes = STR_INIT;
    for (size_t i = 0; i < ps->len; i++) {
        const Shape *s = &ps->items[i];
        if (s->kind == SK_IMAGE) pw_image_shape(w, s, &shapes);
        else if (s->kind == SK_TABLE) pw_table_shape(w, s, &shapes);
        else if (has_math(s)) pw_math_text_shape(w, s, &shapes);
        else if (s->kind == SK_OUTPUT) {
            pw_output_bar(w, s, &shapes);
            pw_text_shape(w, s, false, &shapes);
        } else pw_text_shape(w, s, false, &shapes);
    }
    app(o, kXmlHead);
    app(o, "<p:sld ");
    app(o, kPNs);
    app(o, " ");
    app(o, kMathNs);
    app(o, "><p:cSld><p:spTree>");
    app(o, kGroupProps);
    apps(o, &shapes);
    app(o, "</p:spTree></p:cSld><p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr></p:sld>");
    str_free(&shapes);
}

static void pw_rels(const PptxSlideWriter *w, Str *o) {
    app(o, kXmlHead);
    app(o, "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
           "<Relationship Id=\"rId1\" Type=\"");
    app(o, kRelNs);
    app(o, "slideLayout\" Target=\"../slideLayouts/slideLayout1.xml\"/>");
    for (size_t k = 0; k < w->rels.len; ++k) {
        str_appendf(o, "<Relationship Id=\"rId%ld\" Type=\"", (long)k + 2);
        app(o, kRelNs);
        apps(o, &w->rels.items[k].a);
        app(o, "\" Target=\"");
        x_esc(o, V(&w->rels.items[k].b));
        app(o, "\"");
        app(o, eq(&w->rels.items[k].a, "hyperlink") ? " TargetMode=\"External\"" : "");
        app(o, "/>");
    }
    app(o, "</Relationships>");
}

static void clr(Str *o, const char *name, const char *rgb) { str_appendf(o, "<a:%s><a:srgbClr val=\"%s\"/></a:%s>", name, rgb, name); }

static void pptx_theme(Str *o) {
    Str three_fills = STR_INIT, three_lines = STR_INIT, three_effects = STR_INIT;
    for (int k = 0; k < 3; ++k) {
        app(&three_fills, "<a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill>");
        app(&three_lines, "<a:ln w=\"6350\"><a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill></a:ln>");
        app(&three_effects, "<a:effectStyle><a:effectLst/></a:effectStyle>");
    }
    // Arial, not Office's Calibri: the layout above is measured in Liberation
    // Sans, which is Arial's metrics, and every reader has one or the other
    // -- where Calibri is missing (Linux) it falls back to something far
    // wider, and table headers and titles break over lines.
    const char *font = "<a:latin typeface=\"Arial\"/><a:ea typeface=\"\"/><a:cs typeface=\"\"/>";
    app(o, kXmlHead);
    app(o, "<a:theme xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" name=\"mep\"><a:themeElements>"
           "<a:clrScheme name=\"mep\">");
    clr(o, "dk1", "1F2328");
    clr(o, "lt1", "FFFFFF");
    clr(o, "dk2", "24292F");
    clr(o, "lt2", "F6F8FA");
    clr(o, "accent1", "6B8AFD");
    clr(o, "accent2", "E5A50A");
    clr(o, "accent3", "2F7D32");
    clr(o, "accent4", "C678DD");
    clr(o, "accent5", "0B7285");
    clr(o, "accent6", "C62828");
    clr(o, "hlink", "0B5CAD");
    clr(o, "folHlink", "8250DF");
    app(o, "</a:clrScheme><a:fontScheme name=\"mep\"><a:majorFont>");
    app(o, font);
    app(o, "</a:majorFont><a:minorFont>");
    app(o, font);
    app(o, "</a:minorFont></a:fontScheme><a:fmtScheme name=\"mep\"><a:fillStyleLst>");
    apps(o, &three_fills);
    app(o, "</a:fillStyleLst><a:lnStyleLst>");
    apps(o, &three_lines);
    app(o, "</a:lnStyleLst><a:effectStyleLst>");
    apps(o, &three_effects);
    app(o, "</a:effectStyleLst><a:bgFillStyleLst>");
    apps(o, &three_fills);
    app(o, "</a:bgFillStyleLst></a:fmtScheme></a:themeElements></a:theme>");
    str_free(&three_fills);
    str_free(&three_lines);
    str_free(&three_effects);
}

static void core_props(const Deck *d, Str *o) {
    app(o, kXmlHead);
    app(o, "<cp:coreProperties xmlns:cp=\"http://schemas.openxmlformats.org/package/2006/metadata/core-properties\" "
           "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:dcterms=\"http://purl.org/dc/terms/\" "
           "xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\"><dc:title>");
    x_esc(o, V(&d->title));
    app(o, "</dc:title><dc:creator>");
    x_esc(o, V(&d->author));
    app(o, "</dc:creator></cp:coreProperties>");
}

// The file at `path` (up to an embedded NUL in it, as the stream opened
// it) holding `bytes`; false with *error when it cannot be written.
static bool write_file(StrView path, const Str *bytes, Str *error) {
    Str p = str_from(path);
    FILE *f = fopen(str_cstr(&p), "wb");
    str_free(&p);
    bool ok = f != NULL;
    if (f) {
        if (bytes->len > 0 && fwrite(bytes->ptr, 1, bytes->len, f) != bytes->len) ok = false;
        fclose(f);
    }
    if (!ok) {
        if (error) {
            str_set(error, SV_LIT("cannot write "));
            appv(error, path);
        }
        return false;
    }
    return true;
}

// --- Impress ---------------------------------------------------------------------------------

static void cm(Str *o, long emu) { str_appendf(o, "%.3fcm", (double)emu / 360000.0); }
static void pt_str(Str *o, double pt) { str_appendf(o, "%.1fpt", pt); }

// ODF text: runs of spaces as <text:s/>, tabs as <text:tab/>.
static void odf_text(Str *o, StrView t) {
    size_t i = 0;
    while (i < t.len) {
        const char c = t.ptr[i];
        if (c == '\t') {
            app(o, "<text:tab/>");
            ++i;
        } else if (c == ' ' && (i == 0 || i + 1 == t.len || t.ptr[i + 1] == ' ')) {
            size_t j = i;
            while (j < t.len && t.ptr[j] == ' ') ++j;
            // One space inside the text stays a space; the rest are counted.
            if (i > 0 && j < t.len) {
                str_push(o, ' ');
                ++i;
            }
            if (j > i) str_appendf(o, "<text:s text:c=\"%ld\"/>", (long)(j - i));
            i = j;
        } else {
            x_esc(o, sv_make(&t.ptr[i], 1));
            ++i;
        }
    }
}

typedef struct Formula {
    Str name, mathml;  // mathml: the whole <math> document
    double pt;
} Formula;

typedef struct OdpWriter {
    StrMap text_styles;  // properties -> name's number
    StrMap para_styles;
    Str auto_styles;
    NamedBytesList pictures;  // (zip name, bytes)
    struct {
        Formula *items;
        size_t len, cap;
    } formulas;  // "Object N": a display equation's, or a formula paragraph's, object
} OdpWriter;

static void ow_text_style(OdpWriter *w, const Run *r, double pt, Str *o) {
    Str props = str_from_cstr("fo:font-size=\"");
    pt_str(&props, pt);
    app(&props, "\"");
    if (r->bold) app(&props, " fo:font-weight=\"bold\"");
    if (r->italic) app(&props, " fo:font-style=\"italic\"");
    if (r->underline)
        app(&props, " style:text-underline-style=\"solid\" style:text-underline-width=\"auto\" style:text-underline-color=\"font-color\"");
    if (r->strike) app(&props, " style:text-line-through-style=\"solid\"");
    if (r->super) app(&props, " style:text-position=\"super 58%\"");
    if (r->sub) app(&props, " style:text-position=\"sub 58%\"");
    if (r->color.len > 0) {
        app(&props, " fo:color=\"#");
        apps(&props, &r->color);
        app(&props, "\"");
    }
    if (r->mono) app(&props, " fo:font-family=\"'Liberation Mono'\" style:font-family-generic=\"modern\" style:font-pitch=\"fixed\"");
    else if (r->serif) app(&props, " fo:font-family=\"'Liberation Serif'\" style:font-family-generic=\"roman\"");
    const long *known = strmap_get(&w->text_styles, V(&props));
    if (known) {
        str_appendf(o, "T%ld", *known);
        str_free(&props);
        return;
    }
    const long n = (long)strmap_len(&w->text_styles) + 1;
    str_appendf(&w->auto_styles, "<style:style style:name=\"T%ld\" style:family=\"text\"><style:text-properties ", n);
    apps(&w->auto_styles, &props);
    app(&w->auto_styles, "/></style:style>");
    *(long *)strmap_put(&w->text_styles, V(&props), NULL) = n;
    str_appendf(o, "T%ld", n);
    str_free(&props);
}

// `pt`: the paragraph's own size, which a list's label is drawn at.
static void ow_para_style(OdpWriter *w, StrView props, double pt, Str *o) {
    Str key = str_from(props);
    str_push(&key, '|');
    pt_str(&key, pt);
    const long *known = strmap_get(&w->para_styles, V(&key));
    if (known) {
        str_appendf(o, "P%ld", *known);
        str_free(&key);
        return;
    }
    const long n = (long)strmap_len(&w->para_styles) + 1;
    str_appendf(&w->auto_styles, "<style:style style:name=\"P%ld\" style:family=\"paragraph\"><style:paragraph-properties ", n);
    appv(&w->auto_styles, props);
    app(&w->auto_styles, "/>");
    if (pt > 0) {
        app(&w->auto_styles, "<style:text-properties fo:font-size=\"");
        pt_str(&w->auto_styles, pt);
        app(&w->auto_styles, "\"/>");
    }
    app(&w->auto_styles, "</style:style>");
    *(long *)strmap_put(&w->para_styles, V(&key), NULL) = n;
    str_appendf(o, "P%ld", n);
    str_free(&key);
}

static void ow_span(OdpWriter *w, const Run *x, double pt, Str *o) {
    app(o, "<text:span text:style-name=\"");
    ow_text_style(w, x, pt, o);
    app(o, "\">");
    odf_text(o, V(&x->text));
    app(o, "</text:span>");
}

static void ow_para_xml(OdpWriter *w, const Para *p, double scale, bool center, Str *o) {
    const double pt = base_pt(p->kind) * scale;
    Str props = str_from_cstr("fo:margin-top=\"");
    if (mono_kind(p->kind) || p->kind == PK_TITLE) app(&props, "0cm");
    else pt_str(&props, pt * para_spacing(p->kind));
    app(&props, "\" fo:margin-bottom=\"0cm\"");
    if (center || p->kind == PK_MATH || p->kind == PK_CAPTION) app(&props, " fo:text-align=\"center\"");
    app(o, "<text:p text:style-name=\"");
    ow_para_style(w, V(&props), pt, o);
    app(o, "\">");
    str_free(&props);
    for (size_t i = 0; i < p->runs.len; i++) {
        Run r;
        run_copy(&r, &p->runs.items[i]);
        if (p->kind == PK_HEADING || p->kind == PK_TITLE) r.bold = true;
        if ((p->kind == PK_CAPTION || p->kind == PK_NOTE) && r.color.len == 0) str_set(&r.color, SV_LIT("59636E"));
        if (p->kind == PK_CAPTION && !r.bold) r.italic = true;
        if (mono_kind(p->kind)) r.mono = true;
        // Maths: its typeset text (a text box has no room for a formula).
        if (r.tex.len > 0) {
            Runs ms = math_runs(&r);
            for (size_t k = 0; k < ms.len; k++) ow_span(w, &ms.items[k], pt, o);
            runs_free(&ms);
            run_free(&r);
            continue;
        }
        // Impress reads a link as a field of plain text: the span goes outside.
        Str text = STR_INIT;
        if (r.link.len > 0) {
            app(&text, "<text:a xlink:type=\"simple\" xlink:href=\"");
            x_esc(&text, V(&r.link));
            app(&text, "\">");
            odf_text(&text, V(&r.text));
            app(&text, "</text:a>");
        } else {
            odf_text(&text, V(&r.text));
        }
        app(o, "<text:span text:style-name=\"");
        ow_text_style(w, &r, pt, o);
        app(o, "\">");
        apps(o, &text);
        app(o, "</text:span>");
        str_free(&text);
        run_free(&r);
    }
    app(o, "</text:p>");
}

// A list item: its paragraph inside `level + 1` nested lists, the
// number carried on the innermost item.
static void ow_list_xml(OdpWriter *w, const Para *p, double scale, Str *o) {
    const char *style = p->kind == PK_NUMBER ? "LNum" : "LBul";
    Str open = STR_INIT, close = STR_INIT;
    for (int k = 0; k <= p->level; ++k) {
        if (k == 0) str_appendf(&open, "<text:list text:style-name=\"%s\">", style);
        else app(&open, "<text:list>");
        if (k == p->level && p->kind == PK_NUMBER) str_appendf(&open, "<text:list-item text:start-value=\"%d\">", imax(1, p->number));
        else app(&open, "<text:list-item>");
        str_insert(&close, 0, SV_LIT("</text:list-item></text:list>"));
    }
    apps(o, &open);
    ow_para_xml(w, p, scale, false, o);
    apps(o, &close);
    str_free(&open);
    str_free(&close);
}

static void frame_open(const Shape *s, const char *style, Str *o) {
    str_appendf(o, "<draw:frame draw:style-name=\"%s\" draw:layer=\"layout\" svg:x=\"", style);
    cm(o, s->x);
    app(o, "\" svg:y=\"");
    cm(o, s->y);
    app(o, "\" svg:width=\"");
    cm(o, s->w);
    app(o, "\" svg:height=\"");
    cm(o, s->h);
    app(o, "\">");
}
static void frame(const Shape *s, const char *style, StrView inner, Str *o) {
    frame_open(s, style, o);
    appv(o, inner);
    app(o, "</draw:frame>");
}

static void ow_text_shape(OdpWriter *w, const Shape *s, Str *o) {
    Str body = STR_INIT;
    for (size_t i = 0; i < s->paras.len; i++) {
        const Para *p = &s->paras.items[i];
        if (p->kind == PK_BULLET || p->kind == PK_NUMBER) ow_list_xml(w, p, s->scale, &body);
        else ow_para_xml(w, p, s->scale, s->center, &body);
    }
    const bool title = s->paras.len == 1 && s->paras.items[0].kind == PK_TITLE;
    Str inner = str_from_cstr("<draw:text-box>");
    apps(&inner, &body);
    app(&inner, "</draw:text-box>");
    if (s->kind == SK_OUTPUT) {
        // The results' bar, down their left edge.
        app(o, "<draw:rect draw:style-name=\"grOutputBar\" draw:layer=\"layout\" svg:x=\"");
        cm(o, s->x);
        app(o, "\" svg:y=\"");
        cm(o, s->y);
        app(o, "\" svg:width=\"");
        cm(o, kOutputBarW);
        app(o, "\" svg:height=\"");
        cm(o, s->h);
        app(o, "\"/>");
    }
    frame(s, s->kind == SK_CODE ? "grCode" : s->kind == SK_OUTPUT ? "grOutput" : title ? "grTitle" : "grText", V(&inner), o);
    str_free(&inner);
    str_free(&body);
}

static void ow_image_shape(OdpWriter *w, const Shape *s, Str *o) {
    const Item *im = s->item;
    Str name = STR_INIT;
    str_appendf(&name, "Pictures/image%ld.", (long)w->pictures.len + 1);
    apps(&name, &im->ext);
    nbl_push(&w->pictures, V(&name), V(&im->bytes));
    Str inner = str_from_cstr("<draw:image xlink:href=\"");
    apps(&inner, &name);
    app(&inner, "\" xlink:type=\"simple\" xlink:show=\"embed\" xlink:actuate=\"onLoad\"><text:p/></draw:image>");
    if (im->alt.len > 0) {
        app(&inner, "<svg:title>");
        x_esc(&inner, V(&im->alt));
        app(&inner, "</svg:title><svg:desc>");
        x_esc(&inner, V(&im->alt));
        app(&inner, "</svg:desc>");
    }
    frame(s, "grImage", V(&inner), o);
    str_free(&inner);
    str_free(&name);
}

static void ow_formula_push(OdpWriter *w, Str *name, Str mathml, double pt) {
    str_appendf(name, "Object %ld", (long)w->formulas.len + 1);
    Formula f = {str_from(V(name)), mathml, pt};
    array_push(&w->formulas, f);
}

static void object_frame(const Shape *f, const Str *name, Str *o) {
    frame_open(f, "grMath", o);
    app(o, "<draw:object xlink:href=\"./");
    apps(o, name);
    app(o, "\" xlink:type=\"simple\" xlink:show=\"embed\" xlink:actuate=\"onLoad\"/>");
    app(o, "</draw:frame>");
}

// A display equation: a formula object of its own, centred in its box.
// Impress stretches a formula to fill its frame, so the frame is the
// formula's own size (tex_math_extent), not the box's.
static void ow_formula_shape(OdpWriter *w, const Shape *s, Str *o) {
    const double pt = base_pt(PK_MATH) * s->scale;
    Str name = STR_INIT;
    ow_formula_push(w, &name, tex_to_libreoffice_mathml(V(&s->tex), true), pt);
    double wem = 0, hem = 0;
    tex_math_extent(V(&s->tex), true, &wem, &hem, NULL);
    Shape f = *s;
    f.w = lmin(s->w, (long)(wem * pt / 72.0 * kEmuIn));
    f.h = lmin(s->h, (long)(hem * pt / 72.0 * kEmuIn));
    f.x = s->x + (s->w - f.w) / 2;
    f.y = s->y + (s->h - f.h) / 2;
    object_frame(&f, &name, o);
    str_free(&name);
}

// Whether two runs set as one piece of a formula line's text.
static bool same_text_style(const Run *a, const Run *b) {
    return a->bold == b->bold && a->italic == b->italic && a->mono == b->mono && a->underline == b->underline &&
           a->strike == b->strike && sv_eq(V(&a->color), V(&b->color));
}

// A formula paragraph (split_formula_paragraphs): its object, and a list
// item's label as text beside it.
static void ow_formula_para_shape(OdpWriter *w, const Shape *s, Str *o) {
    const Para *p = &s->paras.items[0];
    const double pt = base_pt(p->kind) * s->scale;
    FormulaLines lines = formula_para_lines(p, s->w, s->scale);
    Str star = STR_INIT, mml = str_from_cstr("<mtable columnalign=\"left\">");
    for (size_t k = 0; k < lines.len; ++k) {
        app(&star, k ? " newline alignl" : "alignl");
        app(&mml, "<mtr><mtd><mrow>");
        // The line's words run together into one string per style: each
        // separate element would get Math's own gap on either side.
        Runs pieces = ARRAY_INIT;
        for (size_t q = 0; q < lines.items[k].units.len; q++) {
            const Run *r = &lines.items[k].units.items[q].style;
            if (pieces.len > 0 && r->tex.len == 0 && array_last(&pieces).tex.len == 0 && same_text_style(&array_last(&pieces), r)) {
                apps(&array_last(&pieces).text, &r->text);
                continue;
            }
            Run c;
            run_copy(&c, r);
            array_push(&pieces, c);
        }
        for (size_t q = 0; q < pieces.len; q++) {
            const Run *r = &pieces.items[q];
            if (r->tex.len > 0) {
                app(&star, " {");
                Str sm = tex_to_starmath(V(&r->tex), false);
                apps(&star, &sm);
                str_free(&sm);
                app(&star, "}");
                Str body = tex_to_mathml_body(V(&r->tex), false);
                apps(&mml, &body);
                str_free(&body);
                continue;
            }
            Str t = str_from(V(&r->text));
            // (Trailing space at a line's end is not part of the line.)
            if (q + 1 == pieces.len)
                while (t.len > 0 && t.ptr[t.len - 1] == ' ') str_truncate(&t, t.len - 1);
            if (t.len == 0) {
                str_free(&t);
                continue;
            }
            Str word = str_from_cstr(r->mono ? "font fixed " : "font sans ");
            app(&word, r->bold ? "bold " : "");
            app(&word, r->italic ? "ital " : "");
            star_math_quote(V(&t), &word);
            if (r->underline) {
                str_insert(&word, 0, SV_LIT("underline{"));
                str_push(&word, '}');
            }
            if (r->strike) {
                str_insert(&word, 0, SV_LIT("overstrike{"));
                str_push(&word, '}');
            }
            if (r->color.len > 0) {
                Str c = str_from_cstr("color hex ");
                apps(&c, &r->color);
                app(&c, " {");
                apps(&c, &word);
                app(&c, "}");
                str_free(&word);
                word = c;
            }
            str_push(&star, ' ');
            apps(&star, &word);
            str_free(&word);
            const char *variant = r->mono                    ? "monospace"
                                  : r->bold && r->italic ? "sans-serif-bold-italic"
                                  : r->bold              ? "bold-sans-serif"
                                  : r->italic            ? "sans-serif-italic"
                                                         : "sans-serif";
            Str edge = str_from(V(&t));
            if (edge.ptr[0] == ' ') {
                str_erase(&edge, 0, 1);
                str_insert(&edge, 0, SV_LIT("\xc2\xa0"));
            }
            if (edge.ptr[edge.len - 1] == ' ') {
                str_truncate(&edge, edge.len - 1);
                app(&edge, "\xc2\xa0");
            }
            str_appendf(&mml, "<mtext mathvariant=\"%s\"", variant);
            if (r->color.len > 0) {
                app(&mml, " mathcolor=\"#");
                apps(&mml, &r->color);
                app(&mml, "\"");
            }
            app(&mml, ">");
            x_esc(&mml, V(&edge));
            app(&mml, "</mtext>");
            str_free(&edge);
            str_free(&t);
        }
        runs_free(&pieces);
        app(&mml, "</mrow></mtd></mtr>");
    }
    app(&mml, "</mtable>");
    Str doc = str_from_cstr("<math xmlns=\"http://www.w3.org/1998/Math/MathML\" display=\"inline\"><semantics>");
    apps(&doc, &mml);
    app(&doc, "<annotation encoding=\"StarMath 5.0\">");
    x_esc(&doc, V(&star));
    app(&doc, "</annotation></semantics></math>");
    Str name = STR_INIT;
    ow_formula_push(w, &name, doc, pt);
    double wem = 0;
    for (size_t k = 0; k < lines.len; k++) wem = dmax(wem, lines.items[k].w);
    const long space = (long)(pt * para_spacing(p->kind) / 72.0 * kEmuIn);
    Shape f = *s;
    f.x = s->x + formula_indent(p);
    f.y = s->y + kFormulaPadY + space;
    f.w = lmin(s->w - formula_indent(p), (long)(wem * kFormulaWidthScale * pt / 72.0 * kEmuIn));
    f.h = (long)(formula_lines_height_em(&lines) * pt / 72.0 * kEmuIn);
    object_frame(&f, &name, o);
    if (p->kind == PK_BULLET || p->kind == PK_NUMBER) {
        // The label, a text box of the list's own, level with the first line.
        Shape label = *s;
        label.x = s->x + kFormulaPadX + 324000L * p->level;
        label.w = 288000L + 2 * kFormulaPadX;
        // On the first line's baseline: its text's top is that line's
        // ascent less a line of text's.
        const long text_h = (long)(kFormulaTextEm * pt / 72.0 * kEmuIn);
        label.y = f.y + (long)((lines.items[0].asc - kFormulaTextAscEm) * pt / 72.0 * kEmuIn) - kFormulaPadY;
        label.h = text_h + 2 * kFormulaPadY;
        Run r;
        memset(&r, 0, sizeof r);
        if (p->kind == PK_NUMBER) str_appendf(&r.text, "%d.", imax(1, p->number));
        else app(&r.text, p->level % 2 ? "–" : "•");
        label.x -= kFormulaPadX;
        Str inner = str_from_cstr("<draw:text-box><text:p text:style-name=\"");
        ow_para_style(w, SV_LIT("fo:margin-top=\"0cm\" fo:margin-bottom=\"0cm\""), 0, &inner);
        app(&inner, "\"><text:span text:style-name=\"");
        ow_text_style(w, &r, pt, &inner);
        app(&inner, "\">");
        x_esc(&inner, V(&r.text));
        app(&inner, "</text:span></text:p></draw:text-box>");
        frame(&label, "grTitle", V(&inner), o);
        str_free(&inner);
        run_free(&r);
    }
    str_free(&name);
    str_free(&star);
    str_free(&mml);
    formula_lines_free(&lines);
}

static void ow_table_shape(OdpWriter *w, const Shape *s, Str *o) {
    const Item *t = s->item;
    Longs cols = table_columns(t, s->w + 1, s->scale);
    Str tbl = str_from_cstr("<table:table>");
    for (size_t c = 0; c < cols.len; ++c) {
        Str name = STR_INIT;
        str_appendf(&name, "co%ld_%ld", (long)w->auto_styles.len, (long)c);
        app(&w->auto_styles, "<style:style style:name=\"");
        apps(&w->auto_styles, &name);
        app(&w->auto_styles, "\" style:family=\"table-column\"><style:table-column-properties style:column-width=\"");
        cm(&w->auto_styles, cols.items[c]);
        app(&w->auto_styles, "\"/></style:style>");
        app(&tbl, "<table:table-column table:style-name=\"");
        apps(&tbl, &name);
        app(&tbl, "\"/>");
        str_free(&name);
    }
    const long row_h = s->h / lmax(1, (long)t->rows.len);
    Str row_style = STR_INIT;
    str_appendf(&row_style, "ro%ld", (long)w->auto_styles.len);
    app(&w->auto_styles, "<style:style style:name=\"");
    apps(&w->auto_styles, &row_style);
    app(&w->auto_styles, "\" style:family=\"table-row\"><style:table-row-properties style:row-height=\"");
    cm(&w->auto_styles, row_h);
    app(&w->auto_styles, "\"/></style:style>");
    for (size_t r = 0; r < t->rows.len; ++r) {
        const bool head = (int)r < t->header_rows;
        app(&tbl, "<table:table-row table:style-name=\"");
        apps(&tbl, &row_style);
        app(&tbl, "\">");
        for (size_t c = 0; c < cols.len; ++c) {
            Runs rs = ARRAY_INIT;
            if (c < t->rows.items[r].len) rs = runs_dup(&t->rows.items[r].items[c]);
            for (size_t k = 0; k < rs.len; k++) rs.items[k].bold = rs.items[k].bold || head;
            const double pt = kTablePt * s->scale;
            Str para = str_from_cstr("<text:p text:style-name=\"");
            ow_para_style(w, SV_LIT("fo:margin-top=\"0cm\" fo:margin-bottom=\"0cm\""), 0, &para);
            app(&para, "\">");
            for (size_t k = 0; k < rs.len; k++) {
                const Run *run = &rs.items[k];
                if (run->tex.len == 0) {
                    ow_span(w, run, pt, &para);
                } else {
                    Runs ms = math_runs(run);
                    for (size_t q = 0; q < ms.len; q++) ow_span(w, &ms.items[q], pt, &para);
                    runs_free(&ms);
                }
            }
            app(&para, "</text:p>");
            str_appendf(&tbl, "<table:table-cell table:style-name=\"%s\">", head ? "ceHead" : "ceBody");
            apps(&tbl, &para);
            app(&tbl, "</table:table-cell>");
            str_free(&para);
            runs_free(&rs);
        }
        app(&tbl, "</table:table-row>");
    }
    app(&tbl, "</table:table>");
    frame(s, "grTable", V(&tbl), o);
    str_free(&tbl);
    str_free(&row_style);
    array_free(&cols);
}

static void ow_page(OdpWriter *w, const Shapes *ps, int n, Str *o) {
    str_appendf(o, "<draw:page draw:name=\"page%d\" draw:style-name=\"dp1\" draw:master-page-name=\"Default\">", n);
    for (size_t i = 0; i < ps->len; i++) {
        const Shape *s = &ps->items[i];
        if (s->kind == SK_IMAGE) ow_image_shape(w, s, o);
        else if (s->kind == SK_TABLE) ow_table_shape(w, s, o);
        else if (s->kind == SK_MATH) ow_formula_shape(w, s, o);
        else if (s->kind == SK_FORMULA) ow_formula_para_shape(w, s, o);
        else ow_text_shape(w, s, o);
    }
    app(o, "</draw:page>");
}

static const char *const kOdfNs =
    "xmlns:office=\"urn:oasis:names:tc:opendocument:xmlns:office:1.0\" "
    "xmlns:style=\"urn:oasis:names:tc:opendocument:xmlns:style:1.0\" "
    "xmlns:text=\"urn:oasis:names:tc:opendocument:xmlns:text:1.0\" "
    "xmlns:table=\"urn:oasis:names:tc:opendocument:xmlns:table:1.0\" "
    "xmlns:draw=\"urn:oasis:names:tc:opendocument:xmlns:drawing:1.0\" "
    "xmlns:fo=\"urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0\" "
    "xmlns:xlink=\"http://www.w3.org/1999/xlink\" "
    "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
    "xmlns:meta=\"urn:oasis:names:tc:opendocument:xmlns:meta:1.0\" "
    "xmlns:svg=\"urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0\" "
    "xmlns:presentation=\"urn:oasis:names:tc:opendocument:xmlns:presentation:1.0\" "
    "office:version=\"1.3\"";

static void odp_list_styles(Str *o) {
    Str bul = str_from_cstr("<text:list-style style:name=\"LBul\">"), num = str_from_cstr("<text:list-style style:name=\"LNum\">");
    for (int l = 1; l <= 9; ++l) {
        char props[160];
        snprintf(props, sizeof props, "<style:list-level-properties text:space-before=\"%.2fcm\" text:min-label-width=\"0.8cm\"/>",
                 (l - 1) * 0.9);
        str_appendf(&bul,
                    "<text:list-level-style-bullet text:level=\"%d\" text:bullet-char=\"%s\" text:bullet-relative-size=\"100%%\">%s"
                    "<style:text-properties fo:font-family=\"'Liberation Sans'\" fo:font-size=\"100%%\"/></text:list-level-style-bullet>",
                    l, l % 2 ? "•" : "–", props);
        str_appendf(&num,
                    "<text:list-level-style-number text:level=\"%d\" style:num-format=\"1\" style:num-suffix=\".\">%s"
                    "<style:text-properties fo:font-size=\"100%%\"/></text:list-level-style-number>",
                    l, props);
    }
    apps(o, &bul);
    app(o, "</text:list-style>");
    apps(o, &num);
    app(o, "</text:list-style>");
    str_free(&bul);
    str_free(&num);
}

static void entry(ZipEntries *l, const char *name, const Str *data, bool store) { zip_entries_push(l, sv_from_cstr(name), V(data), store); }

static bool no_slides(const Deck *deck, Str *error) {
    if (deck->slides.len > 0) return false;
    if (error) str_set(error, SV_LIT("no \\slide in the document to export"));
    return true;
}

bool mepml_write_pptx(const MepmlDocument *doc, StrView path, StrView base_dir, Str *error) {
    Builder bd;
    memset(&bd, 0, sizeof bd);
    bd.doc = doc;
    bd.base_dir = base_dir;
    bd.styler = mepml_export_text_styler_new(doc);
    Deck deck;
    builder_build(&bd, &deck);
    mepml_export_text_styler_free(bd.styler);
    for (size_t k = 0; k < bd.notes.len; k++) runs_free(&bd.notes.items[k]);
    array_free(&bd.notes);
    if (no_slides(&deck, error)) {
        deck_free(&deck);
        return false;
    }
    PlacedSlides placed = layout(&deck);
    ZipEntries entries = {NULL, 0, 0};
    int images = 0;
    Str slide_ids = STR_INIT, pres_rels = STR_INIT, overrides = STR_INIT;
    for (size_t k = 0; k < placed.len; ++k) {
        PptxSlideWriter w;
        memset(&w, 0, sizeof w);
        w.next_id = 2;
        strmap_init(&w.link_ids, sizeof(Str));
        w.image_counter = &images;
        const long n = (long)k + 1;
        Str name = STR_INIT, body = STR_INIT;
        str_appendf(&name, "ppt/slides/slide%ld.xml", n);
        pw_slide(&w, &placed.items[k], &body);
        zip_entries_push(&entries, V(&name), V(&body), false);
        str_clear(&name);
        str_clear(&body);
        str_appendf(&name, "ppt/slides/_rels/slide%ld.xml.rels", n);
        pw_rels(&w, &body);
        zip_entries_push(&entries, V(&name), V(&body), false);
        str_free(&name);
        str_free(&body);
        for (size_t m = 0; m < w.media.len; m++) zip_entries_push(&entries, V(&w.media.items[m].a), V(&w.media.items[m].b), true);
        str_appendf(&slide_ids, "<p:sldId id=\"%ld\" r:id=\"rId%ld\"/>", 256 + (long)k, (long)k + 10);
        str_appendf(&pres_rels, "<Relationship Id=\"rId%ld\" Type=\"%sslide\" Target=\"slides/slide%ld.xml\"/>", (long)k + 10, kRelNs, n);
        str_appendf(&overrides,
                    "<Override PartName=\"/ppt/slides/slide%ld.xml\" ContentType=\"application/"
                    "vnd.openxmlformats-officedocument.presentationml.slide+xml\"/>",
                    n);
        nbl_free(&w.rels);
        nbl_free(&w.media);
        for (size_t q = 0; q < strmap_len(&w.link_ids); q++) str_free((Str *)strmap_value_at(&w.link_ids, q));
        strmap_free(&w.link_ids);
    }
    const char *ct = "application/vnd.openxmlformats-officedocument.presentationml.";
    Str rels_head = str_from_cstr(kXmlHead);
    app(&rels_head, "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">");
    ZipEntries head = {NULL, 0, 0};
    Str t = STR_INIT;
    app(&t, kXmlHead);
    str_appendf(&t,
                "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
                "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
                "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
                "<Default Extension=\"png\" ContentType=\"image/png\"/><Default Extension=\"jpeg\" ContentType=\"image/jpeg\"/>"
                "<Override PartName=\"/ppt/presentation.xml\" ContentType=\"%spresentation.main+xml\"/>"
                "<Override PartName=\"/ppt/slideMasters/slideMaster1.xml\" ContentType=\"%sslideMaster+xml\"/>"
                "<Override PartName=\"/ppt/slideLayouts/slideLayout1.xml\" ContentType=\"%sslideLayout+xml\"/>"
                "<Override PartName=\"/ppt/presProps.xml\" ContentType=\"%spresProps+xml\"/>"
                "<Override PartName=\"/ppt/viewProps.xml\" ContentType=\"%sviewProps+xml\"/>"
                "<Override PartName=\"/ppt/tableStyles.xml\" ContentType=\"%stableStyles+xml\"/>"
                "<Override PartName=\"/ppt/theme/theme1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.theme+xml\"/>"
                "<Override PartName=\"/docProps/core.xml\" ContentType=\"application/vnd.openxmlformats-package.core-properties+xml\"/>"
                "<Override PartName=\"/docProps/app.xml\" ContentType=\"application/"
                "vnd.openxmlformats-officedocument.extended-properties+xml\"/>",
                ct, ct, ct, ct, ct, ct);
    apps(&t, &overrides);
    app(&t, "</Types>");
    entry(&head, "[Content_Types].xml", &t, false);
    str_clear(&t);
    apps(&t, &rels_head);
    str_appendf(&t,
                "<Relationship Id=\"rId1\" Type=\"%sofficeDocument\" Target=\"ppt/presentation.xml\"/>"
                "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties\" "
                "Target=\"docProps/core.xml\"/>"
                "<Relationship Id=\"rId3\" Type=\"%sextended-properties\" Target=\"docProps/app.xml\"/></Relationships>",
                kRelNs, kRelNs);
    entry(&head, "_rels/.rels", &t, false);
    str_clear(&t);
    core_props(&deck, &t);
    entry(&head, "docProps/core.xml", &t, false);
    str_clear(&t);
    app(&t, kXmlHead);
    str_appendf(&t,
                "<Properties xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/extended-properties\"><Application>mep</"
                "Application><Slides>%ld</Slides></Properties>",
                (long)placed.len);
    entry(&head, "docProps/app.xml", &t, false);
    str_clear(&t);
    app(&t, kXmlHead);
    str_appendf(&t, "<p:presentation %s saveSubsetFonts=\"1\"><p:sldMasterIdLst><p:sldMasterId id=\"2147483648\" r:id=\"rId1\"/></p:sldMasterIdLst><p:sldIdLst>", kPNs);
    apps(&t, &slide_ids);
    str_appendf(&t, "</p:sldIdLst><p:sldSz cx=\"%ld\" cy=\"%ld\"/><p:notesSz cx=\"6858000\" cy=\"9144000\"/></p:presentation>", kPageW, kPageH);
    entry(&head, "ppt/presentation.xml", &t, false);
    str_clear(&t);
    apps(&t, &rels_head);
    str_appendf(&t,
                "<Relationship Id=\"rId1\" Type=\"%sslideMaster\" Target=\"slideMasters/slideMaster1.xml\"/>"
                "<Relationship Id=\"rId2\" Type=\"%stheme\" Target=\"theme/theme1.xml\"/>"
                "<Relationship Id=\"rId3\" Type=\"%spresProps\" Target=\"presProps.xml\"/>"
                "<Relationship Id=\"rId4\" Type=\"%sviewProps\" Target=\"viewProps.xml\"/>"
                "<Relationship Id=\"rId5\" Type=\"%stableStyles\" Target=\"tableStyles.xml\"/>",
                kRelNs, kRelNs, kRelNs, kRelNs, kRelNs);
    apps(&t, &pres_rels);
    app(&t, "</Relationships>");
    entry(&head, "ppt/_rels/presentation.xml.rels", &t, false);
    str_clear(&t);
    app(&t, kXmlHead);
    str_appendf(&t, "<p:presentationPr %s/>", kPNs);
    entry(&head, "ppt/presProps.xml", &t, false);
    str_clear(&t);
    app(&t, kXmlHead);
    str_appendf(&t, "<p:viewPr %s/>", kPNs);
    entry(&head, "ppt/viewProps.xml", &t, false);
    str_clear(&t);
    app(&t, kXmlHead);
    app(&t, "<a:tblStyleLst xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" def=\"{5C22544A-7EE6-4342-B048-85BDC9FD1C3A}\"/>");
    entry(&head, "ppt/tableStyles.xml", &t, false);
    str_clear(&t);
    app(&t, kXmlHead);
    str_appendf(&t,
                "<p:sldMaster %s><p:cSld><p:bg><p:bgPr><a:solidFill><a:srgbClr val=\"FFFFFF\"/></a:solidFill><a:effectLst/></p:bgPr></"
                "p:bg><p:spTree>%s",
                kPNs, kGroupProps);
    app(&t, "</p:spTree></p:cSld><p:clrMap bg1=\"lt1\" tx1=\"dk1\" bg2=\"lt2\" tx2=\"dk2\" accent1=\"accent1\" accent2=\"accent2\" "
            "accent3=\"accent3\" accent4=\"accent4\" accent5=\"accent5\" accent6=\"accent6\" hlink=\"hlink\" folHlink=\"folHlink\"/>"
            "<p:sldLayoutIdLst><p:sldLayoutId id=\"2147483649\" r:id=\"rId1\"/></p:sldLayoutIdLst>"
            "<p:txStyles><p:titleStyle><a:lvl1pPr><a:defRPr sz=\"3200\"/></a:lvl1pPr></p:titleStyle>"
            "<p:bodyStyle><a:lvl1pPr><a:defRPr sz=\"2200\"/></a:lvl1pPr></p:bodyStyle>"
            "<p:otherStyle><a:lvl1pPr><a:defRPr sz=\"1800\"/></a:lvl1pPr></p:otherStyle></p:txStyles></p:sldMaster>");
    entry(&head, "ppt/slideMasters/slideMaster1.xml", &t, false);
    str_clear(&t);
    apps(&t, &rels_head);
    str_appendf(&t,
                "<Relationship Id=\"rId1\" Type=\"%sslideLayout\" Target=\"../slideLayouts/slideLayout1.xml\"/>"
                "<Relationship Id=\"rId2\" Type=\"%stheme\" Target=\"../theme/theme1.xml\"/></Relationships>",
                kRelNs, kRelNs);
    entry(&head, "ppt/slideMasters/_rels/slideMaster1.xml.rels", &t, false);
    str_clear(&t);
    app(&t, kXmlHead);
    str_appendf(&t, "<p:sldLayout %s type=\"blank\" preserve=\"1\"><p:cSld name=\"Blank\"><p:spTree>%s", kPNs, kGroupProps);
    app(&t, "</p:spTree></p:cSld><p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr></p:sldLayout>");
    entry(&head, "ppt/slideLayouts/slideLayout1.xml", &t, false);
    str_clear(&t);
    apps(&t, &rels_head);
    str_appendf(&t, "<Relationship Id=\"rId1\" Type=\"%sslideMaster\" Target=\"../slideMasters/slideMaster1.xml\"/></Relationships>", kRelNs);
    entry(&head, "ppt/slideLayouts/_rels/slideLayout1.xml.rels", &t, false);
    str_clear(&t);
    pptx_theme(&t);
    entry(&head, "ppt/theme/theme1.xml", &t, false);
    str_free(&t);
    for (size_t i = 0; i < entries.len; i++)
        zip_entries_push(&head, V(&entries.items[i].name), V(&entries.items[i].data), entries.items[i].store);
    Str zip = STR_INIT;
    zip_build_archive(head.items, head.len, &zip);
    const bool ok = write_file(path, &zip, error);
    str_free(&zip);
    zip_entries_free(&head);
    zip_entries_free(&entries);
    str_free(&rels_head);
    str_free(&slide_ids);
    str_free(&pres_rels);
    str_free(&overrides);
    placed_free(&placed);
    deck_free(&deck);
    return ok;
}

bool mepml_write_odp(const MepmlDocument *doc, StrView path, StrView base_dir, Str *error) {
    Builder bd;
    memset(&bd, 0, sizeof bd);
    bd.doc = doc;
    bd.base_dir = base_dir;
    bd.styler = mepml_export_text_styler_new(doc);
    Deck deck;
    builder_build(&bd, &deck);
    mepml_export_text_styler_free(bd.styler);
    for (size_t k = 0; k < bd.notes.len; k++) runs_free(&bd.notes.items[k]);
    array_free(&bd.notes);
    split_formula_paragraphs(&deck);
    if (no_slides(&deck, error)) {
        deck_free(&deck);
        return false;
    }
    PlacedSlides placed = layout(&deck);
    OdpWriter w;
    memset(&w, 0, sizeof w);
    strmap_init(&w.text_styles, sizeof(long));
    strmap_init(&w.para_styles, sizeof(long));
    Str pages = STR_INIT;
    for (size_t k = 0; k < placed.len; ++k) ow_page(&w, &placed.items[k], (int)k + 1, &pages);
    const char *frame_base =
        "draw:stroke=\"none\" draw:fill=\"none\" draw:textarea-vertical-align=\"top\" draw:auto-grow-height=\"false\" "
        "fo:padding-top=\"0.13cm\" fo:padding-bottom=\"0.13cm\" fo:padding-left=\"0.25cm\" fo:padding-right=\"0.25cm\"";
    Str graphics = STR_INIT;
    str_appendf(&graphics,
                "<style:style style:name=\"dp1\" style:family=\"drawing-page\"><style:drawing-page-properties "
                "presentation:background-visible=\"true\"/></style:style>"
                "<style:style style:name=\"grText\" style:family=\"graphic\"><style:graphic-properties %s style:shrink-to-fit=\"true\"/></style:style>"
                "<style:style style:name=\"grTitle\" style:family=\"graphic\"><style:graphic-properties %s/></style:style>",
                frame_base, frame_base);
    app(&graphics,
        "<style:style style:name=\"grCode\" style:family=\"graphic\"><style:graphic-properties draw:stroke=\"solid\" svg:stroke-color=\"#d0d7de\" "
        "svg:stroke-width=\"0.03cm\" draw:fill=\"solid\" draw:fill-color=\"#f6f8fa\" draw:textarea-vertical-align=\"top\" draw:auto-grow-height=\"false\" "
        "fo:padding-top=\"0.13cm\" fo:padding-bottom=\"0.13cm\" fo:padding-left=\"0.25cm\" fo:padding-right=\"0.25cm\" style:shrink-to-fit=\"true\"/></style:style>"
        "<style:style style:name=\"grOutput\" style:family=\"graphic\"><style:graphic-properties draw:stroke=\"none\" draw:fill=\"none\" "
        "draw:textarea-vertical-align=\"top\" draw:auto-grow-height=\"false\" fo:padding-top=\"0.13cm\" fo:padding-bottom=\"0.13cm\" "
        "fo:padding-left=\"");
    cm(&graphics, kOutputBarW + 137160);
    app(&graphics, "\" fo:padding-right=\"0.25cm\" style:shrink-to-fit=\"true\"/></style:style>"
                   "<style:style style:name=\"grOutputBar\" style:family=\"graphic\"><style:graphic-properties draw:stroke=\"none\" draw:fill=\"solid\" "
                   "draw:fill-color=\"#");
    app(&graphics, kOutputAccent);
    app(&graphics,
        "\"/></style:style>"
        "<style:style style:name=\"grImage\" style:family=\"graphic\"><style:graphic-properties draw:stroke=\"none\" draw:fill=\"none\"/></style:style>"
        "<style:style style:name=\"grTable\" style:family=\"graphic\"><style:graphic-properties draw:stroke=\"none\" draw:fill=\"none\"/></style:style>"
        "<style:style style:name=\"grMath\" style:family=\"graphic\"><style:graphic-properties draw:stroke=\"none\" draw:fill=\"none\"/></style:style>"
        "<style:style style:name=\"ceHead\" style:family=\"table-cell\"><style:graphic-properties draw:fill=\"solid\" draw:fill-color=\"#e8edf5\"/>"
        "<style:paragraph-properties fo:border=\"0.03pt solid #bfc5cc\"/></style:style>"
        "<style:style style:name=\"ceBody\" style:family=\"table-cell\"><style:graphic-properties draw:fill=\"none\"/>"
        "<style:paragraph-properties fo:border=\"0.03pt solid #bfc5cc\"/></style:style>");
    Str content = STR_INIT;
    str_appendf(&content, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<office:document-content %s><office:automatic-styles>", kOdfNs);
    apps(&content, &graphics);
    apps(&content, &w.auto_styles);
    odp_list_styles(&content);
    app(&content, "</office:automatic-styles><office:body><office:presentation>");
    apps(&content, &pages);
    app(&content, "</office:presentation></office:body></office:document-content>");
    Str styles = STR_INIT;
    str_appendf(&styles,
                "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<office:document-styles %s><office:styles><style:default-style "
                "style:family=\"graphic\"><style:text-properties fo:font-family=\"'Liberation Sans'\" "
                "fo:font-size=\"18pt\" fo:color=\"#1f2328\"/></style:default-style></office:styles><office:automatic-styles>"
                "<style:page-layout style:name=\"PM1\"><style:page-layout-properties fo:margin-top=\"0cm\" fo:margin-bottom=\"0cm\" "
                "fo:margin-left=\"0cm\" fo:margin-right=\"0cm\" fo:page-width=\"",
                kOdfNs);
    cm(&styles, kPageW);
    app(&styles, "\" fo:page-height=\"");
    cm(&styles, kPageH);
    app(&styles,
        "\" style:print-orientation=\"landscape\"/></style:page-layout>"
        "<style:style style:name=\"Mdp1\" style:family=\"drawing-page\"><style:drawing-page-properties draw:background-size=\"border\" "
        "draw:fill=\"solid\" draw:fill-color=\"#ffffff\"/></style:style></office:automatic-styles>"
        "<office:master-styles><draw:layer-set><draw:layer draw:name=\"layout\"/><draw:layer draw:name=\"background\"/>"
        "<draw:layer draw:name=\"backgroundobjects\"/><draw:layer draw:name=\"controls\"/><draw:layer draw:name=\"measurelines\"/></draw:layer-set>"
        "<style:master-page style:name=\"Default\" style:page-layout-name=\"PM1\" draw:style-name=\"Mdp1\"/></office:master-styles></office:document-styles>");
    Str meta = STR_INIT;
    str_appendf(&meta, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<office:document-meta %s><office:meta><meta:generator>mep</meta:generator><dc:title>", kOdfNs);
    x_esc(&meta, V(&deck.title));
    app(&meta, "</dc:title><meta:initial-creator>");
    x_esc(&meta, V(&deck.author));
    app(&meta, "</meta:initial-creator></office:meta></office:document-meta>");
    Str manifest = str_from_cstr(
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<manifest:manifest xmlns:manifest=\"urn:oasis:names:tc:opendocument:xmlns:manifest:1.0\" manifest:version=\"1.3\">"
        "<manifest:file-entry manifest:full-path=\"/\" manifest:version=\"1.3\" manifest:media-type=\"application/vnd.oasis.opendocument.presentation\"/>"
        "<manifest:file-entry manifest:full-path=\"content.xml\" manifest:media-type=\"text/xml\"/>"
        "<manifest:file-entry manifest:full-path=\"styles.xml\" manifest:media-type=\"text/xml\"/>"
        "<manifest:file-entry manifest:full-path=\"meta.xml\" manifest:media-type=\"text/xml\"/>");
    for (size_t i = 0; i < w.pictures.len; i++) {
        const StrView name = V(&w.pictures.items[i].a);
        app(&manifest, "<manifest:file-entry manifest:full-path=\"");
        appv(&manifest, name);
        app(&manifest, "\" manifest:media-type=\"image/");
        app(&manifest, name.len > 4 && sv_ends_with(name, SV_LIT(".png")) ? "png" : "jpeg");
        app(&manifest, "\"/>");
    }
    for (size_t i = 0; i < w.formulas.len; i++) {
        const Str *n = &w.formulas.items[i].name;
        app(&manifest, "<manifest:file-entry manifest:full-path=\"");
        apps(&manifest, n);
        app(&manifest, "/\" manifest:version=\"1.3\" manifest:media-type=\"application/vnd.oasis.opendocument.formula\"/>"
                       "<manifest:file-entry manifest:full-path=\"");
        apps(&manifest, n);
        app(&manifest, "/content.xml\" manifest:media-type=\"text/xml\"/><manifest:file-entry manifest:full-path=\"");
        apps(&manifest, n);
        app(&manifest, "/settings.xml\" manifest:media-type=\"text/xml\"/>");
    }
    app(&manifest, "</manifest:manifest>");
    ZipEntries entries = {NULL, 0, 0};
    zip_entries_push(&entries, SV_LIT("mimetype"), SV_LIT("application/vnd.oasis.opendocument.presentation"), true);
    entry(&entries, "META-INF/manifest.xml", &manifest, false);
    entry(&entries, "content.xml", &content, false);
    entry(&entries, "styles.xml", &styles, false);
    entry(&entries, "meta.xml", &meta, false);
    for (size_t i = 0; i < w.pictures.len; i++) zip_entries_push(&entries, V(&w.pictures.items[i].a), V(&w.pictures.items[i].b), true);
    // A formula object is MathML, and its settings carry the size it is
    // set at (LibreOffice Math's base font height, in points).
    for (size_t i = 0; i < w.formulas.len; i++) {
        const Formula *f = &w.formulas.items[i];
        Str name = str_from(V(&f->name)), data = str_from_cstr("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
        app(&name, "/content.xml");
        apps(&data, &f->mathml);
        zip_entries_push(&entries, V(&name), V(&data), false);
        str_set(&name, V(&f->name));
        app(&name, "/settings.xml");
        str_set(&data, SV_LIT("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<office:document-settings "
                              "xmlns:office=\"urn:oasis:names:tc:opendocument:xmlns:office:1.0\" "
                              "xmlns:config=\"urn:oasis:names:tc:opendocument:xmlns:config:1.0\" office:version=\"1.3\"><office:settings>"
                              "<config:config-item-set config:name=\"ooo:configuration-settings\"><config:config-item config:name=\"BaseFontHeight\" "
                              "config:type=\"short\">"));
        lround_num(&data, f->pt);
        app(&data, "</config:config-item></config:config-item-set></office:settings></office:document-settings>");
        zip_entries_push(&entries, V(&name), V(&data), false);
        str_free(&name);
        str_free(&data);
    }
    Str zip = STR_INIT;
    zip_build_archive(entries.items, entries.len, &zip);
    const bool ok = write_file(path, &zip, error);
    str_free(&zip);
    zip_entries_free(&entries);
    str_free(&manifest);
    str_free(&meta);
    str_free(&styles);
    str_free(&content);
    str_free(&graphics);
    str_free(&pages);
    for (size_t i = 0; i < w.formulas.len; i++) {
        str_free(&w.formulas.items[i].name);
        str_free(&w.formulas.items[i].mathml);
    }
    array_free(&w.formulas);
    nbl_free(&w.pictures);
    str_free(&w.auto_styles);
    strmap_free(&w.text_styles);
    strmap_free(&w.para_styles);
    placed_free(&placed);
    deck_free(&deck);
    return ok;
}
