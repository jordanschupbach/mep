#include "pdf_content.h"

#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/thread.h"
#include "gfx/rasterizer.h"
#include "pdf_filters.h"

// -- std::min/max/clamp and the casts, exactly ---------------------------
// std::min(a, b) is `b < a ? b : a`, std::max(a, b) `a < b ? b : a`, and
// std::clamp(v, lo, hi) `v < lo ? lo : hi < v ? hi : v` -- the argument
// order matters once a NaN is involved, so these keep it.

static double min_d(double a, double b) { return b < a ? b : a; }
static double max_d(double a, double b) { return a < b ? b : a; }
static float min_f(float a, float b) { return b < a ? b : a; }
static float max_f(float a, float b) { return a < b ? b : a; }
static int min_i(int a, int b) { return b < a ? b : a; }
static int max_i(int a, int b) { return a < b ? b : a; }
static float clamp_f(float v, float lo, float hi) { return v < lo ? lo : hi < v ? hi : v; }
static double clamp_d(double v, double lo, double hi) { return v < lo ? lo : hi < v ? hi : v; }
static int clamp_i(int v, int lo, int hi) { return v < lo ? lo : hi < v ? hi : v; }

// (int)v as x86-64 computes it: INT_MIN for a value out of int's range
// (or NaN), where C leaves the conversion undefined. Hostile content
// reaches these (a 1e300 coordinate, an inf from an overflowing matrix).
static int to_int(double v) {
    if (!(v > -2147483649.0 && v < 2147483648.0)) return INT_MIN;
    return (int)v;
}

// -- Matrix ------------------------------------------------------------

PdfMat pdf_mat_multiply(const PdfMat *m1, const PdfMat *m2) {
    PdfMat r;
    r.a = m1->a * m2->a + m1->b * m2->c;
    r.b = m1->a * m2->b + m1->b * m2->d;
    r.c = m1->c * m2->a + m1->d * m2->c;
    r.d = m1->c * m2->b + m1->d * m2->d;
    r.e = m1->e * m2->a + m1->f * m2->c + m2->e;
    r.f = m1->e * m2->b + m1->f * m2->d + m2->f;
    return r;
}

static PdfMat mat_mul(PdfMat m1, PdfMat m2) { return pdf_mat_multiply(&m1, &m2); }

static PdfMat make_mat(double a, double b, double c, double d, double e, double f) {
    PdfMat m;
    m.a = a;
    m.b = b;
    m.c = c;
    m.d = d;
    m.e = e;
    m.f = f;
    return m;
}

static PdfMat identity_mat(void) { return make_mat(1, 0, 0, 1, 0, 0); }

void pdf_mat_transform(const PdfMat *m, double x, double y, double *out_x, double *out_y) {
    *out_x = m->a * x + m->c * y + m->e;
    *out_y = m->b * x + m->d * y + m->f;
}

// See pdf_content.h's own doc comment: derived by tracking where each
// corner of the unrotated [0,W]x[0,H] page lands after physically
// rotating the page `rotate` degrees clockwise, then flipping to device
// (y-down) space -- verified against pdftoppm's actual rendered output
// during this phase's own testing, not just derived on paper.
PdfMat pdf_page_to_device_matrix(double llx, double lly, double urx, double ury, int rotate, double px_per_pt) {
    double w = urx - llx, h = ury - lly;
    PdfMat m;
    if (rotate == 90) {
        m = make_mat(0, 1, 1, 0, 0, 0);
    } else if (rotate == 180) {
        m = make_mat(-1, 0, 0, 1, w, 0);
    } else if (rotate == 270) {
        m = make_mat(0, -1, -1, 0, h, w);
    } else {
        m = make_mat(1, 0, 0, -1, 0, h);
    }
    // Fold in the box-origin translation (old_x = user_x - llx, old_y =
    // user_y - lly) directly into e/f, then scale every coefficient by
    // px_per_pt (a uniform scale of the whole output applies to all 6).
    m.e = m.e - m.a * llx - m.c * lly;
    m.f = m.f - m.b * llx - m.d * lly;
    m.a *= px_per_pt;
    m.b *= px_per_pt;
    m.c *= px_per_pt;
    m.d *= px_per_pt;
    m.e *= px_per_pt;
    m.f *= px_per_pt;
    return m;
}

// -- Canvas --------------------------------------------------------------

void pdf_canvas_init_white(PdfCanvas *c, int width, int height) {
    c->width = max_i(width, 1);
    c->height = max_i(height, 1);
    size_t n = (size_t)c->width * (size_t)c->height * 4;
    c->rgba = (unsigned char *)xmalloc(n);
    memset(c->rgba, 255, n);
}

void pdf_canvas_free(PdfCanvas *c) {
    free(c->rgba);
    c->rgba = NULL;
    c->width = c->height = 0;
}

void pdf_text_glyph_list_free(PdfTextGlyphList *list) {
    for (size_t i = 0; i < list->len; ++i) {
        str_free(&list->items[i].utf8_text);
        str_free(&list->items[i].actual_text);
    }
    array_free(list);
}

// -- Content-stream tokenizer ---------------------------------------------
// Reuses pdf_object.h's object lexer for every operand (numbers, names,
// strings, arrays, dicts -- the last needed for BI's inline image dict,
// skipped wholesale in this phase, see Do/BI handling below); a bare
// keyword (letters/`*`/`'`/`"`, e.g. "re", "f*", "Tj") is an operator.
// PDF operators are never `true`/`false`/`null` (those only ever appear
// as dict/array VALUES, which pdf_parse_object already handles when
// parsing e.g. BI's dict), so treating every letter-led bare token as an
// operator unconditionally is safe -- notably including the single-
// letter "f" and "n" operators, which would otherwise collide with
// pdf_object.c's own `false`/`null` keyword recognition if this dispatched by
// content instead of by leading-character class.

static bool is_ws(unsigned char c) { return c == 0 || c == 9 || c == 10 || c == 12 || c == 13 || c == 32; }
static bool is_delim(unsigned char c) {
    switch (c) {
        case '(':
        case ')':
        case '<':
        case '>':
        case '[':
        case ']':
        case '{':
        case '}':
        case '/':
        case '%':
            return true;
        default:
            return false;
    }
}

typedef struct ContentToken {
    bool is_operator;
    PdfObj operand;
    StrView op;  // borrowed from the content bytes
} ContentToken;

static bool next_content_token(const unsigned char *data, size_t len, size_t *pos, ContentToken *out) {
    while (true) {
        pdf_skip_ws(data, len, pos);
        if (*pos >= len) return false;
        unsigned char c = data[*pos];
        if (c == '/' || c == '(' || c == '[' || c == '<' || c == '+' || c == '-' || c == '.' || (c >= '0' && c <= '9')) {
            out->is_operator = false;
            return pdf_parse_object(data, len, pos, &out->operand);
        }
        size_t start = *pos;
        while (*pos < len && !is_ws(data[*pos]) && !is_delim(data[*pos])) ++*pos;
        if (*pos == start) {
            ++*pos;  // stray delimiter with no meaning here (e.g. an orphan ']'): skip one byte, keep going
            continue;
        }
        out->is_operator = true;
        out->op = sv_make((const char *)data + start, *pos - start);
        return true;
    }
}

// -- Color spaces ----------------------------------------------------------
// Scoping decision 3 (PDFIUM_REMOVAL_PLAN.md): DeviceGray/RGB/CMYK
// direct, Indexed via its base space + lookup table, ICCBased via its
// declared /N component count (profile itself ignored), Separation/
// DeviceN approximated as grayscale = 1 - average(tint components)
// (ignoring the alternate space and tint-transform function entirely --
// a documented, deliberately crude fallback, not a real colorimetric
// conversion). Pattern color space (rare for plain fill/stroke color,
// mostly used for tiling fills) falls back to a flat mid-gray rather
// than either crashing or silently keeping a stale color.

typedef enum CsKind { CS_DEVICE_GRAY, CS_DEVICE_RGB, CS_DEVICE_CMYK, CS_INDEXED, CS_SEPARATION, CS_PATTERN } CsKind;

typedef struct CsIndexed CsIndexed;

// A color space. `indexed` (Indexed only) is shared by every copy, so a
// graphics-state copy (`q`) costs a reference count.
typedef struct ColorSpaceInfo {
    CsKind kind;
    int n;
    CsIndexed *indexed;
} ColorSpaceInfo;

struct CsIndexed {
    int refs;
    ColorSpaceInfo base;
    Str lookup;  // base.n bytes per entry, 0-255 each
};

static ColorSpaceInfo cs_make(CsKind kind, int n) {
    ColorSpaceInfo cs = {kind, n, NULL};
    return cs;
}

static ColorSpaceInfo cs_retain(ColorSpaceInfo cs) {
    if (cs.indexed) cs.indexed->refs++;
    return cs;
}

static void cs_release(ColorSpaceInfo *cs) {
    CsIndexed *ix = cs->indexed;
    cs->indexed = NULL;
    if (ix && --ix->refs == 0) {
        cs_release(&ix->base);
        str_free(&ix->lookup);
        free(ix);
    }
}

static void cmyk_to_rgb(double c, double m, double y, double k, float *rgb) {
    rgb[0] = (float)(1.0 - min_d(1.0, c + k));
    rgb[1] = (float)(1.0 - min_d(1.0, m + k));
    rgb[2] = (float)(1.0 - min_d(1.0, y + k));
}

// `obj` itself, or what it references, into `*out`.
static void deref(const unsigned char *data, size_t len, const PdfXref *table, const PdfObj *obj, PdfObj *out) {
    if (!pdf_obj_is_reference(obj)) {
        pdf_obj_copy(out, obj);
        return;
    }
    pdf_xref_resolve_object(data, len, table, obj->ref_val.num, obj->ref_val.gen, out);
}

// How deep an Indexed space's base may nest (through references) before
// the rest reads as DeviceGray: an Indexed space naming itself as its
// own base would otherwise recurse forever.
#define MAX_CS_DEPTH 32

static ColorSpaceInfo build_color_space_info(const unsigned char *data, size_t len, const PdfXref *table,
                                             const PdfObj *cs_obj_in, int depth) {
    ColorSpaceInfo out = cs_make(CS_DEVICE_GRAY, 1);
    if (depth > MAX_CS_DEPTH) return out;
    PdfObj cs_obj = PDF_OBJ_INIT, family = PDF_OBJ_INIT;
    deref(data, len, table, cs_obj_in, &cs_obj);
    if (pdf_obj_is_name(&cs_obj)) {
        StrView name = str_view(&cs_obj.str_val);
        if (sv_eq_cstr(name, "DeviceGray") || sv_eq_cstr(name, "CalGray") || sv_eq_cstr(name, "G"))
            out = cs_make(CS_DEVICE_GRAY, 1);
        else if (sv_eq_cstr(name, "DeviceCMYK") || sv_eq_cstr(name, "CMYK"))
            out = cs_make(CS_DEVICE_CMYK, 4);
        else if (sv_eq_cstr(name, "Pattern"))
            out = cs_make(CS_PATTERN, 1);
        else
            out = cs_make(CS_DEVICE_RGB, 3);  // DeviceRGB/CalRGB/Lab/RGB and any unrecognized name
        goto done;
    }
    if (!pdf_obj_is_array(&cs_obj) || cs_obj.array_val.len == 0) goto done;

    deref(data, len, table, &cs_obj.array_val.items[0], &family);
    StrView fam = pdf_obj_as_sv(&family, SV_LIT(""));
    const PdfObjArray *arr = &cs_obj.array_val;
    if (sv_eq_cstr(fam, "ICCBased") && arr->len >= 2) {
        PdfObj stream_dict = PDF_OBJ_INIT;
        Str raw = STR_INIT;
        const PdfObj *ref = &arr->items[1];
        int n = 3;
        if (pdf_obj_is_reference(ref)) {
            pdf_xref_resolve_stream(data, len, table, ref->ref_val.num, ref->ref_val.gen, &stream_dict, &raw);
            const PdfObj *n_obj = pdf_obj_find(&stream_dict, "N");
            if (n_obj) n = (int)pdf_obj_as_int(n_obj, 3);
        }
        pdf_obj_free(&stream_dict);
        str_free(&raw);
        if (n == 1)
            out = cs_make(CS_DEVICE_GRAY, 1);
        else if (n == 4)
            out = cs_make(CS_DEVICE_CMYK, 4);
        else
            out = cs_make(CS_DEVICE_RGB, 3);
        goto done;
    }
    if (sv_eq_cstr(fam, "Indexed") && arr->len >= 4) {
        CsIndexed *ix = (CsIndexed *)xmalloc(sizeof *ix);
        ix->refs = 1;
        ix->base = build_color_space_info(data, len, table, &arr->items[1], depth + 1);
        str_init(&ix->lookup);
        // /Lookup is either a literal string or a reference to a stream
        // object (spec 8.6.6.3 allows both) -- try the stream form first
        // (pdf_xref_resolve_stream fails cleanly, leaving `lookup` untouched, if the
        // reference isn't actually a stream), falling back to a plain
        // dereferenced string otherwise.
        const PdfObj *lookup_ref = &arr->items[3];
        bool resolved_as_stream = false;
        if (pdf_obj_is_reference(lookup_ref)) {
            PdfObj stream_dict = PDF_OBJ_INIT;
            Str raw = STR_INIT;
            if (pdf_xref_resolve_stream(data, len, table, lookup_ref->ref_val.num, lookup_ref->ref_val.gen,
                                        &stream_dict, &raw)) {
                pdffilter_decode_stream(str_view(&raw), &stream_dict, &ix->lookup);
                resolved_as_stream = true;
            }
            pdf_obj_free(&stream_dict);
            str_free(&raw);
        }
        if (!resolved_as_stream) {
            PdfObj lookup_obj = PDF_OBJ_INIT;
            deref(data, len, table, lookup_ref, &lookup_obj);
            if (pdf_obj_is_string(&lookup_obj)) str_set(&ix->lookup, str_view(&lookup_obj.str_val));
            pdf_obj_free(&lookup_obj);
        }
        out.kind = CS_INDEXED;
        out.n = 1;
        out.indexed = ix;
        goto done;
    }
    if ((sv_eq_cstr(fam, "Separation") || sv_eq_cstr(fam, "DeviceN")) && arr->len >= 2) {
        int n = 1;
        PdfObj names = PDF_OBJ_INIT;
        deref(data, len, table, &arr->items[1], &names);
        if (pdf_obj_is_array(&names)) n = (int)names.array_val.len;
        pdf_obj_free(&names);
        out = cs_make(CS_SEPARATION, max_i(1, n));
        goto done;
    }
    if (sv_eq_cstr(fam, "Pattern")) out = cs_make(CS_PATTERN, 1);
done:
    pdf_obj_free(&cs_obj);
    pdf_obj_free(&family);
    return out;
}

static void apply_color(const ColorSpaceInfo *cs, const double *comps, size_t ncomps, float *out_rgb) {
    switch (cs->kind) {
        case CS_DEVICE_GRAY: {
            float g = ncomps == 0 ? 0.0f : (float)comps[0];
            out_rgb[0] = out_rgb[1] = out_rgb[2] = g;
            return;
        }
        case CS_DEVICE_RGB:
            for (size_t i = 0; i < 3; ++i) out_rgb[i] = (float)(i < ncomps ? comps[i] : 0.0);
            return;
        case CS_DEVICE_CMYK: {
            double c = ncomps > 0 ? comps[0] : 0, m = ncomps > 1 ? comps[1] : 0, y = ncomps > 2 ? comps[2] : 0,
                   k = ncomps > 3 ? comps[3] : 0;
            cmyk_to_rgb(c, m, y, k, out_rgb);
            return;
        }
        case CS_INDEXED: {
            int index = ncomps == 0 ? 0 : to_int(comps[0]);
            const CsIndexed *ix = cs->indexed;
            int base_n = ix ? ix->base.n : 1;
            double stack_comps[8];
            double *base_comps = base_n <= 8 ? stack_comps : (double *)xmalloc((size_t)base_n * sizeof(double));
            size_t off = (size_t)index * (size_t)base_n;
            for (int i = 0; i < base_n; ++i) {
                size_t idx = off + (size_t)i;
                base_comps[i] = ix && idx < ix->lookup.len ? (unsigned char)ix->lookup.ptr[idx] / 255.0 : 0.0;
            }
            if (ix) apply_color(&ix->base, base_comps, (size_t)base_n, out_rgb);
            if (base_comps != stack_comps) free(base_comps);
            return;
        }
        case CS_SEPARATION: {
            double sum = 0;
            for (size_t i = 0; i < ncomps; ++i) sum += comps[i];
            double avg = ncomps == 0 ? 0.0 : sum / (double)ncomps;
            float g = (float)(1.0 - avg);
            out_rgb[0] = out_rgb[1] = out_rgb[2] = g;
            return;
        }
        case CS_PATTERN:
            out_rgb[0] = out_rgb[1] = out_rgb[2] = 0.5f;
            return;
    }
}

// -- Graphics state ----------------------------------------------------

// A path's coverage over just its own device-space bounding box (clipped
// to the canvas) rather than the whole page: a page of thousands of tiny
// strokes (a plotted mesh) used to allocate, rasterize and composite a
// full-page buffer per stroke, which took seconds to minutes per page.
typedef struct Coverage {
    int x0, y0, w, h;
    unsigned char *data;  // w*h, row-major; (0,0) is canvas (x0,y0)
} Coverage;

static void coverage_free(Coverage *c) {
    free(c->data);
    c->data = NULL;
}

// The current clip: a Coverage rectangle, fully clipped (0) outside it,
// so intersecting clips and compositing under one only touch that
// rectangle rather than the whole page. null = unclipped.
typedef struct ClipMask {
    int refs;
    Coverage cov;
} ClipMask;

static ClipMask *clip_retain(ClipMask *clip) {
    if (clip) clip->refs++;
    return clip;
}

static void clip_release(ClipMask *clip) {
    if (clip && --clip->refs == 0) {
        coverage_free(&clip->cov);
        free(clip);
    }
}

// `clip`'s 0-1 factor at canvas pixel (x, y).
static double clip_factor(const ClipMask *clip, int x, int y) {
    if (!clip) return 1.0;
    const Coverage *c = &clip->cov;
    int cx = x - c->x0, cy = y - c->y0;
    if (cx < 0 || cy < 0 || cx >= c->w || cy >= c->h) return 0.0;
    return (double)c->data[(size_t)cy * (size_t)c->w + (size_t)cx] / 255.0;
}

// A loaded font, shared between the render cache, the interpreters'
// own caches and every graphics state that selected it.
typedef struct FontHandle {
    AtomicInt refs;
    PdfFont *font;
} FontHandle;

static FontHandle *font_retain(FontHandle *h) {
    if (h) atomic_int_add(&h->refs, 1);
    return h;
}

static void font_release(FontHandle *h) {
    if (h && atomic_int_add(&h->refs, -1) == 1) {
        pdf_font_free(h->font);
        free(h);
    }
}

typedef ARRAY(double) DoubleArray;

typedef struct GState {
    PdfMat ctm;
    double line_width;
    // `d` (spec 8.4.3.6): on/off lengths in user space, and the phase
    // into them each subpath starts at. Empty = solid.
    DoubleArray dash;
    double dash_phase;
    float fill_rgb[3];
    float stroke_rgb[3];
    float fill_alpha, stroke_alpha;
    ColorSpaceInfo fill_cs;
    ColorSpaceInfo stroke_cs;
    ClipMask *clip;  // NULL = unclipped

    // Text state (spec 9.3) -- persists across BT/ET and survives q/Q
    // (unlike Tm/Tlm, the text/text-line matrices, which reset at every
    // BT and live on the Interpreter itself, not in GState).
    FontHandle *font;           // shared: cheap GState copies on q, font itself immutable once loaded
    double font_size;
    double char_spacing;  // Tc
    double word_spacing;  // Tw
    double h_scale;       // Tz, percent
    double leading;       // TL
    int render_mode;      // Tr: 0=fill,1=stroke,2=fill+stroke,3=invisible (4-7, clipping variants, treated as their non-clipping base mode -- clipping via text is out of scope)
    double rise;          // Ts
} GState;

static void gstate_init(GState *g) {
    memset(g, 0, sizeof *g);
    g->ctm = identity_mat();
    g->line_width = 1.0;
    g->fill_alpha = g->stroke_alpha = 1;
    g->fill_cs = cs_make(CS_DEVICE_GRAY, 1);
    g->stroke_cs = cs_make(CS_DEVICE_GRAY, 1);
    g->font_size = 1.0;
    g->h_scale = 100.0;
}

static GState gstate_copy(const GState *src) {
    GState g = *src;
    g.dash.items = NULL;
    g.dash.len = g.dash.cap = 0;
    for (size_t i = 0; i < src->dash.len; ++i) array_push(&g.dash, src->dash.items[i]);
    g.fill_cs = cs_retain(src->fill_cs);
    g.stroke_cs = cs_retain(src->stroke_cs);
    clip_retain(g.clip);
    font_retain(g.font);
    return g;
}

static void gstate_free(GState *g) {
    array_free(&g->dash);
    cs_release(&g->fill_cs);
    cs_release(&g->stroke_cs);
    clip_release(g->clip);
    g->clip = NULL;
    font_release(g->font);
    g->font = NULL;
}

typedef struct DPoint {
    double x, y;
} DPoint;

typedef ARRAY(DPoint) DPointArray;

typedef struct SubPath {
    DPointArray points;
    bool closed;
} SubPath;

typedef ARRAY(SubPath) SubPathArray;

static void subpaths_clear(SubPathArray *path) {
    for (size_t i = 0; i < path->len; ++i) array_free(&path->items[i].points);
    array_clear(path);
}

static void subpaths_free(SubPathArray *path) {
    subpaths_clear(path);
    array_free(path);
}

static DPoint dpoint(double x, double y) {
    DPoint p = {x, y};
    return p;
}

// Same tolerance/depth bar as gfx/rasterizer.c's own cubic flattener, just
// collecting points instead of Edges -- path construction needs actual
// point sequences for stroking (offset quads per segment), which an
// Edge list alone can't reconstruct.
static void flatten_cubic_to_points(DPointArray *pts, DPoint p0, DPoint c1, DPoint c2, DPoint p1, int depth) {
    const double kToleranceSq = 0.09;
    double dx = p1.x - p0.x, dy = p1.y - p0.y;
    double d1 = (c1.x - p1.x) * dy - (c1.y - p1.y) * dx;
    double d2 = (c2.x - p1.x) * dy - (c2.y - p1.y) * dx;
    double d = max_d(d1 * d1, d2 * d2);
    if (depth >= 10 || d < kToleranceSq * (dx * dx + dy * dy)) {
        array_push(pts, p1);
        return;
    }
    DPoint p01 = dpoint((p0.x + c1.x) / 2, (p0.y + c1.y) / 2);
    DPoint p12 = dpoint((c1.x + c2.x) / 2, (c1.y + c2.y) / 2);
    DPoint p23 = dpoint((c2.x + p1.x) / 2, (c2.y + p1.y) / 2);
    DPoint p012 = dpoint((p01.x + p12.x) / 2, (p01.y + p12.y) / 2);
    DPoint p123 = dpoint((p12.x + p23.x) / 2, (p12.y + p23.y) / 2);
    DPoint p0123 = dpoint((p012.x + p123.x) / 2, (p012.y + p123.y) / 2);
    flatten_cubic_to_points(pts, p0, p01, p012, p0123, depth + 1);
    flatten_cubic_to_points(pts, p0123, p123, p23, p1, depth + 1);
}

// -- Compositing ---------------------------------------------------------

static Coverage rasterize_edges(RasterEdges *edges, int canvas_w, int canvas_h, RasterFillRule rule) {
    Coverage cov = {0, 0, 0, 0, NULL};
    if (edges->len == 0) return cov;
    float min_x = edges->items[0].x_at_ymin, max_x = min_x;
    float min_y = edges->items[0].ymin, max_y = edges->items[0].ymax;
    for (size_t i = 0; i < edges->len; ++i) {
        const RasterEdge *e = &edges->items[i];
        float x_end = e->x_at_ymin + (e->ymax - e->ymin) * e->dxdy;
        min_x = min_f(min_f(min_x, e->x_at_ymin), x_end);
        max_x = max_f(max_f(max_x, e->x_at_ymin), x_end);
        min_y = min_f(min_y, e->ymin);
        max_y = max_f(max_y, e->ymax);
    }
    // Clamp in float before converting: a far-off-page path can put
    // coordinates outside int's range.
    int x0 = to_int((double)floorf(clamp_f(min_x, 0.0f, (float)canvas_w)));
    int x1 = to_int((double)ceilf(clamp_f(max_x, 0.0f, (float)canvas_w)));
    int y0 = to_int((double)floorf(clamp_f(min_y, 0.0f, (float)canvas_h)));
    int y1 = to_int((double)ceilf(clamp_f(max_y, 0.0f, (float)canvas_h)));
    x1 = min_i(canvas_w, x1 + 1);
    y1 = min_i(canvas_h, y1 + 1);
    if (x1 <= x0 || y1 <= y0) return cov;
    cov.x0 = x0;
    cov.y0 = y0;
    // (A NaN coordinate makes x0/y0 INT_MIN; the subtraction then wraps
    // negative, as it did in practice, and the region is empty.)
    cov.w = (int)((unsigned)x1 - (unsigned)x0);
    cov.h = (int)((unsigned)y1 - (unsigned)y0);
    cov.data = raster_fill_region(edges->items, edges->len, x0, y0, cov.w, cov.h, rule);
    if (!cov.data)
        cov.data = (unsigned char *)xcalloc((size_t)max_i(cov.w, 0) * (size_t)max_i(cov.h, 0) + 1, 1);
    return cov;
}

static void composite_coverage(PdfCanvas *canvas, const Coverage *coverage, const ClipMask *clip, const float rgb[3],
                               float alpha) {
    unsigned char r = (unsigned char)(clamp_f(rgb[0], 0.0f, 1.0f) * 255.0f + 0.5f);
    unsigned char g = (unsigned char)(clamp_f(rgb[1], 0.0f, 1.0f) * 255.0f + 0.5f);
    unsigned char b = (unsigned char)(clamp_f(rgb[2], 0.0f, 1.0f) * 255.0f + 0.5f);
    // Only where the path's own rectangle and the clip's overlap.
    int ylo = 0, yhi = coverage->h, xlo = 0, xhi = coverage->w;
    if (clip) {
        ylo = max_i(ylo, clip->cov.y0 - coverage->y0);
        yhi = min_i(yhi, clip->cov.y0 + clip->cov.h - coverage->y0);
        xlo = max_i(xlo, clip->cov.x0 - coverage->x0);
        xhi = min_i(xhi, clip->cov.x0 + clip->cov.w - coverage->x0);
    }
    const double fill_alpha = (double)clamp_f(alpha, 0.0f, 1.0f);
    const bool solid_fill = !clip && fill_alpha >= 1.0;
    const unsigned char opaque[4] = {r, g, b, 255};  // (the canvas's alpha is 255 everywhere)
    double unclipped[256];
    for (int c = 0; c < 256; ++c) unclipped[c] = (double)c / 255.0 * fill_alpha;
    for (int y = ylo; y < yhi; ++y) {
        const unsigned char *row = coverage->data + (size_t)y * (size_t)coverage->w;
        const unsigned char *clip_row = NULL;  // indexed by the same x as `row`
        size_t clip_x = 0;
        if (clip) {
            clip_row = clip->cov.data + (size_t)(coverage->y0 + y - clip->cov.y0) * (size_t)clip->cov.w;
            clip_x = (size_t)(coverage->x0 + xlo - clip->cov.x0);
        }
        unsigned char *line = &canvas->rgba[((size_t)(coverage->y0 + y) * (size_t)canvas->width + (size_t)coverage->x0) * 4];
        for (int x = xlo; x < xhi; ++x) {
            // Most of a stroke's rectangle is empty and most of a filled
            // shape is solid: take both by the word.
            uint64_t word;
            while (x + 8 <= xhi && (memcpy(&word, row + x, 8), word == 0 || (solid_fill && word == UINT64_MAX))) {
                if (word)
                    for (int k = 0; k < 8; ++k) memcpy(line + (size_t)(x + k) * 4, opaque, 4);
                x += 8;
            }
            if (x >= xhi) break;
            const unsigned char c = row[x];
            if (c == 0) continue;
            const unsigned char in_clip = clip_row ? clip_row[clip_x + (size_t)(x - xlo)] : 255;
            const double a = in_clip == 255 ? unclipped[c] : (double)c / 255.0 * ((double)in_clip / 255.0) * fill_alpha;
            if (a <= 0.0) continue;
            unsigned char *px = line + (size_t)x * 4;
            if (a >= 1.0) {
                px[0] = r;
                px[1] = g;
                px[2] = b;
                continue;
            }
            px[0] = (unsigned char)(px[0] + ((double)r - px[0]) * a + 0.5);
            px[1] = (unsigned char)(px[1] + ((double)g - px[1]) * a + 0.5);
            px[2] = (unsigned char)(px[2] + ((double)b - px[2]) * a + 0.5);
            // px[3] (alpha channel) left at 255 -- canvas is always opaque,
            // matching pdf_doc.h's RenderPage contract.
        }
    }
}

// Composites a single glyph's small coverage bitmap (from
// pdf_font_glyph_bitmap) onto the canvas at device-pixel
// offset (origin_x+xoff, origin_y+yoff) -- a glyph bitmap is tiny
// relative to the page, so this walks just its own w*h pixels rather
// than the whole canvas the way composite_coverage does for a full-page
// path fill.
static void composite_glyph_bitmap(PdfCanvas *canvas, const unsigned char *bitmap, int gw, int gh, double origin_x,
                                   double origin_y, int xoff, int yoff, const ClipMask *clip, const float rgb[3],
                                   float alpha) {
    unsigned char r = (unsigned char)(clamp_f(rgb[0], 0.0f, 1.0f) * 255.0f + 0.5f);
    unsigned char g = (unsigned char)(clamp_f(rgb[1], 0.0f, 1.0f) * 255.0f + 0.5f);
    unsigned char b = (unsigned char)(clamp_f(rgb[2], 0.0f, 1.0f) * 255.0f + 0.5f);
    // Floor, not round: the glyph was rasterized with its sub-pixel
    // offset already applied (see ShowText), so the whole-pixel part is
    // all that is left to place. Rounding here would add the half-pixel
    // displacement back.
    int base_x = (int)((unsigned)to_int(floor(origin_x)) + (unsigned)xoff);
    int base_y = (int)((unsigned)to_int(floor(origin_y)) + (unsigned)yoff);
    for (int y = 0; y < gh; ++y) {
        int py = (int)((unsigned)base_y + (unsigned)y);
        if (py < 0 || py >= canvas->height) continue;
        for (int x = 0; x < gw; ++x) {
            int px_x = (int)((unsigned)base_x + (unsigned)x);
            if (px_x < 0 || px_x >= canvas->width) continue;
            double cov = (double)bitmap[(size_t)y * (size_t)gw + (size_t)x] / 255.0;
            if (cov <= 0.0) continue;
            size_t cpx = (size_t)py * (size_t)canvas->width + (size_t)px_x;
            cov *= clip_factor(clip, px_x, py);
            double a = cov * (double)clamp_f(alpha, 0.0f, 1.0f);
            if (a <= 0.0) continue;
            unsigned char *dst = &canvas->rgba[cpx * 4];
            dst[0] = (unsigned char)(dst[0] + ((double)r - dst[0]) * a + 0.5);
            dst[1] = (unsigned char)(dst[1] + ((double)g - dst[1]) * a + 0.5);
            dst[2] = (unsigned char)(dst[2] + ((double)b - dst[2]) * a + 0.5);
        }
    }
}

static Coverage rasterize_fill(const SubPathArray *path, int width, int height, RasterFillRule rule) {
    RasterEdges edges = {NULL, 0, 0};
    for (size_t s = 0; s < path->len; ++s) {
        const SubPath *sp = &path->items[s];
        if (sp->points.len < 2) continue;
        const DPoint *pts = sp->points.items;
        for (size_t i = 0; i + 1 < sp->points.len; ++i) {
            raster_add_line(&edges, (float)pts[i].x, (float)pts[i].y, (float)pts[i + 1].x, (float)pts[i + 1].y);
        }
        // Fill always implicitly closes every subpath, regardless of
        // whether 'h' was used (spec 8.5.3.1).
        const DPoint *first = &pts[0];
        const DPoint *last = &pts[sp->points.len - 1];
        raster_add_line(&edges, (float)last->x, (float)last->y, (float)first->x, (float)first->y);
    }
    Coverage cov = rasterize_edges(&edges, width, height, rule);
    array_free(&edges);
    return cov;
}

static void add_quad_clockwise(RasterEdges *edges, DPoint a, DPoint b, DPoint c, DPoint d) {
    raster_add_line(edges, (float)a.x, (float)a.y, (float)b.x, (float)b.y);
    raster_add_line(edges, (float)b.x, (float)b.y, (float)c.x, (float)c.y);
    raster_add_line(edges, (float)c.x, (float)c.y, (float)d.x, (float)d.y);
    raster_add_line(edges, (float)d.x, (float)d.y, (float)a.x, (float)a.y);
}

// Basic stroke: each segment becomes a rectangle of the given device-
// space half-width, no miter joins/round caps/dash patterns (Scoping
// decision 6) -- overlapping per-segment quads at each join are simply
// unioned via nonzero fill (consistently-wound quads mean overlaps just
// accumulate winding > 1, still "inside", no seam/gap artifacts).
static Coverage rasterize_stroke(const SubPathArray *path, double half_width, int width, int height) {
    RasterEdges edges = {NULL, 0, 0};
    for (size_t s = 0; s < path->len; ++s) {
        const SubPath *sp = &path->items[s];
        size_t n = sp->points.len;
        if (n < 2) continue;
        size_t segments = sp->closed ? n : n - 1;
        for (size_t i = 0; i < segments; ++i) {
            const DPoint *p0 = &sp->points.items[i];
            const DPoint *p1 = &sp->points.items[(i + 1) % n];
            double dx = p1->x - p0->x, dy = p1->y - p0->y;
            double len = sqrt(dx * dx + dy * dy);
            if (len < 1e-9) continue;
            double nx = -dy / len * half_width, ny = dx / len * half_width;
            add_quad_clockwise(&edges, dpoint(p0->x + nx, p0->y + ny), dpoint(p1->x + nx, p1->y + ny),
                               dpoint(p1->x - nx, p1->y - ny), dpoint(p0->x - nx, p0->y - ny));
        }
    }
    Coverage cov = rasterize_edges(&edges, width, height, RASTER_FILL_NONZERO);
    array_free(&edges);
    return cov;
}

// Splits `path` into the "on" pieces of a dash pattern (device-space
// lengths, already scaled from user space), each one an open subpath --
// rasterize_stroke then strokes them like any other. The pattern restarts
// at `phase` for every subpath (spec 8.4.3.6); a closed subpath's closing
// segment is dashed too. A degenerate pattern (all zero / negative)
// leaves the path solid.
static void dash_path(const SubPathArray *path, const DoubleArray *dash, double phase, SubPathArray *out) {
    double total = 0;
    for (size_t i = 0; i < dash->len; ++i) {
        double d = dash->items[i];
        if (d < 0) goto solid;
        total += d;
    }
    if (dash->len == 0 || total <= 1e-9) goto solid;
    for (size_t s = 0; s < path->len; ++s) {
        const SubPath *sp = &path->items[s];
        size_t n = sp->points.len;
        if (n < 2) continue;
        // Position within the pattern: index `di`, `left` length remaining in it.
        size_t di = 0;
        double left = dash->items[0];
        double ph = fmod(max_d(0.0, phase), total);
        while (ph > 0) {
            if (ph >= left) {
                ph -= left;
                di = (di + 1) % dash->len;
                left = dash->items[di];
            } else {
                left -= ph;
                ph = 0;
            }
        }
        bool on = di % 2 == 0;
        SubPath cur = {{NULL, 0, 0}, false};
        if (on) array_push(&cur.points, sp->points.items[0]);
        size_t segments = sp->closed ? n : n - 1;
        for (size_t i = 0; i < segments; ++i) {
            DPoint a = sp->points.items[i];
            const DPoint b = sp->points.items[(i + 1) % n];
            double seg = hypot(b.x - a.x, b.y - a.y);
            while (seg > 1e-12) {
                double step = min_d(seg, left);
                double t = step / seg;
                DPoint p = dpoint(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t);
                if (on) array_push(&cur.points, p);
                a = p;
                seg -= step;
                left -= step;
                if (left <= 1e-12) {
                    // Dash boundary: close out an "on" piece, start the next.
                    if (on && cur.points.len >= 2) {
                        array_push(out, cur);
                    } else {
                        array_free(&cur.points);
                    }
                    cur.points.items = NULL;
                    cur.points.len = cur.points.cap = 0;
                    cur.closed = false;
                    di = (di + 1) % dash->len;
                    left = dash->items[di];
                    on = di % 2 == 0;
                    if (on) array_push(&cur.points, a);
                }
            }
        }
        if (on && cur.points.len >= 2) {
            array_push(out, cur);
        } else {
            array_free(&cur.points);
        }
    }
    return;
solid:
    // A degenerate pattern: the path itself, copied.
    for (size_t s = 0; s < path->len; ++s) {
        SubPath cp = {{NULL, 0, 0}, path->items[s].closed};
        for (size_t i = 0; i < path->items[s].points.len; ++i) array_push(&cp.points, path->items[s].points.items[i]);
        array_push(out, cp);
    }
}

static double ctm_scale(const PdfMat *m) { return sqrt(fabs(m->a * m->d - m->b * m->c)); }

static ClipMask *clip_from(Coverage cov) {
    ClipMask *clip = (ClipMask *)xmalloc(sizeof *clip);
    clip->refs = 1;
    clip->cov = cov;
    return clip;
}

// The clip after intersecting `existing` with a new clip path's coverage:
// the overlap of the two rectangles (possibly empty = everything clipped).
// Takes ownership of `fresh`; returns a new reference.
static ClipMask *intersect_mask(const ClipMask *existing, Coverage fresh) {
    if (!existing) return clip_from(fresh);
    const Coverage *ex = &existing->cov;
    Coverage out;
    out.x0 = max_i(ex->x0, fresh.x0);
    out.y0 = max_i(ex->y0, fresh.y0);
    out.w = max_i(0, min_i(ex->x0 + ex->w, fresh.x0 + fresh.w) - out.x0);
    out.h = max_i(0, min_i(ex->y0 + ex->h, fresh.y0 + fresh.h) - out.y0);
    if (out.w == 0 || out.h == 0) out.w = out.h = 0;
    out.data = (unsigned char *)xmalloc((size_t)out.w * (size_t)out.h + 1);
    for (int y = 0; y < out.h; ++y) {
        for (int x = 0; x < out.w; ++x) {
            int a = ex->data[(size_t)(out.y0 + y - ex->y0) * (size_t)ex->w + (size_t)(out.x0 + x - ex->x0)];
            int b = fresh.data[(size_t)(out.y0 + y - fresh.y0) * (size_t)fresh.w + (size_t)(out.x0 + x - fresh.x0)];
            out.data[(size_t)y * (size_t)out.w + (size_t)x] = (unsigned char)(a * b / 255);
        }
    }
    coverage_free(&fresh);
    return clip_from(out);
}

// -- Images ----------------------------------------------------------------
// PDFIUM_REMOVAL_PLAN.md Phase 8. An image XObject (or inline image)
// occupies the unit square [0,1]x[0,1] in the current user space (spec
// 8.9.5.1), sampled at Width x Height with row 0 at the TOP (image
// space is y-down, unlike PDF user space). Composited via inverse
// mapping: for each device pixel in the image's device-space bounding
// box, invert the CTM to find its (u,v) position in the unit square and
// nearest-neighbor-sample the source -- simpler and more robust for
// arbitrary rotated/skewed placements than forward-mapping, matching
// this codebase's general "correctness over resampling-quality tricks"
// convention (e.g. the JPEG codec's own nearest/box chroma upsampling
// choice).

static bool invert_mat(const PdfMat *m, PdfMat *out) {
    double det = m->a * m->d - m->b * m->c;
    if (fabs(det) < 1e-12) return false;
    double inv_det = 1.0 / det;
    out->a = m->d * inv_det;
    out->b = -m->b * inv_det;
    out->c = -m->c * inv_det;
    out->d = m->a * inv_det;
    out->e = -(m->e * out->a + m->f * out->c);
    out->f = -(m->e * out->b + m->f * out->d);
    return true;
}

typedef struct DecodedImage {
    int width, height;
    unsigned char *rgba;  // width*height*4, straight alpha
    bool is_mask;         // true: rgb unused, colorized with the current fill color at draw time
    // /Interpolate (spec 8.9.5.1, Table 89), default false: whether the
    // producer wants the image smoothed when it is drawn larger than its
    // own sample grid. Honoured only for magnification -- minification
    // is averaged regardless, since that is anti-aliasing rather than
    // interpolation and no viewer leaves it off.
    bool interpolate;
} DecodedImage;

static void decoded_image_free(DecodedImage *img) {
    free(img->rgba);
    img->rgba = NULL;
}

// The most pixels an image may claim: a /Width and /Height from hostile
// (or corrupted) content can ask for terabytes, which is an allocation
// failure, not an image. 2^28 pixels is a 16384x16384 scan.
#define MAX_IMAGE_PIXELS ((size_t)1 << 28)

// Full-name-or-abbreviated key lookup -- inline images (BI/ID/EI) use
// abbreviated keys (spec Table 93); regular Image XObjects always use
// full names. Sharing one decode path for both means checking both
// spellings everywhere rather than normalizing keys up front.
static const PdfObj *find_key(const PdfObj *dict, const char *full, const char *abbrev) {
    const PdfObj *v = pdf_obj_find(dict, full);
    if (v) return v;
    return abbrev ? pdf_obj_find(dict, abbrev) : NULL;
}

// A shift as x86 performs it: the count taken modulo 32 (C leaves a
// count of 32 or more, or a negative one, undefined; absurd
// /BitsPerComponent values reach these).
static unsigned shl_u(unsigned v, int n) { return v << (n & 31); }
static int shr_i(int v, int n) { return v >> (n & 31); }

// Reads a `bpc`-wide sample (MSB-first, spec 8.9.5.2) at the given
// 0-based sample index within one image row's raw bytes.
static unsigned read_sample(const unsigned char *row, int bpc, int sample_index) {
    if (bpc == 8) return row[sample_index];
    if (bpc == 16) return row[sample_index * 2];  // high byte only, matches this codebase's own 16-bit truncation convention (png_codec.c)
    long bit_off = (long)sample_index * bpc;
    long byte_off = bit_off / 8;
    int shift = 8 - bpc - (int)(bit_off % 8);
    unsigned mask = shl_u(1u, bpc) - 1u;
    return (unsigned)shr_i(row[byte_off], shift) & mask;
}

// Decodes a generic (non-DCT) image's raw sample bytes into RGBA8,
// honoring /Decode (or inline's /D) and /ImageMask (or /IM). `cs` is
// pre-resolved by the caller (Null/unused for an ImageMask).
static DecodedImage unpack_samples(StrView samples, int width, int height, int bpc, int n_comps,
                                   const ColorSpaceInfo *cs, bool is_indexed, bool is_mask, const PdfObj *decode_arr) {
    DecodedImage img;
    img.width = max_i(width, 0);
    img.height = max_i(height, 0);
    img.is_mask = is_mask;
    img.interpolate = false;
    if ((size_t)img.width * (size_t)img.height > MAX_IMAGE_PIXELS) img.width = img.height = 0;
    img.rgba = (unsigned char *)xcalloc((size_t)img.width * (size_t)img.height * 4 + 1, 1);
    if (img.width == 0 || img.height == 0 || bpc <= 0) return img;

    int actual_n = is_mask ? 1 : n_comps;
    size_t row_bytes = ((size_t)width * (size_t)actual_n * (size_t)bpc + 7) / 8;
    if (samples.len < row_bytes * (size_t)height) {
        // Truncated/short sample data: tolerate, decode whatever rows fit
        // (matches this codebase's "skip bad content" convention) rather
        // than refusing the whole image.
        height = (int)(samples.len / (row_bytes > 1 ? row_bytes : 1));
    }

    double dmax_default = is_indexed ? (double)(shl_u(1u, bpc) - 1u) : 1.0;
    double *dmin = (double *)xmalloc((size_t)actual_n * sizeof(double) + 1);
    double *dmax = (double *)xmalloc((size_t)actual_n * sizeof(double) + 1);
    double *comps = (double *)xmalloc((size_t)actual_n * sizeof(double) + 1);
    for (int i = 0; i < actual_n; ++i) {
        dmin[i] = 0.0;
        dmax[i] = dmax_default;
    }
    if (decode_arr && pdf_obj_is_array(decode_arr) && decode_arr->array_val.len == (size_t)actual_n * 2) {
        for (int i = 0; i < actual_n; ++i) {
            dmin[i] = pdf_obj_as_double(&decode_arr->array_val.items[(size_t)i * 2], 0.0);
            dmax[i] = pdf_obj_as_double(&decode_arr->array_val.items[(size_t)i * 2 + 1], 0.0);
        }
    }
    double max_sample = (double)(shl_u(1u, bpc) - 1u);

    const unsigned char *base = (const unsigned char *)samples.ptr;
    for (int y = 0; y < img.height && y < height; ++y) {
        const unsigned char *row = base + (size_t)y * row_bytes;
        for (int x = 0; x < width; ++x) {
            for (int c = 0; c < actual_n; ++c) {
                unsigned raw = read_sample(row, bpc, x * actual_n + c);
                double norm = max_sample > 0 ? (double)raw / max_sample : 0.0;
                comps[c] = dmin[c] + norm * (dmax[c] - dmin[c]);
            }
            size_t idx = ((size_t)y * (size_t)width + (size_t)x) * 4;
            if (is_mask) {
                // Default Decode [0 1]: sample 0 -> paint (opaque), 1 -> don't (spec 8.9.6.2).
                bool paint = comps[0] < 0.5;
                img.rgba[idx + 3] = paint ? 255 : 0;
            } else {
                float rgb[3];
                apply_color(cs, comps, (size_t)actual_n, rgb);
                img.rgba[idx + 0] = (unsigned char)(clamp_f(rgb[0], 0.0f, 1.0f) * 255.0f + 0.5f);
                img.rgba[idx + 1] = (unsigned char)(clamp_f(rgb[1], 0.0f, 1.0f) * 255.0f + 0.5f);
                img.rgba[idx + 2] = (unsigned char)(clamp_f(rgb[2], 0.0f, 1.0f) * 255.0f + 0.5f);
                img.rgba[idx + 3] = 255;
            }
        }
    }
    free(dmin);
    free(dmax);
    free(comps);
    return img;
}

// Decodes an /SMask (always DeviceGray, no /ColorSpace needed) into a
// standalone width/height + gray buffer for alpha lookup, independent
// of the base image's own dimensions (spec allows them to differ).
typedef struct SMaskAlpha {
    int width, height;
    unsigned char *gray;
} SMaskAlpha;

static bool decode_smask(const unsigned char *doc_data, size_t doc_len, const PdfXref *table, const PdfObj *smask_ref,
                         SMaskAlpha *out) {
    if (!pdf_obj_is_reference(smask_ref)) return false;
    PdfObj dict = PDF_OBJ_INIT;
    Str raw = STR_INIT, decoded = STR_INIT;
    bool ok = false;
    if (!pdf_xref_resolve_stream(doc_data, doc_len, table, smask_ref->ref_val.num, smask_ref->ref_val.gen, &dict, &raw))
        goto done;
    if (!pdffilter_decode_stream(str_view(&raw), &dict, &decoded)) goto done;
    const PdfObj *v = find_key(&dict, "Width", NULL);
    int width = (int)(v ? pdf_obj_as_int(v, 0) : 0);
    v = find_key(&dict, "Height", NULL);
    int height = (int)(v ? pdf_obj_as_int(v, 0) : 0);
    v = find_key(&dict, "BitsPerComponent", NULL);
    int bpc = (int)(v ? pdf_obj_as_int(v, 0) : 8);
    ColorSpaceInfo gray_cs = cs_make(CS_DEVICE_GRAY, 1);
    DecodedImage unpacked =
        unpack_samples(str_view(&decoded), width, height, bpc, 1, &gray_cs, false, false, pdf_obj_find(&dict, "Decode"));
    out->width = unpacked.width;
    out->height = unpacked.height;
    size_t n = (size_t)out->width * (size_t)out->height;
    out->gray = (unsigned char *)xmalloc(n + 1);
    for (size_t i = 0; i < n; ++i) out->gray[i] = unpacked.rgba[i * 4 + 0];
    decoded_image_free(&unpacked);
    ok = true;
done:
    pdf_obj_free(&dict);
    str_free(&raw);
    str_free(&decoded);
    return ok;
}

static bool is_device_cs_name(StrView n) {
    return sv_eq_cstr(n, "DeviceGray") || sv_eq_cstr(n, "DeviceRGB") || sv_eq_cstr(n, "DeviceCMYK") ||
           sv_eq_cstr(n, "G") || sv_eq_cstr(n, "RGB") || sv_eq_cstr(n, "CMYK");
}

// An image dict's /ColorSpace, resolved through the page's
// /Resources /ColorSpace when it's a named (non-device) space.
static ColorSpaceInfo image_color_space(const PdfObj *dict, const PdfObj *resources, const unsigned char *doc_data,
                                        size_t doc_len, const PdfXref *table) {
    const PdfObj *cs_obj = find_key(dict, "ColorSpace", "CS");
    if (!cs_obj) return cs_make(CS_DEVICE_GRAY, 1);
    PdfObj resolved_cs = PDF_OBJ_INIT;
    pdf_obj_copy(&resolved_cs, cs_obj);
    if (pdf_obj_is_name(cs_obj)) {
        StrView n = str_view(&cs_obj->str_val);
        if (!is_device_cs_name(n)) {
            const PdfObj *cs_dict = pdf_obj_is_dict(resources) ? pdf_obj_find(resources, "ColorSpace") : NULL;
            if (cs_dict) {
                PdfObj rd = PDF_OBJ_INIT;
                deref(doc_data, doc_len, table, cs_dict, &rd);
                const PdfObj *found = pdf_obj_find_sv(&rd, n);
                if (found) pdf_obj_copy(&resolved_cs, found);
                pdf_obj_free(&rd);
            }
        }
    }
    ColorSpaceInfo out = build_color_space_info(doc_data, doc_len, table, &resolved_cs, 0);
    pdf_obj_free(&resolved_cs);
    return out;
}

static bool is_dct_name(StrView n) { return sv_eq_cstr(n, "DCTDecode") || sv_eq_cstr(n, "DCT"); }

// Top-level image decode: dispatches DCTDecode straight to jpeg_decode
// (spec 7.4.8: never combined with another filter), else runs the
// generic filter chain and unpacks samples. CCITTFaxDecode goes through
// that generic chain like any other byte-producing filter (see
// pdf_filters.h's own note on why it isn't beside it the way DCTDecode
// is). Bakes /SMask alpha into the result (nearest-neighbor-resampled
// to the base image's own dimensions, since the two can differ).
// Returns false for a filter pdffilter_decode_stream still refuses
// (JBIG2Decode/JPXDecode -- Scoping decision 4's remaining
// scanned-image non-goal): the image is simply skipped, matching
// RenderPage's "skip bad content" contract.
static bool decode_image_dict(const PdfObj *dict, StrView raw, const PdfObj *resources, const unsigned char *doc_data,
                              size_t doc_len, const PdfXref *table, DecodedImage *out) {
    const PdfObj *interp = find_key(dict, "Interpolate", "I");
    if (interp) out->interpolate = interp->type == PDF_BOOL && interp->bool_val;
    bool is_mask = false;
    const PdfObj *im = find_key(dict, "ImageMask", "IM");
    if (im) is_mask = im->bool_val && im->type == PDF_BOOL;
    const PdfObj *v = find_key(dict, "Width", "W");
    int width = (int)(v ? pdf_obj_as_int(v, 0) : 0);
    v = find_key(dict, "Height", "H");
    int height = (int)(v ? pdf_obj_as_int(v, 0) : 0);
    if (width <= 0 || height <= 0) return false;

    const PdfObj *filter = find_key(dict, "Filter", "F");
    bool is_dct = false;
    if (filter) {
        if (pdf_obj_is_name(filter) && is_dct_name(str_view(&filter->str_val))) is_dct = true;
        if (pdf_obj_is_array(filter)) {
            for (size_t i = 0; i < filter->array_val.len; ++i) {
                if (is_dct_name(pdf_obj_as_sv(&filter->array_val.items[i], SV_LIT("")))) is_dct = true;
            }
        }
    }

    if (is_dct) {
        Str rgba_buf = STR_INIT;
        int jw = 0, jh = 0;
        if (!pdffilter_dct_decode(raw, &rgba_buf, &jw, &jh)) {
            str_free(&rgba_buf);
            return false;
        }
        decoded_image_free(out);
        out->width = jw;
        out->height = jh;
        out->is_mask = false;
        out->rgba = (unsigned char *)str_take(&rgba_buf);
        size_t rgba_len = (size_t)jw * (size_t)jh * 4;
        // The JPEG decoder yields plain gray/RGB; a /Decode [1 0 ...] and a
        // Separation/DeviceN space (samples are ink *amounts*: 1 = full
        // ink, i.e. dark -- same 1 - tint approximation as ColorToRgb) each
        // invert that, e.g. a /Separation /Black figure drawn as a negative
        // before this.
        ColorSpaceInfo ics = image_color_space(dict, resources, doc_data, doc_len, table);
        bool invert = ics.kind == CS_SEPARATION;
        cs_release(&ics);
        const PdfObj *decode = find_key(dict, "Decode", "D");
        if (decode) {
            if (pdf_obj_is_array(decode) && decode->array_val.len >= 2 &&
                pdf_obj_as_double(&decode->array_val.items[0], 0) > pdf_obj_as_double(&decode->array_val.items[1], 0)) {
                invert = !invert;
            }
        }
        if (invert) {
            for (size_t i = 0; i + 3 < rgba_len; i += 4) {
                for (size_t c = 0; c < 3; ++c) out->rgba[i + c] = (unsigned char)(255 - out->rgba[i + c]);
            }
        }
    } else {
        Str decoded = STR_INIT;
        if (!pdffilter_decode_stream(raw, dict, &decoded)) {  // JBIG2/JPX: skip, Scoping decision 4
            str_free(&decoded);
            return false;
        }
        v = find_key(dict, "BitsPerComponent", "BPC");
        int bpc = is_mask ? 1 : (int)(v ? pdf_obj_as_int(v, 0) : 8);
        ColorSpaceInfo cs = cs_make(CS_DEVICE_GRAY, 1);
        bool is_indexed = false;
        if (!is_mask) {
            cs = image_color_space(dict, resources, doc_data, doc_len, table);
            is_indexed = cs.kind == CS_INDEXED;
        }
        int n_comps = is_mask ? 1 : cs.n;
        decoded_image_free(out);
        // (A fresh image: this drops the /Interpolate read above, as the
        // C++ assignment of UnpackSamples' result did -- so it only ever
        // reaches DCT images.)
        *out = unpack_samples(str_view(&decoded), width, height, bpc, n_comps, &cs, is_indexed, is_mask,
                              find_key(dict, "Decode", "D"));
        cs_release(&cs);
        str_free(&decoded);
    }

    if (!is_mask) {
        const PdfObj *smask_ref = pdf_obj_find(dict, "SMask");
        if (smask_ref) {
            SMaskAlpha smask = {0, 0, NULL};
            if (decode_smask(doc_data, doc_len, table, smask_ref, &smask) && smask.width > 0 && smask.height > 0) {
                for (int y = 0; y < out->height; ++y) {
                    int sy = (int)((long long)smask.height * y / out->height);
                    for (int x = 0; x < out->width; ++x) {
                        int sx = (int)((long long)smask.width * x / out->width);
                        size_t didx = ((size_t)y * (size_t)out->width + (size_t)x) * 4;
                        out->rgba[didx + 3] = smask.gray[(size_t)sy * (size_t)smask.width + (size_t)sx];
                    }
                }
            }
            free(smask.gray);
        }
    }
    return true;
}

// One filtered sample of `img` at unit-square position (u, v), given how
// much of the source one device pixel covers (`fu`, `fv`, in texels).
//
// Nearest-neighbour was the original choice, and it aliases badly under
// *minification* -- which is what a scanned page is, 2500-odd source
// pixels landing on a 1200-pixel-wide render. One texel in four or more
// was being read and the rest discarded, so thin strokes broke up and
// bitonal scans came out speckled. Bilinear would not fix that either:
// it still reads at most four texels however many a pixel covers, so
// minification has to be a box average over the real footprint.
//
// Magnification is left alone unless the producer asked for smoothing
// via /Interpolate, which defaults to false (spec 8.9.5.1) -- blurring
// a deliberately blocky image, or the hard edge of a stencil mask, is
// not an improvement.
//
// Written against the alpha channel as well as the colour, which is what
// makes it smooth an ImageMask -- a scanned bitonal page, and the bitmap
// glyphs of a Type 3 font, are ImageMasks, and they are the case where
// nearest-neighbour is most visible.
static void sample_image(const DecodedImage *img, double u, double v, double fu, double fv, unsigned char out[4]) {
    const double cx = u * img->width;
    const double cy = (1.0 - v) * img->height;  // image space is y-down
    const double hx = max_d(0.5, fabs(fu) * 0.5);
    const double hy = max_d(0.5, fabs(fv) * 0.5);

    if (hx <= 0.5 && hy <= 0.5) {
        if (!img->interpolate) {
            // Magnifying an image whose producer did not ask for
            // interpolation: spec 8.9.5.1 says do not smooth it, and
            // /Interpolate defaults to false. Blurring here would also
            // soften the deliberately hard edges of an ImageMask used
            // as a stencil.
            const int col = clamp_i(to_int(cx), 0, img->width - 1);
            const int row = clamp_i(to_int(cy), 0, img->height - 1);
            const size_t idx = ((size_t)row * (size_t)img->width + (size_t)col) * 4;
            for (int c = 0; c < 4; ++c) out[c] = img->rgba[idx + (size_t)c];
            return;
        }
        // Magnifying with /Interpolate true: bilinear between the four
        // texels around the sample point. Texel centres sit at +0.5,
        // hence the shift.
        const double sx = cx - 0.5, sy = cy - 0.5;
        const int x0 = to_int(floor(sx)), y0 = to_int(floor(sy));
        const double tx = sx - (double)x0, ty = sy - (double)y0;
        const int xa = clamp_i(x0, 0, img->width - 1), xb = clamp_i((int)((unsigned)x0 + 1u), 0, img->width - 1);
        const int ya = clamp_i(y0, 0, img->height - 1), yb = clamp_i((int)((unsigned)y0 + 1u), 0, img->height - 1);
        const size_t i00 = ((size_t)ya * (size_t)img->width + (size_t)xa) * 4;
        const size_t i10 = ((size_t)ya * (size_t)img->width + (size_t)xb) * 4;
        const size_t i01 = ((size_t)yb * (size_t)img->width + (size_t)xa) * 4;
        const size_t i11 = ((size_t)yb * (size_t)img->width + (size_t)xb) * 4;
        for (int c = 0; c < 4; ++c) {
            const double top =
                (double)img->rgba[i00 + (size_t)c] * (1.0 - tx) + (double)img->rgba[i10 + (size_t)c] * tx;
            const double bot =
                (double)img->rgba[i01 + (size_t)c] * (1.0 - tx) + (double)img->rgba[i11 + (size_t)c] * tx;
            out[c] = (unsigned char)(clamp_d(top * (1.0 - ty) + bot * ty, 0.0, 255.0) + 0.5);
        }
        return;
    }

    // Minifying: average the texels this device pixel actually covers.
    // Capped per axis so a figure scaled down to nothing cannot walk the
    // whole source for one pixel -- past that the skipped texels change
    // the average by less than a level.
    const int kMaxTaps = 8;
    int ix0 = to_int(floor(cx - hx)), ix1 = to_int(ceil(cx + hx));
    int iy0 = to_int(floor(cy - hy)), iy1 = to_int(ceil(cy + hy));
    ix0 = clamp_i(ix0, 0, img->width - 1);
    ix1 = clamp_i(ix1, ix0 + 1, img->width);
    iy0 = clamp_i(iy0, 0, img->height - 1);
    iy1 = clamp_i(iy1, iy0 + 1, img->height);
    const int step_x = max_i(1, (ix1 - ix0 + kMaxTaps - 1) / kMaxTaps);
    const int step_y = max_i(1, (iy1 - iy0 + kMaxTaps - 1) / kMaxTaps);
    // Integers, not doubles: the samples are bytes and the counts are
    // small, so this cannot overflow a 32-bit accumulator for any
    // footprint this loop will take (8x8 taps x 255). A stencil's colour
    // comes from the fill colour rather than the image, so only its
    // alpha is averaged -- there is nothing in the other three channels
    // to average.
    //
    // Measured cost of the filtering as a whole, on the fixture built
    // for it (a full-page 2400x3000 stencil, tools/pdf_make_scan.py):
    // 108ms to draw with point sampling against 143ms with this, three
    // runs each. Most of that 108ms is decoding 7.2M source pixels, not
    // sampling them. The +32% buys 39% less error against poppler on
    // that fixture and 16-32% on the pages of a real 4205x6000 CCITT
    // scan; on a page of text rather than an image it is unmeasurable.
    // The cap below never binds at a scan's own ratio -- 4 and 8 taps
    // per axis time identically -- it is only there so a figure scaled
    // down to nothing cannot walk the whole source for one pixel.
    unsigned int acc_a = 0, acc_r = 0, acc_g = 0, acc_b = 0;
    unsigned int n = 0;
    for (int y = iy0; y < iy1; y += step_y) {
        const size_t row = (size_t)y * (size_t)img->width;
        for (int x = ix0; x < ix1; x += step_x) {
            const unsigned char *t = &img->rgba[(row + (size_t)x) * 4];
            acc_a += t[3];
            if (!img->is_mask) {
                acc_r += t[0];
                acc_g += t[1];
                acc_b += t[2];
            }
            ++n;
        }
    }
    if (n == 0) n = 1;
    out[3] = (unsigned char)((acc_a + n / 2) / n);
    if (img->is_mask) {
        out[0] = out[1] = out[2] = 0;  // unused; draw_image substitutes the fill colour
    } else {
        out[0] = (unsigned char)((acc_r + n / 2) / n);
        out[1] = (unsigned char)((acc_g + n / 2) / n);
        out[2] = (unsigned char)((acc_b + n / 2) / n);
    }
}

// Composites `img` onto `canvas` as if it fills the unit square under
// `ctm`, via inverse-mapping + filtered sampling (see sample_image). `mask_rgb` colors an ImageMask's opaque
// texels (spec: painted with the current fill color); ignored for a
// real image.
static void draw_image(PdfCanvas *canvas, const DecodedImage *img, const PdfMat *ctm, const ClipMask *clip,
                       const float mask_rgb[3], float alpha) {
    if (img->width <= 0 || img->height <= 0) return;
    PdfMat inv;
    if (!invert_mat(ctm, &inv)) return;

    double corners_x[4], corners_y[4];
    pdf_mat_transform(ctm, 0, 0, &corners_x[0], &corners_y[0]);
    pdf_mat_transform(ctm, 1, 0, &corners_x[1], &corners_y[1]);
    pdf_mat_transform(ctm, 1, 1, &corners_x[2], &corners_y[2]);
    pdf_mat_transform(ctm, 0, 1, &corners_x[3], &corners_y[3]);
    double min_x = corners_x[0], max_x = corners_x[0], min_y = corners_y[0], max_y = corners_y[0];
    for (int k = 1; k < 4; ++k) {
        min_x = min_d(min_x, corners_x[k]);
        max_x = max_d(max_x, corners_x[k]);
        min_y = min_d(min_y, corners_y[k]);
        max_y = max_d(max_y, corners_y[k]);
    }
    int x0 = max_i(0, to_int(floor(min_x)));
    int y0 = max_i(0, to_int(floor(min_y)));
    int x1 = min_i(canvas->width, to_int(ceil(max_x)));
    int y1 = min_i(canvas->height, to_int(ceil(max_y)));

    // One device pixel's footprint in source texels. The inverse maps
    // device space to the unit square, so its linear part gives how far
    // u and v move per pixel; scaling by the source dimensions turns
    // that into texels. Both axes of the step are counted, so a rotated
    // or skewed placement gets a footprint rather than just its
    // axis-aligned part.
    const double texels_per_px_u = hypot(inv.a, inv.c) * (double)img->width;
    const double texels_per_px_v = hypot(inv.b, inv.d) * (double)img->height;

    for (int py = y0; py < y1; ++py) {
        for (int px = x0; px < x1; ++px) {
            double u, v;
            pdf_mat_transform(&inv, (double)px + 0.5, (double)py + 0.5, &u, &v);
            if (u < 0 || u >= 1 || v < 0 || v >= 1) continue;
            unsigned char sample[4];
            sample_image(img, u, v, texels_per_px_u, texels_per_px_v, sample);
            double src_alpha = (double)sample[3] / 255.0;
            if (src_alpha <= 0) continue;
            size_t cpx = (size_t)py * (size_t)canvas->width + (size_t)px;
            double a = src_alpha * (double)clamp_f(alpha, 0.0f, 1.0f);
            a *= clip_factor(clip, px, py);
            if (a <= 0) continue;
            unsigned char r, g, b;
            if (img->is_mask) {
                r = (unsigned char)(clamp_f(mask_rgb[0], 0.0f, 1.0f) * 255.0f + 0.5f);
                g = (unsigned char)(clamp_f(mask_rgb[1], 0.0f, 1.0f) * 255.0f + 0.5f);
                b = (unsigned char)(clamp_f(mask_rgb[2], 0.0f, 1.0f) * 255.0f + 0.5f);
            } else {
                r = sample[0];
                g = sample[1];
                b = sample[2];
            }
            unsigned char *dst = &canvas->rgba[cpx * 4];
            dst[0] = (unsigned char)(dst[0] + ((double)r - dst[0]) * a + 0.5);
            dst[1] = (unsigned char)(dst[1] + ((double)g - dst[1]) * a + 0.5);
            dst[2] = (unsigned char)(dst[2] + ((double)b - dst[2]) * a + 0.5);
        }
    }
}

// -- RenderCache -----------------------------------------------------------

// Rough budget for cached glyph bitmaps. A glyph at a normal reading
// scale is a few hundred bytes and one page has on the order of a
// hundred distinct (code, matrix) pairs, so this holds many pages'
// worth at several scales; past it the whole glyph map is dropped
// rather than evicted one by one, which keeps the bookkeeping to a
// counter and costs one re-raster of the pages still on screen.
#define GLYPH_CACHE_BUDGET ((size_t)48 * 1024 * 1024)

// One rasterized glyph: coverage bitmap plus the offsets
// composite_glyph_bitmap needs. Shared (reference-counted, since a cache
// clear on another thread must not pull it out from under a render), so
// callers must not write to it.
typedef struct CachedGlyph {
    AtomicInt refs;
    int w, h, xoff, yoff;
    unsigned char *bitmap;
} CachedGlyph;

static CachedGlyph *glyph_retain(CachedGlyph *g) {
    if (g) atomic_int_add(&g->refs, 1);
    return g;
}

static void glyph_release(CachedGlyph *g) {
    if (g && atomic_int_add(&g->refs, -1) == 1) {
        free(g->bitmap);
        free(g);
    }
}

struct PdfRenderCache {
    Mutex mu;
    IntMap fonts;    // font object number -> FontHandle * (NULL: the dict did not load)
    StrMap glyphs;   // 24-byte GlyphKey -> CachedGlyph * (NULL: the glyph rendered nothing)
    size_t glyph_bytes;
};

PdfRenderCache *pdf_render_cache_new(void) {
    PdfRenderCache *c = (PdfRenderCache *)xmalloc(sizeof *c);
    mutex_init(&c->mu);
    intmap_init(&c->fonts, sizeof(FontHandle *));
    strmap_init(&c->glyphs, sizeof(CachedGlyph *));
    c->glyph_bytes = 0;
    return c;
}

static void clear_glyphs(PdfRenderCache *c) {
    for (size_t i = 0; i < strmap_len(&c->glyphs); ++i) glyph_release(*(CachedGlyph **)strmap_value_at(&c->glyphs, i));
    strmap_clear(&c->glyphs);
    c->glyph_bytes = 0;
}

static void clear_fonts(PdfRenderCache *c) {
    for (size_t i = 0; i < intmap_len(&c->fonts); ++i) font_release(*(FontHandle **)intmap_value_at(&c->fonts, i));
    intmap_clear(&c->fonts);
}

void pdf_render_cache_free(PdfRenderCache *c) {
    if (!c) return;
    clear_fonts(c);
    clear_glyphs(c);
    intmap_free(&c->fonts);
    strmap_free(&c->glyphs);
    mutex_destroy(&c->mu);
    free(c);
}

void pdf_render_cache_clear(PdfRenderCache *c) {
    mutex_lock(&c->mu);
    clear_fonts(c);
    clear_glyphs(c);
    mutex_unlock(&c->mu);
}

size_t pdf_render_cache_glyph_bytes(const PdfRenderCache *c) {
    mutex_lock((Mutex *)&c->mu);
    size_t n = c->glyph_bytes;
    mutex_unlock((Mutex *)&c->mu);
    return n;
}

typedef struct FontLoad {
    const unsigned char *data;
    size_t len;
    const PdfXref *table;
    const PdfObj *entry;
} FontLoad;

// The font `l->entry` names, loaded; NULL if it is not a dict.
static FontHandle *font_load(const FontLoad *l) {
    PdfObj font_dict = PDF_OBJ_INIT;
    deref(l->data, l->len, l->table, l->entry, &font_dict);
    FontHandle *h = NULL;
    if (pdf_obj_is_dict(&font_dict)) {
        h = (FontHandle *)xmalloc(sizeof *h);
        atomic_int_store(&h->refs, 1);
        h->font = pdf_font_new();
        pdf_font_load(h->font, l->data, l->len, l->table, &font_dict);
    }
    pdf_obj_free(&font_dict);
    return h;
}

// The font for `obj_num`, loading it on a miss; a new reference (or
// NULL). The load runs with no lock held -- parsing a font program is
// slow and must not block another pane's render -- so two threads racing
// the same font may both parse it; one result is kept and both callers
// get that one.
static FontHandle *cache_font(PdfRenderCache *c, int obj_num, const FontLoad *load) {
    uint64_t key = (uint64_t)(int64_t)obj_num;
    mutex_lock(&c->mu);
    FontHandle **hit = (FontHandle **)intmap_get(&c->fonts, key);
    if (hit) {
        FontHandle *h = font_retain(*hit);
        mutex_unlock(&c->mu);
        return h;
    }
    mutex_unlock(&c->mu);
    // Loaded without the lock: parsing an embedded font program is the
    // slow thing this cache exists to avoid, and holding the mutex
    // across it would serialize two panes' renders on it.
    FontHandle *loaded = font_load(load);
    mutex_lock(&c->mu);
    bool added = false;
    FontHandle **slot = (FontHandle **)intmap_put(&c->fonts, key, &added);
    FontHandle *result;
    if (!added) {
        result = font_retain(*slot);  // another thread won; keep one copy
        font_release(loaded);
    } else {
        *slot = loaded;
        result = font_retain(loaded);
    }
    mutex_unlock(&c->mu);
    return result;
}

static uint32_t float_bits(float f) {
    uint32_t out = 0;
    memcpy(&out, &f, sizeof out);
    return out;
}

typedef struct GlyphRender {
    const PdfFont *font;
    uint32_t code;
    float ma, mb, mc, md, sub_x, sub_y;
} GlyphRender;

// Rasterizes one glyph; NULL if it has no bitmap.
static CachedGlyph *glyph_render(const GlyphRender *r) {
    int gw = 0, gh = 0, xoff = 0, yoff = 0;
    unsigned char *bmp =
        pdf_font_glyph_bitmap_matrix(r->font, r->code, r->ma, r->mb, r->mc, r->md, &gw, &gh, &xoff, &yoff, r->sub_x, r->sub_y);
    if (!bmp) return NULL;
    CachedGlyph *out = (CachedGlyph *)xmalloc(sizeof *out);
    atomic_int_store(&out->refs, 1);
    out->w = gw;
    out->h = gh;
    out->xoff = xoff;
    out->yoff = yoff;
    const size_t n = (size_t)gw * (size_t)gh;
    out->bitmap = (unsigned char *)xmalloc(n + 1);
    memcpy(out->bitmap, bmp, n);
    pdf_font_free_glyph_bitmap(r->font, bmp);
    return out;
}

// The glyph for (font object, code, render matrix), rasterizing on a
// miss; a new reference, or NULL if the render produced nothing (a blank
// glyph, an unparseable charstring). The matrix is part of the key by
// its exact float bits: every glyph in one text run shares a matrix, so
// runs hit, and a different font size correctly misses rather than
// being scaled. A NULL result is cached too, so a bad glyph is not
// retried once per occurrence.
static CachedGlyph *cache_glyph(PdfRenderCache *c, int font_obj, uint32_t code, const GlyphRender *render) {
    uint32_t key_words[6] = {(uint32_t)font_obj, code, float_bits(render->ma), float_bits(render->mb),
                             float_bits(render->mc), float_bits(render->md)};
    StrView key = sv_make((const char *)key_words, sizeof key_words);
    mutex_lock(&c->mu);
    CachedGlyph **hit = (CachedGlyph **)strmap_get(&c->glyphs, key);
    if (hit) {
        CachedGlyph *g = glyph_retain(*hit);
        mutex_unlock(&c->mu);
        return g;
    }
    mutex_unlock(&c->mu);
    CachedGlyph *made = glyph_render(render);
    mutex_lock(&c->mu);
    hit = (CachedGlyph **)strmap_get(&c->glyphs, key);
    if (hit) {
        CachedGlyph *g = glyph_retain(*hit);
        mutex_unlock(&c->mu);
        glyph_release(made);
        return g;
    }
    if (c->glyph_bytes > GLYPH_CACHE_BUDGET) clear_glyphs(c);
    if (made) c->glyph_bytes += (size_t)made->w * (size_t)made->h;
    *(CachedGlyph **)strmap_put(&c->glyphs, key, NULL) = made;  // a NULL result is cached too: a bad glyph is not retried per occurrence
    CachedGlyph *result = glyph_retain(made);
    mutex_unlock(&c->mu);
    return result;
}

// -- Interpreter -----------------------------------------------------------

// A marked-content sequence open in the content (BMC/BDC ... EMC, spec 14.6).
typedef struct Marked {
    int mcid;
    bool artifact;
    Str actual_text;
} Marked;

typedef ARRAY(Marked) MarkedArray;
typedef ARRAY(GState) GStateArray;
typedef ARRAY(PdfObj) ObjArray;

typedef struct Interpreter {
    PdfCanvas *canvas;
    const unsigned char *doc_data;
    size_t doc_len;
    const PdfXref *table;

    // Shared across every render of this document when the caller
    // provides one; null means fall back to the per-Interpreter
    // font_cache below.
    PdfRenderCache *cache;

    GStateArray gs;
    ObjArray operands;
    SubPathArray path;
    DPoint current_point, subpath_start;
    bool has_current_point;
    bool pending_clip;
    RasterFillRule pending_clip_rule;
    int form_depth;

    // Text object state (spec 9.4.2): Tm/Tlm reset at every BT, unlike
    // the rest of text state which lives in GState and survives q/Q/BT/ET.
    PdfMat text_matrix, text_line_matrix;

    // Fonts are cached per Font dict object number so repeated Tf calls
    // (or repeated glyphs under one Tf) don't re-parse/re-decode the
    // embedded font program every time -- scoped to this one
    // Interpreter instance (a Form XObject's recursive sub-Interpreter,
    // see do_xobject, gets its own cache; not shared across Do calls,
    // a deliberate simplicity-over-micro-optimization tradeoff, see
    // PDFIUM_REMOVAL_PLAN.md Phase 10's own note on this).
    IntMap font_cache;  // object number -> FontHandle *
    // Which object number each resolved font came from, so a cached
    // glyph can be keyed by it. -1 for a font that was not an indirect
    // reference and so has no stable identity to cache under.
    IntMap font_obj_of;  // (uintptr_t)PdfFont * -> int

    // Non-null only for text extraction (pdf_extract_content_stream_text,
    // PDFIUM_REMOVAL_PLAN.md Phase 11) -- show_text appends one PdfTextGlyph
    // per code shown when set, in ADDITION to (not instead of) its
    // normal rendering, so the exact same interpreter pass serves both
    // purposes at once and can never disagree with itself about
    // position. A real render call (pdf_render_content_stream) simply never
    // sets this.
    PdfTextGlyphList *text_output;
    // With it, where the non-text content of each marked-content sequence
    // is painted (see PdfMarkedBox).
    PdfMarkedBoxList *marked_output;

    // The marked-content sequences open here (BMC/BDC ... EMC, spec
    // 14.6), innermost last. Only kept while extracting.
    MarkedArray marked;

    // The resources dict the current interp_run executes against -- kept
    // here so show_text can hand a Type 3 glyph procedure the page's (or
    // enclosing Form's) resources when the font has none of its own.
    const PdfObj *run_resources;

    // Set by a Type 3 glyph procedure's `d1` operator (spec 9.6.5): the
    // glyph is a stencil painted in the text fill color, and any color
    // operators inside it shall be ignored.
    bool color_locked;
} Interpreter;

static void interp_init(Interpreter *in, PdfCanvas *canvas, const unsigned char *doc_data, size_t doc_len,
                        const PdfXref *table) {
    memset(in, 0, sizeof *in);
    in->canvas = canvas;
    in->doc_data = doc_data;
    in->doc_len = doc_len;
    in->table = table;
    in->pending_clip_rule = RASTER_FILL_NONZERO;
    in->text_matrix = identity_mat();
    in->text_line_matrix = identity_mat();
    intmap_init(&in->font_cache, sizeof(FontHandle *));
    intmap_init(&in->font_obj_of, sizeof(int));
}

static void clear_operands(Interpreter *in) {
    for (size_t i = 0; i < in->operands.len; ++i) pdf_obj_free(&in->operands.items[i]);
    array_clear(&in->operands);
}

static void clear_marked(MarkedArray *m) {
    for (size_t i = 0; i < m->len; ++i) str_free(&m->items[i].actual_text);
    array_clear(m);
}

static void interp_free(Interpreter *in) {
    for (size_t i = 0; i < in->gs.len; ++i) gstate_free(&in->gs.items[i]);
    array_free(&in->gs);
    clear_operands(in);
    array_free(&in->operands);
    subpaths_free(&in->path);
    for (size_t i = 0; i < intmap_len(&in->font_cache); ++i) font_release(*(FontHandle **)intmap_value_at(&in->font_cache, i));
    intmap_free(&in->font_cache);
    intmap_free(&in->font_obj_of);
    clear_marked(&in->marked);
    array_free(&in->marked);
}

static GState *top(Interpreter *in) { return &in->gs.items[in->gs.len - 1]; }

static void push_gstate(Interpreter *in, const GState *g) {
    GState copy = gstate_copy(g);
    array_push(&in->gs, copy);
}

static int current_mcid(const Interpreter *in) {
    for (size_t i = in->marked.len; i-- > 0;)
        if (in->marked.items[i].mcid >= 0) return in->marked.items[i].mcid;
    return -1;
}

static bool in_artifact(const Interpreter *in) {
    for (size_t i = 0; i < in->marked.len; ++i)
        if (in->marked.items[i].artifact) return true;
    return false;
}

    // BMC / BDC: the tag, and for BDC its property list -- a dict, or a
    // name looked up in the resources' /Properties.
static void begin_marked(Interpreter *in, const PdfObj *resources) {
    if (!in->text_output && !in->marked_output) return;
    Marked m = {-1, false, STR_INIT};
    PdfObj props = PDF_OBJ_INIT;
    StrView tag = SV_LIT("");
    ObjArray *ops = &in->operands;
    if (ops->len >= 2) {
        tag = pdf_obj_as_sv(&ops->items[ops->len - 2], SV_LIT(""));
        pdf_obj_copy(&props, &ops->items[ops->len - 1]);
        if (!pdf_obj_is_dict(&props) && pdf_obj_is_dict(resources)) {
            const PdfObj *table_entry = pdf_obj_find(resources, "Properties");
            if (table_entry) {
                PdfObj all = PDF_OBJ_INIT;
                deref(in->doc_data, in->doc_len, in->table, table_entry, &all);
                const PdfObj *named = pdf_obj_find_sv(&all, pdf_obj_as_sv(&props, SV_LIT("")));
                if (named) {
                    PdfObj resolved = PDF_OBJ_INIT;
                    deref(in->doc_data, in->doc_len, in->table, named, &resolved);
                    pdf_obj_move(&props, &resolved);
                }
                pdf_obj_free(&all);
            }
        }
    } else if (ops->len > 0) {
        tag = pdf_obj_as_sv(&ops->items[ops->len - 1], SV_LIT(""));
    }
    m.artifact = sv_eq_cstr(tag, "Artifact");
    if (pdf_obj_is_dict(&props)) {
        const PdfObj *id = pdf_obj_find(&props, "MCID");
        if (id && pdf_obj_is_number(id)) m.mcid = to_int(pdf_obj_as_double(id, 0.0));
        const PdfObj *actual = pdf_obj_find(&props, "ActualText");
        if (actual && pdf_obj_is_string(actual)) pdf_text_string_to_utf8(str_view(&actual->str_val), &m.actual_text);
    }
    pdf_obj_free(&props);
    array_push(&in->marked, m);
}

static void end_marked(Interpreter *in) {
    if (in->marked.len > 0) {
        str_free(&in->marked.items[in->marked.len - 1].actual_text);
        in->marked.len--;
    }
}

    // Something other than text was painted over these device points.
static void note_marked_box(Interpreter *in, double x0, double y0, double x1, double y1) {
    if (!in->marked_output) return;
    const int mcid = current_mcid(in);
    if (mcid < 0) return;
    PdfMarkedBox b;
    b.mcid = mcid;
    b.left = min_d(x0, x1);
    b.right = max_d(x0, x1);
    b.bottom = min_d(y0, y1);
    b.top = max_d(y0, y1);
    array_push(in->marked_output, b);
}

static void note_marked_path(Interpreter *in) {
    if (!in->marked_output || in->path.len == 0 || current_mcid(in) < 0) return;
    bool any = false;
    double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    for (size_t s = 0; s < in->path.len; ++s)
        for (size_t i = 0; i < in->path.items[s].points.len; ++i) {
            const DPoint pt = in->path.items[s].points.items[i];
            if (!any) {
                x0 = x1 = pt.x;
                y0 = y1 = pt.y;
                any = true;
            }
            x0 = min_d(x0, pt.x);
            x1 = max_d(x1, pt.x);
            y0 = min_d(y0, pt.y);
            y1 = max_d(y1, pt.y);
        }
    if (any) note_marked_box(in, x0, y0, x1, y1);
}

static void note_marked_image(Interpreter *in) {
    if (!in->marked_output) return;
    double xs[4], ys[4];
    const PdfMat *ctm = &top(in)->ctm;
    pdf_mat_transform(ctm, 0, 0, &xs[0], &ys[0]);
    pdf_mat_transform(ctm, 1, 0, &xs[1], &ys[1]);
    pdf_mat_transform(ctm, 1, 1, &xs[2], &ys[2]);
    pdf_mat_transform(ctm, 0, 1, &xs[3], &ys[3]);
    double min_x = xs[0], max_x = xs[0], min_y = ys[0], max_y = ys[0];
    for (int k = 1; k < 4; ++k) {
        min_x = min_d(min_x, xs[k]);
        min_y = min_d(min_y, ys[k]);
        max_x = max_d(max_x, xs[k]);
        max_y = max_d(max_y, ys[k]);
    }
    note_marked_box(in, min_x, min_y, max_x, max_y);
}

// The font `name` in `resources` (a new reference, or NULL).
static FontHandle *resolve_font(Interpreter *in, StrView name, const PdfObj *resources) {
    const PdfObj *font_dict_entry = pdf_obj_is_dict(resources) ? pdf_obj_find(resources, "Font") : NULL;
    if (!font_dict_entry) return NULL;
    PdfObj fonts = PDF_OBJ_INIT;
    FontHandle *font = NULL;
    deref(in->doc_data, in->doc_len, in->table, font_dict_entry, &fonts);
    const PdfObj *ref = pdf_obj_find_sv(&fonts, name);
    if (!ref) goto done;
    int key = pdf_obj_is_reference(ref) ? ref->ref_val.num : -1;
    if (key >= 0) {
        FontHandle **hit = (FontHandle **)intmap_get(&in->font_cache, (uint64_t)(int64_t)key);
        if (hit) {
            font = font_retain(*hit);
            goto done;
        }
    }
        // Resolve the dict before consulting the shared cache: a font
        // that is not an indirect reference has no stable key and must
        // be loaded inline.
    FontLoad load = {in->doc_data, in->doc_len, in->table, ref};
    font = (in->cache && key >= 0) ? cache_font(in->cache, key, &load) : font_load(&load);
    if (!font) goto done;
        // Kept locally as well, so a second Tf for the same font in this
        // stream costs no lock at all.
    if (key >= 0) {
        bool added = false;
        FontHandle **slot = (FontHandle **)intmap_put(&in->font_cache, (uint64_t)(int64_t)key, &added);
        if (!added) font_release(*slot);
        *slot = font_retain(font);
    }
    *(int *)intmap_put(&in->font_obj_of, (uint64_t)(uintptr_t)font->font, NULL) = key;
done:
    pdf_obj_free(&fonts);
    return font;
}

static void interp_run(Interpreter *in, StrView content, const PdfObj *resources);
static void draw_type3_glyph(Interpreter *in, uint32_t code, const PdfMat *trm);

static int phase_of(double v) {
    const int kPhaseSteps = 2;
    double frac = v - floor(v);
    int q = (int)lround(frac * kPhaseSteps);
    return q % kPhaseSteps;  // a frac that rounds to 1.0 is phase 0 of the next pixel
}

    // Shows one PDF string's worth of glyphs (spec 9.4.3), advancing
    // text_matrix per code shown. Vertical writing mode (Identity-V and
    // friends) is out of scope -- Scoping decision, see this plan's own
    // writeup -- only horizontal advance is implemented.
static void show_text(Interpreter *in, StrView bytes) {
    GState *g = top(in);
    if (!g->font) return;
    const PdfFont *font = g->font->font;
    int bpc = pdf_font_bytes_per_code(font);
    double h_frac = g->h_scale / 100.0;
    Str text = STR_INIT;

    for (size_t i = 0; i + (size_t)bpc <= bytes.len; i += (size_t)bpc) {
        uint32_t code = (unsigned char)bytes.ptr[i];
        if (bpc == 2) code = (code << 8) | (unsigned char)bytes.ptr[i + 1];

            // Trm = [Tfs*Th 0 0; 0 Tfs 0; 0 Trise 1] * Tm * CTM (spec 9.4.4).
        PdfMat text_space_matrix = make_mat(g->font_size * h_frac, 0, 0, g->font_size, 0, g->rise);
        PdfMat trm = mat_mul(text_space_matrix, mat_mul(in->text_matrix, g->ctm));
        double origin_x, origin_y;
        pdf_mat_transform(&trm, 0, 0, &origin_x, &origin_y);
            // Rasterize the glyph -- unless this run is only after the
            // text, in which case there is nothing to draw it onto. An
            // extraction pass is given a throwaway 1x1 canvas, so every
            // glyph was being outlined from its charstring, allocated,
            // composited against that one pixel and freed, purely to be
            // discarded. It is about 98% of extraction time: on the
            // fixtures, pulling a page's glyphs out took 3.5-4.5ms while
            // the row grouping and text assembly that actually use the
            // result took 0.06ms. Search re-extracts every page of the
            // document, so it paid that per page.
            //
            // Nothing in the glyph bitmap feeds the extracted text: the
            // text comes from the code's /ToUnicode, and DrawType3Glyph
            // deliberately runs a glyph procedure with no text_output of
            // its own (see its comment).
        if (g->render_mode != 3 && in->text_output == NULL) {  // 3 = invisible
            const float *rgb = (g->render_mode == 1) ? g->stroke_rgb : g->fill_rgb;  // 1=stroke-only: approximate with stroke color, no separate outline-only rendering
            const float alpha = (g->render_mode == 1) ? g->stroke_alpha : g->fill_alpha;
            if (pdf_font_is_type3(font)) {
                    // A Type 3 glyph is a content stream, not an
                    // outline, so there is no bitmap to cache -- it runs
                    // through a sub-interpreter against the live canvas.
                draw_type3_glyph(in, code, &trm);
                g = top(in);
            } else {
                const float ma = (float)trm.a, mb = (float)trm.b;
                const float mc = (float)trm.c, md = (float)trm.d;
                    // Where the pen sits *within* its pixel. Composite
                    // time rounds the origin to a whole pixel, so
                    // without this each glyph is displaced by up to half
                    // a pixel horizontally and vertically, independently
                    // of its neighbours. Running prose hides that;
                    // stacked mathematics does not, because a fraction
                    // bar and the numerator above it get unrelated
                    // displacements.
                    //
                    // Quantized rather than taken exactly, so the glyph
                    // cache still hits: a run of text shares a matrix,
                    // and N phases per axis costs N*N cache entries per
                    // glyph instead of one rasterization per occurrence.
                    //
                    // Two per axis, measured. Against poppler at 144dpi
                    // on the maths fixtures, two phases scored
                    // 0.0355/0.0382/0.0367 RMSE and four scored
                    // 0.0368/0.0374/0.0364 -- the same within noise --
                    // while four made a warm re-render at a new zoom
                    // about 35% slower (5.6ms against 3.5ms a page),
                    // four times the cache entries meaning that many
                    // fewer hits. Half-pixel placement already removes
                    // most of the misalignment; the rest is not worth
                    // the cache.
                const int kPhaseSteps = 2;
                const int px_phase = phase_of(origin_x), py_phase = phase_of(origin_y);
                const float sub_x = (float)px_phase / (float)kPhaseSteps;
                const float sub_y = (float)py_phase / (float)kPhaseSteps;
                    // Every glyph in a text run shares this matrix, and
                    // a page reuses a few dozen (code, matrix) pairs
                    // across thousands of occurrences, so this is where
                    // caching pays. Without it each occurrence was
                    // outlined from its charstring, allocated,
                    // composited and freed again.
                GlyphRender render = {font, code, ma, mb, mc, md, sub_x, sub_y};
                const int *obj_slot = (const int *)intmap_get(&in->font_obj_of, (uint64_t)(uintptr_t)font);
                const int font_obj = obj_slot ? *obj_slot : -1;
                CachedGlyph *glyph;
                if (in->cache && font_obj >= 0) {
                        // The phase joins the code in the key: the same
                        // glyph at the same size is a different bitmap
                        // at a different sub-pixel position.
                    const uint32_t keyed_code = (code << 4) | ((uint32_t)px_phase << 2) | (uint32_t)py_phase;
                    glyph = cache_glyph(in->cache, font_obj, keyed_code, &render);
                } else {
                        // No shared cache, or a font with no stable
                        // object number to key one by.
                    glyph = glyph_render(&render);
                }
                if (glyph)
                    composite_glyph_bitmap(in->canvas, glyph->bitmap, glyph->w, glyph->h, origin_x, origin_y,
                                           glyph->xoff, glyph->yoff, g->clip, rgb, alpha);
                glyph_release(glyph);
            }
        }

        double w0 = pdf_font_width(font, code);

        if (in->text_output) {
            pdf_font_unicode_text(font, code, &text);
            if (text.len > 0) {
                    // The glyph's em box, transformed corner by corner
                    // through the full text render matrix and then
                    // bounded. Ascent/descent stay approximate
                    // (0.75em/-0.2em from the baseline) because no real
                    // per-font ascent/descent is plumbed through PdfFont
                    // for this purpose -- a rough highlight box, not
                    // pixel-exact glyph bounds, is the norm for PDF
                    // search UIs generally.
                    //
                    // Taking all four corners rather than just the
                    // baseline's two endpoints is what makes this hold
                    // for rotated text. The advance used to be measured
                    // along x and the em height along y independently,
                    // which for 90-degree-rotated text (a landscape
                    // page, a rotated axis label) put the whole advance
                    // into the vertical extent and left left == right:
                    // every box on such a page was zero-width, so the
                    // row grouper and the word-gap test had no usable
                    // horizontal geometry and a landscape page
                    // extracted one character per line. For unrotated
                    // text this is arithmetically identical to what it
                    // replaced.
                const double ex = w0 / 1000.0;
                const double asc = 0.75, desc = -0.2;
                const double corners[4][2] = {{0, desc}, {ex, desc}, {0, asc}, {ex, asc}};
                double min_x = 0, max_x = 0, min_y = 0, max_y = 0;
                for (int ci = 0; ci < 4; ++ci) {
                    double cx, cy;
                    pdf_mat_transform(&trm, corners[ci][0], corners[ci][1], &cx, &cy);
                    if (ci == 0) {
                        min_x = max_x = cx;
                        min_y = max_y = cy;
                    } else {
                        min_x = min_d(min_x, cx);
                        max_x = max_d(max_x, cx);
                        min_y = min_d(min_y, cy);
                        max_y = max_d(max_y, cy);
                    }
                }
                PdfTextGlyph tg;
                tg.left = min_x;
                tg.right = max_x;
                tg.bottom = min_y;
                tg.top = max_y;
                tg.utf8_text = text;
                str_init(&text);
                tg.mcid = current_mcid(in);
                tg.artifact = in_artifact(in);
                str_init(&tg.actual_text);
                for (size_t mi = in->marked.len; mi-- > 0;)
                    if (in->marked.items[mi].actual_text.len > 0) {
                        str_set(&tg.actual_text, str_view(&in->marked.items[mi].actual_text));
                        break;
                    }
                array_push(in->text_output, tg);
            }
        }
        double word_spacing = pdf_font_word_spacing_applies(font, code) ? g->word_spacing : 0.0;
        double tx = ((w0 / 1000.0) * g->font_size + g->char_spacing + word_spacing) * h_frac;
        in->text_matrix = mat_mul(make_mat(1, 0, 0, 1, tx, 0), in->text_matrix);
    }
    str_free(&text);
}

    // TJ array element that's a number: per spec 9.4.3, subtracted
    // (in thousandths of a text-space unit) from the advance -- applied
    // as its own zero-glyph "advance-only" step between string runs.
static void apply_tj_adjustment(Interpreter *in, double adjustment) {
    GState *g = top(in);
    double h_frac = g->h_scale / 100.0;
    double tx = (-adjustment / 1000.0) * g->font_size * h_frac;
    in->text_matrix = mat_mul(make_mat(1, 0, 0, 1, tx, 0), in->text_matrix);
}

    // Type 3 glyph (spec 9.6.5): runs the code's /CharProcs content
    // stream in a sub-interpreter whose CTM is FontMatrix x Trm, exactly
    // like a Form XObject (do_xobject) but with the text state's fill
    // color as both fill and stroke color (a `d1` stencil glyph paints
    // in the fill color, and even `d0` glyphs conventionally inherit it).
static void draw_type3_glyph(Interpreter *in, uint32_t code, const PdfMat *trm) {
    if (in->form_depth > 16) return;
    const PdfFont *font = top(in)->font->font;
    StrView proc;
    if (!pdf_font_type3_char_proc(font, code, &proc)) return;
    const double *fm = pdf_font_type3_matrix(font);
    PdfMat glyph_ctm = mat_mul(make_mat(fm[0], fm[1], fm[2], fm[3], fm[4], fm[5]), *trm);
    const PdfObj *font_res = pdf_font_type3_resources(font);
    const PdfObj *res = pdf_obj_is_dict(font_res) ? font_res : in->run_resources;

    ++in->form_depth;
    Interpreter sub;
    interp_init(&sub, in->canvas, in->doc_data, in->doc_len, in->table);
    sub.cache = in->cache;
    push_gstate(&sub, top(in));
    top(&sub)->ctm = glyph_ctm;
    for (int k = 0; k < 3; ++k) top(&sub)->stroke_rgb[k] = top(in)->fill_rgb[k];
    top(&sub)->stroke_alpha = top(in)->fill_alpha;
    sub.form_depth = in->form_depth;
        // No text_output: a glyph procedure's own nested text (rare) is
        // not this glyph's extractable text -- the code's /ToUnicode is.
    PdfObj null_res = PDF_OBJ_INIT;
    interp_run(&sub, proc, res ? res : &null_res);
    interp_free(&sub);
    --in->form_depth;
}

static double num(const Interpreter *in, size_t index_from_end) {
    if (index_from_end >= in->operands.len) return 0;
    return pdf_obj_as_double(&in->operands.items[in->operands.len - 1 - index_from_end], 0.0);
}

static void move_to(Interpreter *in, double x, double y) {
    double dx, dy;
    pdf_mat_transform(&top(in)->ctm, x, y, &dx, &dy);
    in->current_point = dpoint(dx, dy);
    in->subpath_start = in->current_point;
    in->has_current_point = true;
    SubPath sp = {{NULL, 0, 0}, false};
    array_push(&sp.points, in->current_point);
    array_push(&in->path, sp);
}

static void line_to(Interpreter *in, double x, double y) {
    if (in->path.len == 0) move_to(in, x, y);
    double dx, dy;
    pdf_mat_transform(&top(in)->ctm, x, y, &dx, &dy);
    in->current_point = dpoint(dx, dy);
    array_push(&array_last(&in->path).points, in->current_point);
}

static void curve_to(Interpreter *in, double x1, double y1, double x2, double y2, double x3, double y3) {
    if (in->path.len == 0) move_to(in, x1, y1);
    DPoint p0 = in->current_point;
    DPoint c1, c2, p1;
    pdf_mat_transform(&top(in)->ctm, x1, y1, &c1.x, &c1.y);
    pdf_mat_transform(&top(in)->ctm, x2, y2, &c2.x, &c2.y);
    pdf_mat_transform(&top(in)->ctm, x3, y3, &p1.x, &p1.y);
    flatten_cubic_to_points(&array_last(&in->path).points, p0, c1, c2, p1, 0);
    in->current_point = p1;
}

static void rect_path(const PdfMat *ctm, double x, double y, double w, double h, SubPath *sp) {
    DPoint p[4];
    pdf_mat_transform(ctm, x, y, &p[0].x, &p[0].y);
    pdf_mat_transform(ctm, x + w, y, &p[1].x, &p[1].y);
    pdf_mat_transform(ctm, x + w, y + h, &p[2].x, &p[2].y);
    pdf_mat_transform(ctm, x, y + h, &p[3].x, &p[3].y);
    sp->points.items = NULL;
    sp->points.len = sp->points.cap = 0;
    for (int k = 0; k < 4; ++k) array_push(&sp->points, p[k]);
    sp->closed = true;
}

static void rect_op(Interpreter *in, double x, double y, double w, double h) {
    SubPath sp;
    rect_path(&top(in)->ctm, x, y, w, h, &sp);
    array_push(&in->path, sp);
    in->current_point = sp.points.items[0];
    in->subpath_start = in->current_point;
    in->has_current_point = true;
}

static void close_path(Interpreter *in) {
    if (in->path.len > 0) {
        array_last(&in->path).closed = true;
        in->current_point = in->subpath_start;
    }
}

static void finish_paint(Interpreter *in, bool do_fill, RasterFillRule fill_rule, bool do_stroke) {
    if (do_fill || do_stroke) note_marked_path(in);
    PdfCanvas *canvas = in->canvas;
    if (do_fill && in->path.len > 0) {
        Coverage coverage = rasterize_fill(&in->path, canvas->width, canvas->height, fill_rule);
        composite_coverage(canvas, &coverage, top(in)->clip, top(in)->fill_rgb, top(in)->fill_alpha);
        coverage_free(&coverage);
    }
    if (do_stroke && in->path.len > 0) {
        GState *g = top(in);
        const double scale = ctm_scale(&g->ctm);
        double half = max_d(1.0, g->line_width * scale) / 2.0;
        SubPathArray dashed = {NULL, 0, 0};
        if (g->dash.len > 0) {
            DoubleArray dev_dash = {NULL, 0, 0};
            for (size_t i = 0; i < g->dash.len; ++i) array_push(&dev_dash, g->dash.items[i] * scale);
            dash_path(&in->path, &dev_dash, g->dash_phase * scale, &dashed);
            array_free(&dev_dash);
        }
        Coverage coverage =
            rasterize_stroke(g->dash.len == 0 ? &in->path : &dashed, half, canvas->width, canvas->height);
        composite_coverage(canvas, &coverage, g->clip, g->stroke_rgb, g->stroke_alpha);
        coverage_free(&coverage);
        subpaths_free(&dashed);
    }
    if (in->pending_clip && in->path.len > 0) {
        GState *g = top(in);
        ClipMask *next = intersect_mask(g->clip, rasterize_fill(&in->path, canvas->width, canvas->height,
                                                                in->pending_clip_rule));
        clip_release(g->clip);
        g->clip = next;
    }
    in->pending_clip = false;
    subpaths_clear(&in->path);
    in->has_current_point = false;
}

static void set_color_space(Interpreter *in, bool is_fill, const PdfObj *name_obj, const PdfObj *resources) {
    PdfObj cs_obj = PDF_OBJ_INIT;
    pdf_obj_copy(&cs_obj, name_obj);
    StrView name = pdf_obj_as_sv(name_obj, SV_LIT(""));
    if (!sv_eq_cstr(name, "DeviceGray") && !sv_eq_cstr(name, "DeviceRGB") && !sv_eq_cstr(name, "DeviceCMYK") &&
        !sv_eq_cstr(name, "Pattern")) {
        const PdfObj *cs_dict = pdf_obj_is_dict(resources) ? pdf_obj_find(resources, "ColorSpace") : NULL;
        if (cs_dict) {
            PdfObj resolved_dict = PDF_OBJ_INIT;
            deref(in->doc_data, in->doc_len, in->table, cs_dict, &resolved_dict);
            const PdfObj *found = pdf_obj_find_sv(&resolved_dict, name);
            if (found) pdf_obj_copy(&cs_obj, found);
            pdf_obj_free(&resolved_dict);
        }
    }
    ColorSpaceInfo info = build_color_space_info(in->doc_data, in->doc_len, in->table, &cs_obj, 0);
    pdf_obj_free(&cs_obj);
    GState *g = top(in);
    if (is_fill) {
        cs_release(&g->fill_cs);
        g->fill_cs = info;
        g->fill_rgb[0] = g->fill_rgb[1] = g->fill_rgb[2] = 0;
    } else {
        cs_release(&g->stroke_cs);
        g->stroke_cs = info;
        g->stroke_rgb[0] = g->stroke_rgb[1] = g->stroke_rgb[2] = 0;
    }
}

static void set_color(Interpreter *in, bool is_fill) {
    DoubleArray comps = {NULL, 0, 0};
    for (size_t i = 0; i < in->operands.len; ++i) {
        const PdfObj *o = &in->operands.items[i];
        if (pdf_obj_is_number(o)) array_push(&comps, pdf_obj_as_double(o, 0.0));
    }
    GState *g = top(in);
    const ColorSpaceInfo *cs = is_fill ? &g->fill_cs : &g->stroke_cs;
    float rgb[3];
    apply_color(cs, comps.items, comps.len, rgb);
    float *dst = is_fill ? g->fill_rgb : g->stroke_rgb;
    dst[0] = rgb[0];
    dst[1] = rgb[1];
    dst[2] = rgb[2];
    array_free(&comps);
}

// `d` / an ExtGState's /D: `arr` is the on/off array (an odd-length
// one repeats -- spec: [3] means 3 on, 3 off).
static void set_dash(Interpreter *in, const PdfObj *arr, double phase) {
    GState *g = top(in);
    array_clear(&g->dash);
    if (pdf_obj_is_array(arr)) {
        for (size_t i = 0; i < arr->array_val.len; ++i) array_push(&g->dash, pdf_obj_as_double(&arr->array_val.items[i], 0.0));
    }
    if (g->dash.len % 2 == 1) {
        size_t n = g->dash.len;
        for (size_t i = 0; i < n; ++i) array_push(&g->dash, g->dash.items[i]);
    }
    g->dash_phase = phase;
}

static void apply_ext_gstate(Interpreter *in, StrView name, const PdfObj *resources) {
    const PdfObj *eg_dict = pdf_obj_is_dict(resources) ? pdf_obj_find(resources, "ExtGState") : NULL;
    if (!eg_dict) return;
    PdfObj resolved = PDF_OBJ_INIT, eg = PDF_OBJ_INIT;
    deref(in->doc_data, in->doc_len, in->table, eg_dict, &resolved);
    const PdfObj *entry = pdf_obj_find_sv(&resolved, name);
    if (entry) {
        deref(in->doc_data, in->doc_len, in->table, entry, &eg);
        GState *g = top(in);
        const PdfObj *v = pdf_obj_find(&eg, "ca");
        if (v) g->fill_alpha = (float)pdf_obj_as_double(v, 1.0);
        v = pdf_obj_find(&eg, "CA");
        if (v) g->stroke_alpha = (float)pdf_obj_as_double(v, 1.0);
        v = pdf_obj_find(&eg, "LW");
        if (v) g->line_width = pdf_obj_as_double(v, g->line_width);
        v = pdf_obj_find(&eg, "D");
        if (v) {
            PdfObj dd = PDF_OBJ_INIT;
            deref(in->doc_data, in->doc_len, in->table, v, &dd);
            if (pdf_obj_is_array(&dd) && dd.array_val.len >= 2) {
                PdfObj arr = PDF_OBJ_INIT;
                deref(in->doc_data, in->doc_len, in->table, &dd.array_val.items[0], &arr);
                set_dash(in, &arr, pdf_obj_as_double(&dd.array_val.items[1], 0.0));
                pdf_obj_free(&arr);
            }
            pdf_obj_free(&dd);
        }
    }
    pdf_obj_free(&resolved);
    pdf_obj_free(&eg);
}

static void do_xobject(Interpreter *in, StrView name, const PdfObj *resources);

static bool is_color_operator(StrView op) {
    static const char *const ops[] = {"g", "G", "rg", "RG", "k", "K", "cs", "CS", "sc", "scn", "SC", "SCN"};
    for (size_t i = 0; i < sizeof ops / sizeof ops[0]; ++i)
        if (sv_eq_cstr(op, ops[i])) return true;
    return false;
}

static void set_device_fill(Interpreter *in, bool is_fill, CsKind kind, int n) {
    GState *g = top(in);
    ColorSpaceInfo *cs = is_fill ? &g->fill_cs : &g->stroke_cs;
    cs_release(cs);
    *cs = cs_make(kind, n);
}

// The inline image (BI ... ID ... EI) starting after "BI" at `*pos`.
static void inline_image(Interpreter *in, const unsigned char *data, size_t len, size_t *pos_io,
                         const PdfObj *resources) {
                // Inline image: "BI" is followed by bare /Key value pairs
                // (NOT wrapped in << >>, unlike every other PDF dict) using
                // abbreviated key names (spec Table 93), then "ID", one
                // whitespace byte, the raw data, then "EI".
    size_t pos = *pos_io;
    PdfObj dict = PDF_OBJ_INIT;
    dict.type = PDF_DICT;
    ContentToken key_tok;
    key_tok.is_operator = false;
    pdf_obj_init(&key_tok.operand);
    key_tok.op = SV_LIT("");
    while (true) {
        pdf_skip_ws(data, len, &pos);
        if (pos + 2 <= len && data[pos] == 'I' && data[pos + 1] == 'D' && (pos + 2 == len || is_ws(data[pos + 2]))) {
            pos += 2;
            break;
        }
        if (!next_content_token(data, len, &pos, &key_tok) || key_tok.is_operator || !pdf_obj_is_name(&key_tok.operand)) {
            break;  // malformed: bail rather than loop forever
        }
        PdfObj value = PDF_OBJ_INIT;
        if (!pdf_parse_object(data, len, &pos, &value)) {
            pdf_obj_free(&value);
            break;
        }
        pdf_obj_move(pdf_dict_put(&dict, str_view(&key_tok.operand.str_val)), &value);
    }
    pdf_obj_free(&key_tok.operand);
    if (pos < len && is_ws(data[pos])) ++pos;  // exactly one whitespace byte separates "ID" from the data

    size_t data_start = pos;
    bool has_filter = find_key(&dict, "Filter", "F") != NULL;
    size_t data_end;
    if (!has_filter) {
        const PdfObj *v = find_key(&dict, "Width", "W");
        int w = (int)(v ? pdf_obj_as_int(v, 0) : 0);
        v = find_key(&dict, "Height", "H");
        int h = (int)(v ? pdf_obj_as_int(v, 0) : 0);
        v = find_key(&dict, "ImageMask", "IM");
        bool im = v && v->bool_val;
        v = find_key(&dict, "BitsPerComponent", "BPC");
        int bpc = im ? 1 : (int)(v ? pdf_obj_as_int(v, 0) : 8);
        int n = 1;
        if (!im) {
            PdfObj none = PDF_OBJ_INIT;
            const PdfObj *cs_obj = find_key(&dict, "ColorSpace", "CS");
            ColorSpaceInfo cs = build_color_space_info(in->doc_data, in->doc_len, in->table, cs_obj ? cs_obj : &none, 0);
            n = cs.n;
            cs_release(&cs);
        }
        size_t row_bytes = ((size_t)w * (size_t)n * (size_t)bpc + 7) / 8;
        size_t exact = row_bytes * (size_t)max_i(h, 0);
        data_end = len < data_start + exact ? len : data_start + exact;
        // Absurd dimensions can wrap the length below the start; the
        // data then runs to the end rather than backwards.
        if (data_end < data_start) data_end = len;
    } else {
                    // Filtered data: exact compressed length isn't known
                    // without decoding it, so fall back to scanning for a
                    // whitespace-bounded "EI" (a plain substring scan is a
                    // deliberate simplification -- filtered inline images
                    // are rare enough in practice, mostly small icons/
                    // masks, that this is an acceptable tolerance).
        data_end = data_start;
        while (data_end + 2 <= len) {
            if (data[data_end] == 'E' && data[data_end + 1] == 'I' && (data_end == data_start || is_ws(data[data_end - 1])) &&
                (data_end + 2 == len || is_ws(data[data_end + 2]))) {
                break;
            }
            ++data_end;
        }
    }

    StrView raw = sv_make((const char *)data + data_start, data_end - data_start);
    DecodedImage img = {0, 0, NULL, false, false};
    if (decode_image_dict(&dict, raw, resources, in->doc_data, in->doc_len, in->table, &img)) {
        GState *g = top(in);
        draw_image(in->canvas, &img, &g->ctm, g->clip, g->fill_rgb, g->fill_alpha);
        note_marked_image(in);
    }
    decoded_image_free(&img);
    pdf_obj_free(&dict);

    pos = data_end;
    pdf_skip_ws(data, len, &pos);
    if (pos + 2 <= len && data[pos] == 'E' && data[pos + 1] == 'I') pos += 2;
    *pos_io = pos;
}

#define OP(s) sv_eq_cstr(op, s)

static void interp_run(Interpreter *in, StrView content, const PdfObj *resources) {
    in->run_resources = resources;
    size_t pos = 0;
    const unsigned char *data = (const unsigned char *)content.ptr;
    size_t len = content.len;
    ContentToken tok;
    tok.is_operator = false;
    pdf_obj_init(&tok.operand);
    tok.op = SV_LIT("");
    while (next_content_token(data, len, &pos, &tok)) {
        if (!tok.is_operator) {
            array_push(&in->operands, tok.operand);
            pdf_obj_init(&tok.operand);
            continue;
        }
        const StrView op = tok.op;
        const ObjArray *ops = &in->operands;
        const size_t nops = ops->len;
        if (in->color_locked && is_color_operator(op)) {
                // Inside a `d1` Type 3 glyph: color operators are ignored (spec 9.6.5).
        } else if (OP("d1")) {
            in->color_locked = true;  // `d0` (colored glyph) needs nothing: colors apply normally
        } else if (OP("q")) {
            push_gstate(in, top(in));
        } else if (OP("Q")) {
            if (in->gs.len > 1) {
                gstate_free(top(in));
                in->gs.len--;
            }
        } else if (OP("cm") && nops >= 6) {
            PdfMat m = make_mat(num(in, 5), num(in, 4), num(in, 3), num(in, 2), num(in, 1), num(in, 0));
            top(in)->ctm = mat_mul(m, top(in)->ctm);
        } else if (OP("w") && nops > 0) {
            top(in)->line_width = num(in, 0);
        } else if (OP("d") && nops >= 2) {
            set_dash(in, &ops->items[nops - 2], num(in, 0));
        } else if (OP("m") && nops >= 2) {
            move_to(in, num(in, 1), num(in, 0));
        } else if (OP("l") && nops >= 2) {
            line_to(in, num(in, 1), num(in, 0));
        } else if (OP("c") && nops >= 6) {
            curve_to(in, num(in, 5), num(in, 4), num(in, 3), num(in, 2), num(in, 1), num(in, 0));
        } else if (OP("v") && nops >= 4) {
                // 'v''s implicit first control point IS the current point --
                // already in device space, so no extra transform applies.
            if (in->path.len == 0) move_to(in, num(in, 3), num(in, 2));
            DPoint p0 = in->current_point;
            DPoint c2, p1;
            pdf_mat_transform(&top(in)->ctm, num(in, 3), num(in, 2), &c2.x, &c2.y);
            pdf_mat_transform(&top(in)->ctm, num(in, 1), num(in, 0), &p1.x, &p1.y);
            flatten_cubic_to_points(&array_last(&in->path).points, p0, p0, c2, p1, 0);
            in->current_point = p1;
        } else if (OP("y") && nops >= 4) {
            if (in->path.len == 0) move_to(in, num(in, 3), num(in, 2));
            DPoint p0 = in->current_point;
            DPoint c1, p1;
            pdf_mat_transform(&top(in)->ctm, num(in, 3), num(in, 2), &c1.x, &c1.y);
            pdf_mat_transform(&top(in)->ctm, num(in, 1), num(in, 0), &p1.x, &p1.y);
            flatten_cubic_to_points(&array_last(&in->path).points, p0, c1, p1, p1, 0);
            in->current_point = p1;
        } else if (OP("re") && nops >= 4) {
            rect_op(in, num(in, 3), num(in, 2), num(in, 1), num(in, 0));
        } else if (OP("h")) {
            close_path(in);
        } else if (OP("S")) {
            finish_paint(in, false, RASTER_FILL_NONZERO, true);
        } else if (OP("s")) {
            close_path(in);
            finish_paint(in, false, RASTER_FILL_NONZERO, true);
        } else if (OP("f") || OP("F")) {
            finish_paint(in, true, RASTER_FILL_NONZERO, false);
        } else if (OP("f*")) {
            finish_paint(in, true, RASTER_FILL_EVENODD, false);
        } else if (OP("B")) {
            finish_paint(in, true, RASTER_FILL_NONZERO, true);
        } else if (OP("B*")) {
            finish_paint(in, true, RASTER_FILL_EVENODD, true);
        } else if (OP("b")) {
            close_path(in);
            finish_paint(in, true, RASTER_FILL_NONZERO, true);
        } else if (OP("b*")) {
            close_path(in);
            finish_paint(in, true, RASTER_FILL_EVENODD, true);
        } else if (OP("n")) {
            finish_paint(in, false, RASTER_FILL_NONZERO, false);
        } else if (OP("W")) {
            in->pending_clip = true;
            in->pending_clip_rule = RASTER_FILL_NONZERO;
        } else if (OP("W*")) {
            in->pending_clip = true;
            in->pending_clip_rule = RASTER_FILL_EVENODD;
        } else if (OP("g") && nops > 0) {
            set_device_fill(in, true, CS_DEVICE_GRAY, 1);
            float v = (float)num(in, 0);
            top(in)->fill_rgb[0] = top(in)->fill_rgb[1] = top(in)->fill_rgb[2] = v;
        } else if (OP("G") && nops > 0) {
            set_device_fill(in, false, CS_DEVICE_GRAY, 1);
            float v = (float)num(in, 0);
            top(in)->stroke_rgb[0] = top(in)->stroke_rgb[1] = top(in)->stroke_rgb[2] = v;
        } else if (OP("rg") && nops >= 3) {
            set_device_fill(in, true, CS_DEVICE_RGB, 3);
            top(in)->fill_rgb[0] = (float)num(in, 2);
            top(in)->fill_rgb[1] = (float)num(in, 1);
            top(in)->fill_rgb[2] = (float)num(in, 0);
        } else if (OP("RG") && nops >= 3) {
            set_device_fill(in, false, CS_DEVICE_RGB, 3);
            top(in)->stroke_rgb[0] = (float)num(in, 2);
            top(in)->stroke_rgb[1] = (float)num(in, 1);
            top(in)->stroke_rgb[2] = (float)num(in, 0);
        } else if (OP("k") && nops >= 4) {
            set_device_fill(in, true, CS_DEVICE_CMYK, 4);
            cmyk_to_rgb(num(in, 3), num(in, 2), num(in, 1), num(in, 0), top(in)->fill_rgb);
        } else if (OP("K") && nops >= 4) {
            set_device_fill(in, false, CS_DEVICE_CMYK, 4);
            cmyk_to_rgb(num(in, 3), num(in, 2), num(in, 1), num(in, 0), top(in)->stroke_rgb);
        } else if (OP("cs") && nops > 0) {
            set_color_space(in, true, &ops->items[nops - 1], resources);
        } else if (OP("CS") && nops > 0) {
            set_color_space(in, false, &ops->items[nops - 1], resources);
        } else if (OP("sc") || OP("scn")) {
            set_color(in, true);
        } else if (OP("SC") || OP("SCN")) {
            set_color(in, false);
        } else if (OP("gs") && nops > 0) {
            apply_ext_gstate(in, pdf_obj_as_sv(&ops->items[nops - 1], SV_LIT("")), resources);
        } else if (OP("Do") && nops > 0) {
            do_xobject(in, pdf_obj_as_sv(&ops->items[nops - 1], SV_LIT("")), resources);
        } else if (OP("BMC") || OP("BDC")) {
            begin_marked(in, resources);
        } else if (OP("EMC")) {
            end_marked(in);
        } else if (OP("BT")) {
            in->text_matrix = identity_mat();
            in->text_line_matrix = identity_mat();
        } else if (OP("ET")) {
                // No state to tear down -- text state itself lives in
                // GState (survives BT/ET per spec), only Tm/Tlm reset.
        } else if (OP("Tc") && nops > 0) {
            top(in)->char_spacing = num(in, 0);
        } else if (OP("Tw") && nops > 0) {
            top(in)->word_spacing = num(in, 0);
        } else if (OP("Tz") && nops > 0) {
            top(in)->h_scale = num(in, 0);
        } else if (OP("TL") && nops > 0) {
            top(in)->leading = num(in, 0);
        } else if (OP("Tf") && nops >= 2) {
            FontHandle *font = resolve_font(in, pdf_obj_as_sv(&ops->items[nops - 2], SV_LIT("")), resources);
            GState *g = top(in);
            font_release(g->font);
            g->font = font;
            g->font_size = num(in, 0);
        } else if (OP("Tr") && nops > 0) {
            top(in)->render_mode = to_int(num(in, 0));
        } else if (OP("Ts") && nops > 0) {
            top(in)->rise = num(in, 0);
        } else if (OP("Td") && nops >= 2) {
            PdfMat translate = make_mat(1, 0, 0, 1, num(in, 1), num(in, 0));
            in->text_line_matrix = mat_mul(translate, in->text_line_matrix);
            in->text_matrix = in->text_line_matrix;
        } else if (OP("TD") && nops >= 2) {
            top(in)->leading = -num(in, 0);
            PdfMat translate = make_mat(1, 0, 0, 1, num(in, 1), num(in, 0));
            in->text_line_matrix = mat_mul(translate, in->text_line_matrix);
            in->text_matrix = in->text_line_matrix;
        } else if (OP("Tm") && nops >= 6) {
            in->text_line_matrix = make_mat(num(in, 5), num(in, 4), num(in, 3), num(in, 2), num(in, 1), num(in, 0));
            in->text_matrix = in->text_line_matrix;
        } else if (OP("T*")) {
            PdfMat translate = make_mat(1, 0, 0, 1, 0, -top(in)->leading);
            in->text_line_matrix = mat_mul(translate, in->text_line_matrix);
            in->text_matrix = in->text_line_matrix;
        } else if (OP("Tj") && nops > 0) {
            show_text(in, str_view(&ops->items[nops - 1].str_val));
        } else if (OP("'") && nops > 0) {
            PdfMat translate = make_mat(1, 0, 0, 1, 0, -top(in)->leading);
            in->text_line_matrix = mat_mul(translate, in->text_line_matrix);
            in->text_matrix = in->text_line_matrix;
            show_text(in, str_view(&ops->items[nops - 1].str_val));
        } else if (OP("\"") && nops >= 3) {
            top(in)->word_spacing = num(in, 2);
            top(in)->char_spacing = num(in, 1);
            PdfMat translate = make_mat(1, 0, 0, 1, 0, -top(in)->leading);
            in->text_line_matrix = mat_mul(translate, in->text_line_matrix);
            in->text_matrix = in->text_line_matrix;
            show_text(in, str_view(&ops->items[nops - 1].str_val));
        } else if (OP("TJ") && nops > 0 && pdf_obj_is_array(&ops->items[nops - 1])) {
            const PdfObj *arr = &ops->items[nops - 1];
            for (size_t i = 0; i < arr->array_val.len; ++i) {
                const PdfObj *elem = &arr->array_val.items[i];
                if (pdf_obj_is_string(elem)) {
                    show_text(in, str_view(&elem->str_val));
                } else if (pdf_obj_is_number(elem)) {
                    apply_tj_adjustment(in, pdf_obj_as_double(elem, 0.0));
                }
            }
        } else if (OP("BI")) {
            inline_image(in, data, len, &pos, resources);
        }
        clear_operands(in);
    }
    pdf_obj_free(&tok.operand);
}

#undef OP

static void do_xobject(Interpreter *in, StrView name, const PdfObj *resources) {
    if (in->form_depth > 16) return;  // guard against a malformed self-referential Form chain
    const PdfObj *xobj_dict = pdf_obj_is_dict(resources) ? pdf_obj_find(resources, "XObject") : NULL;
    if (!xobj_dict) return;
    PdfObj resolved = PDF_OBJ_INIT, stream_dict = PDF_OBJ_INIT, form_resources = PDF_OBJ_INIT;
    Str raw = STR_INIT, decoded = STR_INIT;
    deref(in->doc_data, in->doc_len, in->table, xobj_dict, &resolved);
    const PdfObj *entry = pdf_obj_find_sv(&resolved, name);
    if (!entry || !pdf_obj_is_reference(entry)) goto done;

    if (!pdf_xref_resolve_stream(in->doc_data, in->doc_len, in->table, entry->ref_val.num, entry->ref_val.gen,
                                 &stream_dict, &raw))
        goto done;
    const PdfObj *subtype = pdf_obj_find(&stream_dict, "Subtype");
    if (subtype && pdf_obj_text_is(subtype, "Image")) {
        DecodedImage img = {0, 0, NULL, false, false};
        if (decode_image_dict(&stream_dict, str_view(&raw), resources, in->doc_data, in->doc_len, in->table, &img)) {
            GState *g = top(in);
            draw_image(in->canvas, &img, &g->ctm, g->clip, g->fill_rgb, g->fill_alpha);
            note_marked_image(in);
        }
        decoded_image_free(&img);
        goto done;
    }
    if (!subtype || !pdf_obj_text_is(subtype, "Form")) goto done;

    if (!pdffilter_decode_stream(str_view(&raw), &stream_dict, &decoded)) goto done;

    PdfMat form_matrix = identity_mat();
    const PdfObj *m = pdf_obj_find(&stream_dict, "Matrix");
    if (m) {
        if (pdf_obj_is_array(m) && m->array_val.len == 6) {
            const PdfObj *a = m->array_val.items;
            form_matrix = make_mat(pdf_obj_as_double(&a[0], 1), pdf_obj_as_double(&a[1], 0), pdf_obj_as_double(&a[2], 0),
                                   pdf_obj_as_double(&a[3], 1), pdf_obj_as_double(&a[4], 0), pdf_obj_as_double(&a[5], 0));
        }
    }

    pdf_obj_copy(&form_resources, resources);
    const PdfObj *r = pdf_obj_find(&stream_dict, "Resources");
    if (r) deref(in->doc_data, in->doc_len, in->table, r, &form_resources);

    push_gstate(in, top(in));
    top(in)->ctm = mat_mul(form_matrix, top(in)->ctm);

    const PdfObj *bbox = pdf_obj_find(&stream_dict, "BBox");
    if (bbox) {
        if (pdf_obj_is_array(bbox) && bbox->array_val.len == 4) {
            const PdfObj *b = bbox->array_val.items;
            double x0 = pdf_obj_as_double(&b[0], 0.0), y0 = pdf_obj_as_double(&b[1], 0.0);
            double x1 = pdf_obj_as_double(&b[2], 0.0), y1 = pdf_obj_as_double(&b[3], 0.0);
            SubPathArray clip_path = {NULL, 0, 0};
            SubPath sp;
            sp.points.items = NULL;
            sp.points.len = sp.points.cap = 0;
            DPoint p[4];
            pdf_mat_transform(&top(in)->ctm, x0, y0, &p[0].x, &p[0].y);
            pdf_mat_transform(&top(in)->ctm, x1, y0, &p[1].x, &p[1].y);
            pdf_mat_transform(&top(in)->ctm, x1, y1, &p[2].x, &p[2].y);
            pdf_mat_transform(&top(in)->ctm, x0, y1, &p[3].x, &p[3].y);
            for (int k = 0; k < 4; ++k) array_push(&sp.points, p[k]);
            sp.closed = true;
            array_push(&clip_path, sp);
            GState *g = top(in);
            ClipMask *next = intersect_mask(
                g->clip, rasterize_fill(&clip_path, in->canvas->width, in->canvas->height, RASTER_FILL_NONZERO));
            clip_release(g->clip);
            g->clip = next;
            subpaths_free(&clip_path);
        }
    }

    ++in->form_depth;
    Interpreter sub;
    interp_init(&sub, in->canvas, in->doc_data, in->doc_len, in->table);
    sub.cache = in->cache;  // a Form XObject's fonts and glyphs are the same document's
    push_gstate(&sub, top(in));
    sub.form_depth = in->form_depth;
    sub.text_output = in->text_output;  // propagate so text inside a Form XObject is extracted too
    sub.marked_output = in->marked_output;
    // A form drawn inside a marked-content sequence is that sequence's content.
    for (size_t i = 0; i < in->marked.len; ++i) {
        Marked mk = in->marked.items[i];
        mk.actual_text = str_from(str_view(&in->marked.items[i].actual_text));
        array_push(&sub.marked, mk);
    }
    interp_run(&sub, str_view(&decoded), &form_resources);
    interp_free(&sub);
    --in->form_depth;

    gstate_free(top(in));
    in->gs.len--;
done:
    pdf_obj_free(&resolved);
    pdf_obj_free(&stream_dict);
    pdf_obj_free(&form_resources);
    str_free(&raw);
    str_free(&decoded);
}

void pdf_page_content(const unsigned char *data, size_t len, const PdfXref *table, const PdfPage *page, Str *out,
                      PdfPageContentStatus *out_status) {
    if (out_status) {
        out_status->streams_total = 0;
        out_status->streams_failed = 0;
    }
    str_clear(out);
    const PdfObj *contents = pdf_obj_find(&page->dict, "Contents");
    if (!contents) return;
    // /Contents is an array of content streams or a single one -- but the
    // array itself is very often an indirect reference (e.g. a linearized
    // PDF that packs the array object into an ObjStm), not an inline
    // array in the page dict. Deref before the IsArray() check: same
    // un-dereferenced-indirect-reference bug class already fixed for
    // /Widths/W/Resources -- here it silently blanked EVERY page of any
    // document whose /Contents was `N 0 R` -> array (caught by a live
    // render of a real linearized textbook PDF, all pages blank).
    PdfObj resolved = PDF_OBJ_INIT;
    deref(data, len, table, contents, &resolved);
    const PdfObj *list = pdf_obj_is_array(&resolved) ? resolved.array_val.items : contents;
    size_t count = pdf_obj_is_array(&resolved) ? resolved.array_val.len : 1;
    PdfObj dict = PDF_OBJ_INIT;
    Str raw = STR_INIT, decoded = STR_INIT;
    for (size_t i = 0; i < count; ++i) {
        const PdfObj *ref = &list[i];
        if (!pdf_obj_is_reference(ref)) continue;
        if (out_status) out_status->streams_total++;
        if (!pdf_xref_resolve_stream(data, len, table, ref->ref_val.num, ref->ref_val.gen, &dict, &raw)) {
            if (out_status) out_status->streams_failed++;
            continue;
        }
        if (!pdffilter_decode_stream(str_view(&raw), &dict, &decoded)) {
            if (out_status) out_status->streams_failed++;
            continue;
        }
        if (out->len > 0) str_push(out, ' ');
        str_append(out, str_view(&decoded));
    }
    pdf_obj_free(&dict);
    str_free(&raw);
    str_free(&decoded);
    pdf_obj_free(&resolved);
}

static void run_top_level(StrView content, PdfCanvas *canvas, const PdfMat *initial_ctm, const PdfObj *resources,
                          const unsigned char *doc_data, size_t doc_len, const PdfXref *table, PdfTextGlyphList *glyphs,
                          PdfMarkedBoxList *marked, PdfRenderCache *cache) {
    Interpreter interp;
    interp_init(&interp, canvas, doc_data, doc_len, table);
    interp.cache = cache;
    GState initial;
    gstate_init(&initial);
    initial.ctm = *initial_ctm;
    array_push(&interp.gs, initial);
    interp.text_output = glyphs;
    interp.marked_output = marked;
    interp_run(&interp, content, resources);
    interp_free(&interp);
}

void pdf_render_content_stream(StrView content, PdfCanvas *canvas, const PdfMat *initial_ctm, const PdfObj *resources,
                               const unsigned char *doc_data, size_t doc_len, const PdfXref *table,
                               PdfRenderCache *cache) {
    run_top_level(content, canvas, initial_ctm, resources, doc_data, doc_len, table, NULL, NULL, cache);
}

void pdf_extract_content_stream_text(StrView content, PdfCanvas *canvas, const PdfMat *initial_ctm,
                                     const PdfObj *resources, const unsigned char *doc_data, size_t doc_len,
                                     const PdfXref *table, PdfTextGlyphList *out_glyphs, PdfMarkedBoxList *out_marked,
                                     PdfRenderCache *cache) {
    run_top_level(content, canvas, initial_ctm, resources, doc_data, doc_len, table, out_glyphs, out_marked, cache);
}
