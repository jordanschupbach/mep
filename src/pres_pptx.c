// PowerPoint (.pptx) reading and writing for pres_doc.h.
//
// Reading resolves what a PowerPoint slide inherits, the way PowerPoint
// draws it: a placeholder without its own position takes its layout's (or
// failing that its master's); text takes its size, bullets and alignment
// from the placeholder chain and then from the master's text styles; a
// theme colour (<a:schemeClr>) comes from the theme with its tints and
// shades applied. Groups are flattened (their child coordinate space
// mapped onto the slide); an <mc:AlternateContent> is read from its
// Fallback (what every reader can show); a table becomes a text box with a
// line per row. What has no place in pres_doc.h's model is left out.

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "math_markup.h"
#include "office_math.h"
#include "pres_doc.h"
#include "pres_internal.h"
#include "zip_archive.h"

static PresMathPictureFn g_math_picture;
static void *g_math_picture_ctx;

void pres_set_math_picture_renderer(PresMathPictureFn fn, void *ctx) {
    g_math_picture = fn;
    g_math_picture_ctx = ctx;
}

// --- Small helpers -----------------------------------------------------------------

static bool streq(const char *a, const char *b) { return strcmp(a, b) == 0; }
static bool sv_is(StrView a, const char *b) { return sv_eq_cstr(a, b); }
static bool str_is(const Str *a, const char *b) { return sv_eq_cstr(str_view(a), b); }
static void put(Str *o, StrView s) { str_append(o, s); }
static void puts_(Str *o, const char *s) { str_append_cstr(o, s); }
static void put_str(Str *o, const Str *s) { str_append(o, str_view(s)); }
static void put_esc(Str *o, StrView s) { pres_esc(o, s); }
static void put_num(Str *o, long v) { str_appendf(o, "%ld", v); }
static long dlround(double v) { return lround(v); }
static long lmin(long a, long b) { return b < a ? b : a; }
static long lmax(long a, long b) { return a < b ? b : a; }
static int imax(int a, int b) { return a < b ? b : a; }
// Two's-complement arithmetic, for lengths a hostile file can push to the
// edges of `long` (where the C++ original overflowed; see the plan's notes).
static long wadd(long a, long b) { return (long)((unsigned long)a + (unsigned long)b); }
static long wneg(long a) { return (long)(0UL - (unsigned long)a); }
static long wabs(long a) { return a < 0 ? wneg(a) : a; }

#define FOR_NODES(var, list) for (size_t var##_i = 0; var##_i < (list).len && ((var) = (list).items[var##_i], 1); var##_i++)

// --- Reading ------------------------------------------------------------------------

typedef struct Zip {
    StrView bytes;
} Zip;

static bool zip_get(const Zip *z, const Str *name, Str *out) {
    return zip_extract((const unsigned char *)z->bytes.ptr, z->bytes.len, str_cstr(name), out);
}
static bool zip_get_c(const Zip *z, const char *name, Str *out) {
    return zip_extract((const unsigned char *)z->bytes.ptr, z->bytes.len, name, out);
}

// A part's relationships: id -> (type, resolved target).
typedef struct Rel {
    Str type, target;
} Rel;

typedef struct Rels {
    StrMap by_id;  // of Rel
} Rels;

static void rels_init(Rels *r) { strmap_init(&r->by_id, sizeof(Rel)); }

static void rels_free(Rels *r) {
    for (size_t i = 0; i < strmap_len(&r->by_id); i++) {
        Rel *v = (Rel *)strmap_value_at(&r->by_id, i);
        str_free(&v->type);
        str_free(&v->target);
    }
    strmap_free(&r->by_id);
}

static StrView rels_target(const Rels *r, StrView id) {
    const Rel *v = (const Rel *)strmap_get(&r->by_id, id);
    return v ? str_view(&v->target) : SV_LIT("");
}

static StrView rels_of_type(const Rels *r, const char *type_suffix) {
    size_t *order = strmap_sorted_order(&r->by_id);
    StrView found = SV_LIT("");
    for (size_t k = 0; k < strmap_len(&r->by_id); k++) {
        const Rel *v = (const Rel *)strmap_value_at(&r->by_id, order[k]);
        if (sv_ends_with(str_view(&v->type), sv_from_cstr(type_suffix))) {
            found = str_view(&v->target);
            break;
        }
    }
    free(order);
    return found;
}

static void read_rels(const Zip *z, StrView part, Rels *r) {
    rels_init(r);
    const size_t slash = sv_rfind_char(part, '/');
    Str rels_part = STR_INIT;
    if (slash != SV_NPOS) str_set(&rels_part, sv_sub(part, 0, slash + 1));
    str_append_cstr(&rels_part, "_rels/");
    str_append(&rels_part, sv_tail(part, slash == SV_NPOS ? 0 : slash + 1));
    str_append_cstr(&rels_part, ".rels");
    Str text = STR_INIT;
    XmlDocument doc;
    xml_document_init(&doc);
    XmlNode *root = NULL;
    if (zip_get(z, &rels_part, &text) && pres_parse_xml(str_view(&text), &doc, &root)) {
        PresNodes rels = pres_children(root, "Relationship");
        XmlNode *rel;
        FOR_NODES(rel, rels) {
            const char *mode = pres_attr(rel, "TargetMode");
            const char *target = pres_attr(rel, "Target");
            Rel v;
            v.type = str_from_cstr(pres_attr(rel, "Type"));
            v.target = streq(mode, "External") ? str_from_cstr(target) : pres_resolve_part(part, sv_from_cstr(target));
            bool added = false;
            Rel *slot = (Rel *)strmap_put(&r->by_id, sv_from_cstr(pres_attr(rel, "Id")), &added);
            if (!added) {
                str_free(&slot->type);
                str_free(&slot->target);
            }
            *slot = v;
        }
        pres_nodes_free(&rels);
    }
    xml_document_free(&doc);
    str_free(&text);
    str_free(&rels_part);
}

// One level of text defaults (<a:lvlNpPr>, a placeholder's lstStyle, the
// master's txStyles). Colours are "" or RRGGBB.
typedef struct LevelStyle {
    double size_pt;
    int bullet;  // -1 unknown, 0 none, 1 bullet, 2 numbered
    int align;   // PresAlign, -1 unknown
    char color[8];
    bool bold, has_bold;
} LevelStyle;

static void level_style_init(LevelStyle *s) {
    memset(s, 0, sizeof *s);
    s->bullet = -1;
    s->align = -1;
}

static void set_color(char dst[8], StrView c) {
    const size_t n = c.len < 7 ? c.len : 7;
    memcpy(dst, c.ptr ? c.ptr : "", n);
    dst[n] = '\0';
}

// Levels 1..9 (a level outside them is never present).
typedef struct LevelStyles {
    bool has[10];
    LevelStyle lv[10];
} LevelStyles;

static void levels_init(LevelStyles *l) {
    memset(l, 0, sizeof *l);
    for (int i = 0; i < 10; i++) level_style_init(&l->lv[i]);
}

// levels[k], or a default LevelStyle when absent.
static LevelStyle levels_at(const LevelStyles *l, int k) {
    if (k >= 1 && k <= 9 && l->has[k]) return l->lv[k];
    LevelStyle d;
    level_style_init(&d);
    return d;
}

// What a placeholder contributes: its position and its text defaults.
typedef struct Placeholder {
    bool has_xfrm;
    long x, y, w, h;
    LevelStyles levels;
    int anchor;  // PresVAlign, -1 unknown
    char fill[8];
} Placeholder;

typedef struct PlaceholderSet {
    StrMap by_type;  // "title", "body", "subTitle", ... (of Placeholder)
    StrMap by_idx;
} PlaceholderSet;

static void phset_init(PlaceholderSet *s) {
    strmap_init(&s->by_type, sizeof(Placeholder));
    strmap_init(&s->by_idx, sizeof(Placeholder));
}
static void phset_free(PlaceholderSet *s) {
    strmap_free(&s->by_type);
    strmap_free(&s->by_idx);
}

static const Placeholder *phset_find(const PlaceholderSet *s, StrView type, StrView idx) {
    if (idx.len) {
        const Placeholder *p = (const Placeholder *)strmap_get(&s->by_idx, idx);
        if (p) return p;
    }
    return (const Placeholder *)strmap_get(&s->by_type, type);
}

typedef struct Theme {
    StrMap colors;  // dk1, lt1, accent1, ... (of char[8])
    Str minor_font, major_font;
} Theme;

typedef struct Reader {
    const Zip *zip;
    Theme theme;
    // The colour map's four entries (tx1 -> dk1, bg1 -> lt1, ...).
    Str map_tx1, map_bg1, map_tx2, map_bg2;
    // The master's text styles.
    LevelStyles title_style, body_style, other_style;
} Reader;

static void reader_init(Reader *r, const Zip *z) {
    memset(r, 0, sizeof *r);
    r->zip = z;
    strmap_init(&r->theme.colors, 8);
    r->map_tx1 = str_from_cstr("dk1");
    r->map_bg1 = str_from_cstr("lt1");
    r->map_tx2 = str_from_cstr("dk2");
    r->map_bg2 = str_from_cstr("lt2");
    levels_init(&r->title_style);
    levels_init(&r->body_style);
    levels_init(&r->other_style);
}

static void reader_free(Reader *r) {
    strmap_free(&r->theme.colors);
    str_free(&r->theme.minor_font);
    str_free(&r->theme.major_font);
    str_free(&r->map_tx1);
    str_free(&r->map_bg1);
    str_free(&r->map_tx2);
    str_free(&r->map_bg2);
}

static Str *color_map_slot(Reader *r, StrView k) {
    if (sv_is(k, "tx1")) return &r->map_tx1;
    if (sv_is(k, "bg1")) return &r->map_bg1;
    if (sv_is(k, "tx2")) return &r->map_tx2;
    if (sv_is(k, "bg2")) return &r->map_bg2;
    return NULL;
}

static void read_theme(Reader *rd, StrView part) {
    Str text = STR_INIT, name = str_from(part);
    XmlDocument doc;
    xml_document_init(&doc);
    XmlNode *root = NULL;
    if (part.len && zip_get(rd->zip, &name, &text) && pres_parse_xml(str_view(&text), &doc, &root)) {
        XmlNode *elems = pres_child(root, "themeElements");
        PresNodes cs = pres_elements(pres_child(elems, "clrScheme"));
        XmlNode *c;
        FOR_NODES(c, cs) {
            const char *v = "";
            XmlNode *srgb = pres_child(c, "srgbClr"), *sys = NULL;
            if (srgb) v = pres_attr(srgb, "val");
            else if ((sys = pres_child(c, "sysClr"))) v = pres_attr(sys, "lastClr");
            Str norm = pres_normalize_color(sv_from_cstr(v));
            char *slot = (char *)strmap_put(&rd->theme.colors, sv_from_cstr(pres_local(xml_node_name(c))), NULL);
            set_color(slot, str_view(&norm));
            str_free(&norm);
        }
        pres_nodes_free(&cs);
        XmlNode *fonts = pres_child(elems, "fontScheme");
        str_set(&rd->theme.minor_font, sv_from_cstr(pres_attr(pres_path(fonts, "minorFont/latin"), "typeface")));
        str_set(&rd->theme.major_font, sv_from_cstr(pres_attr(pres_path(fonts, "majorFont/latin"), "typeface")));
    }
    xml_document_free(&doc);
    str_free(&text);
    str_free(&name);
}

static StrView reader_font(const Reader *rd, const char *typeface) {
    if (streq(typeface, "+mn-lt")) return str_view(&rd->theme.minor_font);
    if (streq(typeface, "+mj-lt")) return str_view(&rd->theme.major_font);
    return sv_from_cstr(typeface);
}

// The colour a colour element (<a:srgbClr>, <a:schemeClr>, ...) holds,
// with its modifiers.
static Str color_of(Reader *rd, const XmlNode *c) {
    Str rgb = STR_INIT;
    if (pres_is(c, "srgbClr")) rgb = pres_normalize_color(sv_from_cstr(pres_attr(c, "val")));
    else if (pres_is(c, "sysClr")) rgb = pres_normalize_color(sv_from_cstr(pres_attr(c, "lastClr")));
    else if (pres_is(c, "prstClr")) rgb = str_from_cstr(streq(pres_attr(c, "val"), "white") ? "FFFFFF" : "000000");
    else if (pres_is(c, "schemeClr")) {
        StrView name = sv_from_cstr(pres_attr(c, "val"));
        const Str *m = color_map_slot(rd, name);
        if (m) name = str_view(m);
        const char *t = (const char *)strmap_get(&rd->theme.colors, name);
        rgb = str_from_cstr(t ? t : "");
    } else {
        return rgb;
    }
    int lum_mod = 100000, lum_off = 0, shade = 0, tint = 0;
    PresNodes mods = pres_elements(c);
    XmlNode *mod;
    FOR_NODES(mod, mods) {
        const int v = atoi(pres_attr(mod, "val"));
        if (pres_is(mod, "lumMod")) lum_mod = v;
        else if (pres_is(mod, "lumOff")) lum_off = v;
        else if (pres_is(mod, "shade")) shade = v;
        else if (pres_is(mod, "tint")) tint = v;
    }
    pres_nodes_free(&mods);
    Str lum = pres_apply_lum(str_view(&rgb), lum_mod, lum_off);
    Str out = pres_apply_shade(str_view(&lum), shade, tint);
    str_free(&lum);
    str_free(&rgb);
    return out;
}

// The colour of the first element child of `n` ("" when it has none).
static Str first_color(Reader *rd, const XmlNode *n) {
    PresNodes e = pres_elements(n);
    Str out = e.len ? color_of(rd, e.items[0]) : (Str)STR_INIT;
    pres_nodes_free(&e);
    return out;
}

// The colour inside a fill-like element (<a:solidFill>, a gradient's first stop).
static Str fill_color(Reader *rd, const XmlNode *fill) {
    if (pres_is(fill, "solidFill")) {
        PresNodes e = pres_elements(fill);
        const bool any = e.len != 0;
        pres_nodes_free(&e);
        if (any) return first_color(rd, fill);
    }
    if (pres_is(fill, "gradFill")) {
        XmlNode *gs = pres_path(fill, "gsLst/gs");
        PresNodes e = pres_elements(gs);
        const bool any = e.len != 0;
        pres_nodes_free(&e);
        if (any) return first_color(rd, gs);
    }
    return (Str)STR_INIT;
}

static int align_of(const char *algn) {
    if (streq(algn, "ctr")) return PRES_ALIGN_CENTER;
    if (streq(algn, "r")) return PRES_ALIGN_RIGHT;
    if (streq(algn, "just") || streq(algn, "dist")) return PRES_ALIGN_JUSTIFY;
    if (streq(algn, "l")) return PRES_ALIGN_LEFT;
    return -1;
}

static void read_levels(Reader *rd, const XmlNode *lst, LevelStyles *out) {
    levels_init(out);
    if (!lst) return;
    for (int lvl = 1; lvl <= 9; ++lvl) {
        char name[16];
        snprintf(name, sizeof name, "lvl%dpPr", lvl);
        XmlNode *p = pres_child(lst, name);
        if (!p) continue;
        LevelStyle s;
        level_style_init(&s);
        s.align = align_of(pres_attr(p, "algn"));
        if (pres_child(p, "buNone")) s.bullet = 0;
        else if (pres_child(p, "buAutoNum")) s.bullet = 2;
        else if (pres_child(p, "buChar") || pres_child(p, "buBlip")) s.bullet = 1;
        XmlNode *d = pres_child(p, "defRPr");
        if (d) {
            const char *sz = pres_attr(d, "sz");
            if (*sz) s.size_pt = atof(sz) / 100.0;
            PresNodes fs = pres_elements(d);
            XmlNode *f;
            FOR_NODES(f, fs) {
                if (!pres_is(f, "solidFill")) continue;
                Str c = fill_color(rd, f);
                set_color(s.color, str_view(&c));
                str_free(&c);
            }
            pres_nodes_free(&fs);
            if (pres_has_attr(d, "b")) {
                s.has_bold = true;
                s.bold = streq(pres_attr(d, "b"), "1") || streq(pres_attr(d, "b"), "true");
            }
        }
        out->has[lvl] = true;
        out->lv[lvl] = s;
    }
}

static void overlay(LevelStyles *base, const LevelStyles *top) {
    for (int k = 1; k <= 9; k++) {
        if (!top->has[k]) continue;
        base->has[k] = true;
        LevelStyle *b = &base->lv[k];
        const LevelStyle *t = &top->lv[k];
        if (t->size_pt > 0) b->size_pt = t->size_pt;
        if (t->bullet >= 0) b->bullet = t->bullet;
        if (t->align >= 0) b->align = t->align;
        if (t->color[0]) memcpy(b->color, t->color, sizeof b->color);
        if (t->has_bold) {
            b->has_bold = true;
            b->bold = t->bold;
        }
    }
}

static bool read_xfrm(const XmlNode *xfrm, long *x, long *y, long *w, long *h) {
    XmlNode *off = pres_child(xfrm, "off"), *ext = pres_child(xfrm, "ext");
    if (!off || !ext) return false;
    *x = atol(pres_attr(off, "x"));
    *y = atol(pres_attr(off, "y"));
    *w = atol(pres_attr(ext, "cx"));
    *h = atol(pres_attr(ext, "cy"));
    return true;
}

// The placeholder key of a shape: its type ("body" when unnamed) and idx.
static void ph_key(const XmlNode *sp, const char **type, const char **idx, bool *is_ph) {
    XmlNode *nv = NULL;
    PresNodes e = pres_elements(sp);
    XmlNode *c;
    FOR_NODES(c, e) {
        if (strncmp(pres_local(xml_node_name(c)), "nv", 2) == 0) nv = c;
    }
    pres_nodes_free(&e);
    XmlNode *ph = pres_path(nv, "nvPr/ph");
    *is_ph = ph != NULL;
    *type = ph ? pres_attr(ph, "type") : "";
    if (ph && !**type) *type = "body";
    *idx = ph ? pres_attr(ph, "idx") : "";
}

// A layout's or master's placeholders.
static void read_placeholders(Reader *rd, const XmlNode *root, PlaceholderSet *set) {
    phset_init(set);
    PresNodes sps = pres_children(pres_path(root, "cSld/spTree"), "sp");
    XmlNode *sp;
    FOR_NODES(sp, sps) {
        const char *type, *idx;
        bool is_ph = false;
        ph_key(sp, &type, &idx, &is_ph);
        if (!is_ph) continue;
        Placeholder p;
        memset(&p, 0, sizeof p);
        p.has_xfrm = read_xfrm(pres_path(sp, "spPr/xfrm"), &p.x, &p.y, &p.w, &p.h);
        read_levels(rd, pres_path(sp, "txBody/lstStyle"), &p.levels);
        const char *anchor = pres_attr(pres_path(sp, "txBody/bodyPr"), "anchor");
        p.anchor = streq(anchor, "ctr") ? 1 : streq(anchor, "b") ? 2 : streq(anchor, "t") ? 0 : -1;
        PresNodes fs = pres_elements(pres_child(sp, "spPr"));
        XmlNode *f;
        FOR_NODES(f, fs) {
            if (!pres_is(f, "solidFill")) continue;
            Str c = fill_color(rd, f);
            set_color(p.fill, str_view(&c));
            str_free(&c);
        }
        pres_nodes_free(&fs);
        if (*idx) *(Placeholder *)strmap_put(&set->by_idx, sv_from_cstr(idx), NULL) = p;
        bool added = false;
        Placeholder *slot = (Placeholder *)strmap_put(&set->by_type, sv_from_cstr(type), &added);
        if (added) *slot = p;
    }
    pres_nodes_free(&sps);
}

static Str background_of(Reader *rd, const XmlNode *root) {
    XmlNode *bg = pres_path(root, "cSld/bg");
    if (!bg) return (Str)STR_INIT;
    XmlNode *pr = pres_child(bg, "bgPr");
    if (pr) {
        PresNodes fs = pres_elements(pr);
        XmlNode *f;
        FOR_NODES(f, fs) {
            if (pres_is(f, "solidFill") || pres_is(f, "gradFill")) {
                pres_nodes_free(&fs);
                return fill_color(rd, f);
            }
        }
        pres_nodes_free(&fs);
    }
    XmlNode *ref = pres_child(bg, "bgRef");
    if (ref) {
        PresNodes e = pres_elements(ref);
        const bool any = e.len != 0;
        pres_nodes_free(&e);
        if (any) return first_color(rd, ref);
    }
    return (Str)STR_INIT;
}

typedef struct Context {
    PlaceholderSet layout, master;
    StrView part;
    Rels rels;
} Context;

// A group's child coordinate space mapped onto its parent's.
typedef struct Transform {
    double sx, sy, dx, dy;
} Transform;

static void read_tree(Reader *rd, const XmlNode *tree, const Context *ctx, const Transform *t, PresSlide *out);

static bool load_part(const Zip *z, StrView part, Str *text, XmlDocument *doc, XmlNode **root) {
    Str name = str_from(part);
    const bool ok = part.len && zip_get(z, &name, text) && pres_parse_xml(str_view(text), doc, root);
    str_free(&name);
    return ok;
}

static bool read_slide(Reader *rd, StrView part, PresSlide *out) {
    Str text = STR_INIT;
    XmlDocument doc;
    xml_document_init(&doc);
    XmlNode *root = NULL;
    {
        Str name = str_from(part);
        const bool ok = zip_get(rd->zip, &name, &text) && pres_parse_xml(str_view(&text), &doc, &root);
        str_free(&name);
        if (!ok) {
            xml_document_free(&doc);
            str_free(&text);
            return false;
        }
    }
    Context ctx;
    phset_init(&ctx.layout);
    phset_init(&ctx.master);
    ctx.part = part;
    read_rels(rd->zip, part, &ctx.rels);
    // Layout, then master.
    Str layout_bg = STR_INIT, master_bg = STR_INIT;
    const StrView layout_part = rels_of_type(&ctx.rels, "/slideLayout");
    Str layout_text = STR_INIT, master_text = STR_INIT;
    XmlDocument layout_doc, master_doc;
    xml_document_init(&layout_doc);
    xml_document_init(&master_doc);
    XmlNode *layout_root = NULL, *master_root = NULL;
    if (load_part(rd->zip, layout_part, &layout_text, &layout_doc, &layout_root)) {
        phset_free(&ctx.layout);
        read_placeholders(rd, layout_root, &ctx.layout);
        layout_bg = background_of(rd, layout_root);
        Rels lrels;
        read_rels(rd->zip, layout_part, &lrels);
        const StrView master_part = rels_of_type(&lrels, "/slideMaster");
        if (load_part(rd->zip, master_part, &master_text, &master_doc, &master_root)) {
            phset_free(&ctx.master);
            read_placeholders(rd, master_root, &ctx.master);
            master_bg = background_of(rd, master_root);
            XmlNode *cm = pres_child(master_root, "clrMap");
            if (cm) {
                static const char *const keys[] = {"tx1", "tx2", "bg1", "bg2"};
                for (size_t k = 0; k < 4; k++) {
                    const char *v = pres_attr(cm, keys[k]);
                    if (*v) str_set(color_map_slot(rd, sv_from_cstr(keys[k])), sv_from_cstr(v));
                }
            }
            XmlNode *tx = pres_child(master_root, "txStyles");
            read_levels(rd, pres_child(tx, "titleStyle"), &rd->title_style);
            read_levels(rd, pres_child(tx, "bodyStyle"), &rd->body_style);
            read_levels(rd, pres_child(tx, "otherStyle"), &rd->other_style);
        }
        rels_free(&lrels);
    }
    Str bg = background_of(rd, root);
    str_set(&out->background, str_view(&bg));
    str_free(&bg);
    if (out->background.len == 0) str_set(&out->background, layout_bg.len == 0 ? str_view(&master_bg) : str_view(&layout_bg));
    if (str_is(&out->background, "FFFFFF")) str_clear(&out->background);
    const Transform identity = {1, 1, 0, 0};
    read_tree(rd, pres_path(root, "cSld/spTree"), &ctx, &identity, out);
    // Speaker notes: the notes slide's body placeholder.
    const StrView notes_part = rels_of_type(&ctx.rels, "/notesSlide");
    Str notes_text = STR_INIT;
    XmlDocument notes_doc;
    xml_document_init(&notes_doc);
    XmlNode *notes_root = NULL;
    if (load_part(rd->zip, notes_part, &notes_text, &notes_doc, &notes_root)) {
        PresNodes sps = pres_children(pres_path(notes_root, "cSld/spTree"), "sp");
        XmlNode *sp;
        FOR_NODES(sp, sps) {
            const char *type, *idx;
            bool is_ph = false;
            ph_key(sp, &type, &idx, &is_ph);
            if (!streq(type, "body")) continue;
            PresNodes ps = pres_children(pres_child(sp, "txBody"), "p");
            XmlNode *p;
            FOR_NODES(p, ps) {
                if (out->notes.len) str_push(&out->notes, '\n');
                pres_all_text(p, &out->notes);
            }
            pres_nodes_free(&ps);
        }
        pres_nodes_free(&sps);
    }
    xml_document_free(&notes_doc);
    str_free(&notes_text);
    xml_document_free(&layout_doc);
    xml_document_free(&master_doc);
    str_free(&layout_text);
    str_free(&master_text);
    str_free(&layout_bg);
    str_free(&master_bg);
    rels_free(&ctx.rels);
    phset_free(&ctx.layout);
    phset_free(&ctx.master);
    xml_document_free(&doc);
    str_free(&text);
    return true;
}

static bool has_office_math(const XmlNode *n) {
    if (!n) return false;
    for (size_t i = 0; i < n->nchildren; i++) {
        const XmlNode *c = n->children[i];
        if (c->type != XML_NODE_ELEMENT) continue;
        if (streq(xml_node_name(c), "a14:m") || has_office_math(c)) return true;
    }
    return false;
}

static void place(const Transform *t, long x, long y, long w, long h, PresShape *s) {
    s->x = dlround((double)x * t->sx + t->dx);
    s->y = dlround((double)y * t->sy + t->dy);
    s->w = dlround((double)w * t->sx);
    s->h = dlround((double)h * t->sy);
}

static void set_take(Str *dst, Str src) {
    str_free(dst);
    *dst = src;
}

static void read_sp_pr(Reader *rd, const XmlNode *sppr, const XmlNode *style, PresShape *s) {
    bool fill_set = false, line_set = false;
    PresNodes fs = pres_elements(sppr);
    XmlNode *f;
    FOR_NODES(f, fs) {
        if (pres_is(f, "solidFill") || pres_is(f, "gradFill")) {
            set_take(&s->fill, fill_color(rd, f));
            fill_set = true;
        } else if (pres_is(f, "noFill")) {
            str_clear(&s->fill);
            fill_set = true;
        } else if (pres_is(f, "ln")) {
            const char *w = pres_attr(f, "w");
            if (*w) s->line_pt = atof(w) / (double)PRES_EMU_PER_PT;
            PresNodes lfs = pres_elements(f);
            XmlNode *lf;
            FOR_NODES(lf, lfs) {
                if (pres_is(lf, "solidFill")) {
                    set_take(&s->line, fill_color(rd, lf));
                    line_set = true;
                } else if (pres_is(lf, "noFill")) {
                    str_clear(&s->line);
                    line_set = true;
                }
            }
            pres_nodes_free(&lfs);
        }
    }
    pres_nodes_free(&fs);
    // A shape drawn from the theme's styles (<p:style>): its fill and
    // outline references.
    if (style) {
        XmlNode *fr = pres_child(style, "fillRef"), *lr = pres_child(style, "lnRef");
        if (!fill_set && fr && atoi(pres_attr(fr, "idx")) > 0) {
            PresNodes cs = pres_elements(fr);
            XmlNode *c;
            FOR_NODES(c, cs) set_take(&s->fill, color_of(rd, c));
            pres_nodes_free(&cs);
        }
        if (!line_set && lr && atoi(pres_attr(lr, "idx")) > 0) {
            PresNodes cs = pres_elements(lr);
            XmlNode *c;
            FOR_NODES(c, cs) set_take(&s->line, color_of(rd, c));
            pres_nodes_free(&cs);
            if (s->line_pt <= 0) s->line_pt = 1;
        }
        XmlNode *fontref = pres_child(style, "fontRef");
        if (fontref) {
            PresNodes cs = pres_elements(fontref);
            XmlNode *c;
            FOR_NODES(c, cs) set_take(&s->text_color, color_of(rd, c));
            pres_nodes_free(&cs);
        }
    }
    if (s->line.len == 0) s->line_pt = 0;
}

static void push_shape(PresSlide *out, PresShape *s) { array_push(&out->shapes, *s); }

static void read_paragraph(Reader *rd, const XmlNode *p, LevelStyles *levels, const Context *ctx, double font_scale, PresShape *s);

static void read_sp(Reader *rd, const XmlNode *sp, const Context *ctx, const Transform *t, PresSlide *out) {
    PresShape s;
    pres_shape_init(&s);
    str_set(&s.name, sv_from_cstr(pres_attr(pres_path(sp, "nvSpPr/cNvPr"), "name")));
    const char *type, *idx;
    bool is_ph = false;
    ph_key(sp, &type, &idx, &is_ph);
    const bool title = streq(type, "title") || streq(type, "ctrTitle");
    s.is_title = title;
    // Footers, dates and slide numbers are the program's to fill in.
    if (streq(type, "dt") || streq(type, "ftr") || streq(type, "sldNum") || streq(type, "hdr")) {
        pres_shape_free(&s);
        return;
    }
    const Placeholder *lay = is_ph ? phset_find(&ctx->layout, sv_from_cstr(type), sv_from_cstr(idx)) : NULL;
    const Placeholder *mas =
        is_ph ? phset_find(&ctx->master, sv_from_cstr(streq(type, "ctrTitle") ? "title" : streq(type, "subTitle") ? "body" : type), sv_from_cstr(idx))
              : NULL;
    if (is_ph && !mas) mas = phset_find(&ctx->master, sv_from_cstr(title ? "title" : "body"), SV_LIT(""));
    XmlNode *sppr = pres_child(sp, "spPr");
    long x, y, w, h;
    if (read_xfrm(pres_child(sppr, "xfrm"), &x, &y, &w, &h)) place(t, x, y, w, h, &s);
    else if (lay && lay->has_xfrm) place(t, lay->x, lay->y, lay->w, lay->h, &s);
    else if (mas && mas->has_xfrm) place(t, mas->x, mas->y, mas->w, mas->h, &s);
    else if (!is_ph) {
        pres_shape_free(&s);
        return;
    }
    // A shape filled with a picture (an equation's fallback, a picture
    // placeholder): the picture.
    XmlNode *blip = pres_path(sppr, "blipFill/blip");
    if (blip) {
        Str bytes = STR_INIT, part = str_from(rels_target(&ctx->rels, sv_from_cstr(pres_attr(blip, "embed"))));
        if (part.len && zip_get(rd->zip, &part, &bytes) && s.w != 0) {
            s.kind = PRES_SHAPE_IMAGE;
            s.image = pres_blob_new(str_view(&bytes));
            set_take(&s.image_ext, pres_ext_of(str_view(&part)));
            push_shape(out, &s);
            str_free(&bytes);
            str_free(&part);
            return;
        }
        str_free(&bytes);
        str_free(&part);
    }
    const char *prst = pres_attr(pres_child(sppr, "prstGeom"), "prst");
    if (streq(prst, "ellipse")) s.kind = PRES_SHAPE_ELLIPSE;
    else if (streq(prst, "roundRect")) s.kind = PRES_SHAPE_ROUND_RECT;
    else if (streq(prst, "line") || streq(prst, "straightConnector1")) s.kind = PRES_SHAPE_LINE;
    else if (streq(pres_attr(pres_path(sp, "nvSpPr/cNvSpPr"), "txBox"), "1") || is_ph) s.kind = PRES_SHAPE_TEXT;
    else s.kind = PRES_SHAPE_RECT;
    if (lay && lay->fill[0]) str_set(&s.fill, sv_from_cstr(lay->fill));
    read_sp_pr(rd, sppr, pres_child(sp, "style"), &s);
    if (s.kind == PRES_SHAPE_RECT && s.fill.len == 0 && s.line.len == 0) s.kind = PRES_SHAPE_TEXT;
    // Text, with its inherited defaults: master text style, then the
    // master's placeholder, the layout's, and the shape's own lstStyle.
    LevelStyles levels = title ? rd->title_style
                         : is_ph && !streq(type, "body") && !streq(type, "subTitle") && !streq(type, "obj") ? rd->other_style
                                                                                                         : rd->body_style;
    if (!is_ph) {
        levels = rd->other_style;
        for (int k = 1; k <= 9; k++)
            if (levels.has[k]) levels.lv[k].bullet = 0;
    }
    if (streq(type, "subTitle") || streq(type, "ctrTitle"))
        for (int k = 1; k <= 9; k++)
            if (levels.has[k]) levels.lv[k].bullet = 0;
    if (mas) overlay(&levels, &mas->levels);
    if (lay) overlay(&levels, &lay->levels);
    XmlNode *body = pres_child(sp, "txBody");
    {
        LevelStyles own;
        read_levels(rd, pres_child(body, "lstStyle"), &own);
        overlay(&levels, &own);
    }
    XmlNode *bodypr = pres_child(body, "bodyPr");
    const char *anchor = pres_attr(bodypr, "anchor");
    int va = streq(anchor, "ctr") ? 1 : streq(anchor, "b") ? 2 : streq(anchor, "t") ? 0 : -1;
    if (va < 0 && lay) va = lay->anchor;
    if (va < 0 && mas) va = mas->anchor;
    s.valign = va == 1 ? PRES_VALIGN_MIDDLE : va == 2 ? PRES_VALIGN_BOTTOM : PRES_VALIGN_TOP;
    if (va < 0 && (s.kind == PRES_SHAPE_RECT || s.kind == PRES_SHAPE_ELLIPSE || s.kind == PRES_SHAPE_ROUND_RECT)) s.valign = PRES_VALIGN_MIDDLE;
    s.autofit = pres_child(bodypr, "normAutofit") != NULL;
    double font_scale = 1.0;
    XmlNode *na = pres_child(bodypr, "normAutofit");
    if (na) {
        const char *fs = pres_attr(na, "fontScale");
        if (*fs) font_scale = atof(fs) / 100000.0;
    }
    s.font_pt = levels.has[1] && levels.lv[1].size_pt > 0 ? levels.lv[1].size_pt : 18;
    if (levels.has[1] && levels.lv[1].color[0]) str_set(&s.text_color, sv_from_cstr(levels.lv[1].color));
    PresNodes ps = pres_children(body, "p");
    XmlNode *p;
    FOR_NODES(p, ps) read_paragraph(rd, p, &levels, ctx, font_scale, &s);
    pres_nodes_free(&ps);
    // An empty placeholder is only a prompt ("Click to add title").
    if (is_ph && s.fill.len == 0) {
        Str plain = STR_INIT;
        pres_shape_plain_text(&s, &plain);
        bool blank = true;
        for (size_t i = 0; i < plain.len && blank; i++) blank = plain.ptr[i] == ' ' || plain.ptr[i] == '\n' || plain.ptr[i] == '\t';
        str_free(&plain);
        if (blank) {
            pres_shape_free(&s);
            return;
        }
    }
    if (s.paras.len == 0 && pres_shape_has_text(&s)) {
        PresPara e;
        pres_para_init(&e);
        array_push(&s.paras, e);
    }
    if (s.font_pt * font_scale > 0) s.font_pt *= font_scale;
    push_shape(out, &s);
}

// What run_from needs from its paragraph.
typedef struct RunCtx {
    Reader *rd;
    const LevelStyle *ls;
    const Context *ctx;
    double font_scale;
    const PresShape *s;
} RunCtx;

static void run_from(const RunCtx *rc, const XmlNode *rpr, Str text, PresRun *r) {
    const LevelStyle *ls = rc->ls;
    const PresShape *s = rc->s;
    pres_run_init(r);
    r->text = text;
    r->bold = ls->has_bold && ls->bold;
    const char *sz = pres_attr(rpr, "sz");
    if (*sz) r->size_pt = atof(sz) / 100.0 * rc->font_scale;
    else if (ls->size_pt > 0 && fabs(ls->size_pt - s->font_pt) > 0.01) r->size_pt = ls->size_pt * rc->font_scale;
    if (pres_has_attr(rpr, "b")) r->bold = streq(pres_attr(rpr, "b"), "1") || streq(pres_attr(rpr, "b"), "true");
    r->italic = streq(pres_attr(rpr, "i"), "1") || streq(pres_attr(rpr, "i"), "true");
    const char *u = pres_attr(rpr, "u");
    r->underline = *u && !streq(u, "none");
    const char *st = pres_attr(rpr, "strike");
    r->strike = *st && !streq(st, "noStrike");
    const int base = atoi(pres_attr(rpr, "baseline"));
    r->baseline = base > 0 ? 1 : base < 0 ? -1 : 0;
    PresNodes cs = pres_elements(rpr);
    XmlNode *c;
    FOR_NODES(c, cs) {
        if (pres_is(c, "solidFill")) set_take(&r->color, fill_color(rc->rd, c));
        else if (pres_is(c, "latin")) str_set(&r->font, reader_font(rc->rd, pres_attr(c, "typeface")));
        else if (pres_is(c, "hlinkClick")) str_set(&r->link, rels_target(&rc->ctx->rels, sv_from_cstr(pres_attr(c, "id"))));
    }
    pres_nodes_free(&cs);
    if (r->color.len == 0 && ls->color[0] && !sv_eq(sv_from_cstr(ls->color), str_view(&s->text_color)))
        str_set(&r->color, sv_from_cstr(ls->color));
    // What only restates the shape's defaults is left to them.
    if (sv_eq(str_view(&r->color), str_view(&s->text_color))) str_clear(&r->color);
    if (fabs(r->size_pt - s->font_pt * rc->font_scale) < 0.01) r->size_pt = 0;
}

static const XmlNode *find_rpr(const XmlNode *n) {
    if (!n) return NULL;
    for (size_t i = 0; i < n->nchildren; i++) {
        const XmlNode *k = n->children[i];
        if (k->type != XML_NODE_ELEMENT) continue;
        if (streq(xml_node_name(k), "a:rPr") && pres_has_attr(k, "sz")) return k;
        const XmlNode *f = find_rpr(k);
        if (f) return f;
    }
    return NULL;
}

static Str all_text_of(const XmlNode *n) {
    Str t = STR_INIT;
    pres_all_text(n, &t);
    return t;
}

static void push_run_if_text(PresPara *para, PresRun *r) {
    if (r->text.len) array_push(&para->runs, *r);
    else pres_run_free(r);
}

static void read_paragraph(Reader *rd, const XmlNode *p, LevelStyles *levels, const Context *ctx, double font_scale, PresShape *s) {
    PresPara para;
    pres_para_init(&para);
    XmlNode *ppr = pres_child(p, "pPr");
    para.level = imax(0, atoi(pres_attr(ppr, "lvl")));
    // (level + 1 as two's complement: the C++ original overflowed at INT_MAX.)
    const LevelStyle ls = levels_at(levels, (int)((unsigned)para.level + 1u));
    int align = align_of(pres_attr(ppr, "algn"));
    if (align < 0) align = ls.align;
    para.align = align < 0 ? PRES_ALIGN_LEFT : (PresAlign)align;
    int bullet = ls.bullet;
    if (pres_child(ppr, "buNone")) bullet = 0;
    else if (pres_child(ppr, "buAutoNum")) bullet = 2;
    else if (pres_child(ppr, "buChar")) bullet = 1;
    para.bullet = bullet == 1;
    para.numbered = bullet == 2;
    const RunCtx rc = {rd, &ls, ctx, font_scale, s};
    PresNodes cs = pres_elements(p);
    XmlNode *c;
    FOR_NODES(c, cs) {
        if (pres_is(c, "r") || pres_is(c, "fld")) {
            PresRun r;
            run_from(&rc, pres_child(c, "rPr"), all_text_of(pres_child(c, "t")), &r);
            push_run_if_text(&para, &r);
        } else if (pres_is(c, "br")) {
            // A line break inside a paragraph: a paragraph of its own here.
            PresPara next = para;
            next.runs = (PresRunList)ARRAY_INIT;
            array_push(&s->paras, para);
            para = next;
        } else if (streq(xml_node_name(c), "a14:m")) {
            // An Office equation: a paragraph of display maths
            // (<m:oMathPara>) or inline maths (<m:oMath>).
            PresRun style;
            run_from(&rc, NULL, (Str)STR_INIT, &style);
            // Its size: the equation's own runs', else the text's before it.
            const XmlNode *rpr = find_rpr(c);
            if (rpr) {
                style.size_pt = atof(pres_attr(rpr, "sz")) / 100.0 * font_scale;
                if (fabs(style.size_pt - s->font_pt * font_scale) < 0.01) style.size_pt = 0;
            } else {
                for (size_t k = para.runs.len; k-- > 0;)
                    if (!pres_run_is_math(&para.runs.items[k])) {
                        style.size_pt = para.runs.items[k].size_pt;
                        break;
                    }
            }
            PresNodes ms = pres_elements(c);
            XmlNode *m;
            FOR_NODES(m, ms) {
                const bool para_math = pres_is(m, "oMathPara");
                PresNodes maths = ARRAY_INIT;
                if (para_math) maths = pres_children(m, "oMath");
                else array_push(&maths, m);
                XmlNode *om;
                FOR_NODES(om, maths) {
                    Str tex = office_omml_to_tex(om);
                    if (tex.len) {
                        PresRun r;
                        pres_math_run(&r, str_view(&tex), para_math);
                        r.size_pt = style.size_pt;
                        str_set(&r.color, str_view(&style.color));
                        array_push(&para.runs, r);
                    }
                    str_free(&tex);
                }
                pres_nodes_free(&maths);
            }
            pres_nodes_free(&ms);
            pres_run_free(&style);
        } else if (pres_is(c, "AlternateContent")) {
            // Inline maths (a14:m) and friends: the fallback's runs.
            XmlNode *fb = pres_child(c, "Fallback");
            PresNodes rs = pres_children(fb, "r");
            XmlNode *rn;
            FOR_NODES(rn, rs) {
                PresRun tr;
                run_from(&rc, pres_child(rn, "rPr"), all_text_of(pres_child(rn, "t")), &tr);
                push_run_if_text(&para, &tr);
            }
            pres_nodes_free(&rs);
        }
    }
    pres_nodes_free(&cs);
    array_push(&s->paras, para);
}

static void read_pic(Reader *rd, const XmlNode *pic, const Context *ctx, const Transform *t, PresSlide *out) {
    PresShape s;
    pres_shape_init(&s);
    s.kind = PRES_SHAPE_IMAGE;
    XmlNode *cnv = pres_path(pic, "nvPicPr/cNvPr");
    str_set(&s.name, sv_from_cstr(pres_attr(cnv, "name")));
    str_set(&s.alt, sv_from_cstr(pres_attr(cnv, "descr")));
    long x, y, w, h;
    Str part = STR_INIT, bytes = STR_INIT;
    if (read_xfrm(pres_path(pic, "spPr/xfrm"), &x, &y, &w, &h)) {
        place(t, x, y, w, h, &s);
        str_set(&part, rels_target(&ctx->rels, sv_from_cstr(pres_attr(pres_path(pic, "blipFill/blip"), "embed"))));
        if (part.len && zip_get(rd->zip, &part, &bytes)) {
            s.image = pres_blob_new(str_view(&bytes));
            set_take(&s.image_ext, pres_ext_of(str_view(&part)));
            push_shape(out, &s);
            pres_shape_init(&s);
        }
    }
    str_free(&part);
    str_free(&bytes);
    pres_shape_free(&s);
}

static void read_connector(Reader *rd, const XmlNode *cxn, const Transform *t, PresSlide *out) {
    PresShape s;
    pres_shape_init(&s);
    s.kind = PRES_SHAPE_LINE;
    str_set(&s.name, sv_from_cstr(pres_attr(pres_path(cxn, "nvCxnSpPr/cNvPr"), "name")));
    long x, y, w, h;
    XmlNode *xfrm = pres_path(cxn, "spPr/xfrm");
    if (!read_xfrm(xfrm, &x, &y, &w, &h)) {
        pres_shape_free(&s);
        return;
    }
    place(t, x, y, w, h, &s);
    // A flipped line runs from the other corner; the model's line runs
    // from (x, y) to (x + w, y + h), so a flip becomes a negative extent.
    if (streq(pres_attr(xfrm, "flipH"), "1")) {
        s.x = wadd(s.x, s.w);
        s.w = wneg(s.w);
    }
    if (streq(pres_attr(xfrm, "flipV"), "1")) {
        s.y = wadd(s.y, s.h);
        s.h = wneg(s.h);
    }
    str_set(&s.line, SV_LIT("1F2328"));
    s.line_pt = 1;
    read_sp_pr(rd, pres_child(cxn, "spPr"), pres_child(cxn, "style"), &s);
    if (s.line.len == 0) {
        pres_shape_free(&s);
        return;
    }
    push_shape(out, &s);
}

static void read_graphic_frame(const XmlNode *gf, const Transform *t, PresSlide *out) {
    XmlNode *tbl = pres_path(gf, "graphic/graphicData/tbl");
    if (!tbl) return;
    PresShape s;
    pres_shape_init(&s);
    s.kind = PRES_SHAPE_TEXT;
    str_set(&s.name, sv_from_cstr(pres_attr(pres_path(gf, "nvGraphicFramePr/cNvPr"), "name")));
    long x, y, w, h;
    if (!read_xfrm(pres_child(gf, "xfrm"), &x, &y, &w, &h)) {
        pres_shape_free(&s);
        return;
    }
    place(t, x, y, w, h, &s);
    s.font_pt = 14;
    str_set(&s.line, SV_LIT("BFC5CC"));
    s.line_pt = 0.75;
    // Rows as lines of tab-separated cells, the header row bold.
    bool first = true;
    PresNodes trs = pres_children(tbl, "tr");
    XmlNode *tr;
    FOR_NODES(tr, trs) {
        PresPara p;
        pres_para_init(&p);
        Str text = STR_INIT;
        PresNodes tcs = pres_children(tr, "tc");
        XmlNode *tc;
        FOR_NODES(tc, tcs) {
            Str cell = STR_INIT;
            PresNodes ps = pres_children(pres_child(tc, "txBody"), "p");
            XmlNode *para;
            FOR_NODES(para, ps) {
                if (cell.len) str_push(&cell, ' ');
                pres_all_text(para, &cell);
            }
            pres_nodes_free(&ps);
            if (text.len) str_push(&text, '\t');
            str_append(&text, str_view(&cell));
            str_free(&cell);
        }
        pres_nodes_free(&tcs);
        PresRun r;
        pres_run_init(&r);
        r.text = text;
        r.bold = first && streq(pres_attr(pres_child(tbl, "tblPr"), "firstRow"), "1");
        array_push(&p.runs, r);
        array_push(&s.paras, p);
        first = false;
    }
    pres_nodes_free(&trs);
    push_shape(out, &s);
}

static void read_tree(Reader *rd, const XmlNode *tree, const Context *ctx, const Transform *t, PresSlide *out) {
    PresNodes cs = pres_elements(tree);
    XmlNode *c;
    FOR_NODES(c, cs) {
        if (pres_is(c, "sp")) read_sp(rd, c, ctx, t, out);
        else if (pres_is(c, "pic")) read_pic(rd, c, ctx, t, out);
        else if (pres_is(c, "cxnSp")) read_connector(rd, c, t, out);
        else if (pres_is(c, "graphicFrame")) read_graphic_frame(c, t, out);
        else if (pres_is(c, "grpSp")) {
            XmlNode *xfrm = pres_path(c, "grpSpPr/xfrm");
            long x, y, w, h;
            Transform inner = *t;
            if (read_xfrm(xfrm, &x, &y, &w, &h)) {
                XmlNode *choff = pres_child(xfrm, "chOff"), *chext = pres_child(xfrm, "chExt");
                const double cx = atof(pres_attr(choff, "x")), cy = atof(pres_attr(choff, "y"));
                const double cw = atof(pres_attr(chext, "cx")), ch = atof(pres_attr(chext, "cy"));
                const double sx = cw > 0 ? (double)w / cw : 1, sy = ch > 0 ? (double)h / ch : 1;
                // child -> group: (v - ch_off) * s + off; then the parent's own.
                inner.sx = t->sx * sx;
                inner.sy = t->sy * sy;
                inner.dx = t->sx * ((double)x - cx * sx) + t->dx;
                inner.dy = t->sy * ((double)y - cy * sy) + t->dy;
            }
            read_tree(rd, c, ctx, &inner, out);
        } else if (pres_is(c, "AlternateContent")) {
            // An Office equation (a14:m) from the Choice -- it is the
            // maths itself, where the Fallback is only its picture or
            // text; anything else from what every reader can show.
            XmlNode *choice = pres_child(c, "Choice"), *fb = pres_child(c, "Fallback");
            read_tree(rd, has_office_math(choice) || !fb ? choice : fb, ctx, t, out);
        }
    }
    pres_nodes_free(&cs);
}

static bool reader_read(Reader *rd, PresDeck *out, Str *error) {
    Str pres_text = STR_INIT;
    XmlDocument pres_doc;
    xml_document_init(&pres_doc);
    XmlNode *pres = NULL;
    if (!zip_get_c(rd->zip, "ppt/presentation.xml", &pres_text) || !pres_parse_xml(str_view(&pres_text), &pres_doc, &pres)) {
        if (error) str_set(error, SV_LIT("not a PowerPoint file (no ppt/presentation.xml)"));
        xml_document_free(&pres_doc);
        str_free(&pres_text);
        return false;
    }
    XmlNode *sz = pres_child(pres, "sldSz");
    if (sz) {
        out->width = atol(pres_attr(sz, "cx"));
        out->height = atol(pres_attr(sz, "cy"));
    }
    if (out->width <= 0 || out->height <= 0) {
        out->width = 12192000;
        out->height = 6858000;
    }
    Rels rels;
    read_rels(rd->zip, SV_LIT("ppt/presentation.xml"), &rels);
    read_theme(rd, rels_of_type(&rels, "/theme"));
    PresNodes ids = pres_children(pres_child(pres, "sldIdLst"), "sldId");
    XmlNode *id;
    FOR_NODES(id, ids) {
        // (r:id, not the slide's own numeric id="...")
        const char *rid = xml_attr_as_string(id, xml_node_attribute(id, "r:id"), "");
        if (!*rid) {
            static const char *const alt[] = {"relationships:id", "R:id"};
            for (size_t k = 0; k < 2; k++) rid = xml_attr_as_string(id, xml_node_attribute(id, alt[k]), "");
        }
        Str part = str_from(rels_target(&rels, sv_from_cstr(rid)));
        if (part.len) {
            PresSlide s;
            pres_slide_init(&s);
            if (read_slide(rd, str_view(&part), &s)) array_push(&out->slides, s);
            else pres_slide_free(&s);
        }
        str_free(&part);
    }
    pres_nodes_free(&ids);
    Str core = STR_INIT;
    XmlDocument core_doc;
    xml_document_init(&core_doc);
    XmlNode *core_root = NULL;
    if (zip_get_c(rd->zip, "docProps/core.xml", &core) && pres_parse_xml(str_view(&core), &core_doc, &core_root)) {
        str_clear(&out->title);
        pres_all_text(pres_child(core_root, "title"), &out->title);
        str_clear(&out->author);
        pres_all_text(pres_child(core_root, "creator"), &out->author);
    }
    if (out->slides.len == 0) {
        PresSlide s;
        pres_slide_init(&s);
        array_push(&out->slides, s);
    }
    xml_document_free(&core_doc);
    str_free(&core);
    rels_free(&rels);
    xml_document_free(&pres_doc);
    str_free(&pres_text);
    return true;
}

// --- Writing ------------------------------------------------------------------------

static const char *const kHead = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";
static const char *const kNs =
    "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
    "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" "
    "xmlns:p=\"http://schemas.openxmlformats.org/presentationml/2006/main\"";
#define REL_NS "http://schemas.openxmlformats.org/officeDocument/2006/relationships/"
static const char *const kMathNs =
    "xmlns:mc=\"http://schemas.openxmlformats.org/markup-compatibility/2006\" "
    "xmlns:a14=\"http://schemas.microsoft.com/office/drawing/2010/main\" "
    "xmlns:m=\"http://schemas.openxmlformats.org/officeDocument/2006/math\"";
static const char *const kGroup =
    "<p:nvGrpSpPr><p:cNvPr id=\"1\" name=\"\"/><p:cNvGrpSpPr/><p:nvPr/></p:nvGrpSpPr>"
    "<p:grpSpPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"0\" cy=\"0\"/><a:chOff x=\"0\" y=\"0\"/><a:chExt cx=\"0\" cy=\"0\"/></a:xfrm></p:grpSpPr>";

typedef struct StrPair {
    Str a, b;
} StrPair;
typedef ARRAY(StrPair) StrPairList;

static void pairs_free(StrPairList *l) {
    for (size_t i = 0; i < l->len; i++) {
        str_free(&l->items[i].a);
        str_free(&l->items[i].b);
    }
    array_free(l);
}

typedef struct Writer {
    StrPairList rels;   // (type, target), rId2 on
    StrPairList media;  // (zip name, bytes)
    int *media_counter;
    int next_id;
    // Writing a shape's Choice (Office equations) rather than its Fallback.
    bool math_mode;
} Writer;

// Appends "rId<n>" for a new relationship.
static void writer_rel(Writer *w, Str *o, const char *type, StrView target) {
    StrPair p = {str_from_cstr(type), str_from(target)};
    array_push(&w->rels, p);
    str_appendf(o, "rId%ld", (long)w->rels.len + 1);
}

static void put_xfrm(Str *o, const PresShape *s, const char *ns) {
    long x = s->x, y = s->y, w = s->w, h = s->h;
    Str flip = STR_INIT;
    if (w < 0) {
        x = wadd(x, w);
        w = wneg(w);
        str_append_cstr(&flip, " flipH=\"1\"");
    }
    if (h < 0) {
        y = wadd(y, h);
        h = wneg(h);
        str_append_cstr(&flip, " flipV=\"1\"");
    }
    str_appendf(o, "<%s:xfrm", ns);
    put_str(o, &flip);
    str_appendf(o, "><a:off x=\"%ld\" y=\"%ld\"/><a:ext cx=\"%ld\" cy=\"%ld\"/></%s:xfrm>", x, y, w, h, ns);
    str_free(&flip);
}

static void put_fill(Str *o, StrView c) {
    if (c.len == 0) {
        puts_(o, "<a:noFill/>");
        return;
    }
    puts_(o, "<a:solidFill><a:srgbClr val=\"");
    put(o, c);
    puts_(o, "\"/></a:solidFill>");
}

static void put_line(Str *o, const PresShape *s) {
    if (s->line.len == 0 || s->line_pt <= 0) {
        puts_(o, "<a:ln><a:noFill/></a:ln>");
        return;
    }
    puts_(o, "<a:ln w=\"");
    put_num(o, dlround(s->line_pt * (double)PRES_EMU_PER_PT));
    puts_(o, "\">");
    put_fill(o, str_view(&s->line));
    puts_(o, "</a:ln>");
}

static void put_run(Writer *wr, Str *o, const PresRun *r, const PresShape *s) {
    const double pt = r->size_pt > 0 ? r->size_pt : s->font_pt;
    puts_(o, "<a:r><a:rPr lang=\"en-US\" sz=\"");
    put_num(o, dlround(pt * 100));
    puts_(o, "\"");
    puts_(o, r->bold ? " b=\"1\"" : " b=\"0\"");
    puts_(o, r->italic ? " i=\"1\"" : " i=\"0\"");
    if (r->underline) puts_(o, " u=\"sng\"");
    if (r->strike) puts_(o, " strike=\"sngStrike\"");
    if (r->baseline) puts_(o, r->baseline > 0 ? " baseline=\"30000\"" : " baseline=\"-25000\"");
    puts_(o, ">");
    const StrView color = r->color.len ? str_view(&r->color) : str_view(&s->text_color);
    if (color.len) put_fill(o, color);
    const StrView font = r->font.len ? str_view(&r->font) : SV_LIT("+mn-lt");
    puts_(o, "<a:latin typeface=\"");
    put_esc(o, font);
    puts_(o, "\"/><a:cs typeface=\"");
    put_esc(o, font);
    puts_(o, "\"/>");
    if (r->link.len) {
        puts_(o, "<a:hlinkClick r:id=\"");
        writer_rel(wr, o, "hyperlink", str_view(&r->link));
        puts_(o, "\"/>");
    }
    puts_(o, "</a:rPr><a:t>");
    put_esc(o, str_view(&r->text));
    puts_(o, "</a:t></a:r>");
}

// Maths: an Office equation in the Choice, and the text it reads as
// (typeset runs, math_markup.h) in the Fallback.
static void put_math(Writer *wr, Str *o, const PresRun *r, const PresShape *s) {
    const double pt = r->size_pt > 0 ? r->size_pt : s->font_pt;
    if (wr->math_mode) {
        Str rpr = str_printf("<a:rPr lang=\"en-US\" sz=\"%ld\"><a:latin typeface=\"Cambria Math\"/><a:cs typeface=\"Cambria Math\"/></a:rPr>",
                             dlround(pt * 100));
        Str omml = tex_to_omml(str_view(&r->tex), str_view(&rpr));
        if (r->display) {
            puts_(o, "<a14:m><m:oMathPara><m:oMathParaPr><m:jc m:val=\"centerGroup\"/></m:oMathParaPr>");
            put_str(o, &omml);
            puts_(o, "</m:oMathPara></a14:m>");
        } else {
            puts_(o, "<a14:m>");
            put_str(o, &omml);
            puts_(o, "</a14:m>");
        }
        str_free(&omml);
        str_free(&rpr);
        return;
    }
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
        str_set(&t.font, SV_LIT("Times New Roman"));
        put_run(wr, o, &t, s);
        pres_run_free(&t);
    }
    tex_text_runs_free(&runs);
}

static void put_para(Writer *wr, Str *o, const PresPara *p, const PresShape *s) {
    puts_(o, "<a:p><a:pPr");
    switch (p->align) {
        case PRES_ALIGN_LEFT: puts_(o, " algn=\"l\""); break;
        case PRES_ALIGN_CENTER: puts_(o, " algn=\"ctr\""); break;
        case PRES_ALIGN_RIGHT: puts_(o, " algn=\"r\""); break;
        case PRES_ALIGN_JUSTIFY: puts_(o, " algn=\"just\""); break;
    }
    const long indent = 342900;
    if (p->level > 0) str_appendf(o, " lvl=\"%ld\"", (long)p->level);
    // ((long)level + 1: the C++ original's int level + 1 overflowed at INT_MAX.)
    if (p->bullet || p->numbered) str_appendf(o, " marL=\"%ld\" indent=\"-%ld\"", indent * ((long)p->level + 1), indent);
    else if (p->level > 0) str_appendf(o, " marL=\"%ld\" indent=\"0\"", indent * p->level);
    puts_(o, ">");
    if (p->bullet) {
        puts_(o, "<a:buFont typeface=\"Arial\"/><a:buChar char=\"");
        puts_(o, p->level % 2 ? "–" : "•");
        puts_(o, "\"/>");
    } else if (p->numbered) {
        puts_(o, "<a:buAutoNum type=\"arabicPeriod\"/>");
    } else {
        puts_(o, "<a:buNone/>");
    }
    puts_(o, "</a:pPr>");
    for (size_t i = 0; i < p->runs.len; i++) {
        const PresRun *r = &p->runs.items[i];
        if (pres_run_is_math(r)) {
            put_math(wr, o, r, s);
            continue;
        }
        if (r->text.len) put_run(wr, o, r, s);
    }
    str_appendf(o, "<a:endParaRPr lang=\"en-US\" sz=\"%ld\"/></a:p>", dlround(s->font_pt * 100));
}

static bool shape_has_math(const PresShape *s) {
    for (size_t i = 0; i < s->paras.len; i++)
        for (size_t k = 0; k < s->paras.items[i].runs.len; k++)
            if (pres_run_is_math(&s->paras.items[i].runs.items[k])) return true;
    return false;
}

static void put_text_body(Writer *wr, Str *o, const PresShape *s, const char *tag) {
    const char *anchor = s->valign == PRES_VALIGN_MIDDLE ? "ctr" : s->valign == PRES_VALIGN_BOTTOM ? "b" : "t";
    str_appendf(o, "<%s><a:bodyPr wrap=\"square\" lIns=\"91440\" tIns=\"45720\" rIns=\"91440\" bIns=\"45720\" anchor=\"%s\">%s</a:bodyPr><a:lstStyle>", tag,
                anchor, s->autofit ? "<a:normAutofit/>" : "<a:noAutofit/>");
    // The shape's own text defaults, where a reader looks for them first.
    for (int lvl = 1; lvl <= 9; ++lvl) {
        str_appendf(o, "<a:lvl%dpPr><a:defRPr sz=\"%ld\">", lvl, dlround(s->font_pt * 100));
        if (s->text_color.len) put_fill(o, str_view(&s->text_color));
        str_appendf(o, "</a:defRPr></a:lvl%dpPr>", lvl);
    }
    puts_(o, "</a:lstStyle>");
    if (s->paras.len == 0) puts_(o, "<a:p><a:endParaRPr lang=\"en-US\"/></a:p>");
    for (size_t i = 0; i < s->paras.len; i++) put_para(wr, o, &s->paras.items[i], s);
    str_appendf(o, "</%s>", tag);
}

static void put_shape_once(Writer *wr, Str *o, const PresShape *s) {
    const int id = wr->next_id++;
    Str name = STR_INIT;
    if (s->name.len) str_set(&name, str_view(&s->name));
    else str_appendf(&name, "Shape %ld", (long)id);
    if (s->kind == PRES_SHAPE_IMAGE) {
        if (s->image) {
            const StrView ext = s->image_ext.len ? str_view(&s->image_ext) : SV_LIT("png");
            Str file = str_printf("image%ld.", (long)++*wr->media_counter);
            str_append(&file, ext);
            StrPair m = {str_from_cstr("ppt/media/"), str_from(str_view(&s->image->bytes))};
            str_append(&m.a, str_view(&file));
            array_push(&wr->media, m);
            Str target = str_from_cstr("../media/");
            str_append(&target, str_view(&file));
            Str rid = STR_INIT;
            writer_rel(wr, &rid, "image", str_view(&target));
            str_appendf(o, "<p:pic><p:nvPicPr><p:cNvPr id=\"%ld\" name=\"", (long)id);
            put_esc(o, str_view(&name));
            puts_(o, "\" descr=\"");
            put_esc(o, str_view(&s->alt));
            puts_(o, "\"/><p:cNvPicPr><a:picLocks noChangeAspect=\"1\"/></p:cNvPicPr><p:nvPr/></p:nvPicPr><p:blipFill><a:blip r:embed=\"");
            put_str(o, &rid);
            puts_(o, "\"/><a:stretch><a:fillRect/></a:stretch></p:blipFill><p:spPr>");
            put_xfrm(o, s, "a");
            puts_(o, "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></p:spPr></p:pic>");
            str_free(&rid);
            str_free(&target);
            str_free(&file);
        }
        str_free(&name);
        return;
    }
    if (s->kind == PRES_SHAPE_LINE) {
        str_appendf(o, "<p:cxnSp><p:nvCxnSpPr><p:cNvPr id=\"%ld\" name=\"", (long)id);
        put_esc(o, str_view(&name));
        puts_(o, "\"/><p:cNvCxnSpPr/><p:nvPr/></p:nvCxnSpPr><p:spPr>");
        put_xfrm(o, s, "a");
        puts_(o, "<a:prstGeom prst=\"line\"><a:avLst/></a:prstGeom>");
        put_line(o, s);
        puts_(o, "</p:spPr></p:cxnSp>");
        str_free(&name);
        return;
    }
    const char *prst = s->kind == PRES_SHAPE_ELLIPSE ? "ellipse" : s->kind == PRES_SHAPE_ROUND_RECT ? "roundRect" : "rect";
    str_appendf(o, "<p:sp><p:nvSpPr><p:cNvPr id=\"%ld\" name=\"", (long)id);
    put_esc(o, str_view(&name));
    puts_(o, "\"/><p:cNvSpPr");
    if (s->kind == PRES_SHAPE_TEXT) puts_(o, " txBox=\"1\"");
    puts_(o, "/><p:nvPr>");
    if (s->is_title) puts_(o, "<p:ph type=\"title\"/>");
    puts_(o, "</p:nvPr></p:nvSpPr><p:spPr>");
    put_xfrm(o, s, "a");
    str_appendf(o, "<a:prstGeom prst=\"%s\"><a:avLst/></a:prstGeom>", prst);
    put_fill(o, str_view(&s->fill));
    put_line(o, s);
    puts_(o, "</p:spPr>");
    put_text_body(wr, o, s, "p:txBody");
    puts_(o, "</p:sp>");
    str_free(&name);
}

// A shape with maths is written twice (markup compatibility): with
// Office equations for the readers that know them, and with its maths
// as text for the rest.
static void put_shape(Writer *wr, Str *o, const PresShape *s) {
    if (!pres_shape_has_text(s) || !shape_has_math(s)) {
        put_shape_once(wr, o, s);
        return;
    }
    const int id = wr->next_id;
    wr->math_mode = true;
    Str with = STR_INIT;
    put_shape_once(wr, &with, s);
    wr->math_mode = false;
    wr->next_id = id;
    // An equation's fallback is a picture of it when there is a
    // renderer, centred in the shape.
    Str fallback = STR_INIT;
    Str png = STR_INIT;
    double w_pt = 0, h_pt = 0;
    if (pres_is_equation_shape(s) && g_math_picture) {
        const PresRun *r = &s->paras.items[0].runs.items[0];
        if (g_math_picture(g_math_picture_ctx, str_view(&r->tex), r->size_pt > 0 ? r->size_pt : s->font_pt, &png, &w_pt, &h_pt) && png.len &&
            w_pt > 0) {
            PresShape pic;
            pres_shape_init(&pic);
            pic.kind = PRES_SHAPE_IMAGE;
            str_set(&pic.name, str_view(&s->name));
            str_set(&pic.alt, str_view(&r->tex));
            pic.image = pres_blob_new(str_view(&png));
            str_set(&pic.image_ext, SV_LIT("png"));
            pic.w = lmin(wabs(s->w), dlround(w_pt * (double)PRES_EMU_PER_PT));
            pic.h = dlround(h_pt * (double)PRES_EMU_PER_PT * (double)pic.w / (w_pt * (double)PRES_EMU_PER_PT));
            pic.x = wadd(lmin(s->x, wadd(s->x, s->w)), (long)((unsigned long)wabs(s->w) - (unsigned long)pic.w) / 2);
            pic.y = wadd(lmin(s->y, wadd(s->y, s->h)), lmax(0L, (long)((unsigned long)wabs(s->h) - (unsigned long)pic.h) / 2));
            put_shape_once(wr, &fallback, &pic);
            pres_shape_free(&pic);
        }
    }
    if (fallback.len == 0) put_shape_once(wr, &fallback, s);
    puts_(o, "<mc:AlternateContent><mc:Choice Requires=\"a14\">");
    put_str(o, &with);
    puts_(o, "</mc:Choice><mc:Fallback>");
    put_str(o, &fallback);
    puts_(o, "</mc:Fallback></mc:AlternateContent>");
    str_free(&png);
    str_free(&with);
    str_free(&fallback);
}

static void put_slide(Writer *wr, Str *o, const PresSlide *sl) {
    Str shapes = STR_INIT;
    for (size_t i = 0; i < sl->shapes.len; i++) put_shape(wr, &shapes, &sl->shapes.items[i]);
    puts_(o, kHead);
    str_appendf(o, "<p:sld %s %s><p:cSld>", kNs, kMathNs);
    if (sl->background.len) {
        puts_(o, "<p:bg><p:bgPr>");
        put_fill(o, str_view(&sl->background));
        puts_(o, "<a:effectLst/></p:bgPr></p:bg>");
    }
    puts_(o, "<p:spTree>");
    puts_(o, kGroup);
    put_str(o, &shapes);
    puts_(o, "</p:spTree></p:cSld><p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr></p:sld>");
    str_free(&shapes);
}

static void put_rels(const Writer *wr, Str *o) {
    puts_(o, kHead);
    puts_(o, "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
             "<Relationship Id=\"rId1\" Type=\"" REL_NS "slideLayout\" Target=\"../slideLayouts/slideLayout1.xml\"/>");
    for (size_t k = 0; k < wr->rels.len; ++k) {
        str_appendf(o, "<Relationship Id=\"rId%ld\" Type=\"" REL_NS, (long)k + 2);
        put_str(o, &wr->rels.items[k].a);
        puts_(o, "\" Target=\"");
        put_esc(o, str_view(&wr->rels.items[k].b));
        puts_(o, "\"");
        if (str_is(&wr->rels.items[k].a, "hyperlink")) puts_(o, " TargetMode=\"External\"");
        puts_(o, "/>");
    }
    puts_(o, "</Relationships>");
}

static void put_theme(Str *o) {
    static const char *const clrs[][2] = {{"dk1", "000000"},     {"lt1", "FFFFFF"},     {"dk2", "1F2328"},   {"lt2", "F6F8FA"},
                                          {"accent1", "6B8AFD"}, {"accent2", "E5A50A"}, {"accent3", "2F7D32"}, {"accent4", "C678DD"},
                                          {"accent5", "0B7285"}, {"accent6", "C62828"}, {"hlink", "0B5CAD"},   {"folHlink", "8250DF"}};
    Str fills = STR_INIT, lines = STR_INIT, effects = STR_INIT;
    for (int k = 0; k < 3; ++k) {
        puts_(&fills, "<a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill>");
        puts_(&lines, "<a:ln w=\"6350\"><a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill></a:ln>");
        puts_(&effects, "<a:effectStyle><a:effectLst/></a:effectStyle>");
    }
    const char *font = "<a:latin typeface=\"Arial\"/><a:ea typeface=\"\"/><a:cs typeface=\"\"/>";
    puts_(o, kHead);
    puts_(o, "<a:theme xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" name=\"mep\"><a:themeElements><a:clrScheme name=\"mep\">");
    for (size_t k = 0; k < sizeof clrs / sizeof clrs[0]; k++)
        str_appendf(o, "<a:%s><a:srgbClr val=\"%s\"/></a:%s>", clrs[k][0], clrs[k][1], clrs[k][0]);
    str_appendf(o, "</a:clrScheme><a:fontScheme name=\"mep\"><a:majorFont>%s</a:majorFont><a:minorFont>%s</a:minorFont></a:fontScheme>"
                   "<a:fmtScheme name=\"mep\"><a:fillStyleLst>",
                font, font);
    put_str(o, &fills);
    puts_(o, "</a:fillStyleLst><a:lnStyleLst>");
    put_str(o, &lines);
    puts_(o, "</a:lnStyleLst><a:effectStyleLst>");
    put_str(o, &effects);
    puts_(o, "</a:effectStyleLst><a:bgFillStyleLst>");
    put_str(o, &fills);
    puts_(o, "</a:bgFillStyleLst></a:fmtScheme></a:themeElements></a:theme>");
    str_free(&fills);
    str_free(&lines);
    str_free(&effects);
}

bool pres_load_pptx(StrView bytes, PresDeck *out, Str *error) {
    Zip z = {bytes};
    PresDeck p;
    pres_deck_init(&p);
    Reader r;
    reader_init(&r, &z);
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

static void push_entry(ZipEntries *e, const char *name, const Str *data, bool store) {
    zip_entries_push(e, sv_from_cstr(name), str_view(data), store);
}

void pres_save_pptx(const PresDeck *p, Str *result) {
    ZipEntries slides = {NULL, 0, 0};
    int media = 0;
    Str ids = STR_INIT, pres_rels = STR_INIT, overrides = STR_INIT, exts = STR_INIT;
    StrList seen_ext = STRLIST_INIT;
    for (size_t k = 0; k < p->slides.len; ++k) {
        Writer w;
        memset(&w, 0, sizeof w);
        w.media_counter = &media;
        w.next_id = 2;
        const long n = (long)k + 1;
        Str name = STR_INIT, xml = STR_INIT;
        str_appendf(&name, "ppt/slides/slide%ld.xml", n);
        put_slide(&w, &xml, &p->slides.items[k]);
        push_entry(&slides, str_cstr(&name), &xml, false);
        str_clear(&name);
        str_clear(&xml);
        str_appendf(&name, "ppt/slides/_rels/slide%ld.xml.rels", n);
        put_rels(&w, &xml);
        zip_entries_push(&slides, str_view(&name), str_view(&xml), false);
        for (size_t i = 0; i < w.media.len; i++) {
            const StrPair *m = &w.media.items[i];
            Str ext = pres_ext_of(str_view(&m->a));
            bool seen = false;
            for (size_t s = 0; s < seen_ext.len && !seen; s++) seen = sv_eq(str_view(&seen_ext.items[s]), str_view(&ext));
            if (!seen) {
                strlist_push(&seen_ext, str_view(&ext));
                puts_(&exts, "<Default Extension=\"");
                put_str(&exts, &ext);
                puts_(&exts, "\" ContentType=\"");
                puts_(&exts, pres_mime_for_ext(str_view(&ext)));
                puts_(&exts, "\"/>");
            }
            str_free(&ext);
            zip_entries_push(&slides, str_view(&m->a), str_view(&m->b), true);
        }
        str_appendf(&ids, "<p:sldId id=\"%ld\" r:id=\"rId%ld\"/>", 256 + (long)k, (long)k + 10);
        str_appendf(&pres_rels, "<Relationship Id=\"rId%ld\" Type=\"" REL_NS "slide\" Target=\"slides/slide%ld.xml\"/>", (long)k + 10, n);
        str_appendf(&overrides,
                    "<Override PartName=\"/ppt/slides/slide%ld.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.presentationml.slide+xml\"/>",
                    n);
        str_free(&name);
        str_free(&xml);
        pairs_free(&w.rels);
        pairs_free(&w.media);
    }
#define CT "application/vnd.openxmlformats-officedocument.presentationml."
#define RELS_HEAD "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
    ZipEntries e = {NULL, 0, 0};
    Str s = STR_INIT;
    puts_(&s, kHead);
    puts_(&s, "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
              "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
              "<Default Extension=\"xml\" ContentType=\"application/xml\"/>");
    put_str(&s, &exts);
    puts_(&s, "<Override PartName=\"/ppt/presentation.xml\" ContentType=\"" CT "presentation.main+xml\"/>"
              "<Override PartName=\"/ppt/slideMasters/slideMaster1.xml\" ContentType=\"" CT "slideMaster+xml\"/>"
              "<Override PartName=\"/ppt/slideLayouts/slideLayout1.xml\" ContentType=\"" CT "slideLayout+xml\"/>"
              "<Override PartName=\"/ppt/presProps.xml\" ContentType=\"" CT "presProps+xml\"/>"
              "<Override PartName=\"/ppt/viewProps.xml\" ContentType=\"" CT "viewProps+xml\"/>"
              "<Override PartName=\"/ppt/tableStyles.xml\" ContentType=\"" CT "tableStyles+xml\"/>"
              "<Override PartName=\"/ppt/theme/theme1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.theme+xml\"/>"
              "<Override PartName=\"/docProps/core.xml\" ContentType=\"application/vnd.openxmlformats-package.core-properties+xml\"/>"
              "<Override PartName=\"/docProps/app.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.extended-properties+xml\"/>");
    put_str(&s, &overrides);
    puts_(&s, "</Types>");
    push_entry(&e, "[Content_Types].xml", &s, false);

    str_clear(&s);
    puts_(&s, kHead);
    puts_(&s, RELS_HEAD "<Relationship Id=\"rId1\" Type=\"" REL_NS "officeDocument\" Target=\"ppt/presentation.xml\"/>"
                        "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties\" Target=\"docProps/core.xml\"/>"
                        "<Relationship Id=\"rId3\" Type=\"" REL_NS "extended-properties\" Target=\"docProps/app.xml\"/></Relationships>");
    push_entry(&e, "_rels/.rels", &s, false);

    str_clear(&s);
    puts_(&s, kHead);
    puts_(&s, "<cp:coreProperties xmlns:cp=\"http://schemas.openxmlformats.org/package/2006/metadata/core-properties\" "
              "xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:title>");
    put_esc(&s, str_view(&p->title));
    puts_(&s, "</dc:title><dc:creator>");
    put_esc(&s, str_view(&p->author));
    puts_(&s, "</dc:creator></cp:coreProperties>");
    push_entry(&e, "docProps/core.xml", &s, false);

    str_clear(&s);
    puts_(&s, kHead);
    str_appendf(&s, "<Properties xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/extended-properties\"><Application>mep</Application><Slides>%ld</Slides></Properties>",
                (long)p->slides.len);
    push_entry(&e, "docProps/app.xml", &s, false);

    str_clear(&s);
    puts_(&s, kHead);
    str_appendf(&s, "<p:presentation %s saveSubsetFonts=\"1\"><p:sldMasterIdLst><p:sldMasterId id=\"2147483648\" r:id=\"rId1\"/></p:sldMasterIdLst><p:sldIdLst>", kNs);
    put_str(&s, &ids);
    str_appendf(&s, "</p:sldIdLst><p:sldSz cx=\"%ld\" cy=\"%ld\"/><p:notesSz cx=\"6858000\" cy=\"9144000\"/></p:presentation>", p->width, p->height);
    push_entry(&e, "ppt/presentation.xml", &s, false);

    str_clear(&s);
    puts_(&s, kHead);
    puts_(&s, RELS_HEAD "<Relationship Id=\"rId1\" Type=\"" REL_NS "slideMaster\" Target=\"slideMasters/slideMaster1.xml\"/>"
                        "<Relationship Id=\"rId2\" Type=\"" REL_NS "theme\" Target=\"theme/theme1.xml\"/>"
                        "<Relationship Id=\"rId3\" Type=\"" REL_NS "presProps\" Target=\"presProps.xml\"/>"
                        "<Relationship Id=\"rId4\" Type=\"" REL_NS "viewProps\" Target=\"viewProps.xml\"/>"
                        "<Relationship Id=\"rId5\" Type=\"" REL_NS "tableStyles\" Target=\"tableStyles.xml\"/>");
    put_str(&s, &pres_rels);
    puts_(&s, "</Relationships>");
    push_entry(&e, "ppt/_rels/presentation.xml.rels", &s, false);

    str_clear(&s);
    puts_(&s, kHead);
    str_appendf(&s, "<p:presentationPr %s/>", kNs);
    push_entry(&e, "ppt/presProps.xml", &s, false);

    str_clear(&s);
    puts_(&s, kHead);
    str_appendf(&s, "<p:viewPr %s/>", kNs);
    push_entry(&e, "ppt/viewProps.xml", &s, false);

    str_clear(&s);
    puts_(&s, kHead);
    puts_(&s, "<a:tblStyleLst xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" def=\"{5C22544A-7EE6-4342-B048-85BDC9FD1C3A}\"/>");
    push_entry(&e, "ppt/tableStyles.xml", &s, false);

    str_clear(&s);
    puts_(&s, kHead);
    str_appendf(&s, "<p:sldMaster %s><p:cSld><p:bg><p:bgPr><a:solidFill><a:srgbClr val=\"FFFFFF\"/></a:solidFill><a:effectLst/></p:bgPr></p:bg><p:spTree>", kNs);
    puts_(&s, kGroup);
    puts_(&s, "</p:spTree></p:cSld><p:clrMap bg1=\"lt1\" tx1=\"dk1\" bg2=\"lt2\" tx2=\"dk2\" accent1=\"accent1\" accent2=\"accent2\" "
              "accent3=\"accent3\" accent4=\"accent4\" accent5=\"accent5\" accent6=\"accent6\" hlink=\"hlink\" folHlink=\"folHlink\"/>"
              "<p:sldLayoutIdLst><p:sldLayoutId id=\"2147483649\" r:id=\"rId1\"/></p:sldLayoutIdLst>"
              "<p:txStyles><p:titleStyle><a:lvl1pPr><a:defRPr sz=\"3600\"/></a:lvl1pPr></p:titleStyle>"
              "<p:bodyStyle><a:lvl1pPr><a:defRPr sz=\"2400\"/></a:lvl1pPr></p:bodyStyle>"
              "<p:otherStyle><a:lvl1pPr><a:defRPr sz=\"1800\"/></a:lvl1pPr></p:otherStyle></p:txStyles></p:sldMaster>");
    push_entry(&e, "ppt/slideMasters/slideMaster1.xml", &s, false);

    str_clear(&s);
    puts_(&s, kHead);
    puts_(&s, RELS_HEAD "<Relationship Id=\"rId1\" Type=\"" REL_NS "slideLayout\" Target=\"../slideLayouts/slideLayout1.xml\"/>"
                        "<Relationship Id=\"rId2\" Type=\"" REL_NS "theme\" Target=\"../theme/theme1.xml\"/></Relationships>");
    push_entry(&e, "ppt/slideMasters/_rels/slideMaster1.xml.rels", &s, false);

    str_clear(&s);
    puts_(&s, kHead);
    str_appendf(&s, "<p:sldLayout %s type=\"blank\" preserve=\"1\"><p:cSld name=\"Blank\"><p:spTree>", kNs);
    puts_(&s, kGroup);
    puts_(&s, "</p:spTree></p:cSld><p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr></p:sldLayout>");
    push_entry(&e, "ppt/slideLayouts/slideLayout1.xml", &s, false);

    str_clear(&s);
    puts_(&s, kHead);
    puts_(&s, RELS_HEAD "<Relationship Id=\"rId1\" Type=\"" REL_NS "slideMaster\" Target=\"../slideMasters/slideMaster1.xml\"/></Relationships>");
    push_entry(&e, "ppt/slideLayouts/_rels/slideLayout1.xml.rels", &s, false);

    str_clear(&s);
    put_theme(&s);
    push_entry(&e, "ppt/theme/theme1.xml", &s, false);
#undef CT
#undef RELS_HEAD

    for (size_t i = 0; i < slides.len; i++)
        zip_entries_push(&e, str_view(&slides.items[i].name), str_view(&slides.items[i].data), slides.items[i].store);
    str_clear(result);
    zip_build_archive(e.items, e.len, result);
    zip_entries_free(&e);
    zip_entries_free(&slides);
    str_free(&s);
    strlist_free(&seen_ext);
    str_free(&ids);
    str_free(&pres_rels);
    str_free(&overrides);
    str_free(&exts);
}
