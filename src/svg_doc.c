#include "svg_doc.h"

#include <ctype.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/umap.h"

#define K_PI 3.14159265358979323846f

// std::min / std::max as the C++ spelled them (the order matters for NaN).
static float min_f(float a, float b) { return (b < a) ? b : a; }
static float max_f(float a, float b) { return (a < b) ? b : a; }

// static_cast<int>(float): out of int's range (or NaN) the C++ was UB; x86
// gave INT_MIN, which this keeps.
static int float_to_int(float v) { return (v >= -2147483648.0f && v < 2147483648.0f) ? (int)v : INT_MIN; }

// static_cast<unsigned>(float), as x86-64 compiled it: a 64-bit
// truncation (0x8000000000000000 out of range or NaN), low 32 bits kept.
static unsigned float_to_unsigned(float v) {
    if (!(v >= -9223372036854775808.0f && v < 9223372036854775808.0f)) return 0;
    return (unsigned)(unsigned long long)(long long)v;
}

static bool sv_is(StrView s, const char *lit) { return sv_eq_cstr(s, lit); }
static bool is_space_c(char c) { return isspace((unsigned char)c) != 0; }
static bool is_stream_space(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

// A 2D affine transform in SVG's own [a c e; b d f] column layout.
typedef struct Matrix {
    float a, b, c, d, e, f;
} Matrix;

static const Matrix kIdentity = {1, 0, 0, 1, 0, 0};

static Matrix mat(float a, float b, float c, float d, float e, float f) {
    Matrix m = {a, b, c, d, e, f};
    return m;
}

// m * o: `o` is applied first, then m -- the composition order SVG uses for
// both nested elements and a transform list.
static Matrix mat_mul(Matrix m, Matrix o) {
    return mat(m.a * o.a + m.c * o.b, m.b * o.a + m.d * o.b, m.a * o.c + m.c * o.d, m.b * o.c + m.d * o.d,
               m.a * o.e + m.c * o.f + m.e, m.b * o.e + m.d * o.f + m.f);
}

static void mat_apply(const Matrix *m, float x, float y, float *ox, float *oy) {
    *ox = m->a * x + m->c * y + m->e;
    *oy = m->b * x + m->d * y + m->f;
}

// Uniform length scale: geometric mean of the axis scales, used for
// stroke widths and font sizes under non-uniform/rotated transforms.
static float mat_length_scale(const Matrix *m) { return sqrtf(fabsf(m->a * m->d - m->b * m->c)); }

static StrView trim(StrView s) {
    size_t begin = 0, end = s.len;
    while (begin < end && is_space_c(s.ptr[begin])) ++begin;
    while (end > begin && is_space_c(s.ptr[end - 1])) --end;
    return sv_make(s.ptr + begin, end - begin);
}

static Str lower(StrView s) {
    Str out = str_from(s);
    for (size_t i = 0; i < out.len; i++) out.ptr[i] = (char)tolower((unsigned char)out.ptr[i]);
    return out;
}

static Str lower_trim(StrView s) { return lower(trim(s)); }

// Reads every number out of a whitespace/comma separated list; also used
// for `points`, `viewBox`, and transform function arguments. (The C++ read
// text.c_str(): an embedded NUL ends the list.)
static void parse_number_list(StrView text, HtmlFloatList *out) {
    Str copy = str_from(text);
    const char *p = str_cstr(&copy);
    while (*p) {
        while (*p && (is_space_c(*p) || *p == ',')) ++p;
        if (!*p) break;
        char *end = NULL;
        const float value = strtof(p, &end);
        if (end == p) {
            ++p;
            continue;
        }
        array_push(out, value);
        p = end;
    }
    str_free(&copy);
}

static bool parse_hex_digit(char ch, unsigned *out) {
    if (ch >= '0' && ch <= '9') {
        *out = (unsigned)(ch - '0');
        return true;
    }
    ch = (char)tolower((unsigned char)ch);
    if (ch >= 'a' && ch <= 'f') {
        *out = (unsigned)(ch - 'a') + 10U;
        return true;
    }
    return false;
}

typedef struct NamedColor {
    const char *name;
    unsigned rgb;
} NamedColor;

static const NamedColor kNamedColors[] = {
    {"black", 0x000000},   {"white", 0xffffff},   {"red", 0xff0000},     {"green", 0x008000},
    {"blue", 0x0000ff},    {"yellow", 0xffff00},  {"orange", 0xffa500},  {"purple", 0x800080},
    {"gray", 0x808080},    {"grey", 0x808080},    {"silver", 0xc0c0c0},  {"maroon", 0x800000},
    {"olive", 0x808000},   {"navy", 0x000080},    {"teal", 0x008080},    {"aqua", 0x00ffff},
    {"cyan", 0x00ffff},    {"fuchsia", 0xff00ff}, {"magenta", 0xff00ff}, {"lime", 0x00ff00},
    {"pink", 0xffc0cb},    {"brown", 0xa52a2a},   {"gold", 0xffd700},    {"indigo", 0x4b0082},
    {"violet", 0xee82ee},  {"tomato", 0xff6347},  {"crimson", 0xdc143c}, {"coral", 0xff7f50},
    {"salmon", 0xfa8072},  {"khaki", 0xf0e68c},   {"beige", 0xf5f5dc},   {"ivory", 0xfffff0},
    {"tan", 0xd2b48c},     {"chocolate", 0xd2691e}, {"orchid", 0xda70d6}, {"plum", 0xdda0dd},
    {"turquoise", 0x40e0d0}, {"skyblue", 0x87ceeb}, {"steelblue", 0x4682b4}, {"royalblue", 0x4169e1},
    {"dodgerblue", 0x1e90ff}, {"darkblue", 0x00008b}, {"darkgreen", 0x006400}, {"darkred", 0x8b0000},
    {"darkgray", 0xa9a9a9}, {"darkgrey", 0xa9a9a9}, {"lightgray", 0xd3d3d3}, {"lightgrey", 0xd3d3d3},
    {"lightblue", 0xadd8e6}, {"lightgreen", 0x90ee90}, {"seagreen", 0x2e8b57}, {"forestgreen", 0x228b22},
    {"slategray", 0x708090}, {"slategrey", 0x708090}, {"dimgray", 0x696969}, {"dimgrey", 0x696969},
    {"whitesmoke", 0xf5f5f5}, {"gainsboro", 0xdcdcdc}, {"firebrick", 0xb22222}, {"goldenrod", 0xdaa520},
    {"rebeccapurple", 0x663399}, {"hotpink", 0xff69b4}, {"deeppink", 0xff1493}, {"lavender", 0xe6e6fa},
    {"mintcream", 0xf5fffa}, {"midnightblue", 0x191970}, {"cornflowerblue", 0x6495ed}, {"limegreen", 0x32cd32},
    {"yellowgreen", 0x9acd32}, {"greenyellow", 0xadff2f}, {"orangered", 0xff4500}, {"darkorange", 0xff8c00},
};

static SvgPaint paint(bool present, unsigned char r, unsigned char g, unsigned char b, unsigned char a) {
    SvgPaint p = {present, r, g, b, a};
    return p;
}

static unsigned char clamp_byte(float v) { return (unsigned char)max_f(0.0f, min_f(255.0f, v)); }

// Parses a CSS color into `out`. Returns false for unrecognised text (the
// caller then leaves the inherited paint alone). "none"/"transparent" are
// recognised and yield an absent/fully transparent paint respectively.
static bool parse_color(StrView raw, SvgPaint current_color, SvgPaint *out) {
    Str text_s = lower_trim(raw);
    const StrView text = str_view(&text_s);
    bool ok = false;
    if (text.len == 0) {
        ok = false;
    } else if (sv_is(text, "none")) {
        *out = paint(false, 0, 0, 0, 255);
        ok = true;
    } else if (sv_is(text, "transparent")) {
        *out = paint(true, 0, 0, 0, 0);
        ok = true;
    } else if (sv_is(text, "currentcolor")) {
        *out = current_color;
        ok = true;
    } else if (text.ptr[0] == '#') {
        const StrView hex = sv_tail(text, 1);
        unsigned digits[8] = {0};
        ok = hex.len == 3 || hex.len == 4 || hex.len == 6 || hex.len == 8;
        for (size_t i = 0; ok && i < hex.len; ++i)
            if (!parse_hex_digit(hex.ptr[i], &digits[i])) ok = false;
        if (ok) {
            out->present = true;
            if (hex.len <= 4) {
                out->r = (unsigned char)(digits[0] * 17U);
                out->g = (unsigned char)(digits[1] * 17U);
                out->b = (unsigned char)(digits[2] * 17U);
                out->a = (unsigned char)(hex.len == 4 ? digits[3] * 17U : 255U);
            } else {
                out->r = (unsigned char)(digits[0] * 16U + digits[1]);
                out->g = (unsigned char)(digits[2] * 16U + digits[3]);
                out->b = (unsigned char)(digits[4] * 16U + digits[5]);
                out->a = (unsigned char)(hex.len == 8 ? digits[6] * 16U + digits[7] : 255U);
            }
        }
    } else if (sv_starts_with(text, SV_LIT("rgb(")) || sv_starts_with(text, SV_LIT("rgba("))) {
        const size_t open = sv_find_char(text, '(', 0), close = sv_find_char(text, ')', 0);
        if (open != SV_NPOS && close != SV_NPOS && close >= open) {
            Str inner = str_from(sv_make(text.ptr + open + 1, close - open - 1));
            for (size_t i = 0; i < inner.len; i++)
                if (inner.ptr[i] == '/') inner.ptr[i] = ' ';
            // A trailing "%" on the alpha channel is the only percentage form
            // handled here; rgb(255, 0, 0) and rgb(255 0 0 / 0.5) are the
            // overwhelmingly common spellings in real inline SVG.
            const bool percent_alpha = inner.len && inner.ptr[inner.len - 1] == '%';
            HtmlFloatList channels = {NULL, 0, 0};
            parse_number_list(str_view(&inner), &channels);
            if (channels.len >= 3) {
                out->present = true;
                out->r = clamp_byte(channels.items[0]);
                out->g = clamp_byte(channels.items[1]);
                out->b = clamp_byte(channels.items[2]);
                const float alpha = channels.len >= 4 ? (percent_alpha ? channels.items[3] / 100.0f : channels.items[3]) : 1.0f;
                out->a = clamp_byte(alpha * 255.0f);
                ok = true;
            }
            array_free(&channels);
            str_free(&inner);
        }
    } else {
        for (size_t k = 0; k < sizeof kNamedColors / sizeof kNamedColors[0]; k++) {
            if (!sv_is(text, kNamedColors[k].name)) continue;
            const unsigned v = kNamedColors[k].rgb;
            *out = paint(true, (unsigned char)(v >> 16), (unsigned char)((v >> 8) & 0xffU), (unsigned char)(v & 0xffU), 255);
            ok = true;
            break;
        }
    }
    str_free(&text_s);
    return ok;
}

// The inherited presentation state every SVG element contributes to.
typedef struct SvgStyle {
    SvgPaint fill;  // SVG's initial fill is black
    SvgPaint stroke;  // and its initial stroke is none
    float stroke_width;
    float opacity;  // accumulated group opacity
    float fill_opacity, stroke_opacity;
    float font_size;
    Str text_anchor;
    bool even_odd;  // fill-rule (inherited; nonzero by default)
    bool hidden;    // display:none / visibility:hidden
    SvgPaint color;  // CSS `color`, the target of currentColor
} SvgStyle;

static void style_init(SvgStyle *s) {
    memset(s, 0, sizeof *s);
    s->fill = paint(true, 0, 0, 0, 255);
    s->stroke = paint(false, 0, 0, 0, 255);
    s->stroke_width = 1.0f;
    s->opacity = 1.0f;
    s->fill_opacity = 1.0f;
    s->stroke_opacity = 1.0f;
    s->font_size = 16.0f;
    str_set(&s->text_anchor, SV_LIT("start"));
    s->color = paint(true, 0, 0, 0, 255);
}

static void style_copy(SvgStyle *dst, const SvgStyle *src) {
    *dst = *src;
    dst->text_anchor = str_from(str_view(&src->text_anchor));
}

static void style_free(SvgStyle *s) { str_free(&s->text_anchor); }

// One rule of a <style> sheet inside the SVG, for the simple selectors a
// generated SVG uses: `tag`, `.class`, `tag.class` and `*` (a comma list
// becomes one rule per selector). Anything more (descendants, ids,
// attributes, pseudo-classes) is skipped rather than guessed at.
typedef struct SheetRule {
    Str tag;  // empty = any
    Str cls;  // empty = any
    Str decls;
} SheetRule;

typedef struct SheetRules {
    SheetRule *items;
    size_t len, cap;
} SheetRules;

static void sheet_free(SheetRules *sheet) {
    for (size_t i = 0; i < sheet->len; i++) {
        str_free(&sheet->items[i].tag);
        str_free(&sheet->items[i].cls);
        str_free(&sheet->items[i].decls);
    }
    array_free(sheet);
}

static void parse_decls(StrView text, UMap *props) {
    // std::getline(..., ';') over the text.
    StrView rest = text, decl;
    while (sv_split_next(&rest, ';', &decl)) {
        const size_t colon = sv_find_char(decl, ':', 0);
        if (colon == SV_NPOS) continue;
        Str key = lower_trim(sv_make(decl.ptr, colon));
        umap_set(props, str_view(&key), trim(sv_tail(decl, colon + 1)));
        str_free(&key);
    }
}

static bool has_class(const DomNode *node, StrView cls) {
    const Str *v = dom_attr(node, "class");
    if (!v) return false;
    const StrView s = str_view(v);
    size_t i = 0;
    while (i < s.len) {
        while (i < s.len && is_stream_space(s.ptr[i])) i++;
        const size_t start = i;
        while (i < s.len && !is_stream_space(s.ptr[i])) i++;
        if (i > start && sv_eq(sv_make(s.ptr + start, i - start), cls)) return true;
    }
    return false;
}

// Presentation properties come from attributes, then the <style> sheet's
// matching rules, then style="" -- each overriding the last, the CSS
// cascade's order for SVG presentation attributes, author rules and
// inline style.
static void presentation_props(const DomNode *node, const SheetRules *sheet, UMap *props) {
    static const char *const kKeys[] = {"fill", "stroke", "stroke-width", "opacity", "fill-opacity", "stroke-opacity",
                                        "font-size", "text-anchor", "fill-rule", "display", "visibility", "color", "transform"};
    for (size_t k = 0; k < sizeof kKeys / sizeof kKeys[0]; k++) {
        const Str *v = dom_attr(node, kKeys[k]);
        if (v) umap_set(props, sv_from_cstr(kKeys[k]), str_view(v));
    }
    if (sheet) {
        // A class selector outranks a bare tag one, as its specificity does.
        for (int pass = 0; pass < 2; ++pass)
            for (size_t r = 0; r < sheet->len; r++) {
                const SheetRule *rule = &sheet->items[r];
                if ((pass == 1) != (rule->cls.len != 0)) continue;
                if (rule->tag.len && !sv_eq(str_view(&rule->tag), str_view(&node->tag))) continue;
                if (rule->cls.len && !has_class(node, str_view(&rule->cls))) continue;
                parse_decls(str_view(&rule->decls), props);
            }
    }
    const Str *style = dom_attr(node, "style");
    if (style) parse_decls(str_view(style), props);
}

static void collect_sheet(const DomNode *node, SheetRules *sheet) {
    if (node->type != DOM_ELEMENT) return;
    if (sv_is(str_view(&node->tag), "style")) {
        Str css = STR_INIT;
        for (size_t i = 0; i < node->children.len; i++) {
            const DomNode *child = node->children.items[i];
            if (child->type == DOM_TEXT) str_append(&css, str_view(&child->text));
        }
        for (size_t c; (c = sv_find(str_view(&css), SV_LIT("/*"), 0)) != SV_NPOS;) {
            const size_t e = sv_find(str_view(&css), SV_LIT("*/"), c + 2);
            str_erase(&css, c, e == SV_NPOS ? SV_NPOS : e + 2 - c);
        }
        const StrView cv = str_view(&css);
        size_t pos = 0;
        while (pos < cv.len) {
            const size_t open = sv_find_char(cv, '{', pos);
            if (open == SV_NPOS) break;
            const size_t close = sv_find_char(cv, '}', open);
            if (close == SV_NPOS) break;
            const StrView decls = sv_make(cv.ptr + open + 1, close - open - 1);
            StrView rest = sv_make(cv.ptr + pos, open - pos), piece;
            while (sv_split_next(&rest, ',', &piece)) {
                const StrView sel = trim(piece);
                if (sel.len == 0 || sv_find_any(sel, " >+~:[#", 0) != SV_NPOS) continue;
                SheetRule rule;
                memset(&rule, 0, sizeof rule);
                const size_t dot = sv_find_char(sel, '.', 0);
                rule.tag = lower(sv_make(sel.ptr, dot == SV_NPOS ? sel.len : dot));
                if (sv_is(str_view(&rule.tag), "*")) str_clear(&rule.tag);
                if (dot != SV_NPOS) rule.cls = str_from(sv_tail(sel, dot + 1));
                if (sv_find_char(str_view(&rule.cls), '.', 0) != SV_NPOS) {
                    str_free(&rule.tag);
                    str_free(&rule.cls);
                    continue;
                }
                rule.decls = str_from(decls);
                array_push(sheet, rule);
            }
            pos = close + 1;
        }
        str_free(&css);
        return;
    }
    for (size_t i = 0; i < node->children.len; i++) collect_sheet(node->children.items[i], sheet);
}

static float parse_length(StrView text, float fallback) {
    Str copy = str_from(text);
    char *end = NULL;
    const float value = strtof(str_cstr(&copy), &end);
    const bool none = end == str_cstr(&copy);
    str_free(&copy);
    return none ? fallback : value;
}

static float attr_f(const DomNode *node, const char *key, float fallback) {
    const Str *v = dom_attr(node, key);
    return v ? parse_length(str_view(v), fallback) : fallback;
}

static Matrix parse_transform(StrView text) {
    Matrix result = kIdentity;
    size_t pos = 0;
    while (pos < text.len) {
        const size_t open = sv_find_char(text, '(', pos);
        if (open == SV_NPOS) break;
        const size_t close = sv_find_char(text, ')', open);
        if (close == SV_NPOS) break;
        Str name_s = lower_trim(sv_make(text.ptr + pos, open - pos));
        const StrView name = str_view(&name_s);
        HtmlFloatList args = {NULL, 0, 0};
        parse_number_list(sv_make(text.ptr + open + 1, close - open - 1), &args);
        const float *a = args.items;
        const size_t n = args.len;
        pos = close + 1;
        Matrix m = kIdentity;
        bool known = true;
        if (sv_is(name, "translate") && n) {
            m.e = a[0];
            m.f = n > 1 ? a[1] : 0.0f;
        } else if (sv_is(name, "scale") && n) {
            m.a = a[0];
            m.d = n > 1 ? a[1] : a[0];
        } else if (sv_is(name, "rotate") && n) {
            const float rad = a[0] * K_PI / 180.0f;
            const Matrix rotation = mat(cosf(rad), sinf(rad), -sinf(rad), cosf(rad), 0, 0);
            if (n >= 3) {
                const Matrix to = mat(1, 0, 0, 1, a[1], a[2]), back = mat(1, 0, 0, 1, -a[1], -a[2]);
                m = mat_mul(mat_mul(to, rotation), back);
            } else {
                m = rotation;
            }
        } else if (sv_is(name, "skewx") && n) {
            m.c = tanf(a[0] * K_PI / 180.0f);
        } else if (sv_is(name, "skewy") && n) {
            m.b = tanf(a[0] * K_PI / 180.0f);
        } else if (sv_is(name, "matrix") && n >= 6) {
            m = mat(a[0], a[1], a[2], a[3], a[4], a[5]);
        } else {
            known = false;
        }
        array_free(&args);
        str_free(&name_s);
        if (!known) continue;
        result = mat_mul(result, m);
    }
    return result;
}

static void push2(HtmlFloatList *pts, float x, float y) {
    array_push(pts, x);
    array_push(pts, y);
}

static void append_cubic(HtmlFloatList *pts, float x0, float y0, float cx1, float cy1, float cx2, float cy2, float x1, float y1) {
    const int kSegments = 16;
    for (int i = 1; i <= kSegments; ++i) {
        const float t = (float)i / (float)kSegments, u = 1.0f - t;
        push2(pts, u * u * u * x0 + 3.0f * u * u * t * cx1 + 3.0f * u * t * t * cx2 + t * t * t * x1,
              u * u * u * y0 + 3.0f * u * u * t * cy1 + 3.0f * u * t * t * cy2 + t * t * t * y1);
    }
}

static void append_quadratic(HtmlFloatList *pts, float x0, float y0, float cx, float cy, float x1, float y1) {
    const int kSegments = 12;
    for (int i = 1; i <= kSegments; ++i) {
        const float t = (float)i / (float)kSegments, u = 1.0f - t;
        push2(pts, u * u * x0 + 2.0f * u * t * cx + t * t * x1, u * u * y0 + 2.0f * u * t * cy + t * t * y1);
    }
}

static float arc_angle(float ux, float uy, float vx, float vy) {
    const float dot = ux * vx + uy * vy, len = sqrtf((ux * ux + uy * uy) * (vx * vx + vy * vy));
    const float a = acosf(max_f(-1.0f, min_f(1.0f, len == 0.0f ? 1.0f : dot / len)));
    return (ux * vy - uy * vx) < 0.0f ? -a : a;
}

// SVG elliptical arc, converted from endpoint to center parameterization
// per the SVG implementation notes (F.6.5), then flattened.
static void append_arc(HtmlFloatList *pts, float x0, float y0, float rx, float ry, float rotation_deg, bool large_arc, bool sweep,
                       float x1, float y1) {
    if (x0 == x1 && y0 == y1) return;
    rx = fabsf(rx);
    ry = fabsf(ry);
    if (rx == 0.0f || ry == 0.0f) {
        push2(pts, x1, y1);
        return;
    }
    const float phi = rotation_deg * K_PI / 180.0f, cos_phi = cosf(phi), sin_phi = sinf(phi);
    const float dx = (x0 - x1) / 2.0f, dy = (y0 - y1) / 2.0f;
    const float x1p = cos_phi * dx + sin_phi * dy, y1p = -sin_phi * dx + cos_phi * dy;
    const float lambda = (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry);
    if (lambda > 1.0f) {
        const float s = sqrtf(lambda);
        rx *= s;
        ry *= s;
    }
    const float num = rx * rx * ry * ry - rx * rx * y1p * y1p - ry * ry * x1p * x1p;
    const float den = rx * rx * y1p * y1p + ry * ry * x1p * x1p;
    float coef = den == 0.0f ? 0.0f : sqrtf(max_f(0.0f, num / den));
    if (large_arc == sweep) coef = -coef;
    const float cxp = coef * (rx * y1p / ry), cyp = coef * (-ry * x1p / rx);
    const float cx = cos_phi * cxp - sin_phi * cyp + (x0 + x1) / 2.0f, cy = sin_phi * cxp + cos_phi * cyp + (y0 + y1) / 2.0f;
    const float theta1 = arc_angle(1.0f, 0.0f, (x1p - cxp) / rx, (y1p - cyp) / ry);
    float delta = arc_angle((x1p - cxp) / rx, (y1p - cyp) / ry, (-x1p - cxp) / rx, (-y1p - cyp) / ry);
    if (!sweep && delta > 0.0f) delta -= 2.0f * K_PI;
    else if (sweep && delta < 0.0f) delta += 2.0f * K_PI;
    const int raw_segments = float_to_int(ceilf(fabsf(delta) / (K_PI / 16.0f)));
    const int segments = 4 < raw_segments ? raw_segments : 4;
    for (int i = 1; i <= segments; ++i) {
        const float t = theta1 + delta * (float)i / (float)segments;
        const float ex = rx * cosf(t), ey = ry * sinf(t);
        push2(pts, cos_phi * ex - sin_phi * ey + cx, sin_phi * ex + cos_phi * ey + cy);
    }
    // Land exactly on the endpoint regardless of accumulated rounding.
    pts->items[pts->len - 2] = x1;
    pts->items[pts->len - 1] = y1;
}

// Splits path data into tokens: single-letter commands and numbers. SVG
// allows "1.5.5" (two numbers) and "3-4" (3 and -4) without separators, and
// flags in arcs are single digits that may be run together ("0 01 5,5").
static void tokenize_path(StrView data, StrList *tokens) {
    size_t i = 0;
    const char *d = data.ptr;
    while (i < data.len) {
        const char ch = d[i];
        if (is_space_c(ch) || ch == ',') {
            ++i;
            continue;
        }
        if (isalpha((unsigned char)ch)) {
            strlist_push(tokens, sv_make(&d[i], 1));
            ++i;
            continue;
        }
        const size_t start = i;
        bool sign_only = false;
        if (ch == '+' || ch == '-') {
            ++i;
            sign_only = true;
        }
        bool seen_dot = false, seen_exp = false;
        while (i < data.len) {
            const char c = d[i];
            if (isdigit((unsigned char)c)) {
                ++i;
            } else if (c == '.' && !seen_dot && !seen_exp) {
                seen_dot = true;
                ++i;
            } else if ((c == 'e' || c == 'E') && !seen_exp && i + 1 < data.len &&
                       (isdigit((unsigned char)d[i + 1]) || d[i + 1] == '-' || d[i + 1] == '+')) {
                seen_exp = true;
                ++i;
                if (d[i] == '-' || d[i] == '+') ++i;
            } else {
                break;
            }
            sign_only = false;
        }
        if (i == start || sign_only) {
            ++i;
            continue;
        }
        strlist_push(tokens, sv_make(d + start, i - start));
    }
}

typedef struct PathParser {
    SvgSubpathList *subpaths;
    StrList tokens;
    float cx, cy;
} PathParser;

static SvgSubpath *current_subpath(PathParser *p) {
    SvgSubpathList *s = p->subpaths;
    if (s->len == 0 || s->items[s->len - 1].closed) {
        SvgSubpath sp;
        memset(&sp, 0, sizeof sp);
        push2(&sp.points, p->cx, p->cy);
        array_push(s, sp);
    }
    return &s->items[s->len - 1];
}

static bool token_is_alpha(const PathParser *p, size_t index) { return isalpha((unsigned char)p->tokens.items[index].ptr[0]) != 0; }

static bool path_number(const PathParser *p, size_t index, float *out) {
    if (index >= p->tokens.len || token_is_alpha(p, index)) return false;
    *out = strtof(str_cstr(&p->tokens.items[index]), NULL);
    return true;
}

// Arc flags may be glued to each other or to the following number
// ("1 0 0 1 10 10" vs "1001010"): split a multi-digit token into flags.
static bool path_flag(const PathParser *p, size_t *index, bool *out, Str *carry) {
    if (carry->len) {
        *out = carry->ptr[0] == '1';
        str_erase(carry, 0, 1);
        return true;
    }
    if (*index >= p->tokens.len || token_is_alpha(p, *index)) return false;
    const Str *tok = &p->tokens.items[(*index)++];
    *out = tok->ptr[0] == '1';
    if (tok->len > 1) str_set(carry, sv_tail(str_view(tok), 1));
    return true;
}

void svg_parse_path_data(StrView data, SvgSubpathList *subpaths) {
    PathParser p;
    memset(&p, 0, sizeof p);
    p.subpaths = subpaths;
    tokenize_path(data, &p.tokens);
    size_t i = 0;
    char op = 0;
    float start_x = 0, start_y = 0;
    float last_ctrl_x = 0, last_ctrl_y = 0;  // for S/T reflection
    char last_op = 0;
    while (i < p.tokens.len) {
        if (token_is_alpha(&p, i)) {
            op = p.tokens.items[i].ptr[0];
            ++i;
        } else if (op == 0) {
            ++i;
            continue;
        } else if (op == 'M') {
            op = 'L';  // implicit lineto after moveto
        } else if (op == 'm') {
            op = 'l';
        }
        const bool relative = islower((unsigned char)op) != 0;
        const char cmd = (char)toupper((unsigned char)op);
        float a = 0, b = 0, c = 0, d = 0, e = 0, f = 0;
        if (cmd == 'Z') {
            if (subpaths->len && !subpaths->items[subpaths->len - 1].closed) {
                subpaths->items[subpaths->len - 1].closed = true;
                p.cx = start_x;
                p.cy = start_y;
            }
            last_op = 'Z';
            // A number straight after Z has no command to belong to (Z takes
            // none): an error, so the path stops here as SVG says. The C++
            // never advanced past it and looped forever ("M1 1Z5 5").
            if (i < p.tokens.len && !token_is_alpha(&p, i)) break;
            continue;
        }
        if (cmd == 'M') {
            if (!path_number(&p, i, &a) || !path_number(&p, i + 1, &b)) break;
            i += 2;
            if (relative) {
                a += p.cx;
                b += p.cy;
            }
            p.cx = a;
            p.cy = b;
            start_x = p.cx;
            start_y = p.cy;
            SvgSubpath sp;
            memset(&sp, 0, sizeof sp);
            push2(&sp.points, p.cx, p.cy);
            array_push(subpaths, sp);
        } else if (cmd == 'L') {
            if (!path_number(&p, i, &a) || !path_number(&p, i + 1, &b)) break;
            i += 2;
            if (relative) {
                a += p.cx;
                b += p.cy;
            }
            SvgSubpath *sp = current_subpath(&p);
            p.cx = a;
            p.cy = b;
            push2(&sp->points, p.cx, p.cy);
        } else if (cmd == 'H') {
            if (!path_number(&p, i, &a)) break;
            ++i;
            SvgSubpath *sp = current_subpath(&p);
            p.cx = relative ? p.cx + a : a;
            push2(&sp->points, p.cx, p.cy);
        } else if (cmd == 'V') {
            if (!path_number(&p, i, &a)) break;
            ++i;
            SvgSubpath *sp = current_subpath(&p);
            p.cy = relative ? p.cy + a : a;
            push2(&sp->points, p.cx, p.cy);
        } else if (cmd == 'C') {
            if (!path_number(&p, i, &a) || !path_number(&p, i + 1, &b) || !path_number(&p, i + 2, &c) || !path_number(&p, i + 3, &d) ||
                !path_number(&p, i + 4, &e) || !path_number(&p, i + 5, &f))
                break;
            i += 6;
            if (relative) {
                a += p.cx; b += p.cy; c += p.cx; d += p.cy; e += p.cx; f += p.cy;
            }
            SvgSubpath *sp = current_subpath(&p);
            append_cubic(&sp->points, p.cx, p.cy, a, b, c, d, e, f);
            last_ctrl_x = c; last_ctrl_y = d; p.cx = e; p.cy = f;
        } else if (cmd == 'S') {
            if (!path_number(&p, i, &c) || !path_number(&p, i + 1, &d) || !path_number(&p, i + 2, &e) || !path_number(&p, i + 3, &f)) break;
            i += 4;
            if (relative) {
                c += p.cx; d += p.cy; e += p.cx; f += p.cy;
            }
            const bool reflect = last_op == 'C' || last_op == 'S';
            a = reflect ? 2.0f * p.cx - last_ctrl_x : p.cx;
            b = reflect ? 2.0f * p.cy - last_ctrl_y : p.cy;
            SvgSubpath *sp = current_subpath(&p);
            append_cubic(&sp->points, p.cx, p.cy, a, b, c, d, e, f);
            last_ctrl_x = c; last_ctrl_y = d; p.cx = e; p.cy = f;
        } else if (cmd == 'Q') {
            if (!path_number(&p, i, &a) || !path_number(&p, i + 1, &b) || !path_number(&p, i + 2, &c) || !path_number(&p, i + 3, &d)) break;
            i += 4;
            if (relative) {
                a += p.cx; b += p.cy; c += p.cx; d += p.cy;
            }
            SvgSubpath *sp = current_subpath(&p);
            append_quadratic(&sp->points, p.cx, p.cy, a, b, c, d);
            last_ctrl_x = a; last_ctrl_y = b; p.cx = c; p.cy = d;
        } else if (cmd == 'T') {
            if (!path_number(&p, i, &c) || !path_number(&p, i + 1, &d)) break;
            i += 2;
            if (relative) {
                c += p.cx; d += p.cy;
            }
            const bool reflect = last_op == 'Q' || last_op == 'T';
            a = reflect ? 2.0f * p.cx - last_ctrl_x : p.cx;
            b = reflect ? 2.0f * p.cy - last_ctrl_y : p.cy;
            SvgSubpath *sp = current_subpath(&p);
            append_quadratic(&sp->points, p.cx, p.cy, a, b, c, d);
            last_ctrl_x = a; last_ctrl_y = b; p.cx = c; p.cy = d;
        } else if (cmd == 'A') {
            bool large = false, sweep = false;
            Str carry = STR_INIT;
            bool ok = path_number(&p, i, &a) && path_number(&p, i + 1, &b) && path_number(&p, i + 2, &c);
            if (ok) {
                i += 3;
                ok = path_flag(&p, &i, &large, &carry) && path_flag(&p, &i, &sweep, &carry);
            }
            if (ok) {
                if (carry.len) {
                    e = strtof(str_cstr(&carry), NULL);
                    ok = path_number(&p, i, &f);
                    if (ok) ++i;
                } else {
                    ok = path_number(&p, i, &e) && path_number(&p, i + 1, &f);
                    if (ok) i += 2;
                }
            }
            str_free(&carry);
            if (!ok) break;
            if (relative) {
                e += p.cx;
                f += p.cy;
            }
            SvgSubpath *sp = current_subpath(&p);
            append_arc(&sp->points, p.cx, p.cy, a, b, c, large, sweep, e, f);
            p.cx = e;
            p.cy = f;
        } else {
            ++i;
            continue;
        }
        last_op = cmd;
    }
    strlist_free(&p.tokens);
}

void svg_subpath_list_free(SvgSubpathList *list) {
    for (size_t i = 0; i < list->len; i++) array_free(&list->items[i].points);
    array_free(list);
}

typedef struct UintVec {
    unsigned *items;
    size_t len, cap;
} UintVec;

static inline float tri_cross(const float *raw, unsigned a, unsigned b, unsigned c) {
    const float ax = raw[(size_t)a * 2U], ay = raw[(size_t)a * 2U + 1U];
    const float bx = raw[(size_t)b * 2U], by = raw[(size_t)b * 2U + 1U];
    const float cx = raw[(size_t)c * 2U], cy = raw[(size_t)c * 2U + 1U];
    return (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
}

static void push3(HtmlUintList *out, unsigned a, unsigned b, unsigned c) {
    array_push(out, a);
    array_push(out, b);
    array_push(out, c);
}

void svg_triangulate_polygon(const float *raw, size_t len, HtmlUintList *out) {
    out->len = 0;
    // Drop consecutive duplicates and an explicit closing point so the
    // ear test never sees a zero-length edge.
    UintVec idx = {NULL, 0, 0};
    const size_t n = len / 2;
    for (size_t i = 0; i < n; ++i) {
        if (idx.len && raw[(size_t)array_last(&idx) * 2U] == raw[i * 2] && raw[(size_t)array_last(&idx) * 2U + 1U] == raw[i * 2 + 1]) continue;
        array_push(&idx, (unsigned)i);
    }
    while (idx.len > 1 && raw[(size_t)idx.items[0] * 2U] == raw[(size_t)array_last(&idx) * 2U] &&
           raw[(size_t)idx.items[0] * 2U + 1U] == raw[(size_t)array_last(&idx) * 2U + 1U])
        idx.len--;
    if (idx.len < 3) {
        array_free(&idx);
        return;
    }
    float area = 0.0f;
    for (size_t i = 0; i < idx.len; ++i) {
        const unsigned a = idx.items[i], b = idx.items[(i + 1) % idx.len];
        area += raw[(size_t)a * 2U] * raw[(size_t)b * 2U + 1U] - raw[(size_t)b * 2U] * raw[(size_t)a * 2U + 1U];
    }
    // Emit with negative cross (screen counter-clockwise, see the header):
    // reverse the working order when the input winds the other way.
    if (area > 0.0f)
        for (size_t i = 0; i < idx.len / 2; i++) {
            const unsigned t = idx.items[i];
            idx.items[i] = idx.items[idx.len - 1 - i];
            idx.items[idx.len - 1 - i] = t;
        }
    UintVec work = idx;  // idx is not used again
    size_t guard = 0;
    while (work.len > 3 && guard < work.len * work.len + 16) {
        bool clipped = false;
        for (size_t i = 0; i < work.len; ++i) {
            const unsigned a = work.items[(i + work.len - 1) % work.len], b = work.items[i], c = work.items[(i + 1) % work.len];
            if (tri_cross(raw, a, b, c) >= 0.0f) continue;  // reflex or collinear vertex, not an ear
            bool blocked = false;
            for (size_t k = 0; k < work.len; k++) {
                const unsigned q = work.items[k];
                if (q == a || q == b || q == c) continue;
                if (tri_cross(raw, a, b, q) <= 0.0f && tri_cross(raw, b, c, q) <= 0.0f && tri_cross(raw, c, a, q) <= 0.0f) {
                    blocked = true;
                    break;
                }
            }
            if (blocked) continue;
            push3(out, a, b, c);
            array_remove(&work, i);
            clipped = true;
            break;
        }
        ++guard;
        if (!clipped) break;
    }
    if (work.len == 3 && tri_cross(raw, work.items[0], work.items[1], work.items[2]) < 0.0f) {
        push3(out, work.items[0], work.items[1], work.items[2]);
    } else if (work.len >= 3) {
        // Self-intersecting or otherwise unclippable: fan from the first
        // vertex so the shape is at least visible, orienting each triangle.
        for (size_t i = 2; i < work.len; ++i) {
            const unsigned a = work.items[0];
            unsigned b = work.items[i - 1], c = work.items[i];
            if (tri_cross(raw, a, b, c) > 0.0f) {
                const unsigned t = b;
                b = c;
                c = t;
            }
            push3(out, a, b, c);
        }
    }
    array_free(&work);
}

static void view_box_of(const DomNode *svg, HtmlFloatList *vb) {
    const Str *v = dom_attr(svg, "viewbox");
    if (v) parse_number_list(str_view(v), vb);
}

static bool view_box_usable(const HtmlFloatList *vb) { return vb->len == 4 && vb->items[2] > 0.0f && vb->items[3] > 0.0f; }

bool svg_intrinsic_size(const DomNode *svg, float *width, float *height) {
    const float w = attr_f(svg, "width", 0.0f), h = attr_f(svg, "height", 0.0f);
    HtmlFloatList vb = {NULL, 0, 0};
    view_box_of(svg, &vb);
    const bool has_view_box = view_box_usable(&vb);
    bool ok = false;
    if (w > 0.0f && h > 0.0f) {
        *width = w;
        *height = h;
        ok = true;
    } else if (has_view_box) {
        if (w > 0.0f) {
            *width = w;
            *height = w * vb.items[3] / vb.items[2];
        } else if (h > 0.0f) {
            *height = h;
            *width = h * vb.items[2] / vb.items[3];
        } else {
            *width = vb.items[2];
            *height = vb.items[3];
        }
        ok = true;
    }
    array_free(&vb);
    return ok;
}

// The matrix that fits an element's viewBox into a width x height viewport
// with preserveAspectRatio (xMidYMid meet by default); without a viewBox,
// user units map onto `natural_w` x `natural_h`.
static Matrix view_box_matrix(const DomNode *svg, float width, float height, float natural_w, float natural_h) {
    HtmlFloatList vb = {NULL, 0, 0};
    view_box_of(svg, &vb);
    // Rejects only what is <= 0, as the C++ did: a NaN size here is used
    // (unlike view_box_usable's `> 0`, which the other callers want).
    if (vb.len != 4 || vb.items[2] <= 0.0f || vb.items[3] <= 0.0f) {
        array_free(&vb);
        return mat(width / max_f(1.0f, natural_w), 0, 0, height / max_f(1.0f, natural_h), 0, 0);
    }
    float sx = width / vb.items[2], sy = height / vb.items[3];
    const Str *par_attr = dom_attr(svg, "preserveaspectratio");
    Str par_s = par_attr ? lower(str_view(par_attr)) : (Str)STR_INIT;
    const StrView par = str_view(&par_s);
    float tx = 0.0f, ty = 0.0f;
    if (!sv_is(par, "none")) {
        const bool slice = sv_find(par, SV_LIT("slice"), 0) != SV_NPOS;
        const float s = slice ? max_f(sx, sy) : min_f(sx, sy);
        sx = sy = s;
        const float extra_x = width - vb.items[2] * s, extra_y = height - vb.items[3] * s;
        float ax = 0.5f, ay = 0.5f;
        if (sv_find(par, SV_LIT("xmin"), 0) != SV_NPOS) ax = 0.0f;
        else if (sv_find(par, SV_LIT("xmax"), 0) != SV_NPOS) ax = 1.0f;
        if (sv_find(par, SV_LIT("ymin"), 0) != SV_NPOS) ay = 0.0f;
        else if (sv_find(par, SV_LIT("ymax"), 0) != SV_NPOS) ay = 1.0f;
        tx = extra_x * ax;
        ty = extra_y * ay;
    }
    const Matrix m = mat(sx, 0, 0, sy, tx - vb.items[0] * sx, ty - vb.items[1] * sy);
    str_free(&par_s);
    array_free(&vb);
    return m;
}

typedef struct Builder {
    const DomNode *root;
    SvgDisplayList *out;
    SheetRules sheet;
    // The viewport in user units, what a percentage length is a share of.
    float vw, vh;
} Builder;

// A length attribute: a number, or a percentage of the viewport's width
// (axis 0), height (1) or normalized diagonal (2, SVG's rule for radii).
static float len_attr(const Builder *bld, const DomNode *node, const char *key, float fallback, int axis) {
    const Str *a = dom_attr(node, key);
    if (!a) return fallback;
    const StrView v = trim(str_view(a));
    if (v.len == 0 || v.ptr[v.len - 1] != '%') return parse_length(v, fallback);
    const float ref = axis == 0 ? bld->vw : axis == 1 ? bld->vh : sqrtf((bld->vw * bld->vw + bld->vh * bld->vh) / 2.0f);
    return parse_length(sv_make(v.ptr, v.len - 1), 0.0f) / 100.0f * ref;
}

static const DomNode *find_by_id(const DomNode *node, StrView id) {
    if (node->type == DOM_ELEMENT && sv_eq(dom_node_id(node), id)) return node;
    for (size_t i = 0; i < node->children.len; i++) {
        const DomNode *found = find_by_id(node->children.items[i], id);
        if (found) return found;
    }
    return NULL;
}

static StrView prop_get(const UMap *props, const char *key) { return umap_get_view(props, sv_from_cstr(key)); }
static bool prop_has(const UMap *props, const char *key) { return umap_has(props, sv_from_cstr(key)); }

// Flat approximation of a gradient: the average of its stops. Real
// gradient painting is listed as outstanding in svg_doc.h.
static bool resolve_gradient(const Builder *bld, StrView url, SvgPaint current_color, SvgPaint *resolved) {
    const size_t hash = sv_find_char(url, '#', 0), close = sv_find_char(url, ')', 0);
    if (hash == SV_NPOS) return false;
    const StrView id = sv_sub(url, hash + 1, close == SV_NPOS ? SV_NPOS : close - hash - 1);
    const DomNode *gradient = find_by_id(bld->root, trim(id));
    if (!gradient) return false;
    unsigned r = 0, g = 0, b = 0, a = 0, count = 0;
    for (size_t i = 0; i < gradient->children.len; i++) {
        const DomNode *stop = gradient->children.items[i];
        if (stop->type != DOM_ELEMENT || !sv_is(str_view(&stop->tag), "stop")) continue;
        UMap props = UMAP_INIT;
        presentation_props(stop, NULL, &props);
        SvgPaint p = paint(false, 0, 0, 0, 255);
        StrView color = prop_has(&props, "stop-color") ? prop_get(&props, "stop-color") : sv_make("", 0);
        if (color.len == 0) {
            const Str *attr = dom_attr(stop, "stop-color");
            if (attr) color = str_view(attr);
        }
        const bool ok = parse_color(color, current_color, &p) && p.present;
        umap_free(&props);
        if (!ok) continue;
        float stop_opacity = 1.0f;
        const Str *so = dom_attr(stop, "stop-opacity");
        if (so) stop_opacity = parse_length(str_view(so), 1.0f);
        r += p.r;
        g += p.g;
        b += p.b;
        a += float_to_unsigned((float)p.a * stop_opacity);
        ++count;
    }
    if (!count) return false;
    *resolved = paint(true, (unsigned char)(r / count), (unsigned char)(g / count), (unsigned char)(b / count), (unsigned char)(a / count));
    return true;
}

static void apply_paint(const Builder *bld, StrView value, SvgPaint current_color, SvgPaint *target) {
    Str lv = lower_trim(value);
    const bool url = sv_starts_with(str_view(&lv), SV_LIT("url("));
    str_free(&lv);
    if (url) {
        SvgPaint resolved;
        if (resolve_gradient(bld, value, current_color, &resolved)) *target = resolved;
        return;
    }
    SvgPaint parsed = paint(false, 0, 0, 0, 255);
    if (parse_color(value, current_color, &parsed)) *target = parsed;
}

static float clamp01(float v) { return max_f(0.0f, min_f(1.0f, v)); }

static bool prop_is_lower(const UMap *props, const char *key, const char *want) {
    Str v = lower_trim(prop_get(props, key));
    const bool yes = sv_is(str_view(&v), want);
    str_free(&v);
    return yes;
}

// `style` (initialised) becomes `parent` with `node`'s own presentation
// applied; `matrix` picks up its transform.
static void inherit(const Builder *bld, const DomNode *node, const SvgStyle *parent, Matrix *matrix, SvgStyle *style) {
    style_copy(style, parent);
    UMap props = UMAP_INIT;
    presentation_props(node, &bld->sheet, &props);
    if (prop_has(&props, "color")) {
        SvgPaint c = paint(false, 0, 0, 0, 255);
        if (parse_color(prop_get(&props, "color"), style->color, &c) && c.present) style->color = c;
    }
    if (prop_has(&props, "fill")) apply_paint(bld, prop_get(&props, "fill"), style->color, &style->fill);
    if (prop_has(&props, "stroke")) apply_paint(bld, prop_get(&props, "stroke"), style->color, &style->stroke);
    if (prop_has(&props, "stroke-width")) style->stroke_width = parse_length(prop_get(&props, "stroke-width"), style->stroke_width);
    if (prop_has(&props, "opacity")) style->opacity *= clamp01(parse_length(prop_get(&props, "opacity"), 1.0f));
    if (prop_has(&props, "fill-opacity")) style->fill_opacity = clamp01(parse_length(prop_get(&props, "fill-opacity"), 1.0f));
    if (prop_has(&props, "stroke-opacity")) style->stroke_opacity = clamp01(parse_length(prop_get(&props, "stroke-opacity"), 1.0f));
    if (prop_has(&props, "font-size")) style->font_size = parse_length(prop_get(&props, "font-size"), style->font_size);
    if (prop_has(&props, "text-anchor")) {
        Str anchor = lower_trim(prop_get(&props, "text-anchor"));
        str_free(&style->text_anchor);
        style->text_anchor = anchor;
    }
    if (prop_has(&props, "fill-rule")) style->even_odd = prop_is_lower(&props, "fill-rule", "evenodd");
    if (prop_has(&props, "display") && prop_is_lower(&props, "display", "none")) style->hidden = true;
    if (prop_has(&props, "visibility") && prop_is_lower(&props, "visibility", "hidden")) style->hidden = true;
    if (prop_has(&props, "transform")) *matrix = mat_mul(*matrix, parse_transform(prop_get(&props, "transform")));
    umap_free(&props);
}

static SvgPaint modulate(SvgPaint p, float opacity) {
    if (!p.present) return p;
    p.a = (unsigned char)max_f(0.0f, min_f(255.0f, (float)p.a * opacity));
    return p;
}

static void copy_floats(HtmlFloatList *dst, const float *src, size_t n) {
    dst->len = 0;
    array_reserve(dst, n);
    if (n) memcpy(dst->items, src, n * sizeof *src);
    dst->len = n;
}

static void emit(Builder *bld, const HtmlFloatList *local, bool closed, const SvgStyle *style, const Matrix *m) {
    if (local->len < 4) return;
    HtmlFloatList pts = {NULL, 0, 0};
    array_reserve(&pts, local->len);
    for (size_t i = 0; i + 1 < local->len; i += 2) {
        float x, y;
        mat_apply(m, local->items[i], local->items[i + 1], &x, &y);
        push2(&pts, x, y);
    }
    const SvgPaint fill = modulate(style->fill, style->opacity * style->fill_opacity);
    const SvgPaint stroke = modulate(style->stroke, style->opacity * style->stroke_opacity);
    if (fill.present && fill.a > 0 && pts.len >= 6) {
        SvgShape shape;
        svg_shape_init(&shape);
        shape.kind = SVG_SHAPE_POLYGON;
        copy_floats(&shape.points, pts.items, pts.len);
        shape.closed = true;
        svg_triangulate_polygon(pts.items, pts.len, &shape.triangles);
        shape.fill = fill;
        // Stroke rides along on the same shape when both are painted.
        if (stroke.present && stroke.a > 0) {
            shape.stroke = stroke;
            shape.stroke_width = style->stroke_width * mat_length_scale(m);
        }
        array_push(&bld->out->shapes, shape);
    } else if (stroke.present && stroke.a > 0) {
        SvgShape shape;
        svg_shape_init(&shape);
        shape.kind = SVG_SHAPE_POLYLINE;
        copy_floats(&shape.points, pts.items, pts.len);
        shape.closed = closed;
        shape.stroke = stroke;
        shape.stroke_width = style->stroke_width * mat_length_scale(m);
        array_push(&bld->out->shapes, shape);
    }
    array_free(&pts);
}

static void emit_stroke_only(Builder *bld, const HtmlFloatList *local, const SvgStyle *style, const Matrix *m) {
    SvgStyle open = *style;  // shallow: emit reads, never frees
    open.fill = paint(false, 0, 0, 0, 255);
    emit(bld, local, false, &open, m);
}

static void collect_text(const DomNode *node, Str *text) {
    for (size_t i = 0; i < node->children.len; i++) {
        const DomNode *child = node->children.items[i];
        if (child->type == DOM_TEXT) str_append(text, str_view(&child->text));
        else if (sv_is(str_view(&child->tag), "tspan") || sv_is(str_view(&child->tag), "a")) collect_text(child, text);
    }
}

static void draw(Builder *bld, const DomNode *node, const SvgStyle *parent, const Matrix *parent_matrix, int depth);

static void draw_children(Builder *bld, const DomNode *node, const SvgStyle *style, const Matrix *m, int depth) {
    for (size_t i = 0; i < node->children.len; i++) draw(bld, node->children.items[i], style, m, depth);
}

static void draw(Builder *bld, const DomNode *node, const SvgStyle *parent, const Matrix *parent_matrix, int depth) {
    if (node->type != DOM_ELEMENT || depth > 64) return;
    const StrView tag = str_view(&node->tag);
    // Non-rendered containers: definitions only reachable through <use>
    // or a paint reference.
    if (sv_is(tag, "defs") || sv_is(tag, "symbol") || sv_is(tag, "title") || sv_is(tag, "desc") || sv_is(tag, "metadata") ||
        sv_is(tag, "style") || sv_is(tag, "clippath") || sv_is(tag, "mask") || sv_is(tag, "marker") || sv_is(tag, "pattern") ||
        sv_is(tag, "lineargradient") || sv_is(tag, "radialgradient") || sv_is(tag, "filter") || sv_is(tag, "script"))
        return;
    Matrix m = *parent_matrix;
    SvgStyle style;
    inherit(bld, node, parent, &m, &style);
    if (style.hidden) {
        style_free(&style);
        return;
    }
    if (sv_is(tag, "g") || sv_is(tag, "a") || sv_is(tag, "switch")) {
        draw_children(bld, node, &style, &m, depth + 1);
    } else if (sv_is(tag, "svg")) {
        // A nested <svg> is a new viewport at x/y (width/height default to
        // 100%) whose viewBox is fit into it, as at the root.
        const float w = len_attr(bld, node, "width", bld->vw, 0), h = len_attr(bld, node, "height", bld->vh, 1);
        if (!(w <= 0.0f || h <= 0.0f)) {  // NaN sizes still draw, as the C++'s early return let them
            const Matrix inner = mat_mul(mat_mul(m, mat(1, 0, 0, 1, len_attr(bld, node, "x", 0.0f, 0), len_attr(bld, node, "y", 0.0f, 1))),
                                         view_box_matrix(node, w, h, w, h));
            const float saved_vw = bld->vw, saved_vh = bld->vh;
            HtmlFloatList vb = {NULL, 0, 0};
            view_box_of(node, &vb);
            if (view_box_usable(&vb)) {
                bld->vw = vb.items[2];
                bld->vh = vb.items[3];
            } else {
                bld->vw = w;
                bld->vh = h;
            }
            array_free(&vb);
            draw_children(bld, node, &style, &inner, depth + 1);
            bld->vw = saved_vw;
            bld->vh = saved_vh;
        }
    } else if (sv_is(tag, "use")) {
        const Str *href = dom_attr(node, "href");
        if (!href) href = dom_attr(node, "xlink:href");
        const DomNode *target = NULL;
        if (href && href->len && href->ptr[0] == '#') target = find_by_id(bld->root, sv_tail(str_view(href), 1));
        if (target && target != node) {
            const Matrix placed = mat_mul(m, mat(1, 0, 0, 1, attr_f(node, "x", 0.0f), attr_f(node, "y", 0.0f)));
            if (sv_is(str_view(&target->tag), "symbol")) {
                Matrix symbol_matrix = placed;
                SvgStyle symbol_style;
                inherit(bld, target, &style, &symbol_matrix, &symbol_style);
                draw_children(bld, target, &symbol_style, &symbol_matrix, depth + 1);
                style_free(&symbol_style);
            } else {
                draw(bld, target, &style, &placed, depth + 1);
            }
        }
    } else if (sv_is(tag, "rect")) {
        const float x = len_attr(bld, node, "x", 0.0f, 0), y = len_attr(bld, node, "y", 0.0f, 1);
        const float w = len_attr(bld, node, "width", 0.0f, 0), h = len_attr(bld, node, "height", 0.0f, 1);
        if (!(w <= 0.0f || h <= 0.0f)) {  // NaN sizes still draw, as the C++'s early return let them
            float rx = attr_f(node, "rx", -1.0f), ry = attr_f(node, "ry", -1.0f);
            if (rx < 0.0f && ry < 0.0f) rx = ry = 0.0f;
            else if (rx < 0.0f) rx = ry;
            else if (ry < 0.0f) ry = rx;
            rx = min_f(rx, w / 2.0f);
            ry = min_f(ry, h / 2.0f);
            HtmlFloatList pts = {NULL, 0, 0};
            if (rx > 0.0f && ry > 0.0f) {
                push2(&pts, x + rx, y);
                push2(&pts, x + w - rx, y);
                append_arc(&pts, x + w - rx, y, rx, ry, 0, false, true, x + w, y + ry);
                push2(&pts, x + w, y + h - ry);
                append_arc(&pts, x + w, y + h - ry, rx, ry, 0, false, true, x + w - rx, y + h);
                push2(&pts, x + rx, y + h);
                append_arc(&pts, x + rx, y + h, rx, ry, 0, false, true, x, y + h - ry);
                push2(&pts, x, y + ry);
                append_arc(&pts, x, y + ry, rx, ry, 0, false, true, x + rx, y);
            } else {
                push2(&pts, x, y);
                push2(&pts, x + w, y);
                push2(&pts, x + w, y + h);
                push2(&pts, x, y + h);
            }
            emit(bld, &pts, true, &style, &m);
            array_free(&pts);
        }
    } else if (sv_is(tag, "circle") || sv_is(tag, "ellipse")) {
        const bool circle = sv_is(tag, "circle");
        const float cx = len_attr(bld, node, "cx", 0.0f, 0), cy = len_attr(bld, node, "cy", 0.0f, 1);
        const float rx = circle ? len_attr(bld, node, "r", 0.0f, 2) : len_attr(bld, node, "rx", 0.0f, 0);
        const float ry = circle ? rx : len_attr(bld, node, "ry", 0.0f, 1);
        if (!(rx <= 0.0f || ry <= 0.0f)) {  // NaN radii still draw, as the C++'s early return let them
            // Segment count follows the on-screen radius so large circles
            // stay round and icon-sized ones stay cheap.
            const float screen_r = max_f(rx, ry) * mat_length_scale(&m);
            const int r_int = float_to_int(screen_r);
            const int capped = r_int < 96 ? r_int : 96;
            const int segments = 12 < capped ? capped : 12;
            HtmlFloatList pts = {NULL, 0, 0};
            for (int i = 0; i < segments; ++i) {
                const float t = 2.0f * K_PI * (float)i / (float)segments;
                push2(&pts, cx + rx * cosf(t), cy + ry * sinf(t));
            }
            emit(bld, &pts, true, &style, &m);
            array_free(&pts);
        }
    } else if (sv_is(tag, "line")) {
        HtmlFloatList pts = {NULL, 0, 0};
        push2(&pts, len_attr(bld, node, "x1", 0.0f, 0), len_attr(bld, node, "y1", 0.0f, 1));
        push2(&pts, len_attr(bld, node, "x2", 0.0f, 0), len_attr(bld, node, "y2", 0.0f, 1));
        emit_stroke_only(bld, &pts, &style, &m);
        array_free(&pts);
    } else if (sv_is(tag, "polyline") || sv_is(tag, "polygon")) {
        const Str *points = dom_attr(node, "points");
        if (points) {
            HtmlFloatList pts = {NULL, 0, 0};
            parse_number_list(str_view(points), &pts);
            if (pts.len % 2) pts.len--;
            if (sv_is(tag, "polygon")) emit(bld, &pts, true, &style, &m);
            // An open polyline can still carry a fill in SVG (the fill
            // treats it as implicitly closed); keep that behavior.
            else if (style.fill.present) emit(bld, &pts, false, &style, &m);
            else emit_stroke_only(bld, &pts, &style, &m);
            array_free(&pts);
        }
    } else if (sv_is(tag, "path")) {
        const Str *d = dom_attr(node, "d");
        if (d) {
            SvgSubpathList subs = {NULL, 0, 0};
            svg_parse_path_data(str_view(d), &subs);
            size_t fillable = 0;
            for (size_t k = 0; k < subs.len; k++) fillable += subs.items[k].points.len >= 6 ? 1 : 0;
            const SvgPaint fill = modulate(style.fill, style.opacity * style.fill_opacity);
            if (fillable > 1 && fill.present && fill.a > 0) {
                // Fill every subpath together so inner ones cut holes, then
                // stroke each on its own.
                SvgShape shape;
                svg_shape_init(&shape);
                shape.kind = SVG_SHAPE_POLYGON;
                shape.closed = true;
                shape.fill = fill;
                shape.even_odd = style.even_odd;
                HtmlUintList tris = {NULL, 0, 0};
                HtmlFloatList pts = {NULL, 0, 0};
                for (size_t k = 0; k < subs.len; k++) {
                    const SvgSubpath *sub = &subs.items[k];
                    if (sub->points.len < 6) continue;
                    const unsigned base = (unsigned)(shape.points.len / 2);
                    pts.len = 0;
                    for (size_t i = 0; i + 1 < sub->points.len; i += 2) {
                        float x, y;
                        mat_apply(&m, sub->points.items[i], sub->points.items[i + 1], &x, &y);
                        push2(&pts, x, y);
                    }
                    svg_triangulate_polygon(pts.items, pts.len, &tris);
                    for (size_t t = 0; t < tris.len; t++) array_push(&shape.triangles, base + tris.items[t]);
                    array_push(&shape.contour_starts, base);
                    for (size_t i = 0; i < pts.len; i++) array_push(&shape.points, pts.items[i]);
                }
                array_free(&tris);
                array_free(&pts);
                array_push(&bld->out->shapes, shape);
                for (size_t k = 0; k < subs.len; k++) {
                    SvgStyle open = style;  // shallow: emit reads, never frees
                    open.fill = paint(false, 0, 0, 0, 255);
                    emit(bld, &subs.items[k].points, subs.items[k].closed, &open, &m);
                }
            } else {
                for (size_t k = 0; k < subs.len; k++) {
                    const SvgSubpath *sub = &subs.items[k];
                    if (sub->closed || style.fill.present) emit(bld, &sub->points, sub->closed, &style, &m);
                    else emit_stroke_only(bld, &sub->points, &style, &m);
                }
            }
            svg_subpath_list_free(&subs);
        }
    } else if (sv_is(tag, "text")) {
        Str text = STR_INIT;
        collect_text(node, &text);
        const StrView t = trim(str_view(&text));
        if (t.len) {
            SvgShape shape;
            svg_shape_init(&shape);
            shape.kind = SVG_SHAPE_TEXT;
            float x, y;
            mat_apply(&m, attr_f(node, "x", 0.0f), attr_f(node, "y", 0.0f), &x, &y);
            push2(&shape.points, x, y);
            str_set(&shape.text, t);
            shape.font_size = style.font_size * mat_length_scale(&m);
            str_set(&shape.text_anchor, str_view(&style.text_anchor));
            shape.rotation = atan2f(m.b, m.a);
            if (fabsf(shape.rotation) < 1e-4f) shape.rotation = 0.0f;
            shape.fill = modulate(style.fill, style.opacity * style.fill_opacity);
            if (!shape.fill.present) shape.fill = modulate(style.stroke, style.opacity * style.stroke_opacity);
            if (!shape.fill.present || shape.fill.a == 0) svg_shape_free(&shape);
            else array_push(&bld->out->shapes, shape);
        }
        str_free(&text);
    }
    // Unknown elements (foreignObject, image, ...) are skipped silently.
    style_free(&style);
}

bool svg_parse_css_color(StrView text, unsigned char *r, unsigned char *g, unsigned char *b, unsigned char *a) {
    SvgPaint p = paint(false, 0, 0, 0, 255);
    if (!parse_color(text, paint(true, 0, 0, 0, 255), &p) || !p.present) return false;
    *r = p.r;
    *g = p.g;
    *b = p.b;
    *a = p.a;
    return true;
}

void svg_shape_init(SvgShape *s) {
    memset(s, 0, sizeof *s);
    s->kind = SVG_SHAPE_POLYLINE;
    s->fill.a = 255;
    s->stroke.a = 255;
    s->stroke_width = 1.0f;
    s->font_size = 16.0f;
    str_set(&s->text_anchor, SV_LIT("start"));
}

void svg_shape_free(SvgShape *s) {
    array_free(&s->points);
    array_free(&s->triangles);
    array_free(&s->contour_starts);
    str_free(&s->text);
    str_free(&s->text_anchor);
}

#define COPY_LIST(dst, src)                                                                    \
    do {                                                                                       \
        (dst)->len = 0;                                                                        \
        array_reserve((dst), (src)->len);                                                      \
        if ((src)->len) memcpy((dst)->items, (src)->items, (src)->len * sizeof *(dst)->items); \
        (dst)->len = (src)->len;                                                               \
    } while (0)

void svg_shape_assign(SvgShape *dst, const SvgShape *src) {
    if (dst == src) return;
    SvgShape keep = *dst;
    *dst = *src;
    dst->points = keep.points;
    dst->triangles = keep.triangles;
    dst->contour_starts = keep.contour_starts;
    dst->text = keep.text;
    dst->text_anchor = keep.text_anchor;
    COPY_LIST(&dst->points, &src->points);
    COPY_LIST(&dst->triangles, &src->triangles);
    COPY_LIST(&dst->contour_starts, &src->contour_starts);
    str_set(&dst->text, str_view(&src->text));
    str_set(&dst->text_anchor, str_view(&src->text_anchor));
}

void svg_display_list_init(SvgDisplayList *l) { memset(l, 0, sizeof *l); }

void svg_display_list_free(SvgDisplayList *l) {
    for (size_t i = 0; i < l->shapes.len; i++) svg_shape_free(&l->shapes.items[i]);
    array_free(&l->shapes);
    memset(l, 0, sizeof *l);
}

void svg_display_list_assign(SvgDisplayList *dst, const SvgDisplayList *src) {
    if (dst == src) return;
    svg_display_list_free(dst);
    dst->width = src->width;
    dst->height = src->height;
    array_reserve(&dst->shapes, src->shapes.len);
    for (size_t i = 0; i < src->shapes.len; i++) {
        svg_shape_init(&dst->shapes.items[i]);
        svg_shape_assign(&dst->shapes.items[i], &src->shapes.items[i]);
    }
    dst->shapes.len = src->shapes.len;
}

void svg_build_display_list(const DomNode *svg, float target_width, float target_height, const SvgPaint *current_color,
                            SvgDisplayList *out) {
    svg_display_list_free(out);
    Builder bld;
    memset(&bld, 0, sizeof bld);
    bld.root = svg;
    bld.out = out;
    out->width = target_width;
    out->height = target_height;
    if (target_width <= 0.0f || target_height <= 0.0f) return;

    // The root establishes the user-space -> target-pixel mapping: a
    // viewBox is fit with preserveAspectRatio (xMidYMid meet by default);
    // without one, user units map onto the intrinsic width/height.
    const Matrix root = view_box_matrix(svg, target_width, target_height, attr_f(svg, "width", target_width),
                                        attr_f(svg, "height", target_height));
    HtmlFloatList vb = {NULL, 0, 0};
    view_box_of(svg, &vb);
    if (view_box_usable(&vb)) {
        bld.vw = vb.items[2];
        bld.vh = vb.items[3];
    } else {
        bld.vw = attr_f(svg, "width", target_width);
        bld.vh = attr_f(svg, "height", target_height);
    }
    array_free(&vb);
    collect_sheet(svg, &bld.sheet);
    SvgStyle base;
    style_init(&base);
    base.fill = paint(true, 0, 0, 0, 255);
    base.color = *current_color;
    Matrix m = root;
    SvgStyle style;
    inherit(&bld, svg, &base, &m, &style);
    if (!style.hidden) draw_children(&bld, svg, &style, &m, 1);
    style_free(&style);
    style_free(&base);
    sheet_free(&bld.sheet);
}
