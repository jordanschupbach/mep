// The HTML side of html_doc.h: parsing, the DOM's lifecycle, linked
// resources, media, accessibility. Selectors and the CSS cascade are in
// html_css.c.
#include "html_doc.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/mem.h"
#include "html_doc_internal.h"
#include "url_util.h"
#include "wav_doc.h"

// ---- small string helpers -------------------------------------------------

Str html_lower(StrView s) {
    Str out = str_from(s);
    for (size_t i = 0; i < out.len; i++) out.ptr[i] = (char)tolower((unsigned char)out.ptr[i]);
    return out;
}

bool html_is_stream_space(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

bool html_next_word(StrView s, size_t *pos, StrView *word) {
    size_t i = *pos;
    while (i < s.len && html_is_stream_space(s.ptr[i])) i++;
    if (i >= s.len) {
        *pos = i;
        return false;
    }
    const size_t start = i;
    while (i < s.len && !html_is_stream_space(s.ptr[i])) i++;
    *word = sv_make(s.ptr + start, i - start);
    *pos = i;
    return true;
}

static bool is_trim_ws(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

StrView html_trim_ws(StrView s) {
    size_t a = 0, b = s.len;
    while (a < b && is_trim_ws(s.ptr[a])) a++;
    while (b > a && is_trim_ws(s.ptr[b - 1])) b--;
    return sv_make(s.ptr + a, b - a);
}

void html_push_utf8(Str *out, long cp) {
    if (cp < 0x80) {
        str_push(out, (char)cp);
    } else if (cp < 0x800) {
        str_push(out, (char)(0xC0 | (cp >> 6)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        str_push(out, (char)(0xE0 | (cp >> 12)));
        str_push(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    } else {
        str_push(out, (char)(0xF0 | (cp >> 18)));
        str_push(out, (char)(0x80 | ((cp >> 12) & 0x3F)));
        str_push(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    }
}

static bool sv_is(StrView s, const char *lit) { return sv_eq_cstr(s, lit); }
static bool str_is(const Str *s, const char *lit) { return sv_eq_cstr(str_view(s), lit); }

/**
 * @brief Checks whether a tag is a void element (no closing tag, e.g. <br>, <img>).
 * @param tag Lowercase tag name to check.
 * @return True if `tag` is one of the recognized void elements.
 */
static bool is_void_tag(StrView tag) {
    static const char *const kVoid[] = {
        "area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "param", "source", "track", "wbr",
    };
    for (size_t i = 0; i < sizeof kVoid / sizeof kVoid[0]; i++)
        if (sv_is(tag, kVoid[i])) return true;
    return false;
}

// Content of these is taken verbatim (no nested-tag parsing) up to the
// matching close tag -- real HTML rule for <script>/<style>/<textarea>,
// each for a different reason (script/style bodies routinely contain '<'
// that isn't markup; textarea's is meant to preserve exactly what's typed).
static bool is_raw_text_tag(StrView tag) { return sv_is(tag, "script") || sv_is(tag, "style") || sv_is(tag, "textarea"); }

/**
 * @brief Finds the index of the next case-insensitive "</tag" occurrence at-or-after `from`.
 * @return Index of the matching "</tag" occurrence, or SV_NPOS if none is found.
 */
static size_t find_close_tag_ci(StrView html, StrView tag, size_t from) {
    // `tag` is already lowercase (and so is "</"), so comparing each byte
    // of `html` lowered against it is the C++'s find in a lowered copy.
    const size_t need = tag.len + 2;
    for (size_t i = from; i + need <= html.len; i++) {
        if (html.ptr[i] != '<' || html.ptr[i + 1] != '/') continue;
        size_t k = 0;
        while (k < tag.len && (char)tolower((unsigned char)html.ptr[i + 2 + k]) == tag.ptr[k]) k++;
        if (k == tag.len) return i;
    }
    return SV_NPOS;
}

// Characters the text fonts have no glyph for and that only ever mean
// "a space" or "nothing": the spaces of U+2000-U+200A / U+202F / U+205F
// (and a literal no-break space, which &nbsp; already decodes to a plain
// one) become ' ', and the invisible ones -- zero-width space/joiners, the
// word joiner, a BOM, the soft hyphen, the combining grapheme joiner email
// pads its preheaders with -- go. Left alone they drew as '?' boxes
// ("10:56?PM").
static Str normalize_special_spaces(Str s) {
    if (sv_find_any(str_view(&s), "\xC2\xCD\xE2\xEF", 0) == SV_NPOS) return s;
    Str out = STR_INIT;
    str_reserve(&out, s.len);
    for (size_t i = 0; i < s.len;) {
        const unsigned char b0 = (unsigned char)s.ptr[i];
        const unsigned char b1 = i + 1 < s.len ? (unsigned char)s.ptr[i + 1] : 0;
        const unsigned char b2 = i + 2 < s.len ? (unsigned char)s.ptr[i + 2] : 0;
        if (b0 == 0xC2 && b1 == 0xA0) { str_push(&out, ' '); i += 2; continue; }   // U+00A0
        if (b0 == 0xC2 && b1 == 0xAD) { i += 2; continue; }                        // U+00AD soft hyphen
        if (b0 == 0xCD && b1 == 0x8F) { i += 2; continue; }                        // U+034F
        if (b0 == 0xE2 && b1 == 0x80 && b2 <= 0x8A) { str_push(&out, ' '); i += 3; continue; }  // U+2000-U+200A
        if (b0 == 0xE2 && b1 == 0x80 && b2 >= 0x8B && b2 <= 0x8D) { i += 3; continue; }  // U+200B-U+200D
        if (b0 == 0xE2 && b1 == 0x80 && b2 == 0xAF) { str_push(&out, ' '); i += 3; continue; }  // U+202F
        if (b0 == 0xE2 && b1 == 0x81 && b2 == 0x9F) { str_push(&out, ' '); i += 3; continue; }  // U+205F
        if (b0 == 0xE2 && b1 == 0x81 && b2 == 0xA0) { i += 3; continue; }  // U+2060
        if (b0 == 0xEF && b1 == 0xBB && b2 == 0xBF) { i += 3; continue; }  // U+FEFF
        str_push(&out, s.ptr[i++]);
    }
    str_free(&s);
    return out;
}

// &name; and &#NN;/&#xHH; -- the common subset real-world pages actually
// use, not the full HTML5 named-character-reference table (over 2000
// entries, almost all obscure symbols this monospace-only renderer has no
// glyph for anyway -- see IconForFilename/g_icon_font's own ASCII-first
// precedent, editor.h, for the same "font coverage" reasoning).
typedef struct NamedEntity {
    const char *name;
    const char *text;
} NamedEntity;

/**
 * @brief Decodes HTML character references (&name; and &#NN;/&#xHH;) in a string, covering a common subset (not the full HTML5 named-entity table).
 * @param s Text to decode.
 * @return `s` with recognized entities replaced by their literal characters; unrecognized ones are left as-is.
 */
static Str decode_entities(StrView s) {
    // Real characters, as numeric references already decode to (the text
    // fonts cover Latin-1 and the common punctuation); the invisible
    // joiners and soft hyphen email pads its preheaders with decode to
    // nothing.
    static const NamedEntity kNamed[] = {
        {"amp", "&"}, {"lt", "<"}, {"gt", ">"}, {"quot", "\""},
        {"apos", "'"}, {"nbsp", " "}, {"zwnj", ""}, {"zwj", ""},
        {"shy", ""}, {"lrm", ""}, {"rlm", ""}, {"copy", "\xc2\xa9"},
        {"reg", "\xc2\xae"}, {"trade", "\xe2\x84\xa2"}, {"mdash", "\xe2\x80\x94"}, {"ndash", "\xe2\x80\x93"},
        {"hellip", "\xe2\x80\xa6"}, {"rsquo", "\xe2\x80\x99"}, {"lsquo", "\xe2\x80\x98"}, {"rdquo", "\xe2\x80\x9d"},
        {"ldquo", "\xe2\x80\x9c"}, {"sbquo", "\xe2\x80\x9a"}, {"bdquo", "\xe2\x80\x9e"}, {"deg", "\xc2\xb0"},
        {"middot", "\xc2\xb7"}, {"bull", "\xe2\x80\xa2"}, {"times", "\xc3\x97"}, {"divide", "\xc3\xb7"},
        {"euro", "\xe2\x82\xac"}, {"pound", "\xc2\xa3"}, {"yen", "\xc2\xa5"}, {"cent", "\xc2\xa2"},
        {"sect", "\xc2\xa7"}, {"para", "\xc2\xb6"}, {"laquo", "\xc2\xab"}, {"raquo", "\xc2\xbb"},
        {"lsaquo", "\xe2\x80\xb9"}, {"rsaquo", "\xe2\x80\xba"}, {"larr", "\xe2\x86\x90"}, {"rarr", "\xe2\x86\x92"},
        {"uarr", "\xe2\x86\x91"}, {"darr", "\xe2\x86\x93"}, {"harr", "\xe2\x86\x94"}, {"hearts", "\xe2\x99\xa5"},
        {"check", "\xe2\x9c\x93"}, {"star", "\xe2\x98\x86"}, {"starf", "\xe2\x98\x85"}, {"plusmn", "\xc2\xb1"},
        {"frac12", "\xc2\xbd"}, {"frac14", "\xc2\xbc"}, {"frac34", "\xc2\xbe"}, {"sup1", "\xc2\xb9"},
        {"sup2", "\xc2\xb2"}, {"sup3", "\xc2\xb3"}, {"iexcl", "\xc2\xa1"}, {"iquest", "\xc2\xbf"},
        {"prime", "\xe2\x80\xb2"}, {"Prime", "\xe2\x80\xb3"}, {"dagger", "\xe2\x80\xa0"}, {"Dagger", "\xe2\x80\xa1"},
        {"permil", "\xe2\x80\xb0"}, {"micro", "\xc2\xb5"}, {"ordf", "\xc2\xaa"}, {"ordm", "\xc2\xba"},
        {"not", "\xc2\xac"}, {"macr", "\xc2\xaf"}, {"acute", "\xc2\xb4"}, {"cedil", "\xc2\xb8"},
        {"uml", "\xc2\xa8"}, {"brvbar", "\xc2\xa6"}, {"curren", "\xc2\xa4"}, {"ensp", " "},
        {"emsp", " "}, {"thinsp", " "}, {"hairsp", " "}, {"numsp", " "},
        {"agrave", "\xc3\xa0"}, {"aacute", "\xc3\xa1"}, {"acirc", "\xc3\xa2"}, {"atilde", "\xc3\xa3"},
        {"auml", "\xc3\xa4"}, {"aring", "\xc3\xa5"}, {"aelig", "\xc3\xa6"}, {"ccedil", "\xc3\xa7"},
        {"egrave", "\xc3\xa8"}, {"eacute", "\xc3\xa9"}, {"ecirc", "\xc3\xaa"}, {"euml", "\xc3\xab"},
        {"igrave", "\xc3\xac"}, {"iacute", "\xc3\xad"}, {"icirc", "\xc3\xae"}, {"iuml", "\xc3\xaf"},
        {"eth", "\xc3\xb0"}, {"ntilde", "\xc3\xb1"}, {"ograve", "\xc3\xb2"}, {"oacute", "\xc3\xb3"},
        {"ocirc", "\xc3\xb4"}, {"otilde", "\xc3\xb5"}, {"ouml", "\xc3\xb6"}, {"oslash", "\xc3\xb8"},
        {"ugrave", "\xc3\xb9"}, {"uacute", "\xc3\xba"}, {"ucirc", "\xc3\xbb"}, {"uuml", "\xc3\xbc"},
        {"yacute", "\xc3\xbd"}, {"thorn", "\xc3\xbe"}, {"yuml", "\xc3\xbf"}, {"szlig", "\xc3\x9f"},
        {"Agrave", "\xc3\x80"}, {"Aacute", "\xc3\x81"}, {"Acirc", "\xc3\x82"}, {"Atilde", "\xc3\x83"},
        {"Auml", "\xc3\x84"}, {"Aring", "\xc3\x85"}, {"AElig", "\xc3\x86"}, {"Ccedil", "\xc3\x87"},
        {"Egrave", "\xc3\x88"}, {"Eacute", "\xc3\x89"}, {"Ecirc", "\xc3\x8a"}, {"Euml", "\xc3\x8b"},
        {"Igrave", "\xc3\x8c"}, {"Iacute", "\xc3\x8d"}, {"Icirc", "\xc3\x8e"}, {"Iuml", "\xc3\x8f"},
        {"ETH", "\xc3\x90"}, {"Ntilde", "\xc3\x91"}, {"Ograve", "\xc3\x92"}, {"Oacute", "\xc3\x93"},
        {"Ocirc", "\xc3\x94"}, {"Otilde", "\xc3\x95"}, {"Ouml", "\xc3\x96"}, {"Oslash", "\xc3\x98"},
        {"Ugrave", "\xc3\x99"}, {"Uacute", "\xc3\x9a"}, {"Ucirc", "\xc3\x9b"}, {"Uuml", "\xc3\x9c"},
        {"Yacute", "\xc3\x9d"}, {"THORN", "\xc3\x9e"},
    };
    Str out = STR_INIT;
    str_reserve(&out, s.len);
    for (size_t i = 0; i < s.len;) {
        if (s.ptr[i] != '&') {
            str_push(&out, s.ptr[i++]);
            continue;
        }
        const size_t semi = sv_find_char(s, ';', i);
        if (semi == SV_NPOS || semi - i > 12) {
            str_push(&out, s.ptr[i++]);
            continue;
        }
        char body[16];  // at most 11 bytes, NUL-terminated (strtol reads it as the C++ read body.c_str())
        const size_t body_len = semi - i - 1;
        memcpy(body, s.ptr + i + 1, body_len);
        body[body_len] = '\0';
        if (body_len > 0 && body[0] == '#') {
            const bool hex = body_len > 1 && (body[1] == 'x' || body[1] == 'X');
            const char *num_start = body + (hex ? 2 : 1);
            char *end = NULL;
            const long cp = strtol(num_start, &end, hex ? 16 : 10);
            // Any valid scalar value, encoded as UTF-8 -- the text fonts cover
            // far more than ASCII (a literal U+2014 em-dash in page text
            // already renders), so "&#8212;" must not survive as source text.
            // A codepoint the atlas lacks draws as nothing, which still beats
            // showing markup. Surrogates/0/out-of-range fall through as-is.
            if (end != num_start && cp > 0 && cp < 0x110000 && !(cp >= 0xD800 && cp <= 0xDFFF)) {
                html_push_utf8(&out, cp);
                i = semi + 1;
                continue;
            }
        }
        // An embedded NUL ends the name, as a lookup of body (a std::string
        // holding it) would not: compare by length too.
        const char *found = NULL;
        for (size_t k = 0; k < sizeof kNamed / sizeof kNamed[0]; k++) {
            if (strlen(kNamed[k].name) == body_len && memcmp(kNamed[k].name, body, body_len) == 0) {
                found = kNamed[k].text;
                break;
            }
        }
        if (found) {
            str_append_cstr(&out, found);
            i = semi + 1;
            continue;
        }
        str_push(&out, s.ptr[i++]);  // unrecognized -- keep the literal '&', try again from the next char
    }
    return normalize_special_spaces(out);
}

typedef struct TagParseResult {
    Str tag;
    UMap attrs;
    bool closing;
    bool self_closing;
} TagParseResult;

static bool is_space_c(char c) { return isspace((unsigned char)c) != 0; }

// Parses one tag starting at `pos` (the character right after '<'; `<` of
// a closing tag has already been confirmed present by the caller via
// html[pos]=='/'). Returns the index just past the tag's own '>'.
/**
 * @brief Parses a single start or end tag (name, closing/self-closing flags, and attributes) starting right after its '<'.
 * @return Index just past the tag's own '>'.
 */
static size_t parse_tag(StrView html, size_t pos, TagParseResult *out) {
    const size_t n = html.len;
    const char *h = html.ptr;
    size_t i = pos;
    if (i < n && h[i] == '/') {
        out->closing = true;
        i++;
    }
    const size_t name_start = i;
    while (i < n && (isalnum((unsigned char)h[i]) || h[i] == '-' || h[i] == ':')) i++;
    str_free(&out->tag);
    out->tag = html_lower(sv_make(h + name_start, i - name_start));

    while (i < n && h[i] != '>') {
        while (i < n && is_space_c(h[i])) i++;
        if (i < n && h[i] == '/') {
            out->self_closing = true;
            i++;
            continue;
        }
        if (i >= n || h[i] == '>') break;
        const size_t attr_name_start = i;
        while (i < n && h[i] != '=' && h[i] != '>' && !is_space_c(h[i]) && h[i] != '/') i++;
        Str attr_name = html_lower(sv_make(h + attr_name_start, i - attr_name_start));
        if (attr_name.len == 0) {
            str_free(&attr_name);
            i++;  // stray char (e.g. a bare '"'); skip rather than loop forever
            continue;
        }
        while (i < n && is_space_c(h[i])) i++;
        StrView value = sv_make("", 0);
        if (i < n && h[i] == '=') {
            i++;
            while (i < n && is_space_c(h[i])) i++;
            if (i < n && (h[i] == '"' || h[i] == '\'')) {
                const char quote = h[i++];
                const size_t val_start = i;
                while (i < n && h[i] != quote) i++;
                value = sv_make(h + val_start, i - val_start);
                if (i < n) i++;  // consume closing quote
            } else {
                const size_t val_start = i;
                while (i < n && !is_space_c(h[i]) && h[i] != '>') i++;
                value = sv_make(h + val_start, i - val_start);
            }
        }
        Str decoded = decode_entities(value);
        umap_set(&out->attrs, str_view(&attr_name), str_view(&decoded));
        str_free(&decoded);
        str_free(&attr_name);
    }
    if (i < n && h[i] == '>') i++;
    return i;
}

// Subtrees whose text isn't prose to be scanned for math -- mirrors
// MathJax's own default skip-tag list (script/style/pre/code/textarea),
// plus "math" itself so a span already extracted is never rescanned.
static bool is_math_skip_tag(StrView tag) {
    return sv_is(tag, "script") || sv_is(tag, "style") || sv_is(tag, "pre") || sv_is(tag, "code") || sv_is(tag, "textarea") ||
           sv_is(tag, "math");
}

// Finds the next \(..\), \[..\], $$..$$, or $..$ span at-or-after `from`.
// On a match, [content_start,content_end) bounds the raw LaTeX (delimiters
// excluded), `span_end` is the index just past the closing delimiter, and
// `display` is true for \[..\]/$$..$$. Returns SV_NPOS if none
// found before the end of `s`. The single-`$` form only matches when its
// content has no adjacent whitespace and contains no blank line, the same
// conservative heuristic real MathJax configs use to avoid swallowing an
// ordinary "$5 and $10" sentence as math.
static size_t find_next_math_span(StrView s, size_t from, size_t *content_start, size_t *content_end, size_t *span_end,
                                  bool *display) {
    for (size_t i = from; i < s.len; i++) {
        if (s.ptr[i] == '\\' && i + 1 < s.len && (s.ptr[i + 1] == '(' || s.ptr[i + 1] == '[')) {
            const bool disp = s.ptr[i + 1] == '[';
            const size_t end = sv_find(s, disp ? SV_LIT("\\]") : SV_LIT("\\)"), i + 2);
            if (end == SV_NPOS) continue;
            *content_start = i + 2;
            *content_end = end;
            *span_end = end + 2;
            *display = disp;
            return i;
        }
        if (s.ptr[i] == '$') {
            const bool disp = i + 1 < s.len && s.ptr[i + 1] == '$';
            const size_t open_len = disp ? 2 : 1;
            const size_t body_start = i + open_len;
            if (body_start >= s.len) continue;
            if (!disp && is_space_c(s.ptr[body_start])) continue;  // "$ 5" -- not math
            const StrView close = disp ? SV_LIT("$$") : SV_LIT("$");
            size_t search_from = body_start;
            size_t end = SV_NPOS;
            while (search_from < s.len) {
                const size_t cand = sv_find(s, close, search_from);
                if (cand == SV_NPOS) break;
                if (cand == body_start) {
                    search_from = cand + open_len;  // empty span -- not math, keep looking
                    continue;
                }
                if (!disp && is_space_c(s.ptr[cand - 1])) {
                    search_from = cand + open_len;  // "...text $" -- trailing space before close, not math
                    continue;
                }
                if (sv_find_char(s, '\n', body_start) < cand) break;  // blank-line-spanning $..$ almost never real math
                end = cand;
                break;
            }
            if (end == SV_NPOS) continue;
            *content_start = body_start;
            *content_end = end;
            *span_end = end + open_len;
            *display = disp;
            return i;
        }
    }
    return SV_NPOS;
}

static DomNode *new_text_child(DomNode *parent, StrView text) {
    DomNode *t = dom_node_new_text(text);
    t->parent = parent;
    return t;
}

// Splits math spans out of `parent`'s Text children into sibling <math>
// elements (attrs["display"]="1"/"0"), recursing into element children
// that aren't in is_math_skip_tag's list. Each <math> node's raw LaTeX source
// is stashed as its own single Text child, mirroring how <style>'s raw CSS
// text is stored (above) -- main.cpp's own mini LaTeX layout (js_engine.h's
// neighbor for math, not this raylib-free file, since typesetting needs
// real font metrics) reads it back out via HtmlCollectRawText.
static void extract_math_from_children(DomNode *parent) {
    DomNodeList out_children = {NULL, 0, 0};
    for (size_t ci = 0; ci < parent->children.len; ci++) {
        DomNode *child = parent->children.items[ci];
        parent->children.items[ci] = NULL;
        if (child->type == DOM_ELEMENT) {
            if (!is_math_skip_tag(str_view(&child->tag))) extract_math_from_children(child);
            dom_node_list_push(&out_children, child);
            continue;
        }
        const StrView text = str_view(&child->text);
        size_t pos = 0;
        bool any = false;
        while (pos < text.len) {
            size_t content_start, content_end, span_end;
            bool display;
            const size_t open = find_next_math_span(text, pos, &content_start, &content_end, &span_end, &display);
            if (open == SV_NPOS) break;
            any = true;
            if (open > pos) dom_node_list_push(&out_children, new_text_child(parent, sv_make(text.ptr + pos, open - pos)));
            DomNode *math = dom_node_new_element(SV_LIT("math"));
            umap_set(&math->attrs, SV_LIT("display"), display ? SV_LIT("1") : SV_LIT("0"));
            math->parent = parent;
            dom_node_list_push(&math->children,
                               new_text_child(math, sv_make(text.ptr + content_start, content_end - content_start)));
            dom_node_list_push(&out_children, math);
            pos = span_end;
        }
        if (!any) {
            dom_node_list_push(&out_children, child);
            continue;
        }
        if (pos < text.len) dom_node_list_push(&out_children, new_text_child(parent, sv_make(text.ptr + pos, text.len - pos)));
        dom_node_free(child);
    }
    dom_node_list_free(&parent->children);
    parent->children = out_children;
}

// ---- lifecycle ---------------------------------------------------------------

void canvas_gradient_init(CanvasGradient *g) { memset(g, 0, sizeof *g); }

void canvas_gradient_free(CanvasGradient *g) {
    array_free(&g->stops);
    memset(g, 0, sizeof *g);
}

void canvas_gradient_assign(CanvasGradient *dst, const CanvasGradient *src) {
    if (dst == src) return;
    CanvasGradientStopList stops = dst->stops;
    stops.len = 0;
    array_reserve(&stops, src->stops.len);
    if (src->stops.len) memcpy(stops.items, src->stops.items, src->stops.len * sizeof *stops.items);
    stops.len = src->stops.len;
    *dst = *src;
    dst->stops = stops;
}

void canvas_command_init(CanvasCommand *c) {
    memset(c, 0, sizeof *c);
    c->kind = CANVAS_FILL_RECT;
    c->a = 255;
    c->line_width = 1.0f;
}

void canvas_command_free(CanvasCommand *c) {
    canvas_gradient_free(&c->gradient);
    array_free(&c->points);
    array_free(&c->triangles);
    str_free(&c->text);
    array_free(&c->pixels);
    canvas_command_init(c);
}

#define COPY_ARRAY(dst, src)                                                                            \
    do {                                                                                                \
        (dst)->len = 0;                                                                                 \
        array_reserve((dst), (src)->len);                                                               \
        if ((src)->len) memcpy((dst)->items, (src)->items, (src)->len * sizeof *(dst)->items);          \
        (dst)->len = (src)->len;                                                                        \
    } while (0)

void canvas_command_assign(CanvasCommand *dst, const CanvasCommand *src) {
    if (dst == src) return;
    CanvasCommand keep = *dst;  // the buffers to reuse
    *dst = *src;
    dst->gradient = keep.gradient;
    dst->points = keep.points;
    dst->triangles = keep.triangles;
    dst->text = keep.text;
    dst->pixels = keep.pixels;
    canvas_gradient_assign(&dst->gradient, &src->gradient);
    COPY_ARRAY(&dst->points, &src->points);
    COPY_ARRAY(&dst->triangles, &src->triangles);
    str_set(&dst->text, str_view(&src->text));
    COPY_ARRAY(&dst->pixels, &src->pixels);
}

void html_style_init(ComputedStyle *s) {
    memset(s, 0, sizeof *s);
    s->block = true;
    s->table_role = HTML_TABLE_NONE;
    s->font_family = HTML_FAMILY_SANS;
    s->text_align = HTML_ALIGN_LEFT;
    s->white_space = HTML_WS_NORMAL;
    s->vertical_align = HTML_VALIGN_UNSET;
    s->block_align = HTML_ALIGN_LEFT;
    s->bg_a = 255;
    s->opacity = 1.0f;
    s->border_top.width_px = 1.0f;
    s->border_right.width_px = 1.0f;
    s->border_bottom.width_px = 1.0f;
    s->border_left.width_px = 1.0f;
    s->font_scale = 1.0f;
    s->position = CSS_POS_STATIC;
    s->shadow_a = 64;
    s->text_transform = CSS_TT_NONE;
}

void html_style_free(ComputedStyle *s) {
    str_free(&s->content_before);
    str_free(&s->content_after);
    str_free(&s->link_href);
}

void html_style_assign(ComputedStyle *dst, const ComputedStyle *src) {
    if (dst == src) return;
    Str before = dst->content_before, after = dst->content_after, href = dst->link_href;
    *dst = *src;
    dst->content_before = before;
    dst->content_after = after;
    dst->link_href = href;
    str_set(&dst->content_before, str_view(&src->content_before));
    str_set(&dst->content_after, str_view(&src->content_after));
    str_set(&dst->link_href, str_view(&src->link_href));
}

void dom_node_init(DomNode *n) {
    memset(n, 0, sizeof *n);
    n->type = DOM_ELEMENT;
    html_style_init(&n->style);
    n->media_paused = true;
    n->media_volume = 1.0;
    n->canvas_width = 300;
    n->canvas_height = 150;
}

DomNode *dom_node_new(void) {
    DomNode *n = xmalloc(sizeof *n);
    dom_node_init(n);
    return n;
}

DomNode *dom_node_new_element(StrView tag) {
    DomNode *n = dom_node_new();
    n->type = DOM_ELEMENT;
    str_set(&n->tag, tag);
    return n;
}

DomNode *dom_node_new_text(StrView text) {
    DomNode *n = dom_node_new();
    n->type = DOM_TEXT;
    str_set(&n->text, text);
    return n;
}

void dom_node_list_free(DomNodeList *list) {
    for (size_t i = 0; i < list->len; i++) dom_node_free(list->items[i]);
    array_free(list);
}

void dom_node_list_clear(DomNodeList *list) {
    for (size_t i = 0; i < list->len; i++) dom_node_free(list->items[i]);
    list->len = 0;
}

void dom_node_list_push(DomNodeList *list, DomNode *child) { array_push(list, child); }

void dom_node_list_insert(DomNodeList *list, size_t index, DomNode *child) { array_insert(list, index, child); }

DomNode *dom_node_list_take(DomNodeList *list, size_t i) {
    DomNode *n = list->items[i];
    array_remove(list, i);
    return n;
}

void dom_node_destroy(DomNode *n) {
    str_free(&n->tag);
    str_free(&n->text);
    umap_free(&n->attrs);
    dom_node_list_free(&n->children);
    dom_node_free(n->shadow_root);
    html_style_free(&n->style);
    str_free(&n->form_value);
    str_free(&n->media_error);
    str_free(&n->media_source_path);
    for (size_t i = 0; i < n->canvas_commands.len; i++) canvas_command_free(&n->canvas_commands.items[i]);
    array_free(&n->canvas_commands);
    // Left as a fresh node: a C++ caller's member destructors run after this.
    dom_node_init(n);
}

void dom_node_free(DomNode *n) {
    if (!n) return;
    dom_node_destroy(n);
    free(n);
}

StrView dom_node_id(const DomNode *n) { return umap_get_view(&n->attrs, SV_LIT("id")); }
StrView dom_node_class(const DomNode *n) { return umap_get_view(&n->attrs, SV_LIT("class")); }
const Str *dom_attr(const DomNode *n, const char *name) { return umap_get(&n->attrs, sv_from_cstr(name)); }
bool dom_has_attr(const DomNode *n, const char *name) { return umap_find(&n->attrs, sv_from_cstr(name)) != NULL; }

void html_doc_init(HtmlDoc *doc) {
    memset(doc, 0, sizeof *doc);
    doc->extract_math = true;
    doc->scroll_request_y = -1.0f;
}

void html_doc_reset_js_event_state(HtmlDoc *doc) {
    if (doc->js_event_state && doc->js_event_state_free) doc->js_event_state_free(doc->js_event_state);
    doc->js_event_state = NULL;
    doc->js_event_state_free = NULL;
}

static void free_script_info(HtmlDoc *doc) {
    for (size_t i = 0; i < doc->script_info.len; i++) str_free(&doc->script_info.items[i].url);
    doc->script_info.len = 0;
}

void html_doc_free(HtmlDoc *doc) {
    // The C++ HtmlDoc destroyed its members in reverse declaration order:
    // the JS listener state first (it may hold wrappers of nodes), the
    // tree last.
    html_doc_reset_js_event_state(doc);
    str_free(&doc->document_url);
    str_free(&doc->resource_base_url);
    str_free(&doc->resource_base_dir);
    dom_node_list_free(&doc->detached_nodes);
    free_script_info(doc);
    array_free(&doc->script_info);
    strlist_free(&doc->scripts);
    str_free(&doc->title);
    html_css_cache_free(doc->css_rules_cache);
    dom_node_free(doc->root);
    html_doc_init(doc);
}

// ---- parsing -------------------------------------------------------------------

static Str script_type_of(const UMap *attrs) {
    Str text = html_lower(umap_get_view(attrs, SV_LIT("type")));
    const size_t semicolon = sv_find_char(str_view(&text), ';', 0);
    if (semicolon != SV_NPOS) str_truncate(&text, semicolon);
    while (text.len && text.ptr[text.len - 1] == ' ') str_truncate(&text, text.len - 1);
    return text;
}

// A <script> whose type names JavaScript (or nothing at all) runs; any other type is a data block.
static bool is_executable_script_type(const UMap *attrs) {
    Str t = script_type_of(attrs);
    const StrView type = str_view(&t);
    const bool ok = type.len == 0 || sv_is(type, "module") || sv_is(type, "text/javascript") ||
                    sv_is(type, "application/javascript") || sv_is(type, "text/ecmascript") ||
                    sv_is(type, "application/ecmascript");
    str_free(&t);
    return ok;
}

static bool is_module_script_type(const UMap *attrs) {
    Str t = script_type_of(attrs);
    const bool ok = str_is(&t, "module");
    str_free(&t);
    return ok;
}

static void push_script_info(HtmlDoc *doc, bool is_module, StrView url) {
    HtmlScriptInfo info;
    info.is_module = is_module;
    info.url = str_from(url);
    array_push(&doc->script_info, info);
}

static DomNode *find_tag(DomNode *cur, StrView tag) {
    if (cur->type == DOM_ELEMENT && sv_eq(str_view(&cur->tag), tag)) return cur;
    for (size_t i = 0; i < cur->children.len; i++) {
        DomNode *r = find_tag(cur->children.items[i], tag);
        if (r) return r;
    }
    return NULL;
}

static int canvas_dimension(const DomNode *node, const char *name, int fallback) {
    const Str *v = dom_attr(node, name);
    if (!v) return fallback;
    const char *s = str_cstr(v);
    char *end = NULL;
    long value = strtol(s, &end, 10);
    if (end == s) return fallback;
    if (value > 8192L) value = 8192L;
    if (value < 1L) value = 1L;
    return (int)value;
}

typedef struct ParseState {
    DomNodePtrList stack;
    Str text_buf;
} ParseState;

static DomNode *stack_top(ParseState *st) { return st->stack.items[st->stack.len - 1]; }

/**
 * @brief Flushes any buffered raw text into a new decoded Text node appended to the innermost open element, then clears the buffer.
 */
static void flush_text(ParseState *st) {
    if (st->text_buf.len == 0) return;
    DomNode *node = dom_node_new();
    node->type = DOM_TEXT;
    node->text = decode_entities(str_view(&st->text_buf));
    node->parent = stack_top(st);
    dom_node_list_push(&stack_top(st)->children, node);
    str_clear(&st->text_buf);
}

void html_parse(StrView html, HtmlDoc *out, bool full_document, bool compute_styles) {
    dom_node_free(out->root);
    out->root = dom_node_new_element(SV_LIT("#document"));
    str_clear(&out->title);
    strlist_free(&out->scripts);
    free_script_info(out);
    dom_node_list_clear(&out->detached_nodes);

    ParseState st;
    memset(&st, 0, sizeof st);
    array_push(&st.stack, out->root);

    const char *h = html.ptr;
    size_t i = 0;
    const size_t n = html.len;
    while (i < n) {
        if (h[i] != '<') {
            str_push(&st.text_buf, h[i++]);
            continue;
        }
        if (i + 4 <= n && memcmp(h + i, "<!--", 4) == 0) {
            const size_t end = sv_find(html, SV_LIT("-->"), i + 4);
            i = (end == SV_NPOS) ? n : end + 3;
            continue;
        }
        // <!DOCTYPE ...>, and <?xml ...?> (a processing instruction, which
        // HTML reads as a bogus comment) -- neither is content.
        if (i + 1 < n && (h[i + 1] == '!' || h[i + 1] == '?')) {
            const size_t end = sv_find_char(html, '>', i);
            i = (end == SV_NPOS) ? n : end + 1;
            continue;
        }
        const bool looks_like_tag = i + 1 < n && (h[i + 1] == '/' || isalpha((unsigned char)h[i + 1]));
        if (!looks_like_tag) {
            str_push(&st.text_buf, h[i++]);  // a bare '<' in text (not valid HTML, but common in the wild) -- keep it literal
            continue;
        }
        flush_text(&st);
        TagParseResult tr;
        memset(&tr, 0, sizeof tr);
        i = parse_tag(html, i + 1, &tr);
        const StrView tag = str_view(&tr.tag);
        if (tr.closing) {
            for (size_t k = st.stack.len; k-- > 1;) {
                if (sv_eq(str_view(&st.stack.items[k]->tag), tag)) {
                    st.stack.len = k;
                    break;
                }
            }
            str_free(&tr.tag);
            umap_free(&tr.attrs);
            continue;
        }

        DomNode *node = dom_node_new_element(tag);
        umap_move(&node->attrs, &tr.attrs);
        const Str *value = dom_attr(node, "value");
        if (value) str_set(&node->form_value, str_view(value));
        node->form_checked = dom_has_attr(node, "checked");
        node->form_disabled = dom_has_attr(node, "disabled");
        node->details_open = dom_has_attr(node, "open");
        if (sv_is(tag, "canvas")) {
            node->canvas_width = canvas_dimension(node, "width", 300);
            node->canvas_height = canvas_dimension(node, "height", 150);
        }
        node->parent = stack_top(&st);
        DomNode *raw = node;
        dom_node_list_push(&stack_top(&st)->children, node);

        if (is_raw_text_tag(tag)) {
            const size_t close_start = find_close_tag_ci(html, tag, i);
            const StrView raw_text = close_start == SV_NPOS ? sv_tail(html, i) : sv_make(h + i, close_start - i);
            if (sv_is(tag, "script") && is_executable_script_type(&raw->attrs)) {
                strlist_push(&out->scripts, raw_text);
                push_script_info(out, is_module_script_type(&raw->attrs), SV_LIT(""));
                // Keep the source on the element as well as in the legacy
                // execution list.  Session-level resource loading rebuilds
                // that list in DOM order once local `src` files are folded
                // in, so inline and external scripts interleave correctly.
                dom_node_list_push(&raw->children, new_text_child(raw, raw_text));
            } else if (sv_is(tag, "script")) {
                // A data block (type="application/json", a template, ...):
                // never executed, but its text stays readable from the DOM.
                dom_node_list_push(&raw->children, new_text_child(raw, raw_text));
            } else if (sv_is(tag, "style")) {
                dom_node_list_push(&raw->children, new_text_child(raw, raw_text));
            }
            if (sv_is(tag, "textarea")) {
                str_free(&raw->form_value);
                raw->form_value = decode_entities(raw_text);
            }
            if (close_start == SV_NPOS) {
                i = n;
            } else {
                const size_t gt = sv_find_char(html, '>', close_start);
                i = (gt == SV_NPOS) ? n : gt + 1;
            }
            str_free(&tr.tag);
            continue;
        }

        if (!tr.self_closing && !is_void_tag(tag)) array_push(&st.stack, raw);
        str_free(&tr.tag);
    }
    flush_text(&st);
    str_free(&st.text_buf);
    array_free(&st.stack);

    // Browsers always give a page <html> and <body> even when the markup
    // omits them (fragment parses skip this -- their nodes graft into an
    // existing tree): document.body must be an element (pages hang state off it --
    // the `body.nav-open` off-canvas drawer idiom), and body-/`:root`-keyed
    // selectors need something to match. Synthesize the missing wrappers
    // around the parsed content; a page that wrote its own keeps exactly the
    // tree it wrote. Neither tag carries UA styles here, so a fragment's
    // rendering is unchanged by the extra layers.
    DomNode *html_el = full_document ? find_tag(out->root, SV_LIT("html")) : NULL;
    if (full_document && !html_el) {
        DomNode *html_node = dom_node_new_element(SV_LIT("html"));
        html_node->parent = out->root;
        html_el = html_node;
        for (size_t c = 0; c < out->root->children.len; c++) {
            DomNode *child = out->root->children.items[c];
            child->parent = html_el;
            dom_node_list_push(&html_el->children, child);
        }
        out->root->children.len = 0;
        dom_node_list_push(&out->root->children, html_node);
    }
    if (full_document && !find_tag(out->root, SV_LIT("body"))) {
        DomNode *body_el = dom_node_new_element(SV_LIT("body"));
        body_el->parent = html_el;
        DomNodeList kept = {NULL, 0, 0};  // <head> stays a sibling of <body>, not a child
        for (size_t c = 0; c < html_el->children.len; c++) {
            DomNode *child = html_el->children.items[c];
            if (child->type == DOM_ELEMENT && str_is(&child->tag, "head")) {
                dom_node_list_push(&kept, child);
                continue;
            }
            child->parent = body_el;
            dom_node_list_push(&body_el->children, child);
        }
        array_free(&html_el->children);
        html_el->children = kept;
        dom_node_list_push(&html_el->children, body_el);
    }

    // <title> is always near the document's start in practice, so a plain
    // breadth-first search (rather than a depth-first walk that might
    // detour deep into <body> first) finds it in the fewest node visits.
    // Walked by index, never by erasing the front: a page with no <title>
    // (every exported fragment) visits every node, and erase(begin())
    // shifted the whole queue each time -- O(nodes^2), a third of a large
    // LaTeX export (plans/MEPML_PERFORMANCE_PLAN.md).
    DomNodePtrList queue = {NULL, 0, 0};
    array_push(&queue, out->root);
    for (size_t qi = 0; qi < queue.len && out->title.len == 0; qi++) {
        DomNode *cur = queue.items[qi];
        if (cur->type == DOM_ELEMENT && str_is(&cur->tag, "title")) {
            for (size_t c = 0; c < cur->children.len; c++) {
                const DomNode *child = cur->children.items[c];
                if (child->type == DOM_TEXT) str_append(&out->title, str_view(&child->text));
            }
            break;
        }
        for (size_t c = 0; c < cur->children.len; c++) array_push(&queue, cur->children.items[c]);
    }
    array_free(&queue);

    if (out->extract_math && out->root) extract_math_from_children(out->root);
    if (compute_styles) html_compute_styles(out);
}

bool html_is_path(StrView path) {
    Str lower = html_lower(path);
    const StrView l = str_view(&lower);
    const bool yes = sv_ends_with(l, SV_LIT(".html")) || sv_ends_with(l, SV_LIT(".htm"));
    str_free(&lower);
    return yes;
}

// ---- linked resources ----------------------------------------------------------

static HtmlUrlFetchFn g_fetch_fn;
static void *g_fetch_ctx;

void html_fetch_response_init(HtmlFetchResponse *r) { memset(r, 0, sizeof *r); }

void html_fetch_response_free(HtmlFetchResponse *r) {
    str_free(&r->content_type);
    str_free(&r->url);
    str_free(&r->body);
    str_free(&r->error);
    memset(r, 0, sizeof *r);
}

void html_set_url_fetcher(HtmlUrlFetchFn fn, void *ctx) {
    g_fetch_fn = fn;
    g_fetch_ctx = ctx;
}

bool html_have_url_fetcher(void) { return g_fetch_fn != NULL; }

bool html_fetch_url(StrView url, HtmlFetchResponse *out) {
    if (!g_fetch_fn) return false;
    g_fetch_fn(g_fetch_ctx, url, out);
    return true;
}

// How FoldLinkedResources reads one subresource (`href` -> `*contents`).
typedef bool (*ReadResourceFn)(void *ctx, StrView href, Str *contents);

static void load_styles(DomNode *node, ReadResourceFn read_resource, void *ctx) {
    if (!node) return;
    if (node->type == DOM_ELEMENT && str_is(&node->tag, "link")) {
        const Str *rel = dom_attr(node, "rel");
        const Str *href = dom_attr(node, "href");
        if (rel && href) {
            Str lower = html_lower(str_view(rel));
            const bool sheet = str_is(&lower, "stylesheet");
            str_free(&lower);
            if (sheet) {
                Str css = STR_INIT;
                Str href_copy = str_from(str_view(href));
                if (read_resource(ctx, str_view(&href_copy), &css)) {
                    str_set(&node->tag, SV_LIT("style"));
                    DomNode *text = dom_node_new();
                    text->type = DOM_TEXT;
                    text->text = css;
                    css = (Str)STR_INIT;
                    text->parent = node;
                    dom_node_list_push(&node->children, text);
                }
                str_free(&href_copy);
                str_free(&css);
            }
        }
    }
    for (size_t i = 0; i < node->children.len; i++) load_styles(node->children.items[i], read_resource, ctx);
}

static void collect_scripts(HtmlDoc *doc, const DomNode *node, ReadResourceFn read_resource, void *ctx) {
    if (!node) return;
    if (node->type == DOM_ELEMENT && str_is(&node->tag, "script") && is_executable_script_type(&node->attrs)) {
        Str code = STR_INIT;
        Str url = STR_INIT;
        const bool is_module = is_module_script_type(&node->attrs);
        const Str *src = dom_attr(node, "src");
        if (src) {
            read_resource(ctx, str_view(src), &code);
            if (doc->resource_base_url.len) {
                str_free(&url);
                url = url_resolve(str_view(&doc->resource_base_url), str_view(src));
            } else if (doc->resource_base_dir.len) {
                Str joined = path_join(str_view(&doc->resource_base_dir), str_view(src));
                path_lexically_normal(&joined);
                str_append_cstr(&url, "file://");
                str_append(&url, str_view(&joined));
                str_free(&joined);
            }
        } else {
            for (size_t i = 0; i < node->children.len; i++) {
                const DomNode *child = node->children.items[i];
                if (child->type == DOM_TEXT) str_append(&code, str_view(&child->text));
            }
        }
        if (code.len) {
            strlist_push(&doc->scripts, str_view(&code));
            push_script_info(doc, is_module, str_view(&url));
        }
        str_free(&code);
        str_free(&url);
    }
    for (size_t i = 0; i < node->children.len; i++) collect_scripts(doc, node->children.items[i], read_resource, ctx);
}

// Shared by the local and network loaders: folds every stylesheet
// `read_resource` can produce into the DOM as a <style> node, then
// rebuilds doc->scripts in document order (external bodies via
// `read_resource`, inline ones from their text children).
static void fold_linked_resources(HtmlDoc *doc, ReadResourceFn read_resource, void *ctx) {
    load_styles(doc->root, read_resource, ctx);
    strlist_free(&doc->scripts);
    free_script_info(doc);
    collect_scripts(doc, doc->root, read_resource, ctx);
    html_compute_styles(doc);
}

static bool read_remote(void *ctx, StrView href, Str *contents) {
    const StrView base_url = *(const StrView *)ctx;
    if (href.len == 0 || !g_fetch_fn) return false;
    Str url = url_resolve(base_url, href);
    HtmlFetchResponse result;
    html_fetch_response_init(&result);
    g_fetch_fn(g_fetch_ctx, str_view(&url), &result);
    str_free(&url);
    const bool ok = result.status == 200;
    if (ok) {
        str_free(contents);
        *contents = result.body;
        result.body = (Str)STR_INIT;
    }
    html_fetch_response_free(&result);
    return ok;
}

void html_load_remote_resources(HtmlDoc *doc, StrView base_url) {
    str_set(&doc->resource_base_url, base_url);
    Str base = str_from(base_url);
    StrView base_view = str_view(&base);
    fold_linked_resources(doc, read_remote, &base_view);
    str_free(&base);
}

// The whole file as std::ifstream + istreambuf_iterator read it: anything
// fopen opens counts (a directory reads as empty).
static bool read_whole_file(const char *path, Str *contents) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    str_clear(contents);
    char buf[65536];
    size_t got;
    while ((got = fread(buf, 1, sizeof buf, f)) > 0) str_append_n(contents, buf, got);
    fclose(f);
    return true;
}

static bool read_local(void *ctx, StrView href, Str *contents) {
    const StrView base = *(const StrView *)ctx;
    if (href.len == 0 || sv_find(href, SV_LIT("://"), 0) != SV_NPOS) return false;
    // std::filesystem::path(href), made `base / href` when relative.
    Str resolved = (href.ptr[0] == '/') ? str_from(href) : path_join(base, href);
    const bool ok = read_whole_file(str_cstr(&resolved), contents);
    str_free(&resolved);
    return ok;
}

void html_load_local_resources(HtmlDoc *doc, StrView base_dir) {
    str_set(&doc->resource_base_dir, base_dir);
    Str base = str_from(base_dir);
    StrView base_view = str_view(&base);
    fold_linked_resources(doc, read_local, &base_view);
    str_free(&base);
}

// ---- forms ---------------------------------------------------------------------

static void clear_radio_group(DomNode *n, const DomNode *radio, StrView name) {
    if (n != radio && n->type == DOM_ELEMENT && str_is(&n->tag, "input")) {
        const Str *type = dom_attr(n, "type");
        const Str *other = dom_attr(n, "name");
        if (type && str_is(type, "radio") && other && sv_eq(str_view(other), name)) n->form_checked = false;
    }
    for (size_t i = 0; i < n->children.len; i++) clear_radio_group(n->children.items[i], radio, name);
}

void html_check_radio(DomNode *radio) {
    if (!radio) return;
    radio->form_checked = true;
    const Str *name = dom_attr(radio, "name");
    if (!name || name->len == 0) return;
    DomNode *scope = radio;
    while (scope->parent && !str_is(&scope->tag, "form")) scope = scope->parent;
    clear_radio_group(scope, radio, str_view(name));
}

// ---- accessibility --------------------------------------------------------------

static void a11y_text_content(const DomNode *node, Str *out) {
    if (!node) return;
    if (node->type == DOM_TEXT) {
        str_append(out, str_view(&node->text));
        return;
    }
    for (size_t i = 0; i < node->children.len; i++) a11y_text_content(node->children.items[i], out);
}

static void a11y_role_for(const DomNode *node, Str *out) {
    const Str *explicit_role = dom_attr(node, "role");
    const StrView tag = str_view(&node->tag);
    if (explicit_role) str_set(out, str_view(explicit_role));
    else if (sv_is(tag, "a")) str_set(out, SV_LIT("link"));
    else if (sv_is(tag, "button")) str_set(out, SV_LIT("button"));
    else if (sv_is(tag, "input")) {
        const Str *type = dom_attr(node, "type");
        if (type && (str_is(type, "checkbox") || str_is(type, "radio"))) str_set(out, str_view(type));
        else str_set(out, SV_LIT("textbox"));
    } else if (sv_is(tag, "textarea")) str_set(out, SV_LIT("textbox"));
    else if (sv_is(tag, "select")) str_set(out, SV_LIT("combobox"));
    else if (sv_is(tag, "img")) str_set(out, SV_LIT("img"));
    else if (sv_is(tag, "main") || sv_is(tag, "nav") || sv_is(tag, "header") || sv_is(tag, "footer")) str_set(out, tag);
    else if (tag.len == 2 && tag.ptr[0] == 'h' && isdigit((unsigned char)tag.ptr[1])) str_set(out, SV_LIT("heading"));
    else if (sv_is(tag, "ul") || sv_is(tag, "ol")) str_set(out, SV_LIT("list"));
    else if (sv_is(tag, "li")) str_set(out, SV_LIT("listitem"));
    else str_clear(out);
}

static const DomNode *a11y_find_by_id(const DomNode *node, StrView id) {
    if (!node) return NULL;
    if (sv_eq(dom_node_id(node), id)) return node;
    for (size_t i = 0; i < node->children.len; i++) {
        const DomNode *found = a11y_find_by_id(node->children.items[i], id);
        if (found) return found;
    }
    if (node->shadow_root) {
        const DomNode *found = a11y_find_by_id(node->shadow_root, id);
        if (found) return found;
    }
    return NULL;
}

static void a11y_build(const HtmlDoc *doc, const DomNode *node, HtmlA11yNode *out);

// Appends `node`'s accessible children to `out`, mirroring how a
// real browser's tree treats document structure: <html>/<body> are
// transparent containers (their children surface directly -- so the
// wrappers html_parse synthesizes around a body-less page never shift the
// tree), and non-rendered subtrees (<head>, <style>, <script>, <title>)
// are excluded entirely.
static void a11y_append_children(const HtmlDoc *doc, const DomNode *node, HtmlA11yNodeList *out) {
    for (size_t i = 0; i < node->children.len; i++) {
        const DomNode *child = node->children.items[i];
        if (child->type != DOM_ELEMENT || child->style.display_none) continue;
        const Str *hidden = dom_attr(child, "aria-hidden");
        if (hidden && str_is(hidden, "true")) continue;
        const StrView tag = str_view(&child->tag);
        if (sv_is(tag, "head") || sv_is(tag, "style") || sv_is(tag, "script") || sv_is(tag, "title")) continue;
        if (sv_is(tag, "html") || sv_is(tag, "body")) {
            a11y_append_children(doc, child, out);
            continue;
        }
        HtmlA11yNode built;
        a11y_build(doc, child, &built);
        array_push(out, built);
    }
}

// The texts of every element named by `ids` (aria-labelledby /
// aria-describedby), space-joined.
static void a11y_join_referenced(const HtmlDoc *doc, StrView ids, Str *out) {
    size_t pos = 0;
    StrView id;
    while (html_next_word(ids, &pos, &id)) {
        const DomNode *ref = a11y_find_by_id(doc->root, id);
        if (!ref) continue;
        Str part = STR_INIT;
        a11y_text_content(ref, &part);
        if (part.len) {
            if (out->len) str_push(out, ' ');
            str_append(out, str_view(&part));
        }
        str_free(&part);
    }
}

static void a11y_build(const HtmlDoc *doc, const DomNode *node, HtmlA11yNode *out) {
    memset(out, 0, sizeof *out);
    a11y_role_for(node, &out->role);
    const Str *label = dom_attr(node, "aria-label");
    const Str *labelled_by = dom_attr(node, "aria-labelledby");
    if (label) str_set(&out->name, str_view(label));
    else if (labelled_by && doc->root) a11y_join_referenced(doc, str_view(labelled_by), &out->name);
    else if (str_is(&node->tag, "img") && dom_has_attr(node, "alt")) str_set(&out->name, str_view(dom_attr(node, "alt")));
    else a11y_text_content(node, &out->name);
    const Str *description = dom_attr(node, "aria-description");
    const Str *described_by = dom_attr(node, "aria-describedby");
    if (description) str_set(&out->description, str_view(description));
    else if (described_by && doc->root) a11y_join_referenced(doc, str_view(described_by), &out->description);
    out->disabled = node->form_disabled || dom_has_attr(node, "aria-disabled");
    out->checked = node->form_checked || dom_has_attr(node, "aria-checked");
    a11y_append_children(doc, node, &out->children);
}

void html_build_accessibility_tree(const HtmlDoc *doc, HtmlA11yNode *out) {
    memset(out, 0, sizeof *out);
    str_set(&out->role, SV_LIT("document"));
    str_set(&out->name, str_view(&doc->title));
    if (doc->root) a11y_append_children(doc, doc->root, &out->children);
}

void html_a11y_node_free(HtmlA11yNode *n) {
    str_free(&n->role);
    str_free(&n->name);
    str_free(&n->description);
    for (size_t i = 0; i < n->children.len; i++) html_a11y_node_free(&n->children.items[i]);
    array_free(&n->children);
}

// ---- canvas ---------------------------------------------------------------------

static unsigned char gradient_mix(unsigned char from, unsigned char to, float f) {
    return (unsigned char)((float)from + ((float)to - (float)from) * f);
}

bool canvas_gradient_color_at(const CanvasGradient *gradient, float x, float y, unsigned char *r, unsigned char *g,
                              unsigned char *b, unsigned char *a) {
    if (gradient->stops.len == 0) return false;
    float t = 0.0f;
    if (gradient->radial) {
        const float dx = x - gradient->x1, dy = y - gradient->y1;
        const float span = gradient->r1 - gradient->r0;
        t = span <= 0.0f ? 1.0f : (sqrtf(dx * dx + dy * dy) - gradient->r0) / span;
    } else {
        const float ax = gradient->x1 - gradient->x0, ay = gradient->y1 - gradient->y0;
        const float len2 = ax * ax + ay * ay;
        t = len2 <= 0.0f ? 0.0f : ((x - gradient->x0) * ax + (y - gradient->y0) * ay) / len2;
    }
    // std::max(0.0f, std::min(1.0f, t))
    t = (t < 1.0f) ? t : 1.0f;
    t = (0.0f < t) ? t : 0.0f;
    // Stops are kept sorted by offset at insertion (addColorStop).
    const CanvasGradientStop *stops = gradient->stops.items;
    const size_t count = gradient->stops.len;
    const CanvasGradientStop *lo = &stops[0], *hi = &stops[count - 1];
    for (size_t i = 0; i + 1 < count; ++i) {
        if (t >= stops[i].offset && t <= stops[i + 1].offset) {
            lo = &stops[i];
            hi = &stops[i + 1];
            break;
        }
    }
    if (t <= lo->offset) { *r = lo->r; *g = lo->g; *b = lo->b; *a = lo->a; return true; }
    if (t >= hi->offset) { *r = hi->r; *g = hi->g; *b = hi->b; *a = hi->a; return true; }
    const float f = (t - lo->offset) / (hi->offset - lo->offset);
    *r = gradient_mix(lo->r, hi->r, f);
    *g = gradient_mix(lo->g, hi->g, f);
    *b = gradient_mix(lo->b, hi->b, f);
    *a = gradient_mix(lo->a, hi->a, f);
    return true;
}

// ---- media ----------------------------------------------------------------------

typedef void (*MediaFn)(DomNode *media, void *ctx);

static void for_each_media_node(DomNode *node, MediaFn fn, void *ctx) {
    if (!node) return;
    if (node->type == DOM_ELEMENT && (str_is(&node->tag, "audio") || str_is(&node->tag, "video"))) fn(node, ctx);
    for (size_t i = 0; i < node->children.len; i++) for_each_media_node(node->children.items[i], fn, ctx);
    if (node->shadow_root) for_each_media_node(node->shadow_root, fn, ctx);
}

static void load_one_media(DomNode *media, void *ctx) {
    const StrView base_dir = *(const StrView *)ctx;
    media->media_duration = 0.0;
    media->media_ready_state = 0;
    str_clear(&media->media_error);
    str_clear(&media->media_source_path);
    Str src = STR_INIT;
    const Str *own = dom_attr(media, "src");
    if (own) str_set(&src, str_view(own));
    if (src.len == 0) {
        for (size_t i = 0; i < media->children.len; i++) {
            const DomNode *child = media->children.items[i];
            if (child->type == DOM_ELEMENT && str_is(&child->tag, "source")) {
                const Str *s = dom_attr(child, "src");
                if (s && s->len) {
                    str_set(&src, str_view(s));
                    break;
                }
            }
        }
    }
    if (src.len == 0) return;
    const StrView sv = str_view(&src);
    if (sv_starts_with(sv, SV_LIT("http://")) || sv_starts_with(sv, SV_LIT("https://"))) {
        str_set(&media->media_error, SV_LIT("remote media sources are not fetched"));
        str_free(&src);
        return;
    }
    Str path = STR_INIT;
    if (sv.ptr[0] == '/' || base_dir.len == 0) {
        str_set(&path, sv);
    } else {
        str_set(&path, base_dir);
        str_push(&path, '/');
        str_append(&path, sv);
    }
    Str bytes = STR_INIT;
    if (!read_whole_file(str_cstr(&path), &bytes)) {
        str_set(&media->media_error, SV_LIT("MEDIA_ERR_SRC_NOT_SUPPORTED: cannot open "));
        str_append(&media->media_error, sv);
        str_free(&path);
        str_free(&src);
        return;
    }
    str_set(&media->media_source_path, str_view(&path));
    WavData wav;
    wav_init(&wav);
    if (str_is(&media->tag, "video") || !wav_load(&wav, (const unsigned char *)str_cstr(&bytes), bytes.len)) {
        str_set(&media->media_error, SV_LIT("MEDIA_ERR_SRC_NOT_SUPPORTED: "));
        if (str_is(&media->tag, "video")) str_append_cstr(&media->media_error, "no video decoder");
        else str_append(&media->media_error, str_view(&wav.error));
    } else {
        media->media_duration = (double)wav.nsamples / (double)wav.channels / (double)wav.sample_rate;
        media->media_ready_state = 4;  // HAVE_ENOUGH_DATA: the whole file is decoded
    }
    wav_free(&wav);
    str_free(&bytes);
    str_free(&path);
    str_free(&src);
}

void html_load_media(HtmlDoc *doc, StrView base_dir) {
    Str base = str_from(base_dir);
    StrView base_view = str_view(&base);
    for_each_media_node(doc->root, load_one_media, &base_view);
    str_free(&base);
}

static void advance_one_media(DomNode *media, void *ctx) {
    const double seconds = *(const double *)ctx;
    if (media->media_paused || media->media_ready_state < 4 || media->media_duration <= 0.0) return;
    media->media_current_time += seconds;
    if (media->media_current_time < media->media_duration) return;
    if (dom_has_attr(media, "loop")) {
        media->media_current_time = fmod(media->media_current_time, media->media_duration);
        return;
    }
    media->media_current_time = media->media_duration;
    media->media_paused = true;
    media->media_ended = true;
}

void html_advance_media_clock(HtmlDoc *doc, double seconds) {
    if (seconds <= 0.0) return;
    for_each_media_node(doc->root, advance_one_media, &seconds);
}
