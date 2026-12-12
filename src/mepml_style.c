#include "mepml_style.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/sort.h"
#include "base/thread.h"
#include "mepml_default_style.h"
#include "mepml_doc.h"

static bool IsNameChar(char c) { return isalnum((unsigned char)c) || c == '-' || c == '_'; }
static bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

static StrView Trim(StrView s) {
    size_t a = 0, z = s.len;
    while (a < z && IsSpace(s.ptr[a])) ++a;
    while (z > a && IsSpace(s.ptr[z - 1])) --z;
    return sv_make(s.ptr + a, z - a);
}

// `s` lowercased, into *out (replaced).
static void Lower(StrView s, Str *out) {
    str_clear(out);
    str_reserve(out, s.len);
    for (size_t k = 0; k < s.len; k++) str_push(out, (char)tolower((unsigned char)s.ptr[k]));
}

static bool AllNameChars(StrView s) {
    for (size_t k = 0; k < s.len; k++)
        if (!IsNameChar(s.ptr[k])) return false;
    return true;
}

static bool StartsWith(StrView s, const char *lit) { return sv_starts_with(s, sv_from_cstr(lit)); }

// Whether s holds `lit` (2 bytes) at i: std::string::compare(i, 2, lit) == 0.
static bool At2(StrView s, size_t i, const char *lit) { return i + 2 <= s.len && s.ptr[i] == lit[0] && s.ptr[i + 1] == lit[1]; }

static void AppendUtf8(Str *out, unsigned long cp) {
    if (cp < 0x80) {
        str_push(out, (char)cp);
    } else if (cp < 0x800) {
        str_push(out, (char)(0xC0 | (cp >> 6)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        str_push(out, (char)(0xE0 | (cp >> 12)));
        str_push(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x110000) {
        str_push(out, (char)(0xF0 | (cp >> 18)));
        str_push(out, (char)(0x80 | ((cp >> 12) & 0x3F)));
        str_push(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    }
}

// A quoted string at s[*i] (its opening quote): its text with the escapes
// resolved, *i left after the closing quote. False when it never closes.
// *out (when not NULL) is replaced only on success.
static bool ReadString(StrView s, size_t *i, Str *out) {
    const char quote = s.ptr[*i];
    size_t p = *i + 1;
    Str text = STR_INIT;
    while (p < s.len && s.ptr[p] != quote) {
        if (s.ptr[p] == '\n') {
            str_free(&text);
            return false;
        }
        if (s.ptr[p] != '\\') {
            str_push(&text, s.ptr[p++]);
            continue;
        }
        ++p;
        if (p >= s.len) {
            str_free(&text);
            return false;
        }
        if (isxdigit((unsigned char)s.ptr[p])) {
            size_t q = p;
            while (q < s.len && q - p < 6 && isxdigit((unsigned char)s.ptr[q])) ++q;
            char buf[8];
            memcpy(buf, s.ptr + p, q - p);
            buf[q - p] = '\0';
            AppendUtf8(&text, strtoul(buf, NULL, 16));
            if (q < s.len && s.ptr[q] == ' ') ++q;  // the space that ends an escape
            p = q;
        } else {
            str_push(&text, s.ptr[p++]);
        }
    }
    if (p >= s.len) {
        str_free(&text);
        return false;
    }
    *i = p + 1;
    if (out) {
        str_free(out);
        *out = text;
    } else {
        str_free(&text);
    }
    return true;
}

// The end of the bracketed group opening at s[open] (`(` or `[`): the index
// just past its closer, or SV_NPOS. Strings inside are skipped.
static size_t GroupEnd(StrView s, size_t open) {
    int depth = 0;
    for (size_t i = open; i < s.len; ++i) {
        const char c = s.ptr[i];
        if (c == '"' || c == '\'') {
            size_t j = i;
            if (!ReadString(s, &j, NULL)) return SV_NPOS;
            i = j - 1;
        } else if (c == '(' || c == '[') {
            ++depth;
        } else if (c == ')' || c == ']') {
            if (--depth == 0) return i + 1;
        }
    }
    return SV_NPOS;
}

// A piece of a split: where it starts in the text, and its text.
typedef struct Piece {
    size_t start;
    StrView text;
} Piece;
typedef ARRAY(Piece) Pieces;

// `text` split at the top-level `sep`s (outside strings and brackets),
// appended to *out (views into `text`).
static void SplitTop(StrView text, char sep, Pieces *out) {
    size_t start = 0;
    int depth = 0;
    for (size_t i = 0; i <= text.len; ++i) {
        if (i == text.len || (text.ptr[i] == sep && depth == 0)) {
            Piece pc = {start, sv_make(text.ptr + start, i - start)};
            array_push(out, pc);
            start = i + 1;
            continue;
        }
        const char c = text.ptr[i];
        if (c == '"' || c == '\'') {
            size_t j = i;
            if (!ReadString(text, &j, NULL)) {
                Piece pc = {start, sv_tail(text, start)};
                array_push(out, pc);
                return;
            }
            i = j - 1;
        } else if (c == '(' || c == '[') {
            ++depth;
        } else if ((c == ')' || c == ']') && depth > 0) {
            --depth;
        }
    }
}

static bool ParseNumber(StrView text, float *out) {
    if (text.len == 0) return false;
    // (strtod reads a NUL-terminated copy: like the std::string's c_str(),
    // it ends at an embedded NUL.)
    Str copy = str_from(text);
    const char *b = str_cstr(&copy);
    char *end = NULL;
    const double v = strtod(b, &end);
    const bool ok = !(end == b || *end != '\0');
    str_free(&copy);
    if (!ok) return false;
    *out = (float)v;
    return true;
}

// `name(` ... `)` spanning all of `text`: its arguments, split at commas,
// into *args (cleared first, when it matches).
static bool FunctionArgs(StrView text, const char *name, StrList *args) {
    Str head = STR_INIT;
    str_append_cstr(&head, name);
    str_push(&head, '(');
    bool ok = false;
    if (!(text.len < head.len + 1)) {
        Str low = STR_INIT;
        Lower(sv_make(text.ptr, head.len), &low);
        ok = sv_eq(str_view(&low), str_view(&head)) && GroupEnd(text, head.len - 1) == text.len;
        str_free(&low);
    }
    if (ok) {
        strlist_free(args);
        Pieces pieces = ARRAY_INIT;
        SplitTop(sv_make(text.ptr + head.len, text.len - head.len - 1), ',', &pieces);
        for (size_t k = 0; k < pieces.len; k++) strlist_push(args, Trim(pieces.items[k].text));
        array_free(&pieces);
    }
    str_free(&head);
    return ok;
}

// Every `var(--name[, fallback])` in `value` replaced by the custom
// property's value. False when one is neither set nor given a fallback.
// *out is replaced on success.
static bool SubstituteVars(StrView value_in, const MepmlAttrs *vars, Str *out) {
    Str value = str_from(value_in);
    bool result = false;
    for (int guard = 0; guard < 32; ++guard) {
        const StrView v = str_view(&value);
        size_t at = SV_NPOS;
        for (size_t i = 0; i + 4 <= v.len; ++i) {
            if (v.ptr[i] == '"' || v.ptr[i] == '\'') {
                size_t j = i;
                if (!ReadString(v, &j, NULL)) break;
                i = j - 1;
            } else if (memcmp(v.ptr + i, "var(", 4) == 0 && (i == 0 || !IsNameChar(v.ptr[i - 1]))) {
                at = i;
                break;
            }
        }
        if (at == SV_NPOS) {
            str_set(out, Trim(v));
            result = true;
            goto done;
        }
        const size_t end = GroupEnd(v, at + 3);
        if (end == SV_NPOS) goto done;
        Pieces args = ARRAY_INIT;
        SplitTop(sv_make(v.ptr + at + 4, end - at - 5), ',', &args);
        const StrView name = Trim(args.items[0].text);
        StrView with;
        const Str *found = mepml_fields_get(vars, name);
        if (found) {
            with = str_view(found);
        } else if (args.len > 1) {
            // The fallback is everything after the first comma.
            const size_t from = at + 4 + args.items[1].start;
            with = Trim(sv_make(v.ptr + from, end - 1 - from));
        } else {
            array_free(&args);
            goto done;
        }
        Str next = STR_INIT;
        str_append(&next, sv_make(v.ptr, at));
        str_append(&next, with);
        str_append(&next, sv_tail(v, end));
        array_free(&args);
        str_free(&value);
        value = next;
    }
    // (a custom property that names itself)
done:
    str_free(&value);
    return result;
}

typedef enum Prop {
    PROP_COLOR,
    PROP_BACKGROUND,
    PROP_FONT_WEIGHT,
    PROP_FONT_STYLE,
    PROP_TEXT_DECORATION,
    PROP_TEXT_DECORATION_COLOR,
    PROP_FONT_SIZE,
    PROP_FONT_FAMILY,
    PROP_VERTICAL_ALIGN,
    PROP_TEXT_ALIGN,
    PROP_CONTENT,
    PROP_BORDER_COLOR,
    PROP_BORDER_LEFT_COLOR,
    PROP_UNKNOWN,
} Prop;

// In Prop's order.
static const MepmlPropertyInfo kProperties[] = {
    {"color", true, "a colour", "The text's colour."},
    {"background", false, "a colour or none", "The colour behind the text, or behind a block's box."},
    {"font-weight", true, "normal or bold", "Bold or not."},
    {"font-style", true, "normal or italic", "Italic or not."},
    {"text-decoration", true, "none, underline, line-through, no-underline, no-line-through",
     "Underline and strike-through; each keyword adds to what is inherited."},
    {"text-decoration-color", true, "a colour", "The colour of the underline or strike-through."},
    {"font-size", true, "a number (times the parent's size) or Npt", "The text's size."},
    {"font-family", true, "serif, sans, mono or body, after any named families", "The text's face."},
    {"vertical-align", true, "baseline, super or sub", "Raised or lowered text."},
    {"text-align", true, "left, center or right", "How lines are set across the text width."},
    {"content", false, "a string or none", "Generated text: a label, a list marker, an end mark."},
    {"border-color", false, "a colour or none", "A block's outline."},
    {"border-left-color", false, "a colour or none", "A rule down a block's left edge."},
};

const MepmlPropertyInfo *mepml_style_properties(size_t *count) {
    *count = sizeof kProperties / sizeof kProperties[0];
    return kProperties;
}

static Prop PropFor(StrView name) {
    for (size_t i = 0; i < sizeof kProperties / sizeof kProperties[0]; ++i)
        if (sv_eq(name, sv_from_cstr(kProperties[i].name))) return (Prop)i;
    return PROP_UNKNOWN;
}

// ---------------------------------------------------------------------------
// Colours and computed styles.

void mepml_color_init(MepmlColor *c) {
    c->kind = MEPML_COLOR_NONE;
    c->rgb = 0;
    c->has_fallback = false;
    str_init(&c->group);
    c->alpha = 1.0f;
}

void mepml_color_free(MepmlColor *c) { str_free(&c->group); }

void mepml_color_copy(MepmlColor *dst, const MepmlColor *src) {
    if (dst == src) return;
    dst->kind = src->kind;
    dst->rgb = src->rgb;
    dst->has_fallback = src->has_fallback;
    str_set(&dst->group, str_view(&src->group));
    dst->alpha = src->alpha;
}

bool mepml_color_equal(const MepmlColor *a, const MepmlColor *b) {
    return a->kind == b->kind && a->rgb == b->rgb && a->has_fallback == b->has_fallback &&
           sv_eq(str_view(&a->group), str_view(&b->group)) && a->alpha == b->alpha;
}

// *c back to Color().
static void ColorReset(MepmlColor *c) {
    mepml_color_free(c);
    mepml_color_init(c);
}

void mepml_computed_init(MepmlComputed *c) {
    c->has_color = false;
    mepml_color_init(&c->color);
    mepml_color_init(&c->background);
    c->bold = c->italic = false;
    c->underline = c->strike = false;
    c->has_decoration_color = false;
    mepml_color_init(&c->decoration_color);
    c->font_size = 1.0f;
    str_init(&c->font_family);
    c->font_names.items = NULL;
    c->font_names.len = 0;
    c->font_names.cap = 0;
    c->vertical_align = MEPML_VALIGN_BASELINE;
    c->text_align = MEPML_TALIGN_LEFT;
    c->has_content = false;
    str_init(&c->content);
    mepml_color_init(&c->border_color);
    mepml_color_init(&c->border_left_color);
    c->vars.items = NULL;
    c->vars.len = 0;
    c->vars.cap = 0;
}

void mepml_computed_free(MepmlComputed *c) {
    mepml_color_free(&c->color);
    mepml_color_free(&c->background);
    mepml_color_free(&c->decoration_color);
    str_free(&c->font_family);
    strlist_free(&c->font_names);
    str_free(&c->content);
    mepml_color_free(&c->border_color);
    mepml_color_free(&c->border_left_color);
    mepml_attrs_free(&c->vars);
}

static void StrListCopy(StrList *dst, const StrList *src) {
    if (dst == src) return;
    strlist_free(dst);
    for (size_t i = 0; i < src->len; i++) strlist_push(dst, str_view(&src->items[i]));
}

void mepml_computed_copy(MepmlComputed *dst, const MepmlComputed *src) {
    if (dst == src) return;
    dst->has_color = src->has_color;
    mepml_color_copy(&dst->color, &src->color);
    mepml_color_copy(&dst->background, &src->background);
    dst->bold = src->bold;
    dst->italic = src->italic;
    dst->underline = src->underline;
    dst->strike = src->strike;
    dst->has_decoration_color = src->has_decoration_color;
    mepml_color_copy(&dst->decoration_color, &src->decoration_color);
    dst->font_size = src->font_size;
    str_set(&dst->font_family, str_view(&src->font_family));
    StrListCopy(&dst->font_names, &src->font_names);
    dst->vertical_align = src->vertical_align;
    dst->text_align = src->text_align;
    dst->has_content = src->has_content;
    str_set(&dst->content, str_view(&src->content));
    mepml_color_copy(&dst->border_color, &src->border_color);
    mepml_color_copy(&dst->border_left_color, &src->border_left_color);
    mepml_attrs_copy(&dst->vars, &src->vars);
}

void mepml_computed_list_free(MepmlComputedList *l) {
    for (size_t i = 0; i < l->len; i++) mepml_computed_free(&l->items[i]);
    array_free(l);
}

// A colour property's value: `none` clears it.
static bool ApplyColor(StrView value, MepmlColor *out) {
    MepmlColor c;
    mepml_color_init(&c);
    const bool ok = mepml_style_parse_color_value(value, &c);
    if (ok) mepml_color_copy(out, &c);
    mepml_color_free(&c);
    return ok;
}

static bool Eq(const Str *s, const char *lit) { return sv_eq(str_view(s), sv_from_cstr(lit)); }

// One declaration onto `c`. `value` has its var()s substituted already.
// False when the property does not take the value.
static bool Apply(Prop prop, StrView value, const MepmlComputed *parent, MepmlComputed *c) {
    Str v = STR_INIT;
    Lower(value, &v);
    const bool inherit = Eq(&v, "inherit"), initial = Eq(&v, "initial");
    MepmlComputed initial_style;  // (Computed(): the initial values)
    mepml_computed_init(&initial_style);
    const MepmlComputed *from = inherit ? parent : &initial_style;
    bool ok = true;
    switch (prop) {
        case PROP_COLOR:
            if (inherit || initial || Eq(&v, "none")) {
                const bool none = Eq(&v, "none");
                c->has_color = none ? false : from->has_color;
                if (none) ColorReset(&c->color);
                else mepml_color_copy(&c->color, &from->color);
                break;
            }
            if (!ApplyColor(value, &c->color)) {
                ok = false;
                break;
            }
            c->has_color = c->color.kind != MEPML_COLOR_NONE;
            break;
        case PROP_BACKGROUND:
            if (inherit || initial) {
                mepml_color_copy(&c->background, &from->background);
                break;
            }
            ok = ApplyColor(value, &c->background);
            break;
        case PROP_BORDER_COLOR:
            if (inherit || initial) {
                mepml_color_copy(&c->border_color, &from->border_color);
                break;
            }
            ok = ApplyColor(value, &c->border_color);
            break;
        case PROP_BORDER_LEFT_COLOR:
            if (inherit || initial) {
                mepml_color_copy(&c->border_left_color, &from->border_left_color);
                break;
            }
            ok = ApplyColor(value, &c->border_left_color);
            break;
        case PROP_TEXT_DECORATION_COLOR:
            if (inherit || initial || Eq(&v, "none")) {
                const bool none = Eq(&v, "none");
                c->has_decoration_color = none ? false : from->has_decoration_color;
                if (none) ColorReset(&c->decoration_color);
                else mepml_color_copy(&c->decoration_color, &from->decoration_color);
                break;
            }
            if (!ApplyColor(value, &c->decoration_color)) {
                ok = false;
                break;
            }
            c->has_decoration_color = c->decoration_color.kind != MEPML_COLOR_NONE;
            break;
        case PROP_FONT_WEIGHT:
            if (inherit || initial) c->bold = from->bold;
            else if (Eq(&v, "bold")) c->bold = true;
            else if (Eq(&v, "normal")) c->bold = false;
            else ok = false;
            break;
        case PROP_FONT_STYLE:
            if (inherit || initial) c->italic = from->italic;
            else if (Eq(&v, "italic")) c->italic = true;
            else if (Eq(&v, "normal")) c->italic = false;
            else ok = false;
            break;
        case PROP_TEXT_DECORATION: {
            if (inherit || initial) {
                c->underline = from->underline;
                c->strike = from->strike;
                break;
            }
            // Each keyword adds to (or takes from) what is inherited.
            bool underline = c->underline, strike = c->strike, any = false;
            Pieces pieces = ARRAY_INIT;
            SplitTop(str_view(&v), ' ', &pieces);
            for (size_t k = 0; k < pieces.len && ok; k++) {
                const StrView w = pieces.items[k].text;
                if (w.len == 0) continue;
                any = true;
                if (sv_eq_cstr(w, "none")) underline = strike = false;
                else if (sv_eq_cstr(w, "underline")) underline = true;
                else if (sv_eq_cstr(w, "line-through")) strike = true;
                else if (sv_eq_cstr(w, "no-underline")) underline = false;
                else if (sv_eq_cstr(w, "no-line-through")) strike = false;
                else ok = false;
            }
            array_free(&pieces);
            if (!ok) break;
            if (!any) {
                ok = false;
                break;
            }
            c->underline = underline;
            c->strike = strike;
            break;
        }
        case PROP_FONT_SIZE: {
            if (inherit || initial) {
                c->font_size = from->font_size;
                break;
            }
            float n = 0.0f;
            const StrView vv = str_view(&v);
            if (vv.len > 2 && memcmp(vv.ptr + vv.len - 2, "pt", 2) == 0 && ParseNumber(sv_make(vv.ptr, vv.len - 2), &n) &&
                n > 0.0f) {
                c->font_size = n / 12.0f;
                break;
            }
            StrView num = vv;
            if (num.len > 2 && memcmp(num.ptr + num.len - 2, "em", 2) == 0) num.len -= 2;
            if (!ParseNumber(num, &n) || n <= 0.0f) {
                ok = false;
                break;
            }
            c->font_size = parent->font_size * n;
            break;
        }
        case PROP_FONT_FAMILY: {
            if (inherit || initial) {
                str_set(&c->font_family, str_view(&from->font_family));
                StrListCopy(&c->font_names, &from->font_names);
                break;
            }
            const char *generic = "";
            bool has_generic = false;
            StrList names = STRLIST_INIT;
            Pieces pieces = ARRAY_INIT;
            SplitTop(value, ',', &pieces);
            Str lw = STR_INIT;
            for (size_t k = 0; k < pieces.len && ok; k++) {
                const StrView w = Trim(pieces.items[k].text);
                if (w.len == 0) {
                    ok = false;
                    break;
                }
                if (w.ptr[0] == '"' || w.ptr[0] == '\'') {
                    size_t i = 0;
                    Str text = STR_INIT;
                    if (!ReadString(w, &i, &text) || i != w.len) {
                        str_free(&text);
                        ok = false;
                        break;
                    }
                    strlist_push(&names, str_view(&text));
                    str_free(&text);
                    continue;
                }
                Lower(w, &lw);
                if (Eq(&lw, "serif") || Eq(&lw, "sans") || Eq(&lw, "mono") || Eq(&lw, "body")) {
                    if (has_generic) {
                        ok = false;
                        break;
                    }
                    has_generic = true;
                    generic = Eq(&lw, "body") ? "" : Eq(&lw, "serif") ? "serif" : Eq(&lw, "sans") ? "sans" : "mono";
                } else {
                    strlist_push(&names, w);
                }
            }
            str_free(&lw);
            array_free(&pieces);
            if (ok) {
                str_set(&c->font_family, sv_from_cstr(generic));
                strlist_free(&c->font_names);
                c->font_names = names;
            } else {
                strlist_free(&names);
            }
            break;
        }
        case PROP_VERTICAL_ALIGN:
            if (inherit || initial) c->vertical_align = from->vertical_align;
            else if (Eq(&v, "baseline")) c->vertical_align = MEPML_VALIGN_BASELINE;
            else if (Eq(&v, "super")) c->vertical_align = MEPML_VALIGN_SUPER;
            else if (Eq(&v, "sub")) c->vertical_align = MEPML_VALIGN_SUB;
            else ok = false;
            break;
        case PROP_TEXT_ALIGN:
            if (inherit || initial) c->text_align = from->text_align;
            else if (Eq(&v, "left")) c->text_align = MEPML_TALIGN_LEFT;
            else if (Eq(&v, "center")) c->text_align = MEPML_TALIGN_CENTER;
            else if (Eq(&v, "right")) c->text_align = MEPML_TALIGN_RIGHT;
            else ok = false;
            break;
        case PROP_CONTENT: {
            if (inherit || initial || Eq(&v, "none")) {
                const bool none = Eq(&v, "none");
                c->has_content = none ? false : from->has_content;
                if (none) str_clear(&c->content);
                else str_set(&c->content, str_view(&from->content));
                break;
            }
            // One string, or several run together.
            Str text = STR_INIT, piece = STR_INIT;
            size_t i = 0;
            bool any = false;
            while (i < value.len) {
                if (IsSpace(value.ptr[i])) {
                    ++i;
                    continue;
                }
                if ((value.ptr[i] != '"' && value.ptr[i] != '\'') || !ReadString(value, &i, &piece)) {
                    ok = false;
                    break;
                }
                str_append(&text, str_view(&piece));
                any = true;
            }
            str_free(&piece);
            if (ok && !any) ok = false;
            if (ok) {
                c->has_content = true;
                str_free(&c->content);
                c->content = text;
            } else {
                str_free(&text);
            }
            break;
        }
        case PROP_UNKNOWN:
            ok = false;
            break;
    }
    mepml_computed_free(&initial_style);
    str_free(&v);
    return ok;
}

// What an element starts from: its parent's inherited properties, the
// rest at their initial values. *c is initialized here.
static void Inherited(const MepmlComputed *parent, MepmlComputed *c) {
    mepml_computed_init(c);
    c->has_color = parent->has_color;
    mepml_color_copy(&c->color, &parent->color);
    c->bold = parent->bold;
    c->italic = parent->italic;
    c->underline = parent->underline;
    c->strike = parent->strike;
    c->has_decoration_color = parent->has_decoration_color;
    mepml_color_copy(&c->decoration_color, &parent->decoration_color);
    c->font_size = parent->font_size;
    str_set(&c->font_family, str_view(&parent->font_family));
    StrListCopy(&c->font_names, &parent->font_names);
    c->vertical_align = parent->vertical_align;
    c->text_align = parent->text_align;
    mepml_attrs_copy(&c->vars, &parent->vars);
}

// ---------------------------------------------------------------------------
// Sheets.

static void CompoundFree(MepmlCompound *c) {
    str_free(&c->name);
    for (size_t k = 0; k < c->attrs.len; k++) {
        str_free(&c->attrs.items[k].name);
        str_free(&c->attrs.items[k].value);
    }
    array_free(&c->attrs);
}

void mepml_selector_free(MepmlSelector *s) {
    for (size_t i = 0; i < s->compounds.len; i++) CompoundFree(&s->compounds.items[i]);
    array_free(&s->compounds);
    str_free(&s->part);
}

static void RuleFree(MepmlRule *r) {
    for (size_t i = 0; i < r->selectors.len; i++) mepml_selector_free(&r->selectors.items[i]);
    array_free(&r->selectors);
    for (size_t i = 0; i < r->declarations.len; i++) {
        str_free(&r->declarations.items[i].property);
        str_free(&r->declarations.items[i].value);
    }
    array_free(&r->declarations);
    for (size_t i = 0; i < r->media.len; i++) str_free(&r->media.items[i].tag);
    array_free(&r->media);
}

MepmlSheet *mepml_sheet_new(void) {
    MepmlSheet *s = (MepmlSheet *)xcalloc(1, sizeof *s);
    s->refs = 1;
    return s;
}

const MepmlSheet *mepml_sheet_retain(const MepmlSheet *sheet) {
    if (sheet && sheet->refs >= 0) ((MepmlSheet *)sheet)->refs++;
    return sheet;
}

void mepml_sheet_release(const MepmlSheet *sheet) {
    if (!sheet || sheet->refs < 0) return;
    MepmlSheet *s = (MepmlSheet *)sheet;
    if (--s->refs > 0) return;
    str_free(&s->origin);
    for (size_t i = 0; i < s->rules.len; i++) RuleFree(&s->rules.items[i]);
    array_free(&s->rules);
    for (size_t i = 0; i < s->diagnostics.len; i++) str_free(&s->diagnostics.items[i].message);
    array_free(&s->diagnostics);
    free(s);
}

// ---------------------------------------------------------------------------
// The parser.

typedef ARRAY(size_t) Sizes;
typedef ARRAY(MepmlMediaTerm) MediaTerms;

typedef struct Parser {
    StrView s;
    MepmlSheet *sheet;
    size_t i;
    Sizes line_starts;
} Parser;

// The line of `at`: std::upper_bound(line_starts, at) - 1.
static int CompareSizes(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const size_t x = *(const size_t *)a, y = *(const size_t *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}
static size_t LineOf(const Parser *p, size_t at) {
    return sort_upper_bound(p->line_starts.items, p->line_starts.len, sizeof(size_t), &at, CompareSizes, NULL) - 1;
}

static void Diag(Parser *p, size_t at, Str *message) {
    if (at > p->s.len) at = p->s.len;
    const size_t line = LineOf(p, at);
    MepmlStyleDiagnostic d;
    d.line = (int)line;
    d.col = (int)(at - p->line_starts.items[line]);
    d.message = *message;
    *message = (Str)STR_INIT;
    array_push(&p->sheet->diagnostics, d);
}

static void DiagC(Parser *p, size_t at, const char *message) {
    Str m = str_from_cstr(message);
    Diag(p, at, &m);
}

static void SkipSpace(Parser *p) {
    const StrView s = p->s;
    while (p->i < s.len) {
        if (IsSpace(s.ptr[p->i])) {
            ++p->i;
        } else if (At2(s, p->i, "/*")) {
            const size_t end = sv_find(s, SV_LIT("*/"), p->i + 2);
            if (end == SV_NPOS) {
                DiagC(p, p->i, "comment never closed");
                p->i = s.len;
            } else {
                p->i = end + 2;
            }
        } else {
            break;
        }
    }
}

// Up to (not including) the next top-level `stop` character -- strings,
// comments and brackets skipped -- or the end. Comments become spaces.
// Appended to *out.
static void Until(Parser *p, const char *stops, size_t *start, Str *out) {
    const StrView s = p->s;
    *start = p->i;
    int depth = 0;
    while (p->i < s.len) {
        const char c = s.ptr[p->i];
        if (At2(s, p->i, "/*")) {
            const size_t end = sv_find(s, SV_LIT("*/"), p->i + 2);
            const size_t to = end == SV_NPOS ? s.len : end + 2;
            for (size_t k = p->i; k < to; k++) str_push(out, ' ');
            p->i = to;
            continue;
        }
        if (c == '"' || c == '\'') {
            size_t j = p->i;
            if (!ReadString(s, &j, NULL)) {
                // Unclosed: it ends with its line.
                j = sv_find_char(s, '\n', p->i);
                if (j == SV_NPOS) j = s.len;
            }
            str_append(out, sv_make(s.ptr + p->i, j - p->i));
            p->i = j;
            continue;
        }
        // (A brace ends it whatever the depth: an unclosed bracket must
        // not swallow the rules after it.)
        if (c != '\0' && strchr(stops, c) && (depth == 0 || c == '{' || c == '}')) break;
        if (c == '(' || c == '[') ++depth;
        else if ((c == ')' || c == ']') && depth > 0) --depth;
        str_push(out, c);
        ++p->i;
    }
}

// The `{ ... }` block at s[i] skipped whole (nested ones too).
static void SkipBlock(Parser *p) {
    int depth = 0;
    Str ignored = STR_INIT;
    while (p->i < p->s.len) {
        size_t start = 0;
        str_clear(&ignored);
        Until(p, "{}", &start, &ignored);
        if (p->i >= p->s.len) break;
        if (p->s.ptr[p->i] == '{') ++depth;
        else if (--depth <= 0) {
            ++p->i;
            break;
        }
        ++p->i;
    }
    str_free(&ignored);
}

static void DiagUnexpected(Parser *p, size_t at, char c) {
    Str m = STR_INIT;
    str_append_cstr(&m, "unexpected `");
    str_push(&m, c);
    str_append_cstr(&m, "` in selector");
    Diag(p, at, &m);
}

static void DiagBracket(Parser *p, size_t at, const char *what, StrView inside) {
    Str m = STR_INIT;
    str_append_cstr(&m, what);
    str_append_cstr(&m, " in `[");
    str_append(&m, inside);
    str_append_cstr(&m, "]`");
    Diag(p, at, &m);
}

// *out is a zeroed selector; filled (partly, on failure) either way.
static bool ParseSelector(Parser *p, StrView text, size_t base, MepmlSelector *out) {
    size_t q = 0;
    bool child = false, need_compound = true;
#define SKIP()                                                \
    do {                                                      \
        while (q < text.len && IsSpace(text.ptr[q])) ++q;     \
    } while (0)
    SKIP();
    if (q >= text.len) {
        DiagC(p, base, "empty selector");
        return false;
    }
    while (q < text.len) {
        SKIP();
        if (q >= text.len) break;
        if (text.ptr[q] == '>') {
            if (need_compound) {
                DiagC(p, base + q, "`>` needs a selector on both sides");
                return false;
            }
            child = true;
            need_compound = true;
            ++q;
            continue;
        }
        if (out->part.len) {
            DiagC(p, base + q, "nothing may follow a `::part`");
            return false;
        }
        MepmlCompound c;
        memset(&c, 0, sizeof c);
        c.child = child;
        child = false;
        const size_t compound_start = q;
        if (text.ptr[q] == '*') {
            ++q;
        } else {
            while (q < text.len && IsNameChar(text.ptr[q])) str_push(&c.name, text.ptr[q++]);
        }
        bool failed = false;
        while (!failed && q < text.len && (text.ptr[q] == '[' || text.ptr[q] == '.')) {
            // `.name`: the element's class, `[class=name]` for short.
            if (text.ptr[q] == '.') {
                MepmlAttrSelector a;
                a.name = str_from_cstr("class");
                a.has_value = true;
                str_init(&a.value);
                ++q;
                while (q < text.len && IsNameChar(text.ptr[q])) str_push(&a.value, text.ptr[q++]);
                if (a.value.len == 0) {
                    DiagC(p, base + q, "`.` needs a class name");
                    str_free(&a.name);
                    failed = true;
                    break;
                }
                array_push(&c.attrs, a);
                continue;
            }
            const size_t close = sv_find_char(text, ']', q);
            if (close == SV_NPOS) {
                DiagC(p, base + q, "`[` never closed");
                failed = true;
                break;
            }
            const StrView inside = sv_make(text.ptr + q + 1, close - q - 1);
            MepmlAttrSelector a;
            a.has_value = false;
            str_init(&a.value);
            const size_t eq = sv_find_char(inside, '=', 0);
            a.name = str_from(Trim(eq == SV_NPOS ? inside : sv_make(inside.ptr, eq)));
            if (eq != SV_NPOS) {
                a.has_value = true;
                const StrView v = Trim(sv_tail(inside, eq + 1));
                if (v.len && (v.ptr[0] == '"' || v.ptr[0] == '\'')) {
                    size_t k = 0;
                    Str str = STR_INIT;
                    if (!ReadString(v, &k, &str) || k != v.len) {
                        str_free(&str);
                        DiagBracket(p, base + q, "bad string", inside);
                        str_free(&a.name);
                        failed = true;
                        break;
                    }
                    a.value = str;
                } else {
                    str_set(&a.value, v);
                }
            }
            if (a.name.len == 0 || !AllNameChars(str_view(&a.name))) {
                DiagBracket(p, base + q, "bad attribute name", inside);
                str_free(&a.name);
                str_free(&a.value);
                failed = true;
                break;
            }
            array_push(&c.attrs, a);
            q = close + 1;
        }
        // `:state` -- the renderer's, not the document's (`:active`: the
        // block the cursor is in). Matched like an attribute.
        while (!failed && q + 1 < text.len && text.ptr[q] == ':' && text.ptr[q + 1] != ':') {
            MepmlAttrSelector a;
            a.name = str_from_cstr(":");
            a.has_value = false;
            str_init(&a.value);
            ++q;
            while (q < text.len && IsNameChar(text.ptr[q])) str_push(&a.name, text.ptr[q++]);
            if (a.name.len == 1) {
                DiagC(p, base + q, "`:` needs a state name");
                str_free(&a.name);
                failed = true;
                break;
            }
            array_push(&c.attrs, a);
        }
        if (!failed && At2(text, q, "::")) {
            q += 2;
            while (q < text.len && IsNameChar(text.ptr[q])) str_push(&out->part, text.ptr[q++]);
            if (out->part.len == 0) {
                DiagC(p, base + q, "`::` needs a part name");
                failed = true;
            }
        }
        if (!failed && q == compound_start) {
            DiagUnexpected(p, base + q, text.ptr[q]);
            failed = true;
        }
        if (!failed && q < text.len && !IsSpace(text.ptr[q]) && text.ptr[q] != '>') {
            DiagUnexpected(p, base + q, text.ptr[q]);
            failed = true;
        }
        if (failed) {
            CompoundFree(&c);
            return false;
        }
        out->spec_attrs += (int)c.attrs.len;
        if (c.name.len) ++out->spec_names;
        array_push(&out->compounds, c);
        need_compound = false;
    }
#undef SKIP
    if (need_compound) {
        DiagC(p, base + text.len, "selector ends with `>`");
        return false;
    }
    if (out->part.len) ++out->spec_names;
    return true;
}

static void ParseDeclarations(Parser *p, MepmlRule *rule) {
    const StrView s = p->s;
    Str text = STR_INIT;
    // s[i] is just past the `{`.
    while (p->i < s.len) {
        SkipSpace(p);
        if (p->i >= s.len) {
            DiagC(p, p->i, "`{` never closed");
            str_free(&text);
            return;
        }
        if (s.ptr[p->i] == '}') {
            ++p->i;
            str_free(&text);
            return;
        }
        if (s.ptr[p->i] == ';') {
            ++p->i;
            continue;
        }
        size_t start = 0;
        str_clear(&text);
        Until(p, ";}{", &start, &text);
        if (p->i < s.len && s.ptr[p->i] == '{') {
            DiagC(p, start, "a rule cannot hold another rule");
            SkipBlock(p);
            continue;
        }
        const StrView t = str_view(&text);
        const size_t colon = sv_find_char(t, ':', 0);
        if (colon == SV_NPOS) {
            DiagC(p, start, "expected `property: value`");
            continue;
        }
        MepmlDeclaration d;
        d.property = str_from(Trim(sv_make(t.ptr, colon)));
        d.value = str_from(Trim(sv_tail(t, colon + 1)));
        const bool custom = StartsWith(str_view(&d.property), "--");
        if (!custom) {
            Str low = STR_INIT;
            Lower(str_view(&d.property), &low);
            str_free(&d.property);
            d.property = low;
        }
        {
            const size_t line = LineOf(p, start);
            d.line = (int)line;
            d.col = (int)(start - p->line_starts.items[line]);
        }
        bool keep = true;
        if (d.property.len == 0 || !AllNameChars(str_view(&d.property))) {
            Str m = STR_INIT;
            str_append_cstr(&m, "bad property name `");
            str_append(&m, str_view(&d.property));
            str_append_cstr(&m, "`");
            Diag(p, start, &m);
            keep = false;
        } else if (d.value.len == 0) {
            Str m = STR_INIT;
            str_append_cstr(&m, "`");
            str_append(&m, str_view(&d.property));
            str_append_cstr(&m, "` has no value");
            Diag(p, start, &m);
            keep = false;
        } else if (!custom) {
            const Prop prop = PropFor(str_view(&d.property));
            if (prop == PROP_UNKNOWN) {
                Str m = STR_INIT;
                str_append_cstr(&m, "unknown property `");
                str_append(&m, str_view(&d.property));
                str_append_cstr(&m, "`");
                Diag(p, start, &m);
                keep = false;
            } else if (sv_find(str_view(&d.value), SV_LIT("var("), 0) == SV_NPOS) {
                // A value with a var() is checked when it is computed.
                MepmlComputed scratch, none;
                mepml_computed_init(&scratch);
                mepml_computed_init(&none);
                if (!Apply(prop, str_view(&d.value), &none, &scratch)) {
                    Str m = STR_INIT;
                    str_append_cstr(&m, "`");
                    str_append(&m, str_view(&d.property));
                    str_append_cstr(&m, "` does not take `");
                    str_append(&m, str_view(&d.value));
                    str_append_cstr(&m, "` (");
                    str_append_cstr(&m, kProperties[prop].values);
                    str_append_cstr(&m, ")");
                    Diag(p, start + colon + 1, &m);
                    keep = false;
                }
                mepml_computed_free(&scratch);
                mepml_computed_free(&none);
            }
        }
        if (!keep) {
            str_free(&d.property);
            str_free(&d.value);
            continue;
        }
        array_push(&rule->declarations, d);
    }
    str_free(&text);
    DiagC(p, p->i, "`{` never closed");
}

// One rule at s[i], inside `media` (copied into it).
static void ParseRule(Parser *p, const MediaTerms *media) {
    const StrView s = p->s;
    size_t start = 0;
    Str prelude = STR_INIT;
    Until(p, "{}", &start, &prelude);
    if (p->i >= s.len || s.ptr[p->i] == '}') {
        if (Trim(str_view(&prelude)).len) DiagC(p, start, "expected `{` after the selector");
        str_free(&prelude);
        return;
    }
    ++p->i;  // `{`
    MepmlRule rule;
    memset(&rule, 0, sizeof rule);
    for (size_t k = 0; k < media->len; k++) {
        MepmlMediaTerm t = {media->items[k].negate, str_from(str_view(&media->items[k].tag))};
        array_push(&rule.media, t);
    }
    {
        size_t first = start;
        while (first < s.len && strchr(" \t\r\n", s.ptr[first]) && s.ptr[first] != '\0') ++first;
        if (first > s.len) first = s.len;
        rule.line = (int)LineOf(p, first);
    }
    bool ok = true;
    Pieces pieces = ARRAY_INIT;
    SplitTop(str_view(&prelude), ',', &pieces);
    for (size_t k = 0; k < pieces.len; k++) {
        MepmlSelector sel;
        memset(&sel, 0, sizeof sel);
        if (ParseSelector(p, pieces.items[k].text, start + pieces.items[k].start, &sel)) {
            array_push(&rule.selectors, sel);
        } else {
            mepml_selector_free(&sel);
            ok = false;
        }
    }
    array_free(&pieces);
    str_free(&prelude);
    ParseDeclarations(p, &rule);
    // A selector list with a bad selector drops the whole rule, as in CSS.
    if (ok && rule.selectors.len) array_push(&p->sheet->rules, rule);
    else RuleFree(&rule);
}

static void MediaTermsFree(MediaTerms *m) {
    for (size_t k = 0; k < m->len; k++) str_free(&m->items[k].tag);
    array_free(m);
}

static void ParseSheet(Parser *p) {
    const StrView s = p->s;
    const MediaTerms none = ARRAY_INIT;
    while (true) {
        SkipSpace(p);
        if (p->i >= s.len) return;
        if (s.ptr[p->i] == '}') {
            DiagC(p, p->i, "unexpected `}`");
            ++p->i;
            continue;
        }
        if (s.ptr[p->i] != '@') {
            ParseRule(p, &none);
            continue;
        }
        const size_t at = p->i++;
        Str name = STR_INIT;
        while (p->i < s.len && IsNameChar(s.ptr[p->i])) str_push(&name, s.ptr[p->i++]);
        size_t start = 0;
        Str prelude = STR_INIT;
        Until(p, "{;", &start, &prelude);
        if (!Eq(&name, "media")) {
            Str m = STR_INIT;
            str_append_cstr(&m, "unknown rule `@");
            str_append(&m, str_view(&name));
            str_append_cstr(&m, "`");
            Diag(p, at, &m);
            if (p->i < s.len && s.ptr[p->i] == '{') SkipBlock(p);
            else if (p->i < s.len) ++p->i;
            str_free(&name);
            str_free(&prelude);
            continue;
        }
        str_free(&name);
        if (p->i >= s.len || s.ptr[p->i] != '{') {
            DiagC(p, at, "`@media` needs a `{ ... }` block");
            if (p->i < s.len) ++p->i;
            str_free(&prelude);
            continue;
        }
        ++p->i;
        MediaTerms media = ARRAY_INIT;
        bool ok = true;
        Pieces pieces = ARRAY_INIT;
        SplitTop(str_view(&prelude), ',', &pieces);
        Str term = STR_INIT;
        for (size_t k = 0; k < pieces.len; k++) {
            Lower(Trim(pieces.items[k].text), &term);
            MepmlMediaTerm t = {false, STR_INIT};
            if (StartsWith(str_view(&term), "not ") || StartsWith(str_view(&term), "not\t")) {
                t.negate = true;
                const Str rest = str_from(Trim(sv_tail(str_view(&term), 3)));
                str_free(&term);
                term = rest;
            }
            if (term.len == 0 || !AllNameChars(str_view(&term))) {
                Str m = STR_INIT;
                str_append_cstr(&m, "bad media tag `");
                str_append(&m, str_view(&term));
                str_append_cstr(&m, "`");
                Diag(p, start + pieces.items[k].start, &m);
                ok = false;
                continue;
            }
            t.tag = str_from(str_view(&term));
            array_push(&media, t);
        }
        str_free(&term);
        array_free(&pieces);
        str_free(&prelude);
        if (!ok || media.len == 0) {
            MediaTermsFree(&media);
            --p->i;
            SkipBlock(p);
            continue;
        }
        while (true) {
            SkipSpace(p);
            if (p->i >= s.len) {
                DiagC(p, at, "`@media` never closed");
                MediaTermsFree(&media);
                return;
            }
            if (s.ptr[p->i] == '}') {
                ++p->i;
                break;
            }
            if (s.ptr[p->i] == '@') {
                DiagC(p, p->i, "`@` rules do not nest");
                size_t ignored = 0;
                Str skipped = STR_INIT;
                Until(p, "{;", &ignored, &skipped);
                str_free(&skipped);
                if (p->i < s.len && s.ptr[p->i] == '{') SkipBlock(p);
                else if (p->i < s.len) ++p->i;
                continue;
            }
            ParseRule(p, &media);
        }
        MediaTermsFree(&media);
    }
}

static bool CompoundMatches(const MepmlCompound *c, const MepmlElement *e) {
    if (c->name.len && !sv_eq(str_view(&c->name), str_view(&e->name))) return false;
    for (size_t k = 0; k < c->attrs.len; k++) {
        const MepmlAttrSelector *a = &c->attrs.items[k];
        const Str *v = mepml_element_attr(e, str_view(&a->name));
        if (!v) return false;
        if (a->has_value && !sv_eq(str_view(v), str_view(&a->value))) return false;
    }
    return true;
}

bool mepml_style_parse_color_value(StrView text_in, MepmlColor *out) {
    const StrView text = Trim(text_in);
    Str low = STR_INIT;
    Lower(text, &low);
    MepmlColor c;
    mepml_color_init(&c);
    StrList args = STRLIST_INIT;
    bool ok = false;
    if (Eq(&low, "none") || Eq(&low, "transparent")) {
        ok = true;
    } else if (FunctionArgs(text, "theme", &args)) {
        if (args.len == 0 || args.len > 2 || args.items[0].len == 0 || !AllNameChars(str_view(&args.items[0]))) goto done;
        c.kind = MEPML_COLOR_THEME;
        str_set(&c.group, str_view(&args.items[0]));
        if (args.len == 2) {
            MepmlColor fb;
            mepml_color_init(&fb);
            const bool fb_ok = mepml_style_parse_color_value(str_view(&args.items[1]), &fb) && fb.kind == MEPML_COLOR_RGB;
            const uint32_t rgb = fb.rgb;
            mepml_color_free(&fb);
            if (!fb_ok) goto done;
            c.rgb = rgb;
            c.has_fallback = true;
        }
        ok = true;
    } else if (FunctionArgs(text, "fade", &args)) {
        float a = 0.0f;
        if (args.len != 2 || !mepml_style_parse_color_value(str_view(&args.items[0]), &c) ||
            !ParseNumber(str_view(&args.items[1]), &a))
            goto done;
        c.alpha *= a < 0.0f ? 0.0f : 1.0f < a ? 1.0f : a;  // std::clamp(a, 0, 1)
        ok = true;
    } else if (low.len == 9 && low.ptr[0] == '#') {  // #rrggbbaa
        for (size_t k = 1; k < low.len; ++k)
            if (!isxdigit((unsigned char)low.ptr[k])) goto done;
        char buf[8];
        memcpy(buf, low.ptr + 1, 6);
        buf[6] = '\0';
        c.kind = MEPML_COLOR_RGB;
        c.rgb = (uint32_t)strtoul(buf, NULL, 16);
        memcpy(buf, low.ptr + 7, 2);
        buf[2] = '\0';
        c.alpha = (float)strtoul(buf, NULL, 16) / 255.0f;
        ok = true;
    } else {
        uint32_t rgb = 0;
        if (!mepml_parse_color(str_view(&low), &rgb)) goto done;
        c.kind = MEPML_COLOR_RGB;
        c.rgb = rgb;
        ok = true;
    }
done:
    if (ok) mepml_color_copy(out, &c);
    mepml_color_free(&c);
    strlist_free(&args);
    str_free(&low);
    return ok;
}

const char *mepml_style_generic_family(StrView family) {
    Str f = STR_INIT;
    Lower(family, &f);
    const StrView fv = str_view(&f);
    static const char *const kMono[] = {"mono", "courier", "consol", "code", "menlo", "fixed"};
    static const char *const kSerif[] = {"serif", "times", "georgia", "garamond", "palatino", "cambria", "book", "roman"};
    const char *out = NULL;
    for (size_t k = 0; !out && k < sizeof kMono / sizeof kMono[0]; k++)
        if (sv_find(fv, sv_from_cstr(kMono[k]), 0) != SV_NPOS) out = "mono";
    if (!out && sv_find(fv, SV_LIT("sans"), 0) != SV_NPOS) out = "sans";
    for (size_t k = 0; !out && k < sizeof kSerif / sizeof kSerif[0]; k++)
        if (sv_find(fv, sv_from_cstr(kSerif[k]), 0) != SV_NPOS) out = "serif";
    str_free(&f);
    return out ? out : "sans";  // Helvetica, Arial, Verdana ...
}

MepmlSheet *mepml_style_parse(StrView text, StrView origin) {
    MepmlSheet *sheet = mepml_sheet_new();
    str_set(&sheet->origin, origin);
    Parser p;
    p.s = text;
    p.sheet = sheet;
    p.i = 0;
    p.line_starts.items = NULL;
    p.line_starts.len = 0;
    p.line_starts.cap = 0;
    array_push(&p.line_starts, (size_t)0);
    for (size_t k = 0; k < text.len; ++k)
        if (text.ptr[k] == '\n') array_push(&p.line_starts, k + 1);
    ParseSheet(&p);
    array_free(&p.line_starts);
    return sheet;
}

const char *mepml_style_default_sheet_text(void) { return kMepmlDefaultSheet; }

static MepmlSheet *g_default_sheet;
static void ParseDefaultSheet(void) {
    g_default_sheet = mepml_style_parse(sv_from_cstr(kMepmlDefaultSheet), SV_LIT("default"));
    g_default_sheet->refs = -1;  // never freed
}

const MepmlSheet *mepml_style_default_sheet(void) {
    static Once once = ONCE_INIT;
    once_run(&once, ParseDefaultSheet);
    return g_default_sheet;
}

// cs[ci] is matched; cs[ci - 1] must match an ancestor from anc[ai] on.
static bool MatchStep(const MepmlCompound *cs, size_t ci, const MepmlElement *const *anc, size_t nanc, size_t ai) {
    if (ci == 0) return true;
    const bool child = cs[ci].child;
    for (size_t k = ai; k < nanc; ++k) {
        if (CompoundMatches(&cs[ci - 1], anc[k]) && MatchStep(cs, ci - 1, anc, nanc, k + 1)) return true;
        if (child) break;
    }
    return false;
}

bool mepml_style_matches(const MepmlSelector *sel, const MepmlElement *const *path, size_t n) {
    if (n == 0 || sel->compounds.len == 0) return false;
    const MepmlElement *subject = path[n - 1];
    if (!sv_eq(str_view(&subject->part), str_view(&sel->part))) return false;
    if (!CompoundMatches(&sel->compounds.items[sel->compounds.len - 1], subject)) return false;
    // The subject's ancestors, innermost first. A part is not an element
    // of the tree: what is inside a `::title` has the title's own element
    // as its parent.
    MepmlElementPtrs up = ARRAY_INIT;
    for (size_t k = n - 1; k-- > 0;)
        if (path[k]->part.len == 0) array_push(&up, path[k]);
    // A part's own element is its subject, not its ancestor.
    if (subject->part.len && up.len) array_remove(&up, 0);
    // Match the remaining compounds right to left; a descendant step may
    // skip ancestors, so try each one it could stand on.
    const bool result = MatchStep(sel->compounds.items, sel->compounds.len - 1, up.items, up.len, 0);
    array_free(&up);
    return result;
}

// ---------------------------------------------------------------------------
// The cascade.

void mepml_cascade_init(MepmlCascade *c) {
    c->sheets.items = NULL;
    c->sheets.len = 0;
    c->sheets.cap = 0;
    c->media.items = NULL;
    c->media.len = 0;
    c->media.cap = 0;
}

void mepml_cascade_free(MepmlCascade *c) {
    for (size_t i = 0; i < c->sheets.len; i++) mepml_sheet_release(c->sheets.items[i]);
    array_free(&c->sheets);
    strlist_free(&c->media);
}

void mepml_cascade_add_sheet(MepmlCascade *c, const MepmlSheet *sheet) { array_push(&c->sheets, mepml_sheet_retain(sheet)); }

bool mepml_cascade_media_applies(const MepmlCascade *c, const MepmlMediaTerm *terms, size_t n) {
    if (n == 0) return true;
    for (size_t t = 0; t < n; t++) {
        bool has = false;
        for (size_t k = 0; k < c->media.len && !has; k++)
            if (sv_eq(str_view(&c->media.items[k]), str_view(&terms[t].tag))) has = true;
        if (has != terms[t].negate) return true;
    }
    return false;
}

// A rule with where it stands in the cascade: its sheet, and its place
// among all the rules of all the sheets.
typedef struct RuleRef {
    size_t sheet;
    size_t order;
    const MepmlRule *rule;
} RuleRef;
typedef ARRAY(RuleRef) RuleRefs;
typedef ARRAY(const RuleRef *) RuleRefPtrs;

// The rules that could select an element, by its name: those with a
// selector whose subject names it, and those with one that names none
// (`*`, `[attr]`). Only rules whose @media applies are in it.
typedef struct RuleIndex {
    StrMap by_name;  // name -> size_t index into named
    ARRAY(RuleRefs) named;
    RuleRefs any;
    RuleRefs all;
} RuleIndex;

static void BuildIndex(const MepmlCascade *cascade, RuleIndex *index) {
    strmap_init(&index->by_name, sizeof(size_t));
    index->named.items = NULL;
    index->named.len = index->named.cap = 0;
    index->any.items = NULL;
    index->any.len = index->any.cap = 0;
    index->all.items = NULL;
    index->all.len = index->all.cap = 0;
    size_t order = 0;
    ARRAY(StrView) names = ARRAY_INIT;
    for (size_t si = 0; si < cascade->sheets.len; ++si) {
        const MepmlSheet *sheet = cascade->sheets.items[si];
        if (!sheet) continue;
        for (size_t ri = 0; ri < sheet->rules.len; ri++) {
            const MepmlRule *rule = &sheet->rules.items[ri];
            ++order;
            if (!mepml_cascade_media_applies(cascade, rule->media.items, rule->media.len)) continue;
            const RuleRef ref = {si, order, rule};
            array_push(&index->all, ref);
            bool nameless = false;
            names.len = 0;
            for (size_t k = 0; k < rule->selectors.len; k++) {
                const MepmlSelector *sel = &rule->selectors.items[k];
                // (A selector without compounds -- only a hand-built sheet
                // could hold one -- names nothing.)
                if (sel->compounds.len == 0) continue;
                const StrView name = str_view(&sel->compounds.items[sel->compounds.len - 1].name);
                if (name.len == 0) {
                    nameless = true;
                    continue;
                }
                bool seen = false;
                for (size_t m = 0; m < names.len && !seen; m++)
                    if (sv_eq(names.items[m], name)) seen = true;
                if (!seen) array_push(&names, name);
            }
            if (nameless) {
                array_push(&index->any, ref);
                continue;  // (it is tried for every element anyway)
            }
            for (size_t m = 0; m < names.len; m++) {
                bool added = false;
                size_t *slot = (size_t *)strmap_put(&index->by_name, names.items[m], &added);
                if (added) {
                    *slot = index->named.len;
                    RuleRefs empty = ARRAY_INIT;
                    array_push(&index->named, empty);
                }
                array_push(&index->named.items[*slot], ref);
            }
        }
    }
    array_free(&names);
}

static void FreeIndex(RuleIndex *index) {
    strmap_free(&index->by_name);
    for (size_t k = 0; k < index->named.len; k++) array_free(&index->named.items[k]);
    array_free(&index->named);
    array_free(&index->any);
    array_free(&index->all);
}

typedef struct Hit {
    size_t sheet;
    int attrs, names;
    size_t order;
    const MepmlDeclaration *decl;
} Hit;

static int CompareHits(const void *pa, const void *pb, void *ctx) {
    (void)ctx;
    const Hit *a = (const Hit *)pa, *b = (const Hit *)pb;
    if (a->sheet != b->sheet) return a->sheet < b->sheet ? -1 : 1;
    if (a->attrs != b->attrs) return a->attrs < b->attrs ? -1 : 1;
    if (a->names != b->names) return a->names < b->names ? -1 : 1;
    if (a->order != b->order) return a->order < b->order ? -1 : 1;
    return 0;
}

// The cascade for one element, over the rules `rules` (in cascade order).
static void ApplyRules(const RuleRef *const *rules, size_t nrules, const MepmlElement *const *path, size_t n,
                       const MepmlComputed *parent, MepmlComputed *c) {
    ARRAY(Hit) hits = ARRAY_INIT;
    for (size_t r = 0; r < nrules; r++) {
        const RuleRef *ref = rules[r];
        // The most specific of the rule's selectors that match.
        const MepmlSelector *best = NULL;
        for (size_t k = 0; k < ref->rule->selectors.len; k++) {
            const MepmlSelector *sel = &ref->rule->selectors.items[k];
            if (!mepml_style_matches(sel, path, n)) continue;
            if (!best || sel->spec_attrs > best->spec_attrs ||
                (sel->spec_attrs == best->spec_attrs && sel->spec_names > best->spec_names))
                best = sel;
        }
        if (!best) continue;
        for (size_t k = 0; k < ref->rule->declarations.len; k++) {
            const Hit h = {ref->sheet, best->spec_attrs, best->spec_names, ref->order, &ref->rule->declarations.items[k]};
            array_push(&hits, h);
        }
    }
    sort_stable(hits.items, hits.len, sizeof(Hit), CompareHits, NULL);
    Str value = STR_INIT;
    // Custom properties first: a declaration may use one set by a rule
    // that comes after it.
    for (size_t k = 0; k < hits.len; k++) {
        const MepmlDeclaration *d = hits.items[k].decl;
        if (!StartsWith(str_view(&d->property), "--")) continue;
        if (SubstituteVars(str_view(&d->value), &c->vars, &value)) str_set(mepml_fields_put(&c->vars, str_view(&d->property)), str_view(&value));
    }
    for (size_t k = 0; k < hits.len; k++) {
        const MepmlDeclaration *d = hits.items[k].decl;
        if (StartsWith(str_view(&d->property), "--")) continue;
        // (Most values name no custom property: nothing to substitute.)
        if (sv_find(str_view(&d->value), SV_LIT("var("), 0) == SV_NPOS) {
            Apply(PropFor(str_view(&d->property)), str_view(&d->value), parent, c);
            continue;
        }
        if (!SubstituteVars(str_view(&d->value), &c->vars, &value)) continue;
        Apply(PropFor(str_view(&d->property)), str_view(&value), parent, c);
    }
    str_free(&value);
    array_free(&hits);
}

// The rules of `index` that could select an element named `name`, in
// cascade order, appended to *out.
static void Candidates(const RuleIndex *index, StrView name, RuleRefPtrs *out) {
    const size_t *slot = (const size_t *)strmap_get(&index->by_name, name);
    const RuleRefs *named = slot ? &index->named.items[*slot] : NULL;
    const size_t nn = named ? named->len : 0;
    size_t a = 0, b = 0;
    while (a < nn || b < index->any.len) {
        if (b >= index->any.len || (a < nn && named->items[a].order < index->any.items[b].order))
            array_push(out, &named->items[a++]);
        else
            array_push(out, &index->any.items[b++]);
    }
}

// Presentational markup (rendering.md §4): the author's own colour, face
// and size are the document's, whatever the sheets say.
static void Presentational(const MepmlElement *const *path, size_t n, MepmlComputed *c) {
    const MepmlElement *e = path[n - 1];
    if (e->part.len) return;
    if (Eq(&e->name, "color")) {
        uint32_t rgb = 0;
        const Str *v = mepml_element_attr(e, SV_LIT("value"));
        if (v && mepml_parse_color(str_view(v), &rgb)) {
            c->has_color = true;
            ColorReset(&c->color);
            c->color.kind = MEPML_COLOR_RGB;
            c->color.rgb = rgb;
        }
    } else if (Eq(&e->name, "font")) {
        const Str *v = mepml_element_attr(e, SV_LIT("family"));
        if (v && v->len) {
            str_set(&c->font_family, sv_from_cstr(mepml_style_generic_family(str_view(v))));
            strlist_free(&c->font_names);
            strlist_push(&c->font_names, str_view(v));
        }
    } else if (Eq(&e->name, "font-size")) {
        float pt = 0.0f;
        const Str *v = mepml_element_attr(e, SV_LIT("pt"));
        if (v && ParseNumber(Trim(str_view(v)), &pt) && pt > 0.0f) c->font_size = pt / 12.0f;
    }
}

void mepml_cascade_compute(const MepmlCascade *c, const MepmlElement *const *path, size_t n, const MepmlComputed *parent,
                           MepmlComputed *out) {
    Inherited(parent, out);
    if (n == 0) return;
    RuleIndex index;
    BuildIndex(c, &index);
    RuleRefPtrs rules = ARRAY_INIT;
    for (size_t k = 0; k < index.all.len; k++) array_push(&rules, &index.all.items[k]);
    ApplyRules(rules.items, rules.len, path, n, parent, out);
    Presentational(path, n, out);
    array_free(&rules);
    FreeIndex(&index);
}

void mepml_cascade_compute_all(const MepmlCascade *c, const MepmlElementPaths *paths, MepmlComputedList *out) {
    const size_t base = out->len, count = paths->nodes.len;
    array_reserve(out, base + count);
    MepmlComputed root;
    mepml_computed_init(&root);
    RuleIndex index;
    BuildIndex(c, &index);
    StrMap candidates;  // element name -> index into lists
    strmap_init(&candidates, sizeof(size_t));
    ARRAY(RuleRefPtrs) lists = ARRAY_INIT;
    MepmlElementPtrs path = ARRAY_INIT;
    for (size_t n = 0; n < count; ++n) {
        const int parent = paths->nodes.items[n].parent;
        // (A parent is always interned before its children.)
        const MepmlComputed *from = parent >= 0 && (size_t)parent < n ? &out->items[base + (size_t)parent] : &root;
        // (Only the rules that name this element, or none: a sheet's few
        // hundred rules are mostly about something else.)
        path.len = 0;
        mepml_element_paths_path(paths, (int)n, &path);
        const StrView name = str_view(&path.items[path.len - 1]->name);
        bool added = false;
        size_t *slot = (size_t *)strmap_put(&candidates, name, &added);
        if (added) {
            *slot = lists.len;
            RuleRefPtrs l = ARRAY_INIT;
            Candidates(&index, name, &l);
            array_push(&lists, l);
        }
        const RuleRefPtrs *rules = &lists.items[*slot];
        MepmlComputed *cs = &out->items[base + n];
        Inherited(from, cs);
        ApplyRules(rules->items, rules->len, path.items, path.len, from, cs);
        Presentational(path.items, path.len, cs);
        out->len = base + n + 1;
    }
    for (size_t k = 0; k < lists.len; k++) array_free(&lists.items[k]);
    array_free(&lists);
    array_free(&path);
    strmap_free(&candidates);
    FreeIndex(&index);
    mepml_computed_free(&root);
}

void mepml_style_expand_content(StrView content, StrView number, StrView kind, StrView title, Str *out) {
    for (size_t i = 0; i < content.len; ++i) {
        if (content.ptr[i] != '%' || i + 1 >= content.len) {
            str_push(out, content.ptr[i]);
            continue;
        }
        const char c = content.ptr[++i];
        if (c == 'n') str_append(out, number);
        else if (c == 'k') str_append(out, kind);
        else if (c == 't') str_append(out, title);
        else if (c == '%') str_push(out, '%');
        else {
            str_push(out, '%');
            str_push(out, c);
        }
    }
}
