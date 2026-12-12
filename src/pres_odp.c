// OpenDocument presentation (.odp) reading and writing for pres_doc.h.
//
// Reading resolves ODF's style inheritance: a shape's graphic (or
// presentation) style, its parent chain up to the default graphic style,
// and the paragraph and text styles of its spans. A presentation object
// (presentation:class="title"/"outline"/...) takes what its master page's
// object of the same class defines when it has no geometry of its own. A
// formula object shows as its replacement picture when the file has one.

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "math_markup.h"
#include "office_math.h"
#include "pres_doc.h"
#include "pres_internal.h"
#include "zip_archive.h"

static bool streq(const char *a, const char *b) { return strcmp(a, b) == 0; }
static bool str_is(const Str *a, const char *b) { return sv_eq_cstr(str_view(a), b); }
static void puts_(Str *o, const char *s) { str_append_cstr(o, s); }
static void put_str(Str *o, const Str *s) { str_append(o, str_view(s)); }
static void put_esc(Str *o, StrView s) { pres_esc(o, s); }
static long lmin(long a, long b) { return b < a ? b : a; }
static double dmax(double a, double b) { return a < b ? b : a; }
static int imax(int a, int b) { return a < b ? b : a; }
// Two's-complement arithmetic, for lengths a hostile file can push to the
// edges of `long` (where the C++ original overflowed; see the plan's notes).
static long wadd(long a, long b) { return (long)((unsigned long)a + (unsigned long)b); }
static long wsub(long a, long b) { return (long)((unsigned long)a - (unsigned long)b); }
static long wneg(long a) { return (long)(0UL - (unsigned long)a); }
static long wabs(long a) { return a < 0 ? wneg(a) : a; }
static void set_take(Str *dst, Str src) {
    str_free(dst);
    *dst = src;
}
static void put_emu_cm(Str *o, long emu) {
    Str c = pres_emu_to_cm(emu);
    put_str(o, &c);
    str_free(&c);
}

#define FOR_NODES(var, list) for (size_t var##_i = 0; var##_i < (list).len && ((var) = (list).items[var##_i], 1); var##_i++)

// --- Styles ---------------------------------------------------------------------------

// xml_node offers attributes by name only, so the ones this reader
// uses are asked for by name.
static const char *const kNames[] = {
    "fill", "fill-color", "stroke", "stroke-color", "stroke-width", "textarea-vertical-align", "shrink-to-fit",
    "text-align", "font-size", "font-weight", "font-style", "color", "text-underline-style", "text-line-through-style",
    "font-name", "font-family", "background-color", "page-width", "page-height", "auto-grow-height",
    "textarea-horizontal-align", "fill-image-name", "text-position",
};
enum { kNameCount = sizeof kNames / sizeof kNames[0] };

// A style's properties, flattened (every *-properties element's attributes
// by local name -- of kNames, "" for one not set).
typedef struct Props {
    Str v[kNameCount];
} Props;

static void props_init(Props *p) { memset(p, 0, sizeof *p); }
static void props_free(Props *p) {
    for (size_t i = 0; i < kNameCount; i++) str_free(&p->v[i]);
}
// Every set property of `top` over `base`.
static void props_overlay(Props *base, const Props *top) {
    for (size_t i = 0; i < kNameCount; i++)
        if (top->v[i].len) str_set(&base->v[i], str_view(&top->v[i]));
}
static StrView prop(const Props *p, const char *k) {
    for (size_t i = 0; i < kNameCount; i++)
        if (streq(kNames[i], k)) return str_view(&p->v[i]);
    return SV_LIT("");
}
static bool prop_is(const Props *p, const char *k, const char *v) { return sv_eq_cstr(prop(p, k), v); }

// A style's properties and its parent.
typedef struct Style {
    Str parent;
    Str family;
    Props props;
    Str list_style;  // style:list-style-name (a presentation style's list)
} Style;

static void style_free(Style *s) {
    str_free(&s->parent);
    str_free(&s->family);
    props_free(&s->props);
    str_free(&s->list_style);
}

// A list style: per level, 0 no label, 1 bullet, 2 number.
typedef struct LevelKind {
    int level, kind;
} LevelKind;
typedef ARRAY(LevelKind) ListStyle;

static const int *list_style_find(const ListStyle *l, int level) {
    for (size_t i = 0; i < l->len; i++)
        if (l->items[i].level == level) return &l->items[i].kind;
    return NULL;
}

typedef struct Styles {
    StrMap named;        // by style:name (of Style *)
    StrMap defaults;     // by family (style:default-style) (of Style *)
    StrMap lists;        // (of ListStyle)
    StrMap fill_images;  // draw:fill-image name -> its picture (of Str)
} Styles;

static void styles_init(Styles *s) {
    strmap_init(&s->named, sizeof(Style *));
    strmap_init(&s->defaults, sizeof(Style *));
    strmap_init(&s->lists, sizeof(ListStyle));
    strmap_init(&s->fill_images, sizeof(Str));
}

static void style_map_free(StrMap *m) {
    for (size_t i = 0; i < strmap_len(m); i++) {
        Style *s = *(Style **)strmap_value_at(m, i);
        style_free(s);
        free(s);
    }
    strmap_free(m);
}

static void styles_free(Styles *s) {
    style_map_free(&s->named);
    style_map_free(&s->defaults);
    for (size_t i = 0; i < strmap_len(&s->lists); i++) array_free((ListStyle *)strmap_value_at(&s->lists, i));
    strmap_free(&s->lists);
    for (size_t i = 0; i < strmap_len(&s->fill_images); i++) str_free((Str *)strmap_value_at(&s->fill_images, i));
    strmap_free(&s->fill_images);
}

static const Style *style_get(const StrMap *m, StrView key) {
    Style *const *p = (Style *const *)strmap_get(m, key);
    return p ? *p : NULL;
}

static void style_put(StrMap *m, StrView key, const Style *s) {
    bool added = false;
    Style **slot = (Style **)strmap_put(m, key, &added);
    if (!added) {
        style_free(*slot);
        free(*slot);
    }
    *slot = (Style *)xmalloc(sizeof(Style));
    **slot = *s;
    (*slot)->parent = str_from(str_view(&s->parent));
    (*slot)->family = str_from(str_view(&s->family));
    props_init(&(*slot)->props);
    props_overlay(&(*slot)->props, &s->props);
    (*slot)->list_style = str_from(str_view(&s->list_style));
}

static void collect_attrs(const XmlNode *n, Props *out) {
    for (size_t i = 0; i < kNameCount; i++) {
        const char *v = pres_attr(n, kNames[i]);
        if (*v) str_set(&out->v[i], sv_from_cstr(v));
    }
}

static void styles_add_list(Styles *st, StrView name, const XmlNode *ls) {
    ListStyle l = ARRAY_INIT;
    PresNodes lvls = pres_elements(ls);
    XmlNode *lvl;
    FOR_NODES(lvl, lvls) {
        const int level = imax(1, atoi(pres_attr(lvl, "level")));
        int kind = -1;
        if (pres_is(lvl, "list-level-style-bullet") || pres_is(lvl, "list-level-style-image")) kind = 1;
        else if (pres_is(lvl, "list-level-style-number")) kind = *pres_attr(lvl, "num-format") ? 2 : 0;
        if (kind < 0) continue;
        bool found = false;
        for (size_t i = 0; i < l.len; i++)
            if (l.items[i].level == level) {
                l.items[i].kind = kind;
                found = true;
            }
        if (!found) {
            LevelKind lk = {level, kind};
            array_push(&l, lk);
        }
    }
    pres_nodes_free(&lvls);
    bool added = false;
    ListStyle *slot = (ListStyle *)strmap_put(&st->lists, name, &added);
    if (!added) array_free(slot);
    *slot = l;
}

static void styles_add(Styles *st, const XmlNode *container) {
    PresNodes cs = pres_elements(container);
    XmlNode *c;
    FOR_NODES(c, cs) {
        if (pres_is(c, "style") || pres_is(c, "default-style")) {
            Style s;
            s.parent = str_from_cstr(pres_attr(c, "parent-style-name"));
            s.family = str_from_cstr(pres_attr(c, "family"));
            s.list_style = str_from_cstr(pres_attr(c, "list-style-name"));
            props_init(&s.props);
            PresNodes ps = pres_elements(c);
            XmlNode *p;
            FOR_NODES(p, ps) {
                const char *ln = pres_local(xml_node_name(p));
                if (strstr(ln, "-properties") == NULL) continue;
                collect_attrs(p, &s.props);
                // A graphic style's list styles for its text (presentation outline).
                if (pres_is(p, "graphic-properties")) {
                    XmlNode *ls = pres_child(p, "list-style");
                    if (ls) {
                        Str name = str_from_cstr("#graphic:");
                        str_append_cstr(&name, pres_attr(c, "name"));
                        styles_add_list(st, str_view(&name), ls);
                        str_free(&name);
                    }
                }
            }
            pres_nodes_free(&ps);
            if (pres_is(c, "default-style")) style_put(&st->defaults, str_view(&s.family), &s);
            else style_put(&st->named, sv_from_cstr(pres_attr(c, "name")), &s);
            style_free(&s);
        } else if (pres_is(c, "list-style")) {
            styles_add_list(st, sv_from_cstr(pres_attr(c, "name")), c);
        } else if (pres_is(c, "fill-image")) {
            bool added = false;
            Str *slot = (Str *)strmap_put(&st->fill_images, sv_from_cstr(pres_attr(c, "name")), &added);
            str_set(slot, sv_from_cstr(pres_attr(c, "href")));
        }
    }
    pres_nodes_free(&cs);
}

// `name`'s properties with its ancestors' underneath, then the
// family's default under all (`out` initialised here).
static void styles_resolve(const Styles *st, StrView name, const char *family, Props *out) {
    props_init(out);
    const Style *chain[32];
    size_t n = 0;
    StrView cur = name;
    for (int guard = 0; cur.len && guard < 32; ++guard) {
        const Style *s = style_get(&st->named, cur);
        if (!s) break;
        chain[n++] = s;
        cur = str_view(&s->parent);
    }
    const StrView fam = !*family && n ? str_view(&chain[n - 1]->family) : sv_from_cstr(family);
    const Style *d = style_get(&st->defaults, fam);
    if (d) props_overlay(out, &d->props);
    for (size_t i = n; i-- > 0;) props_overlay(out, &chain[i]->props);
}

// The list style a presentation style (or its ancestors) uses ("" none).
static StrView styles_list_of(const Styles *st, StrView style_name, Str *scratch) {
    StrView cur = style_name;
    for (int guard = 0; cur.len && guard < 32; ++guard) {
        const Style *s = style_get(&st->named, cur);
        if (!s) break;
        if (s->list_style.len) return str_view(&s->list_style);
        str_set(scratch, SV_LIT("#graphic:"));
        str_append(scratch, cur);
        if (strmap_has(&st->lists, str_view(scratch))) return str_view(scratch);
        cur = str_view(&s->parent);
    }
    return SV_LIT("");
}

static double font_size_pt(StrView v, double base) {
    if (v.len == 0) return 0;
    Str c = str_from(v);
    double r;
    if (v.ptr[v.len - 1] == '%') r = base * atof(str_cstr(&c)) / 100.0;
    else r = (double)pres_odf_length_to_emu(str_cstr(&c)) / (double)PRES_EMU_PER_PT;
    str_free(&c);
    return r;
}

static long length_emu(StrView v) {
    Str c = str_from(v);
    const long r = pres_odf_length_to_emu(str_cstr(&c));
    str_free(&c);
    return r;
}

// --- Reading ------------------------------------------------------------------------

typedef struct PageSize {
    long w, h;
} PageSize;

typedef struct Reader {
    StrView bytes;
    XmlDocument content_doc, styles_doc;
    XmlNode *content_root, *styles_root;
    Styles styles;
    StrMap master_pages;  // (of XmlNode *)
    StrMap layouts;       // (of PageSize)
    Str first_master;
    PresAlign default_align;
} Reader;

static void reader_init(Reader *r, StrView bytes) {
    memset(r, 0, sizeof *r);
    r->bytes = bytes;
    xml_document_init(&r->content_doc);
    xml_document_init(&r->styles_doc);
    styles_init(&r->styles);
    strmap_init(&r->master_pages, sizeof(XmlNode *));
    strmap_init(&r->layouts, sizeof(PageSize));
    r->default_align = PRES_ALIGN_LEFT;
}

static void reader_free(Reader *r) {
    xml_document_free(&r->content_doc);
    xml_document_free(&r->styles_doc);
    styles_free(&r->styles);
    strmap_free(&r->master_pages);
    strmap_free(&r->layouts);
    str_free(&r->first_master);
}

static bool reader_get(const Reader *r, const char *name, Str *out) {
    return zip_extract((const unsigned char *)r->bytes.ptr, r->bytes.len, name, out);
}

static Str page_background(const Reader *r, const char *style) {
    Props p;
    styles_resolve(&r->styles, sv_from_cstr(style), "drawing-page", &p);
    Str out = prop_is(&p, "fill", "solid") ? pres_normalize_color(prop(&p, "fill-color")) : (Str)STR_INIT;
    props_free(&p);
    return out;
}

// A master page's presentation object of `cls`, for its geometry.
static XmlNode *master_object(const Reader *r, StrView master, StrView cls) {
    XmlNode *const *m = (XmlNode *const *)strmap_get(&r->master_pages, master);
    if (!m) return NULL;
    PresNodes fs = pres_children(*m, "frame");
    XmlNode *f, *found = NULL;
    FOR_NODES(f, fs) {
        if (sv_eq(sv_from_cstr(pres_attr(f, "class")), cls)) {
            found = f;
            break;
        }
    }
    pres_nodes_free(&fs);
    return found;
}

static bool geometry(const XmlNode *n, PresShape *s) {
    if (!pres_has_attr(n, "width") || !pres_has_attr(n, "height")) return false;
    s->x = pres_odf_length_to_emu(pres_attr(n, "x"));
    s->y = pres_odf_length_to_emu(pres_attr(n, "y"));
    s->w = pres_odf_length_to_emu(pres_attr(n, "width"));
    s->h = pres_odf_length_to_emu(pres_attr(n, "height"));
    return true;
}

// The graphic style of a shape (draw:style-name, else the presentation
// style), flattened.
static void shape_style(const Reader *r, const XmlNode *n, Props *out) {
    styles_resolve(&r->styles, sv_from_cstr(pres_attr(n, "style-name")), "graphic", out);
    // A presentation style underneath the shape's own.
    const char *pres = pres_attr(n, "presentation:style-name");
    if (*pres) {
        Props p;
        styles_resolve(&r->styles, sv_from_cstr(pres), "presentation", &p);
        props_overlay(&p, out);
        props_free(out);
        *out = p;
    }
}

static void apply_graphic(const Props *g, PresShape *s) {
    if (prop_is(g, "fill", "solid")) set_take(&s->fill, pres_normalize_color(prop(g, "fill-color")));
    if (prop_is(g, "stroke", "solid") || prop_is(g, "stroke", "dash")) {
        set_take(&s->line, pres_normalize_color(prop(g, "stroke-color")));
        if (s->line.len == 0) str_set(&s->line, SV_LIT("3465A4"));
        const StrView w = prop(g, "stroke-width");
        s->line_pt = w.len == 0 ? 0.75 : dmax(0.5, (double)length_emu(w) / (double)PRES_EMU_PER_PT);
    }
    const StrView va = prop(g, "textarea-vertical-align");
    s->valign = sv_eq_cstr(va, "middle") ? PRES_VALIGN_MIDDLE : sv_eq_cstr(va, "bottom") ? PRES_VALIGN_BOTTOM : PRES_VALIGN_TOP;
    s->autofit = prop_is(g, "shrink-to-fit", "true");
    const double size = font_size_pt(prop(g, "font-size"), 18);
    if (size > 0) s->font_pt = size;
    Str color = pres_normalize_color(prop(g, "color"));
    if (color.len && !str_is(&color, "000000")) str_set(&s->text_color, str_view(&color));
    str_free(&color);
}

// Strips leading "./" from an href.
static void strip_dot_slash(Str *href) {
    while (sv_starts_with(str_view(href), SV_LIT("./"))) str_erase(href, 0, 2);
}

static void push_shape(PresSlide *s, PresShape *sh) { array_push(&s->shapes, *sh); }

static Str all_text_of(const XmlNode *n) {
    Str t = STR_INIT;
    pres_all_text(n, &t);
    return t;
}

static void read_text(Reader *r, const XmlNode *box, double base_pt, StrView list_style, bool outline, PresShape *sh);

// A formula object's maths, as a text shape of maths runs: a TeX
// annotation (mep's own equations) as written; a paragraph formula
// (mep's: a table whose rows mix <mtext> words with maths) as a
// paragraph of text and inline maths again; any other formula's
// MathML as TeX. Its size in points is what fits the frame.
static bool read_formula(Reader *rd, const XmlNode *obj, PresShape *sh) {
    Str href = str_from_cstr(pres_attr(obj, "href"));
    strip_dot_slash(&href);
    str_append_cstr(&href, "/content.xml");
    Str xml_text = STR_INIT;
    XmlDocument doc;
    xml_document_init(&doc);
    XmlNode *root = NULL;
    bool ok = reader_get(rd, str_cstr(&href), &xml_text) && pres_parse_xml(str_view(&xml_text), &doc, &root) && pres_is(root, "math");
    str_free(&href);
    str_free(&xml_text);
    if (!ok) {
        xml_document_free(&doc);
        return false;
    }
    XmlNode *body = root;
    Str tex_note = STR_INIT;
    XmlNode *sem = pres_child(root, "semantics");
    if (sem) {
        PresNodes as = pres_children(sem, "annotation");
        XmlNode *a;
        FOR_NODES(a, as) {
            if (strstr(pres_attr(a, "encoding"), "tex")) {
                str_clear(&tex_note);
                pres_all_text(a, &tex_note);
            }
        }
        pres_nodes_free(&as);
        PresNodes es = pres_elements(sem);
        XmlNode *c;
        FOR_NODES(c, es) {
            if (!pres_is(c, "annotation") && !pres_is(c, "annotation-xml")) {
                body = c;
                break;
            }
        }
        pres_nodes_free(&es);
    }
    sh->kind = PRES_SHAPE_TEXT;
    str_clear(&sh->fill);
    str_clear(&sh->line);
    for (size_t i = 0; i < sh->paras.len; i++) pres_para_free(&sh->paras.items[i]);
    sh->paras.len = 0;
    // (|h| as two's complement: the C++ original's labs overflowed at LONG_MIN.)
    const double h_pt = (double)wabs(sh->h) / (double)PRES_EMU_PER_PT;
    // A paragraph formula.
    if (tex_note.len == 0 && pres_is(body, "mtable")) {
        PresPara para;
        pres_para_init(&para);
        int rows = 0;
        bool words = false;
        // Its height in ems, row by row as mepml's writer measured it (a
        // line of text, or its tallest maths), gives its text size.
        double height_em = 0;
        PresNodes trs = pres_children(body, "mtr");
        XmlNode *tr;
        FOR_NODES(tr, trs) {
            ++rows;
            double row_em = 1.11;
            XmlNode *row = pres_child(pres_child(tr, "mtd"), "mrow");
            PresNodes cs = pres_elements(row);
            XmlNode *c;
            FOR_NODES(c, cs) {
                if (!pres_is(c, "mtext")) {
                    Str tex = office_mathml_to_tex(c);
                    double wem = 0, hem = 0;
                    tex_math_extent(str_view(&tex), false, &wem, &hem, NULL);
                    row_em = dmax(row_em, hem);
                    PresRun m;
                    pres_math_run(&m, str_view(&tex), false);
                    array_push(&para.runs, m);
                    str_free(&tex);
                    continue;
                }
                words = true;
                PresRun r;
                pres_run_init(&r);
                pres_all_text(c, &r.text);
                str_replace_all(&r.text, SV_LIT("\xC2\xA0"), SV_LIT(" "));
                const char *v = pres_attr(c, "mathvariant");
                r.bold = strstr(v, "bold") != NULL;
                r.italic = strstr(v, "italic") != NULL;
                if (streq(v, "monospace")) str_set(&r.font, SV_LIT("Liberation Mono"));
                set_take(&r.color, pres_normalize_color(sv_from_cstr(pres_attr(c, "mathcolor"))));
                array_push(&para.runs, r);
            }
            pres_nodes_free(&cs);
            height_em += row_em + (rows > 1 ? 0.17 : 0.0);
            // (A row was a line of the one paragraph.) (An empty last run
            // counts as not ending in a space: the C++ original read its
            // text.back() there, out of bounds.)
            if (para.runs.len && !pres_run_is_math(&array_last(&para.runs))) {
                Str *t = &array_last(&para.runs).text;
                if (t->len == 0 || t->ptr[t->len - 1] != ' ') str_push(t, ' ');
            }
        }
        pres_nodes_free(&trs);
        if (words && para.runs.len) {
            while (!pres_run_is_math(&array_last(&para.runs)) && array_last(&para.runs).text.len &&
                   array_last(&para.runs).text.ptr[array_last(&para.runs).text.len - 1] == ' ')
                str_truncate(&array_last(&para.runs).text, array_last(&para.runs).text.len - 1);
            array_push(&sh->paras, para);
            sh->valign = PRES_VALIGN_TOP;
            sh->font_pt = dmax(6.0, h_pt / dmax(1.0, height_em));
            // A formula has no insets; the text box it becomes does.
            sh->x = wsub(sh->x, 91440);
            sh->w = wadd(sh->w, 2 * 91440);
            sh->y = wsub(sh->y, 45720);
            // (and room for a text line's own leading, which Math's lines lack)
            sh->h = wadd(sh->h, 2 * 45720 + sh->h / 4);
            sh->autofit = true;
            str_free(&tex_note);
            xml_document_free(&doc);
            return true;
        }
        pres_para_free(&para);
    }
    Str tex = tex_note.len == 0 ? office_mathml_to_tex(body) : str_from(str_view(&tex_note));
    str_free(&tex_note);
    xml_document_free(&doc);
    if (tex.len == 0) {
        str_free(&tex);
        return false;
    }
    double wem = 0, hem = 0;
    tex_math_extent(str_view(&tex), true, &wem, &hem, NULL);
    sh->font_pt = dmax(6.0, hem > 0 ? h_pt / hem : 18.0);
    sh->valign = PRES_VALIGN_MIDDLE;
    PresPara para;
    pres_para_init(&para);
    para.align = PRES_ALIGN_CENTER;
    PresRun m;
    pres_math_run(&m, str_view(&tex), true);
    array_push(&para.runs, m);
    array_push(&sh->paras, para);
    if (sh->name.len == 0) str_set(&sh->name, SV_LIT("Equation"));
    str_free(&tex);
    return true;
}

static void read_frame(Reader *rd, const XmlNode *f, StrView master, PresSlide *s) {
    PresShape sh;
    pres_shape_init(&sh);
    str_set(&sh.name, sv_from_cstr(pres_attr(f, "name")));
    const char *cls = pres_attr(f, "class");
    if (streq(cls, "page-number") || streq(cls, "footer") || streq(cls, "date-time") || streq(cls, "header") || streq(cls, "notes")) {
        pres_shape_free(&sh);
        return;
    }
    if (!geometry(f, &sh)) {
        XmlNode *mo = master_object(rd, master, sv_from_cstr(cls));
        if (!mo || !geometry(mo, &sh)) {
            pres_shape_free(&sh);
            return;
        }
    }
    sh.is_title = streq(cls, "title");
    Props g;
    shape_style(rd, f, &g);
    apply_graphic(&g, &sh);
    props_free(&g);
    Str scratch = STR_INIT;
    const StrView list = styles_list_of(&rd->styles, sv_from_cstr(pres_attr(f, "presentation:style-name")), &scratch);
    XmlNode *box = pres_child(f, "text-box");
    if (box) {
        sh.kind = PRES_SHAPE_TEXT;
        read_text(rd, box, sh.font_pt, streq(cls, "outline") ? list : SV_LIT(""), streq(cls, "outline"), &sh);
        str_free(&scratch);
        // An empty placeholder is only a prompt.
        if (*cls && streq(pres_attr(f, "placeholder"), "true")) {
            pres_shape_free(&sh);
            return;
        }
        if (sh.paras.len == 0) {
            PresPara p;
            pres_para_init(&p);
            array_push(&sh.paras, p);
        }
        push_shape(s, &sh);
        return;
    }
    str_free(&scratch);
    XmlNode *table = pres_child(f, "table");
    if (table) {
        sh.kind = PRES_SHAPE_TEXT;
        sh.font_pt = 14;
        str_set(&sh.line, SV_LIT("BFC5CC"));
        sh.line_pt = 0.75;
        PresNodes rows = pres_children(table, "table-row");
        XmlNode *row;
        FOR_NODES(row, rows) {
            Str line = STR_INIT;
            PresNodes cells = pres_children(row, "table-cell");
            XmlNode *cell;
            FOR_NODES(cell, cells) {
                if (line.len) str_push(&line, '\t');
                pres_all_text(cell, &line);
            }
            pres_nodes_free(&cells);
            PresPara p;
            pres_para_init(&p);
            PresRun r;
            pres_run_init(&r);
            r.text = line;
            array_push(&p.runs, r);
            array_push(&sh.paras, p);
        }
        pres_nodes_free(&rows);
        push_shape(s, &sh);
        return;
    }
    // A formula object: its maths, typeset by mep, rather than the
    // replacement picture that may come with it.
    XmlNode *obj = pres_child(f, "object");
    if (obj && read_formula(rd, obj, &sh)) {
        push_shape(s, &sh);
        return;
    }
    // A picture, or an object shown by its replacement picture.
    PresNodes imgs = pres_children(f, "image");
    XmlNode *img = imgs.len ? imgs.items[0] : NULL;
    pres_nodes_free(&imgs);
    if (img) {
        Str href = str_from_cstr(pres_attr(img, "href"));
        strip_dot_slash(&href);
        Str bytes = STR_INIT;
        if (href.len && reader_get(rd, str_cstr(&href), &bytes)) {
            sh.kind = PRES_SHAPE_IMAGE;
            sh.image = pres_blob_new(str_view(&bytes));
            set_take(&sh.image_ext, pres_ext_of(str_view(&href)));
            set_take(&sh.alt, all_text_of(pres_child(f, "desc")));
            if (sh.alt.len == 0) set_take(&sh.alt, all_text_of(pres_child(f, "title")));
            str_clear(&sh.fill);
            str_clear(&sh.line);
            push_shape(s, &sh);
            str_free(&href);
            str_free(&bytes);
            return;
        }
        str_free(&href);
        str_free(&bytes);
    }
    pres_shape_free(&sh);
}

static void read_draw_shape(Reader *rd, const XmlNode *n, PresSlide *s) {
    PresShape sh;
    pres_shape_init(&sh);
    str_set(&sh.name, sv_from_cstr(pres_attr(n, "name")));
    if (!geometry(n, &sh)) {
        pres_shape_free(&sh);
        return;
    }
    sh.kind = pres_is(n, "ellipse") || pres_is(n, "circle") ? PRES_SHAPE_ELLIPSE : PRES_SHAPE_RECT;
    if (pres_is(n, "custom-shape")) {
        const char *type = pres_attr(pres_child(n, "enhanced-geometry"), "type");
        if (streq(type, "ellipse")) sh.kind = PRES_SHAPE_ELLIPSE;
        else if (streq(type, "round-rectangle")) sh.kind = PRES_SHAPE_ROUND_RECT;
    }
    if (pres_is(n, "rect") && pres_has_attr(n, "corner-radius")) sh.kind = PRES_SHAPE_ROUND_RECT;
    Props g;
    shape_style(rd, n, &g);
    // A picture as a shape's fill (how LibreOffice keeps a PowerPoint
    // equation's fallback picture): the picture.
    if (prop_is(&g, "fill", "bitmap")) {
        const Str *fi = (const Str *)strmap_get(&rd->styles.fill_images, prop(&g, "fill-image-name"));
        Str href = fi ? str_from(str_view(fi)) : (Str)STR_INIT, bytes = STR_INIT;
        strip_dot_slash(&href);
        if (href.len && reader_get(rd, str_cstr(&href), &bytes)) {
            sh.kind = PRES_SHAPE_IMAGE;
            sh.image = pres_blob_new(str_view(&bytes));
            set_take(&sh.image_ext, pres_ext_of(str_view(&href)));
            push_shape(s, &sh);
            str_free(&href);
            str_free(&bytes);
            props_free(&g);
            return;
        }
        str_free(&href);
        str_free(&bytes);
    }
    apply_graphic(&g, &sh);
    // A shape with neither fill nor outline is a text box; a real
    // shape's text is centred both ways unless its style says otherwise.
    const bool visible = sh.fill.len || sh.line.len;
    if (!visible && sh.kind == PRES_SHAPE_RECT) sh.kind = PRES_SHAPE_TEXT;
    if (prop(&g, "textarea-vertical-align").len == 0) sh.valign = visible ? PRES_VALIGN_MIDDLE : PRES_VALIGN_TOP;
    const StrView ha = prop(&g, "textarea-horizontal-align");
    rd->default_align = sv_eq_cstr(ha, "center") || (ha.len == 0 && visible) ? PRES_ALIGN_CENTER : PRES_ALIGN_LEFT;
    props_free(&g);
    read_text(rd, n, sh.font_pt, SV_LIT(""), false, &sh);
    rd->default_align = PRES_ALIGN_LEFT;
    if (sh.paras.len == 0) {
        PresPara p;
        pres_para_init(&p);
        p.align = PRES_ALIGN_CENTER;
        array_push(&sh.paras, p);
    }
    push_shape(s, &sh);
}

static void read_line(Reader *rd, const XmlNode *n, PresSlide *s) {
    PresShape sh;
    pres_shape_init(&sh);
    sh.kind = PRES_SHAPE_LINE;
    str_set(&sh.name, sv_from_cstr(pres_attr(n, "name")));
    const long x1 = pres_odf_length_to_emu(pres_attr(n, "x1")), y1 = pres_odf_length_to_emu(pres_attr(n, "y1"));
    const long x2 = pres_odf_length_to_emu(pres_attr(n, "x2")), y2 = pres_odf_length_to_emu(pres_attr(n, "y2"));
    sh.x = x1;
    sh.y = y1;
    sh.w = wsub(x2, x1);
    sh.h = wsub(y2, y1);
    Props g;
    shape_style(rd, n, &g);
    apply_graphic(&g, &sh);
    props_free(&g);
    if (sh.line.len == 0) {
        str_set(&sh.line, SV_LIT("1F2328"));
        sh.line_pt = 1;
    }
    str_clear(&sh.fill);
    push_shape(s, &sh);
}

static void read_shapes(Reader *rd, const XmlNode *container, StrView master, PresSlide *s) {
    PresNodes cs = pres_elements(container);
    XmlNode *c;
    FOR_NODES(c, cs) {
        if (pres_is(c, "frame")) read_frame(rd, c, master, s);
        else if (pres_is(c, "rect") || pres_is(c, "ellipse") || pres_is(c, "custom-shape") || pres_is(c, "circle")) read_draw_shape(rd, c, s);
        else if (pres_is(c, "line") || pres_is(c, "connector")) read_line(rd, c, s);
        else if (pres_is(c, "g")) read_shapes(rd, c, master, s);
    }
    pres_nodes_free(&cs);
}

static void read_page(Reader *rd, const XmlNode *page, PresSlide *s) {
    const StrView master = sv_from_cstr(pres_attr(page, "master-page-name"));
    set_take(&s->background, page_background(rd, pres_attr(page, "style-name")));
    if (s->background.len == 0) {
        XmlNode *const *m = (XmlNode *const *)strmap_get(&rd->master_pages, master);
        if (m) set_take(&s->background, page_background(rd, pres_attr(*m, "style-name")));
    }
    if (str_is(&s->background, "FFFFFF")) str_clear(&s->background);
    read_shapes(rd, page, master, s);
    // Speaker notes: the notes page's text.
    XmlNode *notes = pres_child(page, "notes");
    if (notes) {
        PresNodes fs = pres_children(notes, "frame");
        XmlNode *f;
        FOR_NODES(f, fs) {
            if (!streq(pres_attr(f, "class"), "notes")) continue;
            PresNodes ps = pres_elements(pres_child(f, "text-box"));
            XmlNode *p;
            FOR_NODES(p, ps) {
                if (s->notes.len) str_push(&s->notes, '\n');
                pres_all_text(p, &s->notes);
            }
            pres_nodes_free(&ps);
        }
        pres_nodes_free(&fs);
    }
}

static void read_para(Reader *rd, const XmlNode *p, double base_pt, int depth, bool bullet, bool numbered, PresShape *sh);

static void read_list(Reader *rd, const XmlNode *list, double base_pt, int depth, StrView style_in, bool outline, PresShape *sh) {
    StrView style = style_in;
    if (*pres_attr(list, "style-name")) style = sv_from_cstr(pres_attr(list, "style-name"));
    bool bullet = true, numbered = false;
    const ListStyle *ls = (const ListStyle *)strmap_get(&rd->styles.lists, style);
    if (ls) {
        const int *lv = list_style_find(ls, depth + 1);
        if (lv) {
            bullet = *lv == 1;
            numbered = *lv == 2;
        }
    } else if (!outline && style.len == 0) {
        bullet = true;
    }
    PresNodes items = pres_elements(list);
    XmlNode *item;
    FOR_NODES(item, items) {
        if (!pres_is(item, "list-item") && !pres_is(item, "list-header")) continue;
        PresNodes cs = pres_elements(item);
        XmlNode *c;
        FOR_NODES(c, cs) {
            if (pres_is(c, "p") || pres_is(c, "h")) read_para(rd, c, base_pt, depth, bullet && !pres_is(item, "list-header"), numbered, sh);
            else if (pres_is(c, "list")) read_list(rd, c, base_pt, depth + 1, style, outline, sh);
        }
        pres_nodes_free(&cs);
    }
    pres_nodes_free(&items);
}

// Text inside a text box or a shape: paragraphs, headings and lists.
static void read_text(Reader *rd, const XmlNode *box, double base_pt, StrView list_style, bool outline, PresShape *sh) {
    PresNodes cs = pres_elements(box);
    XmlNode *c;
    FOR_NODES(c, cs) {
        if (pres_is(c, "p") || pres_is(c, "h")) read_para(rd, c, base_pt, 0, false, false, sh);
        else if (pres_is(c, "list"))
            read_list(rd, c, base_pt, 0, list_style.len == 0 ? sv_from_cstr(pres_attr(c, "style-name")) : list_style, outline, sh);
    }
    pres_nodes_free(&cs);
}

static bool sv_starts(StrView s, const char *p) { return sv_starts_with(s, sv_from_cstr(p)); }

// `inherit` with text style `style` applied (`r` initialised here).
static void run_style(const Reader *rd, const char *style, double base_pt, const PresRun *inherit, PresRun *r) {
    pres_run_copy(r, inherit);
    if (!*style) return;
    Props t;
    styles_resolve(&rd->styles, sv_from_cstr(style), "text", &t);
    const double size = font_size_pt(prop(&t, "font-size"), base_pt);
    if (size > 0 && fabs(size - base_pt) > 0.01) r->size_pt = size;
    Str c = STR_INIT;
    if (prop(&t, "font-weight").len) {
        str_set(&c, prop(&t, "font-weight"));
        r->bold = prop_is(&t, "font-weight", "bold") || atoi(str_cstr(&c)) >= 600;
    }
    if (prop(&t, "font-style").len) r->italic = prop_is(&t, "font-style", "italic") || prop_is(&t, "font-style", "oblique");
    const StrView u = prop(&t, "text-underline-style");
    if (u.len) r->underline = !sv_eq_cstr(u, "none");
    const StrView st = prop(&t, "text-line-through-style");
    if (st.len) r->strike = !sv_eq_cstr(st, "none");
    const StrView pos = prop(&t, "text-position");
    if (pos.len) {
        str_set(&c, pos);
        const double v = atof(str_cstr(&c));
        r->baseline = sv_starts(pos, "super") || (v > 0) ? 1 : sv_starts(pos, "sub") || v < 0 ? -1 : 0;
    }
    Str color = pres_normalize_color(prop(&t, "color"));
    if (color.len) str_set(&r->color, str_view(&color));
    str_free(&color);
    StrView font = prop(&t, "font-family");
    if (font.len == 0) font = prop(&t, "font-name");
    if (font.len) {
        if (font.ptr[0] == '\'' && font.len > 1) font = sv_sub(font, 1, font.len - 2);
        str_set(&r->font, font);
    }
    str_free(&c);
    props_free(&t);
}

typedef struct ParaCtx {
    Reader *rd;
    double base_pt;
    PresPara para;
    PresShape *sh;
} ParaCtx;

// Text joins the run before it when their styles match (<text:s/>
// and friends split what was written as one run). Takes `r`.
static void para_append(ParaCtx *pc, PresRun *r) {
    const PresShape *sh = pc->sh;
    if (sv_eq(str_view(&r->color), str_view(&sh->text_color)) || (sh->text_color.len == 0 && str_is(&r->color, "000000"))) str_clear(&r->color);
    PresPara *para = &pc->para;
    if (para->runs.len) {
        PresRun *b = &array_last(&para->runs);
        if (b->bold == r->bold && b->italic == r->italic && b->underline == r->underline && b->strike == r->strike &&
            sv_eq(str_view(&b->color), str_view(&r->color)) && b->size_pt == r->size_pt && sv_eq(str_view(&b->font), str_view(&r->font)) &&
            sv_eq(str_view(&b->link), str_view(&r->link)) && b->baseline == r->baseline) {
            str_append(&b->text, str_view(&r->text));
            pres_run_free(r);
            return;
        }
    }
    array_push(&para->runs, *r);
}

static void para_walk(ParaCtx *pc, const XmlNode *n, const PresRun *style) {
    for (size_t i = 0; i < n->nchildren; i++) {
        const XmlNode *c = n->children[i];
        if (c->type == XML_NODE_PCDATA || c->type == XML_NODE_CDATA) {
            PresRun r;
            pres_run_copy(&r, style);
            str_set(&r.text, sv_from_cstr(xml_node_value(c)));
            para_append(pc, &r);
            continue;
        }
        if (c->type != XML_NODE_ELEMENT) continue;
        if (pres_is(c, "span")) {
            PresRun sub;
            run_style(pc->rd, pres_attr(c, "style-name"), pc->base_pt, style, &sub);
            para_walk(pc, c, &sub);
            pres_run_free(&sub);
        } else if (pres_is(c, "a")) {
            PresRun l;
            pres_run_copy(&l, style);
            str_set(&l.link, sv_from_cstr(pres_attr(c, "href")));
            para_walk(pc, c, &l);
            pres_run_free(&l);
        } else if (pres_is(c, "s")) {
            PresRun r;
            pres_run_copy(&r, style);
            const int n_sp = imax(1, atoi(pres_attr(c, "c")));
            str_clear(&r.text);
            for (int k = 0; k < n_sp; k++) str_push(&r.text, ' ');
            para_append(pc, &r);
        } else if (pres_is(c, "tab")) {
            PresRun r;
            pres_run_copy(&r, style);
            str_set(&r.text, SV_LIT("\t"));
            para_append(pc, &r);
        } else if (pres_is(c, "line-break")) {
            PresPara next = pc->para;
            next.runs = (PresRunList)ARRAY_INIT;
            array_push(&pc->sh->paras, pc->para);
            pc->para = next;
        } else {
            para_walk(pc, c, style);  // fields, bookmarks, ...: their text
        }
    }
}

static void read_para(Reader *rd, const XmlNode *p, double base_pt, int depth, bool bullet, bool numbered, PresShape *sh) {
    ParaCtx pc;
    pc.rd = rd;
    pc.base_pt = base_pt;
    pc.sh = sh;
    pres_para_init(&pc.para);
    pc.para.level = depth;
    pc.para.bullet = bullet;
    pc.para.numbered = numbered;
    const char *pstyle = pres_attr(p, "style-name");
    Props props;
    styles_resolve(&rd->styles, sv_from_cstr(pstyle), "paragraph", &props);
    const StrView align = prop(&props, "text-align");
    pc.para.align = rd->default_align;
    if (sv_eq_cstr(align, "start") || sv_eq_cstr(align, "left")) pc.para.align = PRES_ALIGN_LEFT;
    else if (sv_eq_cstr(align, "center")) pc.para.align = PRES_ALIGN_CENTER;
    else if (sv_eq_cstr(align, "end") || sv_eq_cstr(align, "right")) pc.para.align = PRES_ALIGN_RIGHT;
    else if (sv_eq_cstr(align, "justify")) pc.para.align = PRES_ALIGN_JUSTIFY;
    props_free(&props);
    PresRun blank, para_run;
    pres_run_init(&blank);
    run_style(rd, pstyle, base_pt, &blank, &para_run);
    para_walk(&pc, p, &para_run);
    array_push(&sh->paras, pc.para);
    pres_run_free(&para_run);
    pres_run_free(&blank);
}

static bool reader_read(Reader *rd, PresDeck *out, Str *error) {
    Str content = STR_INIT, styles_text = STR_INIT;
    if (!reader_get(rd, "content.xml", &content) || !pres_parse_xml(str_view(&content), &rd->content_doc, &rd->content_root)) {
        if (error) str_set(error, SV_LIT("not an OpenDocument presentation (no content.xml)"));
        str_free(&content);
        return false;
    }
    str_free(&content);
    if (reader_get(rd, "styles.xml", &styles_text) && pres_parse_xml(str_view(&styles_text), &rd->styles_doc, &rd->styles_root)) {
        styles_add(&rd->styles, pres_child(rd->styles_root, "styles"));
        styles_add(&rd->styles, pres_child(rd->styles_root, "automatic-styles"));
    }
    str_free(&styles_text);
    styles_add(&rd->styles, pres_child(rd->content_root, "automatic-styles"));
    // Page size: the first master page's layout.
    XmlNode *masters = pres_child(rd->styles_root, "master-styles");
    PresNodes mps = pres_children(masters, "master-page");
    XmlNode *mp;
    FOR_NODES(mp, mps) {
        *(XmlNode **)strmap_put(&rd->master_pages, sv_from_cstr(pres_attr(mp, "name")), NULL) = mp;
        if (rd->first_master.len == 0) str_set(&rd->first_master, sv_from_cstr(pres_attr(mp, "name")));
    }
    pres_nodes_free(&mps);
    PresNodes pls = pres_children(pres_child(rd->styles_root, "automatic-styles"), "page-layout");
    XmlNode *pl;
    FOR_NODES(pl, pls) {
        XmlNode *p = pres_child(pl, "page-layout-properties");
        const long w = pres_odf_length_to_emu(pres_attr(p, "page-width")), h = pres_odf_length_to_emu(pres_attr(p, "page-height"));
        if (w > 0 && h > 0) {
            PageSize sz = {w, h};
            *(PageSize *)strmap_put(&rd->layouts, sv_from_cstr(pres_attr(pl, "name")), NULL) = sz;
        }
    }
    pres_nodes_free(&pls);
    if (rd->first_master.len) {
        XmlNode *const *m = (XmlNode *const *)strmap_get(&rd->master_pages, str_view(&rd->first_master));
        const PageSize *l = (const PageSize *)strmap_get(&rd->layouts, sv_from_cstr(pres_attr(m ? *m : NULL, "page-layout-name")));
        if (l) {
            out->width = l->w;
            out->height = l->h;
        }
    }
    XmlNode *pres = pres_path(rd->content_root, "body/presentation");
    PresNodes pages = pres_children(pres, "page");
    XmlNode *page;
    FOR_NODES(page, pages) {
        PresSlide s;
        pres_slide_init(&s);
        read_page(rd, page, &s);
        array_push(&out->slides, s);
    }
    pres_nodes_free(&pages);
    Str meta = STR_INIT;
    XmlDocument meta_doc;
    xml_document_init(&meta_doc);
    XmlNode *meta_root = NULL;
    if (reader_get(rd, "meta.xml", &meta) && pres_parse_xml(str_view(&meta), &meta_doc, &meta_root)) {
        XmlNode *m = pres_child(meta_root, "meta");
        str_clear(&out->title);
        pres_all_text(pres_child(m, "title"), &out->title);
        str_clear(&out->author);
        pres_all_text(pres_child(m, "initial-creator"), &out->author);
        if (out->author.len == 0) pres_all_text(pres_child(m, "creator"), &out->author);
    }
    xml_document_free(&meta_doc);
    str_free(&meta);
    if (out->slides.len == 0) {
        PresSlide s;
        pres_slide_init(&s);
        array_push(&out->slides, s);
    }
    return true;
}

// --- Writing ------------------------------------------------------------------------

static const char *const kNs =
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

// A size in points, "%.1fpt" (cut at 31 characters, as the original's
// 32-byte buffer did).
static void put_pt(Str *o, double pt) {
    char b[32];
    snprintf(b, sizeof b, "%.1fpt", pt);
    puts_(o, b);
}

// Text as ODF: runs of spaces as <text:s/>, tabs as <text:tab/>.
static void put_odf_text(Str *o, StrView t) {
    size_t i = 0;
    while (i < t.len) {
        const char c = t.ptr[i];
        if (c == '\t') {
            puts_(o, "<text:tab/>");
            ++i;
        } else if (c == ' ' && (i == 0 || i + 1 == t.len || t.ptr[i + 1] == ' ')) {
            size_t j = i;
            while (j < t.len && t.ptr[j] == ' ') ++j;
            if (i > 0 && j < t.len) {
                str_push(o, ' ');
                ++i;
            }
            if (j > i) str_appendf(o, "<text:s text:c=\"%ld\"/>", (long)(j - i));
            i = j;
        } else {
            put_esc(o, sv_make(&t.ptr[i], 1));
            ++i;
        }
    }
}

typedef struct NamedText {
    Str name, text;
} NamedText;
typedef ARRAY(NamedText) NamedTextList;

static void named_free(NamedTextList *l) {
    for (size_t i = 0; i < l->len; i++) {
        str_free(&l->items[i].name);
        str_free(&l->items[i].text);
    }
    array_free(l);
}

typedef struct Writer {
    Str auto_styles;
    NamedTextList pictures;
    NamedTextList formulas;  // ("Object N", its MathML)
    StrMap styles;           // family|body -> name (of Str)
} Writer;

static void writer_init(Writer *w) {
    memset(w, 0, sizeof *w);
    strmap_init(&w->styles, sizeof(Str));
}

static void writer_free(Writer *w) {
    str_free(&w->auto_styles);
    named_free(&w->pictures);
    named_free(&w->formulas);
    for (size_t i = 0; i < strmap_len(&w->styles); i++) str_free((Str *)strmap_value_at(&w->styles, i));
    strmap_free(&w->styles);
}

// Appends the name of the automatic style of `family` with `body`, adding it when new.
static void put_style(Writer *w, Str *o, const char *family, StrView body) {
    Str key = str_from_cstr(family);
    str_push(&key, '|');
    str_append(&key, body);
    const Str *found = (const Str *)strmap_get(&w->styles, str_view(&key));
    if (found) {
        put_str(o, found);
        str_free(&key);
        return;
    }
    Str name = str_from_cstr(streq(family, "graphic") ? "gr" : streq(family, "paragraph") ? "P" : streq(family, "text") ? "T" : "dp");
    str_appendf(&name, "%ld", (long)strmap_len(&w->styles) + 1);
    str_appendf(&w->auto_styles, "<style:style style:name=\"%s\" style:family=\"%s\">", str_cstr(&name), family);
    str_append(&w->auto_styles, body);
    puts_(&w->auto_styles, "</style:style>");
    put_str(o, &name);
    *(Str *)strmap_put(&w->styles, str_view(&key), NULL) = name;
    str_free(&key);
}

static void put_text_style(Writer *w, Str *o, const PresRun *r, const PresShape *s) {
    const double pt = r->size_pt > 0 ? r->size_pt : s->font_pt;
    Str body = STR_INIT;
    puts_(&body, "<style:text-properties fo:font-size=\"");
    put_pt(&body, pt);
    puts_(&body, "\"");
    puts_(&body, r->bold ? " fo:font-weight=\"bold\"" : " fo:font-weight=\"normal\"");
    puts_(&body, r->italic ? " fo:font-style=\"italic\"" : " fo:font-style=\"normal\"");
    if (r->underline) puts_(&body, " style:text-underline-style=\"solid\" style:text-underline-width=\"auto\" style:text-underline-color=\"font-color\"");
    if (r->strike) puts_(&body, " style:text-line-through-style=\"solid\"");
    if (r->baseline) puts_(&body, r->baseline > 0 ? " style:text-position=\"super 58%\"" : " style:text-position=\"sub 58%\"");
    const StrView color = r->color.len ? str_view(&r->color) : str_view(&s->text_color);
    if (color.len) {
        puts_(&body, " fo:color=\"#");
        str_append(&body, color);
        puts_(&body, "\"");
    }
    if (r->font.len) {
        puts_(&body, " fo:font-family=\"'");
        put_esc(&body, str_view(&r->font));
        puts_(&body, "'\"");
    }
    puts_(&body, "/>");
    put_style(w, o, "text", str_view(&body));
    str_free(&body);
}

static void put_span(Writer *w, Str *o, const PresRun *r, const PresShape *s, StrView inner) {
    puts_(o, "<text:span text:style-name=\"");
    put_text_style(w, o, r, s);
    puts_(o, "\">");
    str_append(o, inner);
    puts_(o, "</text:span>");
}

static void put_para_xml(Writer *w, Str *o, const PresPara *p, const PresShape *s) {
    const char *align = p->align == PRES_ALIGN_CENTER ? "center" : p->align == PRES_ALIGN_RIGHT ? "end" : p->align == PRES_ALIGN_JUSTIFY ? "justify" : "start";
    Str body = STR_INIT;
    str_appendf(&body, "<style:paragraph-properties fo:text-align=\"%s\" fo:margin-top=\"0cm\" fo:margin-bottom=\"0cm\"/><style:text-properties fo:font-size=\"", align);
    put_pt(&body, s->font_pt);
    puts_(&body, "\"/>");
    puts_(o, "<text:p text:style-name=\"");
    put_style(w, o, "paragraph", str_view(&body));
    puts_(o, "\">");
    str_free(&body);
    Str text = STR_INIT;
    for (size_t i = 0; i < p->runs.len; i++) {
        const PresRun *r = &p->runs.items[i];
        // Inline maths: typeset text (an Impress text box cannot hold a
        // formula), in a serif as maths is set.
        if (pres_run_is_math(r)) {
            TexTextRunList runs = tex_to_text_runs(str_view(&r->tex));
            for (size_t k = 0; k < runs.len; k++) {
                const TexTextRun *m = &runs.items[k];
                PresRun t;
                pres_run_copy(&t, r);
                str_clear(&t.tex);
                str_set(&t.text, str_view(&m->text));
                t.italic = m->italic;
                t.bold = r->bold || m->bold;
                t.baseline = m->script;
                str_set(&t.font, SV_LIT("Liberation Serif"));
                str_clear(&text);
                put_odf_text(&text, str_view(&t.text));
                put_span(w, o, &t, s, str_view(&text));
                pres_run_free(&t);
            }
            tex_text_runs_free(&runs);
            continue;
        }
        str_clear(&text);
        if (r->link.len) {
            puts_(&text, "<text:a xlink:type=\"simple\" xlink:href=\"");
            put_esc(&text, str_view(&r->link));
            puts_(&text, "\">");
        }
        put_odf_text(&text, str_view(&r->text));
        if (r->link.len) puts_(&text, "</text:a>");
        put_span(w, o, r, s, str_view(&text));
    }
    str_free(&text);
    puts_(o, "</text:p>");
}

static void put_text_xml(Writer *w, Str *o, const PresShape *s) {
    for (size_t i = 0; i < s->paras.len; i++) {
        const PresPara *p = &s->paras.items[i];
        if (!p->bullet && !p->numbered) {
            put_para_xml(w, o, p, s);
            continue;
        }
        for (int k = 0; k <= p->level; ++k) {
            if (k == 0) str_appendf(o, "<text:list text:style-name=\"%s\">", p->numbered ? "LNum" : "LBul");
            else puts_(o, "<text:list>");
            puts_(o, "<text:list-item>");
        }
        put_para_xml(w, o, p, s);
        for (int k = 0; k <= p->level; ++k) puts_(o, "</text:list-item></text:list>");
    }
}

static void put_graphic_style(Writer *w, Str *o, const PresShape *s, bool text_box) {
    Str props = STR_INIT;
    if (s->fill.len == 0) puts_(&props, "draw:fill=\"none\"");
    else {
        puts_(&props, "draw:fill=\"solid\" draw:fill-color=\"#");
        put_str(&props, &s->fill);
        puts_(&props, "\"");
    }
    if (s->line.len == 0 || s->line_pt <= 0) puts_(&props, " draw:stroke=\"none\"");
    else {
        char wb[32];
        snprintf(wb, sizeof wb, "%.3fcm", s->line_pt * 2.54 / 72.0);
        puts_(&props, " draw:stroke=\"solid\" svg:stroke-color=\"#");
        put_str(&props, &s->line);
        str_appendf(&props, "\" svg:stroke-width=\"%s\"", wb);
    }
    const char *va = s->valign == PRES_VALIGN_MIDDLE ? "middle" : s->valign == PRES_VALIGN_BOTTOM ? "bottom" : "top";
    str_appendf(&props, " draw:textarea-vertical-align=\"%s\" draw:auto-grow-height=\"false\"", va);
    puts_(&props, " fo:padding-top=\"0.13cm\" fo:padding-bottom=\"0.13cm\" fo:padding-left=\"0.25cm\" fo:padding-right=\"0.25cm\"");
    if (s->autofit) puts_(&props, " style:shrink-to-fit=\"true\"");
    if (!text_box) puts_(&props, " draw:textarea-horizontal-align=\"justify\"");
    // The shape's text defaults, where a reader looks for them first.
    Str body = STR_INIT;
    puts_(&body, "<style:graphic-properties ");
    put_str(&body, &props);
    puts_(&body, "/><style:text-properties fo:font-size=\"");
    put_pt(&body, s->font_pt);
    puts_(&body, "\"");
    if (s->text_color.len) {
        puts_(&body, " fo:color=\"#");
        put_str(&body, &s->text_color);
        puts_(&body, "\"");
    }
    puts_(&body, "/>");
    put_style(w, o, "graphic", str_view(&body));
    str_free(&body);
    str_free(&props);
}

static void put_geom(Str *o, const PresShape *s) {
    long x = s->x, y = s->y, w = s->w, h = s->h;
    if (w < 0) {
        x = wadd(x, w);
        w = wneg(w);
    }
    if (h < 0) {
        y = wadd(y, h);
        h = wneg(h);
    }
    puts_(o, "svg:x=\"");
    put_emu_cm(o, x);
    puts_(o, "\" svg:y=\"");
    put_emu_cm(o, y);
    puts_(o, "\" svg:width=\"");
    put_emu_cm(o, w);
    puts_(o, "\" svg:height=\"");
    put_emu_cm(o, h);
    puts_(o, "\"");
}

// A plain shape's graphic style (the default PresShape's).
static void put_default_graphic_style(Writer *w, Str *o) {
    PresShape d;
    pres_shape_init(&d);
    put_graphic_style(w, o, &d, true);
    pres_shape_free(&d);
}

// An equation shape: a formula object (MathML, its TeX kept as an
// annotation) as large as the equation is at the shape's text size and
// centred in the shape -- Impress stretches a formula to its frame.
static void put_formula(Writer *w, Str *o, const PresShape *s, StrView name) {
    const PresRun *r = &s->paras.items[0].runs.items[0];
    const double pt = r->size_pt > 0 ? r->size_pt : s->font_pt;
    double wem = 0, hem = 0;
    tex_math_extent(str_view(&r->tex), true, &wem, &hem, NULL);
    PresShape f = *s;  // (geometry only: put_geom reads nothing else)
    f.w = lmin(wabs(s->w), lround(wem * pt * (double)PRES_EMU_PER_PT));
    f.h = lmin(wabs(s->h), lround(hem * pt * (double)PRES_EMU_PER_PT));
    f.x = wadd(lmin(s->x, wadd(s->x, s->w)), (long)((unsigned long)wabs(s->w) - (unsigned long)f.w) / 2);
    f.y = wadd(lmin(s->y, wadd(s->y, s->h)), (long)((unsigned long)wabs(s->h) - (unsigned long)f.h) / 2);
    NamedText nt;
    nt.name = str_printf("Object %ld", (long)w->formulas.len + 1);
    nt.text = tex_to_libreoffice_mathml(str_view(&r->tex), true);
    array_push(&w->formulas, nt);
    puts_(o, "<draw:frame draw:style-name=\"");
    put_default_graphic_style(w, o);
    puts_(o, "\" draw:layer=\"layout\"");
    str_append(o, name);
    puts_(o, " ");
    put_geom(o, &f);
    puts_(o, "><draw:object xlink:href=\"./");
    put_str(o, &array_last(&w->formulas).name);
    puts_(o, "\" xlink:type=\"simple\" xlink:show=\"embed\" xlink:actuate=\"onLoad\"/></draw:frame>");
}

static void put_shape(Writer *w, Str *o, const PresShape *s) {
    Str name = STR_INIT;
    if (s->name.len) {
        puts_(&name, " draw:name=\"");
        put_esc(&name, str_view(&s->name));
        puts_(&name, "\"");
    }
    switch (s->kind) {
        case PRES_SHAPE_IMAGE: {
            if (!s->image) break;
            const StrView ext = s->image_ext.len ? str_view(&s->image_ext) : SV_LIT("png");
            NamedText pic;
            pic.name = str_printf("Pictures/image%ld.", (long)w->pictures.len + 1);
            str_append(&pic.name, ext);
            pic.text = str_from(str_view(&s->image->bytes));
            array_push(&w->pictures, pic);
            puts_(o, "<draw:frame draw:style-name=\"");
            put_default_graphic_style(w, o);
            puts_(o, "\" draw:layer=\"layout\"");
            put_str(o, &name);
            puts_(o, " ");
            put_geom(o, s);
            puts_(o, "><draw:image xlink:href=\"");
            put_str(o, &array_last(&w->pictures).name);
            puts_(o, "\" xlink:type=\"simple\" xlink:show=\"embed\" xlink:actuate=\"onLoad\"><text:p/></draw:image>");
            if (s->alt.len) {
                puts_(o, "<svg:desc>");
                put_esc(o, str_view(&s->alt));
                puts_(o, "</svg:desc>");
            }
            puts_(o, "</draw:frame>");
            break;
        }
        case PRES_SHAPE_LINE:
            puts_(o, "<draw:line draw:style-name=\"");
            put_graphic_style(w, o, s, false);
            puts_(o, "\" draw:layer=\"layout\"");
            put_str(o, &name);
            puts_(o, " svg:x1=\"");
            put_emu_cm(o, s->x);
            puts_(o, "\" svg:y1=\"");
            put_emu_cm(o, s->y);
            puts_(o, "\" svg:x2=\"");
            put_emu_cm(o, wadd(s->x, s->w));
            puts_(o, "\" svg:y2=\"");
            put_emu_cm(o, wadd(s->y, s->h));
            puts_(o, "\"><text:p/></draw:line>");
            break;
        case PRES_SHAPE_TEXT:
            if (pres_is_equation_shape(s)) {
                put_formula(w, o, s, str_view(&name));
                break;
            }
            puts_(o, "<draw:frame draw:style-name=\"");
            put_graphic_style(w, o, s, true);
            puts_(o, "\" draw:layer=\"layout\"");
            put_str(o, &name);
            if (s->is_title) puts_(o, " presentation:class=\"title\"");
            puts_(o, " ");
            put_geom(o, s);
            puts_(o, "><draw:text-box>");
            put_text_xml(w, o, s);
            puts_(o, "</draw:text-box></draw:frame>");
            break;
        case PRES_SHAPE_RECT:
        case PRES_SHAPE_ROUND_RECT:
            puts_(o, "<draw:rect draw:style-name=\"");
            put_graphic_style(w, o, s, false);
            puts_(o, "\" draw:layer=\"layout\"");
            put_str(o, &name);
            if (s->kind == PRES_SHAPE_ROUND_RECT) {
                puts_(o, " draw:corner-radius=\"");
                put_emu_cm(o, lmin(wabs(s->w), wabs(s->h)) / 6);
                puts_(o, "\"");
            }
            puts_(o, " ");
            put_geom(o, s);
            puts_(o, ">");
            put_text_xml(w, o, s);
            puts_(o, "</draw:rect>");
            break;
        case PRES_SHAPE_ELLIPSE:
            puts_(o, "<draw:ellipse draw:style-name=\"");
            put_graphic_style(w, o, s, false);
            puts_(o, "\" draw:layer=\"layout\"");
            put_str(o, &name);
            puts_(o, " ");
            put_geom(o, s);
            puts_(o, ">");
            put_text_xml(w, o, s);
            puts_(o, "</draw:ellipse>");
            break;
    }
    str_free(&name);
}

static void put_page(Writer *w, Str *o, const PresSlide *sl, int n) {
    Str style = STR_INIT, body = STR_INIT;
    if (sl->background.len) {
        puts_(&body, "<style:drawing-page-properties presentation:background-visible=\"true\" draw:fill=\"solid\" draw:fill-color=\"#");
        put_str(&body, &sl->background);
        puts_(&body, "\"/>");
    } else {
        puts_(&body, "<style:drawing-page-properties presentation:background-visible=\"true\"/>");
    }
    put_style(w, &style, "drawing-page", str_view(&body));
    str_appendf(o, "<draw:page draw:name=\"page%ld\" draw:style-name=\"", (long)n);
    put_str(o, &style);
    puts_(o, "\" draw:master-page-name=\"Default\">");
    for (size_t i = 0; i < sl->shapes.len; i++) put_shape(w, o, &sl->shapes.items[i]);
    puts_(o, "</draw:page>");
    str_free(&style);
    str_free(&body);
}

static void put_list_styles(Str *o) {
    Str bul = str_from_cstr("<text:list-style style:name=\"LBul\">"), num = str_from_cstr("<text:list-style style:name=\"LNum\">");
    for (int l = 1; l <= 9; ++l) {
        char props[160];
        snprintf(props, sizeof props, "<style:list-level-properties text:space-before=\"%.2fcm\" text:min-label-width=\"0.8cm\"/>", (l - 1) * 0.9);
        str_appendf(&bul, "<text:list-level-style-bullet text:level=\"%ld\" text:bullet-char=\"%s\" text:bullet-relative-size=\"100%%\">%s"
                          "<style:text-properties fo:font-family=\"'Liberation Sans'\" fo:font-size=\"100%%\"/></text:list-level-style-bullet>",
                    (long)l, l % 2 ? "•" : "–", props);
        str_appendf(&num, "<text:list-level-style-number text:level=\"%ld\" style:num-format=\"1\" style:num-suffix=\".\">%s"
                          "<style:text-properties fo:font-size=\"100%%\"/></text:list-level-style-number>",
                    (long)l, props);
    }
    put_str(o, &bul);
    puts_(o, "</text:list-style>");
    put_str(o, &num);
    puts_(o, "</text:list-style>");
    str_free(&bul);
    str_free(&num);
}

bool pres_load_odp(StrView bytes, PresDeck *out, Str *error) {
    PresDeck p;
    pres_deck_init(&p);
    Reader r;
    reader_init(&r, bytes);
    const bool ok = reader_read(&r, &p, error);
    reader_free(&r);
    if (!ok) {
        pres_deck_free(&p);
        return false;
    }
    pres_deck_free(out);
    *out = p;
    return true;
}

void pres_save_odp(const PresDeck *p, Str *result) {
    Writer w;
    writer_init(&w);
    Str pages = STR_INIT;
    for (size_t k = 0; k < p->slides.len; ++k) put_page(&w, &pages, &p->slides.items[k], (int)k + 1);
    Str content = STR_INIT;
    str_appendf(&content, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<office:document-content %s><office:automatic-styles>", kNs);
    put_str(&content, &w.auto_styles);
    put_list_styles(&content);
    puts_(&content, "</office:automatic-styles><office:body><office:presentation>");
    put_str(&content, &pages);
    puts_(&content, "</office:presentation></office:body></office:document-content>");
    Str styles = STR_INIT;
    str_appendf(&styles, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<office:document-styles %s", kNs);
    puts_(&styles, "><office:styles><style:default-style style:family=\"graphic\"><style:text-properties fo:font-family=\"'Liberation Sans'\" "
                   "fo:font-size=\"18pt\" fo:color=\"#000000\"/></style:default-style></office:styles><office:automatic-styles>"
                   "<style:page-layout style:name=\"PM1\"><style:page-layout-properties fo:margin-top=\"0cm\" fo:margin-bottom=\"0cm\" fo:margin-left=\"0cm\" "
                   "fo:margin-right=\"0cm\" fo:page-width=\"");
    put_emu_cm(&styles, p->width);
    puts_(&styles, "\" fo:page-height=\"");
    put_emu_cm(&styles, p->height);
    puts_(&styles, "\" style:print-orientation=\"landscape\"/></style:page-layout>"
                   "<style:style style:name=\"Mdp1\" style:family=\"drawing-page\"><style:drawing-page-properties draw:background-size=\"border\" "
                   "draw:fill=\"solid\" draw:fill-color=\"#ffffff\"/></style:style></office:automatic-styles>"
                   "<office:master-styles><draw:layer-set><draw:layer draw:name=\"layout\"/><draw:layer draw:name=\"background\"/>"
                   "<draw:layer draw:name=\"backgroundobjects\"/><draw:layer draw:name=\"controls\"/><draw:layer draw:name=\"measurelines\"/></draw:layer-set>"
                   "<style:master-page style:name=\"Default\" style:page-layout-name=\"PM1\" draw:style-name=\"Mdp1\"/></office:master-styles></office:document-styles>");
    Str meta = STR_INIT;
    str_appendf(&meta, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<office:document-meta %s><office:meta><meta:generator>mep</meta:generator><dc:title>", kNs);
    put_esc(&meta, str_view(&p->title));
    puts_(&meta, "</dc:title><meta:initial-creator>");
    put_esc(&meta, str_view(&p->author));
    puts_(&meta, "</meta:initial-creator></office:meta></office:document-meta>");
    Str manifest = str_from_cstr(
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<manifest:manifest xmlns:manifest=\"urn:oasis:names:tc:opendocument:xmlns:manifest:1.0\" manifest:version=\"1.3\">"
        "<manifest:file-entry manifest:full-path=\"/\" manifest:version=\"1.3\" manifest:media-type=\"application/vnd.oasis.opendocument.presentation\"/>"
        "<manifest:file-entry manifest:full-path=\"content.xml\" manifest:media-type=\"text/xml\"/>"
        "<manifest:file-entry manifest:full-path=\"styles.xml\" manifest:media-type=\"text/xml\"/>"
        "<manifest:file-entry manifest:full-path=\"meta.xml\" manifest:media-type=\"text/xml\"/>");
    for (size_t i = 0; i < w.pictures.len; i++) {
        Str ext = pres_ext_of(str_view(&w.pictures.items[i].name));
        puts_(&manifest, "<manifest:file-entry manifest:full-path=\"");
        put_str(&manifest, &w.pictures.items[i].name);
        str_appendf(&manifest, "\" manifest:media-type=\"%s\"/>", pres_mime_for_ext(str_view(&ext)));
        str_free(&ext);
    }
    for (size_t i = 0; i < w.formulas.len; i++) {
        puts_(&manifest, "<manifest:file-entry manifest:full-path=\"");
        put_str(&manifest, &w.formulas.items[i].name);
        puts_(&manifest, "/\" manifest:version=\"1.3\" manifest:media-type=\"application/vnd.oasis.opendocument.formula\"/>"
                         "<manifest:file-entry manifest:full-path=\"");
        put_str(&manifest, &w.formulas.items[i].name);
        puts_(&manifest, "/content.xml\" manifest:media-type=\"text/xml\"/>");
    }
    puts_(&manifest, "</manifest:manifest>");
    ZipEntries e = {NULL, 0, 0};
    zip_entries_push(&e, SV_LIT("mimetype"), SV_LIT("application/vnd.oasis.opendocument.presentation"), true);
    zip_entries_push(&e, SV_LIT("META-INF/manifest.xml"), str_view(&manifest), false);
    zip_entries_push(&e, SV_LIT("content.xml"), str_view(&content), false);
    zip_entries_push(&e, SV_LIT("styles.xml"), str_view(&styles), false);
    zip_entries_push(&e, SV_LIT("meta.xml"), str_view(&meta), false);
    for (size_t i = 0; i < w.pictures.len; i++) zip_entries_push(&e, str_view(&w.pictures.items[i].name), str_view(&w.pictures.items[i].text), true);
    for (size_t i = 0; i < w.formulas.len; i++) {
        Str name = str_from(str_view(&w.formulas.items[i].name));
        str_append_cstr(&name, "/content.xml");
        Str text = str_from_cstr("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
        put_str(&text, &w.formulas.items[i].text);
        zip_entries_push(&e, str_view(&name), str_view(&text), false);
        str_free(&name);
        str_free(&text);
    }
    str_clear(result);
    zip_build_archive(e.items, e.len, result);
    zip_entries_free(&e);
    str_free(&manifest);
    str_free(&meta);
    str_free(&styles);
    str_free(&content);
    str_free(&pages);
    writer_free(&w);
}
