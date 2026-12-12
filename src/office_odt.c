#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "image_doc.h"
#include "office_doc.h"
#include "xml_doc.h"

// ODT parsing (content.xml + styles.xml via xml_doc.h, both extracted from
// the .odt ZIP container -- see office_read_zip_entry, shared with
// office_doc.c's DOCX parser). Mirrors office_load_docx's tolerance
// convention (skip bad paragraphs/styles rather than fail the whole
// load) but the schema shape differs enough (explicit heading levels,
// real style *sheets* referenced by name rather than DOCX's flat
// per-run toggle elements) that it's its own file per the plan.

// One resolved ODT style's fields, each with a has_* flag so a name-only
// partial override (e.g. a <text:span> style that only sets bold) doesn't
// clobber fields it never mentioned when composed with an enclosing
// format. `parent` is style:parent-style-name -- resolved one level only
// (not a full cascade -- v1 scope, same simplification DOCX's heading-
// name recognition makes for w:basedOn).
typedef struct OdtStyle {
    bool has_bold, bold;
    bool has_italic, italic;
    bool has_underline, underline;
    bool has_strike, strike;
    bool has_super, is_super, is_sub;
    bool has_font_family;
    DocFontFamily font_family;
    bool has_font_size;
    float font_size_pt;
    bool has_color;
    unsigned char color_r, color_g, color_b;
    bool has_highlight;
    unsigned char highlight_r, highlight_g, highlight_b;
    bool has_align;
    DocAlign align;
    Str parent;
} OdtStyle;

static void odt_style_init(OdtStyle *s) {
    memset(s, 0, sizeof *s);
    s->font_family = DOC_FONT_SANS;
    s->highlight_r = 255;
    s->highlight_g = 255;
    s->highlight_b = 0;
    s->align = DOC_ALIGN_LEFT;
}

// -- small XML helpers ---------------------------------------------------------

static bool node_named(const XmlNode *c, const char *name) {
    return c->type == XML_NODE_ELEMENT && sv_eq(str_view(&c->name), sv_from_cstr(name));
}
static size_t nkids(const XmlNode *n) { return n ? n->nchildren : 0; }
static bool cstr_is(const char *a, const char *b) { return strcmp(a, b) == 0; }
static bool cstr_starts(const char *s, const char *prefix) { return strncmp(s, prefix, strlen(prefix)) == 0; }
// The attribute `name`'s value, or NULL when `n` has no such attribute.
static const char *attr_or_null(const XmlNode *n, const char *name) {
    const size_t i = xml_node_attribute(n, name);
    return xml_attr_valid(n, i) ? xml_attr_as_string(n, i, "") : NULL;
}
static int attr_int(const XmlNode *n, const char *name, int def) {
    return xml_attr_as_int(n, xml_node_attribute(n, name), def);
}
static void set_attr(XmlNode *n, const char *name, const char *value) {
    xml_attr_set_value(n, xml_node_append_attribute(n, name), value);
}
static int max_int(int a, int b) { return a < b ? b : a; }
// std::clamp as libstdc++ computes it (min(max(v, lo), hi)).
static int clamp_int(int v, int lo, int hi) {
    const int m = v < lo ? lo : v;
    return hi < m ? hi : m;
}

static void span_push(DocSpanList *l, int start, int end, const DocFormat *fmt) {
    DocSpan s;
    s.start = start;
    s.end = end;
    s.fmt = *fmt;
    array_push(l, s);
}

static bool format_is_default(const DocFormat *f) {
    DocFormat d;
    doc_format_init(&d);
    return doc_format_eq(f, &d);
}

// Same name-heuristic DOCX's own docx_font_family_from_name uses
// (office_doc.c) -- ODF's style:font-name is typically already a
// human-readable family name (not an indirect id needing font-face-decls
// resolution), so the same substring match applies.
/**
 * @brief Maps an ODF font-name/font-family value to one of the 3 embedded logical families.
 * @param name The font name, e.g. from style:font-name or fo:font-family.
 * @return Serif/Mono if `name` matches a recognized family or metric-compatible substitute; Sans otherwise.
 */
static DocFontFamily odt_font_family_from_name(const char *name) {
    Str lower = str_from_cstr(name);
    str_ascii_lower(&lower);
    const StrView l = str_view(&lower);
    DocFontFamily fam = DOC_FONT_SANS;
    if (sv_find(l, SV_LIT("serif"), 0) != SV_NPOS || sv_find(l, SV_LIT("times"), 0) != SV_NPOS ||
        sv_find(l, SV_LIT("georgia"), 0) != SV_NPOS || sv_find(l, SV_LIT("cambria"), 0) != SV_NPOS ||
        sv_find(l, SV_LIT("garamond"), 0) != SV_NPOS) {
        fam = DOC_FONT_SERIF;
    } else if (sv_find(l, SV_LIT("mono"), 0) != SV_NPOS || sv_find(l, SV_LIT("courier"), 0) != SV_NPOS ||
               sv_find(l, SV_LIT("consolas"), 0) != SV_NPOS) {
        fam = DOC_FONT_MONO;
    }
    str_free(&lower);
    return fam;
}

// "#RRGGBB" -> true + rgb out-params; anything else (a named color, an
// empty/"transparent" background) returns false, matching this file's own
// existing "silently ignore what isn't a plain hex value" tolerance.
/**
 * @brief Parses a "#RRGGBB" ODF color string into RGB byte out-params.
 * @param v The color string to parse.
 * @param r Receives the red component on success.
 * @param g Receives the green component on success.
 * @param b Receives the blue component on success.
 * @return True if `v` is a valid "#RRGGBB" hex string; false otherwise (out-params untouched).
 */
static bool parse_odt_hex_color(const char *v, unsigned char *r, unsigned char *g, unsigned char *b) {
    if (strlen(v) != 7 || v[0] != '#') return false;
    unsigned int rgb = 0;
    if (sscanf(v + 1, "%x", &rgb) != 1) return false;
    *r = (unsigned char)((rgb >> 16) & 0xff);
    *g = (unsigned char)((rgb >> 8) & 0xff);
    *b = (unsigned char)(rgb & 0xff);
    return true;
}

// Style name -> OdtStyle (a later definition of a name replaces the earlier).
typedef StrMap StyleMap;

/**
 * @brief Reads a <style:style>'s text/paragraph properties and parent-style-name into an OdtStyle.
 * @param style_node The <style:style> node to read.
 * @param s The style struct to populate (only fields the node actually sets are marked has_*).
 */
static void parse_style_node(const XmlNode *style_node, OdtStyle *s) {
    const XmlNode *tp = xml_node_child(style_node, "style:text-properties");
    if (tp) {
        const char *a;
        if ((a = attr_or_null(tp, "fo:font-weight"))) {
            s->has_bold = true;
            s->bold = cstr_is(a, "bold");
        }
        if ((a = attr_or_null(tp, "fo:font-style"))) {
            s->has_italic = true;
            s->italic = cstr_is(a, "italic");
        }
        if ((a = attr_or_null(tp, "style:text-underline-style"))) {
            s->has_underline = true;
            s->underline = !cstr_is(a, "none");
        }
        if ((a = attr_or_null(tp, "style:text-line-through-style"))) {
            s->has_strike = true;
            s->strike = !cstr_is(a, "none");
        }
        if ((a = attr_or_null(tp, "style:text-position"))) {
            // e.g. "super 58%" / "sub 58%" / "0% 100%" -- only the leading
            // keyword matters here (the percentage is a size scale real
            // office suites apply; mep's own renderer picks its own fixed
            // scale for superscript/subscript runs, same as it already
            // picks its own fixed heading-size scale rather than reading
            // one from the file).
            s->has_super = true;
            s->is_super = cstr_starts(a, "super");
            s->is_sub = cstr_starts(a, "sub");
        }
        if ((a = attr_or_null(tp, "style:font-name"))) {
            s->has_font_family = true;
            s->font_family = odt_font_family_from_name(a);
        } else if ((a = attr_or_null(tp, "fo:font-family"))) {
            s->has_font_family = true;
            s->font_family = odt_font_family_from_name(a);
        }
        if ((a = attr_or_null(tp, "fo:font-size"))) {
            float pt = 0.0f;
            if (sscanf(a, "%f", &pt) == 1 && pt > 0.0f) {
                s->has_font_size = true;
                s->font_size_pt = pt;
            }
        }
        unsigned char r, g, b;
        if ((a = attr_or_null(tp, "fo:color")) && parse_odt_hex_color(a, &r, &g, &b)) {
            s->has_color = true;
            s->color_r = r;
            s->color_g = g;
            s->color_b = b;
        }
        if ((a = attr_or_null(tp, "fo:background-color")) && parse_odt_hex_color(a, &r, &g, &b)) {
            s->has_highlight = true;
            s->highlight_r = r;
            s->highlight_g = g;
            s->highlight_b = b;
        }
    }
    const XmlNode *pp = xml_node_child(style_node, "style:paragraph-properties");
    if (pp) {
        const char *v = attr_or_null(pp, "fo:text-align");
        if (v) {
            s->has_align = true;
            if (cstr_is(v, "center")) s->align = DOC_ALIGN_CENTER;
            else if (cstr_is(v, "end") || cstr_is(v, "right")) s->align = DOC_ALIGN_RIGHT;
            else if (cstr_is(v, "justify")) s->align = DOC_ALIGN_JUSTIFY;
            else s->align = DOC_ALIGN_LEFT;
        }
    }
    const char *parent = attr_or_null(style_node, "style:parent-style-name");
    if (parent) str_set(&s->parent, sv_from_cstr(parent));
}

// Collects every <style:style style:name="..."> under `container` (an
// <office:automatic-styles> or <office:styles> node) into `out` -- called
// twice (content.xml's automatic-styles, then styles.xml's named
// styles/automatic-styles) into the same map; the two namespaces don't
// collide in practice (LibreOffice/Word-exported automatic names like
// "P1"/"T1" vs. named styles like "Standard"/"Heading_20_1").
/**
 * @brief Collects every <style:style style:name="..."> child of `container` into a name -> OdtStyle map.
 * @param container The <office:automatic-styles> or <office:styles> node to scan.
 * @param out The map to insert parsed styles into (merged with any existing entries).
 */
static void collect_styles(const XmlNode *container, StyleMap *out) {
    for (size_t i = 0; i < nkids(container); i++) {
        const XmlNode *style_node = container->children[i];
        if (!node_named(style_node, "style:style")) continue;
        const char *name = attr_or_null(style_node, "style:name");
        if (!name) continue;
        OdtStyle s;
        odt_style_init(&s);
        parse_style_node(style_node, &s);
        bool added = false;
        OdtStyle *slot = (OdtStyle *)strmap_put(out, sv_from_cstr(name), &added);
        if (!added) str_free(&slot->parent);
        *slot = s;
    }
}

static void free_styles(StyleMap *styles) {
    for (size_t i = 0; i < strmap_len(styles); i++) str_free(&((OdtStyle *)strmap_value_at(styles, i))->parent);
    strmap_free(styles);
}

// Resolves a style name against the map, folding in one level of
// style:parent-style-name for any field the named style itself didn't
// set (not a full cascade -- see OdtStyle's own comment). The result's
// `parent` is not filled in (no caller reads it).
/**
 * @brief Looks up a style by name and folds in one level of its parent style for any unset fields.
 * @param styles The name -> OdtStyle map to look up in.
 * @param name The style name to resolve (gives a default OdtStyle if empty or not found).
 * @param result Receives the resolved style, with fields the named style didn't set filled in from its parent (one level only).
 */
static void resolve_style(const StyleMap *styles, const char *name, OdtStyle *result) {
    odt_style_init(result);
    if (!*name) return;
    const OdtStyle *found = (const OdtStyle *)strmap_get(styles, sv_from_cstr(name));
    if (!found) return;
    *result = *found;
    result->parent = (Str)STR_INIT;
    if (found->parent.len == 0) return;
    const OdtStyle *parent = (const OdtStyle *)strmap_get(styles, str_view(&found->parent));
    if (!parent) return;
    if (!result->has_bold && parent->has_bold) {
        result->has_bold = true;
        result->bold = parent->bold;
    }
    if (!result->has_italic && parent->has_italic) {
        result->has_italic = true;
        result->italic = parent->italic;
    }
    if (!result->has_underline && parent->has_underline) {
        result->has_underline = true;
        result->underline = parent->underline;
    }
    if (!result->has_strike && parent->has_strike) {
        result->has_strike = true;
        result->strike = parent->strike;
    }
    if (!result->has_super && parent->has_super) {
        result->has_super = true;
        result->is_super = parent->is_super;
        result->is_sub = parent->is_sub;
    }
    if (!result->has_font_family && parent->has_font_family) {
        result->has_font_family = true;
        result->font_family = parent->font_family;
    }
    if (!result->has_font_size && parent->has_font_size) {
        result->has_font_size = true;
        result->font_size_pt = parent->font_size_pt;
    }
    if (!result->has_color && parent->has_color) {
        result->has_color = true;
        result->color_r = parent->color_r;
        result->color_g = parent->color_g;
        result->color_b = parent->color_b;
    }
    if (!result->has_highlight && parent->has_highlight) {
        result->has_highlight = true;
        result->highlight_r = parent->highlight_r;
        result->highlight_g = parent->highlight_g;
        result->highlight_b = parent->highlight_b;
    }
    if (!result->has_align && parent->has_align) {
        result->has_align = true;
        result->align = parent->align;
    }
}

// Composes a resolved style's set fields onto `fmt` (a <text:span>'s style
// over its enclosing format).
static void apply_style(DocFormat *fmt, const OdtStyle *s) {
    if (s->has_bold) fmt->bold = s->bold;
    if (s->has_italic) fmt->italic = s->italic;
    if (s->has_underline) fmt->underline = s->underline;
    if (s->has_strike) fmt->strike = s->strike;
    if (s->has_super) {
        fmt->superscript = s->is_super;
        fmt->subscript = s->is_sub;
    }
    if (s->has_font_family) fmt->font_family = s->font_family;
    if (s->has_font_size) fmt->font_size_pt = s->font_size_pt;
    if (s->has_color) {
        fmt->has_color = true;
        fmt->color_r = s->color_r;
        fmt->color_g = s->color_g;
        fmt->color_b = s->color_b;
    }
    if (s->has_highlight) {
        fmt->has_highlight = true;
        fmt->highlight_r = s->highlight_r;
        fmt->highlight_g = s->highlight_g;
        fmt->highlight_b = s->highlight_b;
    }
}

// Walks a paragraph/heading's inline content in document order (mixed
// text + element children, unlike DOCX's leaf-only <w:t>), recursing into
// <text:span> (composing its style on top of `base_fmt` -- only fields
// the span's own style sets override) and <text:a> (hyperlink text,
// preserved but not clickable in v1, same convention as DOCX's
// <w:hyperlink> recursion), mapping <text:tab/>/<text:line-break/> to
// embedded '\t'/'\n' and <text:s text:c="N"/> (explicit preserved
// space run) to N literal spaces.
/**
 * @brief Walks a paragraph's mixed text/element children, appending text and building DocSpans for formatted runs.
 * @param node The node whose children to walk (a <text:p>/<text:h>, or a nested <text:span>/<text:a>).
 * @param styles The resolved style map, used to look up <text:span> formatting.
 * @param base_fmt The format inherited from the enclosing context, composed with any span-level overrides.
 * @param out The paragraph to append text/spans onto.
 */
static void collect_odt_inline(const XmlNode *node, const StyleMap *styles, DocFormat base_fmt, OfficePara *out) {
    for (size_t i = 0; i < nkids(node); i++) {
        const XmlNode *child = node->children[i];
        if (child->type == XML_NODE_PCDATA || child->type == XML_NODE_CDATA) {
            int start = (int)out->text.len;
            str_append_cstr(&out->text, xml_node_value(child));
            int len = (int)out->text.len - start;
            if (len > 0 && !format_is_default(&base_fmt)) span_push(&out->spans, start, start + len, &base_fmt);
            continue;
        }
        const char *name = xml_node_name(child);
        if (cstr_is(name, "text:span")) {
            DocFormat fmt = base_fmt;
            const char *sn = attr_or_null(child, "text:style-name");
            if (sn) {
                OdtStyle s;
                resolve_style(styles, sn, &s);
                apply_style(&fmt, &s);
            }
            collect_odt_inline(child, styles, fmt, out);
        } else if (cstr_is(name, "text:a")) {
            collect_odt_inline(child, styles, base_fmt, out);
        } else if (cstr_is(name, "text:tab")) {
            str_push(&out->text, '\t');
        } else if (cstr_is(name, "text:line-break")) {
            str_push(&out->text, '\n');
        } else if (cstr_is(name, "text:s")) {
            int count = max_int(1, attr_int(child, "text:c", 1));
            str_reserve(&out->text, out->text.len + (size_t)count);
            for (int k = 0; k < count; k++) str_push(&out->text, ' ');
        }
        // Other inline content (bookmarks, notes, changes, frames/images)
        // silently skipped -- v1 scope, matches DOCX's own "skip what
        // carries no plain-text content this model represents" rule.
    }
}

/**
 * @brief Parses one <text:p>/<text:h> into an OfficePara, resolving its paragraph style and inline runs.
 * @param p_node The <text:p> or <text:h> node to parse.
 * @param styles The resolved style map.
 * @param in_list Whether this paragraph is inside a <text:list> (marks it as a bullet paragraph).
 * @param out Receives the parsed paragraph (initialised here).
 */
static void parse_odt_paragraph(const XmlNode *p_node, const StyleMap *styles, bool in_list, OfficePara *out) {
    office_para_init(out);
    const char *style_name = attr_or_null(p_node, "text:style-name");
    OdtStyle pstyle;
    resolve_style(styles, style_name ? style_name : "", &pstyle);
    if (pstyle.has_align) out->align = pstyle.align;

    if (cstr_is(xml_node_name(p_node), "text:h")) out->heading_level = clamp_int(attr_int(p_node, "text:outline-level", 1), 1, 6);
    out->list_kind = in_list ? DOC_LIST_BULLET : DOC_LIST_NONE;

    DocFormat base_fmt;
    doc_format_init(&base_fmt);
    base_fmt.bold = pstyle.has_bold && pstyle.bold;
    base_fmt.italic = pstyle.has_italic && pstyle.italic;
    base_fmt.underline = pstyle.has_underline && pstyle.underline;
    base_fmt.strike = pstyle.has_strike && pstyle.strike;
    if (pstyle.has_super) {
        base_fmt.superscript = pstyle.is_super;
        base_fmt.subscript = pstyle.is_sub;
    }
    if (pstyle.has_font_family) base_fmt.font_family = pstyle.font_family;
    if (pstyle.has_font_size) base_fmt.font_size_pt = pstyle.font_size_pt;
    if (pstyle.has_color) {
        base_fmt.has_color = true;
        base_fmt.color_r = pstyle.color_r;
        base_fmt.color_g = pstyle.color_g;
        base_fmt.color_b = pstyle.color_b;
    }
    if (pstyle.has_highlight) {
        base_fmt.has_highlight = true;
        base_fmt.highlight_r = pstyle.highlight_r;
        base_fmt.highlight_g = pstyle.highlight_g;
        base_fmt.highlight_b = pstyle.highlight_b;
    }
    collect_odt_inline(p_node, styles, base_fmt, out);
    office_coalesce_spans(&out->spans);
}

// A <table:table-cell>'s plain text: collect_odt_inline already knows how to
// flatten <text:span>/<text:tab>/<text:line-break>/etc. into a flat string
// (that's exactly what an OfficePara's own `text` field is) -- reused here
// via a scratch OfficePara per <text:p>, discarding its spans (table cells
// carry no per-run formatting, matching this file's own scope note),
// joining multiple paragraphs within one cell with '\n'.
/**
 * @brief Extracts a <table:table-cell>'s plain text, joining multiple paragraphs with '\n'.
 * @param cell_node The <table:table-cell> node to read.
 * @param styles The resolved style map (needed by collect_odt_inline, though spans are discarded here).
 * @return The cell's flattened plain text.
 */
static Str odt_cell_text(const XmlNode *cell_node, const StyleMap *styles) {
    Str text = STR_INIT;
    bool first_p = true;
    for (size_t i = 0; i < nkids(cell_node); i++) {
        const XmlNode *p = cell_node->children[i];
        if (!node_named(p, "text:p")) continue;
        if (!first_p) str_push(&text, '\n');
        first_p = false;
        OfficePara scratch;
        office_para_init(&scratch);
        DocFormat def;
        doc_format_init(&def);
        collect_odt_inline(p, styles, def, &scratch);
        str_append(&text, str_view(&scratch.text));
        office_para_free(&scratch);
    }
    return text;
}

// Parses a <table:table> into an OfficeTable. Column count is taken from the
// widest <table:table-row> (not the <table:table-column> declarations,
// which use table:number-columns-repeated and can disagree with actual
// cell counts) -- shorter rows are padded with empty cells. A repeated
// cell (<table:table-cell table:number-columns-repeated="N"/>, ODF's way
// of saying "N identical empty cells in a row") is expanded to N entries,
// same simplification DOCX's own w:gridCol-vs-actual-w:tc mismatch handling
// makes.
/**
 * @brief Parses a <table:table> into an OfficeTable, expanding repeated cells and padding shorter rows.
 * @param table_node The <table:table> node to parse.
 * @param styles The resolved style map, passed through to cell text extraction.
 * @return The parsed table, sized rows x (widest row's column count).
 */
static OfficeTable parse_odt_table(const XmlNode *table_node, const StyleMap *styles) {
    typedef ARRAY(StrList) RowList;
    RowList rows = ARRAY_INIT;
    int max_cols = 0;
    for (size_t i = 0; i < nkids(table_node); i++) {
        const XmlNode *tr = table_node->children[i];
        if (!node_named(tr, "table:table-row")) continue;
        StrList row = STRLIST_INIT;
        for (size_t j = 0; j < tr->nchildren; j++) {
            const XmlNode *tc = tr->children[j];
            if (!node_named(tc, "table:table-cell")) continue;
            int repeat = max_int(1, attr_int(tc, "table:number-columns-repeated", 1));
            Str text = odt_cell_text(tc, styles);
            for (int k = 0; k < repeat; k++) strlist_push(&row, str_view(&text));
            str_free(&text);
        }
        max_cols = max_int(max_cols, (int)row.len);
        array_push(&rows, row);
    }
    OfficeTable t;
    t.rows = (int)rows.len;
    t.cols = max_int(1, max_cols);
    t.cells = (StrList)STRLIST_INIT;
    for (size_t i = 0; i < (size_t)t.rows * (size_t)t.cols; i++) strlist_push(&t.cells, SV_LIT(""));
    for (int r = 0; r < t.rows; r++) {
        const StrList *row = &rows.items[r];
        for (int c = 0; c < (int)row->len && c < t.cols; c++) str_set(office_table_cell(&t, r, c), str_view(&row->items[c]));
    }
    for (size_t i = 0; i < rows.len; i++) strlist_free(&rows.items[i]);
    array_free(&rows);
    return t;
}

// Recursively searches a <text:p>/<text:h> for an embedded image's
// <draw:image xlink:href="Pictures/..."/> (inside a <draw:frame>) and
// returns its href -- already a package-root-relative zip path in ODF
// (unlike DOCX's indirection through a relationship id), so no separate
// resolution step is needed.
/**
 * @brief Recursively searches a node's descendants for a <draw:image xlink:href="..."/> and returns its href.
 * @param node The node to search within (typically a <text:p>/<text:h>).
 * @param href Receives the image's package-relative href if found.
 * @return True if an image was found (`href` set); false otherwise.
 */
static bool find_odt_image_href(const XmlNode *node, Str *href) {
    for (size_t i = 0; i < nkids(node); i++) {
        const XmlNode *child = node->children[i];
        if (cstr_is(xml_node_name(child), "draw:image")) {
            const char *h = attr_or_null(child, "xlink:href");
            if (h) {
                str_set(href, sv_from_cstr(h));
                return true;
            }
        }
        if (find_odt_image_href(child, href)) return true;
    }
    return false;
}

// Walks <office:text> (and recursively <text:list>/<text:list-item>,
// v1: bullet-or-not only, no real numbering -- same simplification as
// DOCX's <w:numPr> handling) collecting one OfficePara per <text:p>/
// <text:h>, plus one OfficeTable (with a fresh empty anchor paragraph, same
// convention office_load_docx's <w:tbl> handling uses) per
// <table:table>. An embedded image lives *inside* one of the paragraph's
// own children (<draw:frame><draw:image .../></draw:frame>), so unlike a
// table it needs no synthetic anchor -- the paragraph it's already part of
// becomes the anchor via OfficePara::image_ref, same as DOCX's inline
// <w:drawing> handling. Sections are still skipped, not recursed into --
// out of v1 scope, and (unlike a raw ZIP-entry failure) skipping a single
// unsupported element is exactly the per-element tolerance this parser is
// meant to have.
/**
 * @brief Recursively walks a body/list container collecting paragraphs, tables, and inline images.
 * @param container The node whose children to walk (<office:text>, <text:list>, or <text:list-item>).
 * @param styles The resolved style map.
 * @param in_list Whether the current position is inside a <text:list> (marks paragraphs as bullets).
 * @param zip_bytes Pointer to the .odt file's raw bytes, used to resolve embedded image parts.
 * @param zip_len Length of `zip_bytes` in bytes.
 * @param out Receives one paragraph per <text:p>/<text:h> (plus a table anchor per <table:table>),
 *            one table per <table:table> and one image per resolvable embedded image.
 */
static void collect_odt_body_paragraphs(const XmlNode *container, const StyleMap *styles, bool in_list,
                                        const unsigned char *zip_bytes, size_t zip_len, OfficeDocument *out) {
    for (size_t i = 0; i < nkids(container); i++) {
        const XmlNode *child = container->children[i];
        const char *name = xml_node_name(child);
        if (cstr_is(name, "text:p") || cstr_is(name, "text:h")) {
            OfficePara p;
            parse_odt_paragraph(child, styles, in_list, &p);
            Str href = STR_INIT;
            if (find_odt_image_href(child, &href) && href.len) {
                const char *zip_path = href.ptr[0] == '/' ? href.ptr + 1 : href.ptr;
                Str img_bytes = STR_INIT;
                if (office_read_zip_entry(zip_bytes, zip_len, zip_path, &img_bytes)) {
                    ImageData probe;
                    image_data_init(&probe);
                    if (image_data_load(&probe, (const unsigned char *)img_bytes.ptr, img_bytes.len)) {
                        OfficeImage img;
                        img.bytes = img_bytes;
                        img_bytes = (Str)STR_INIT;
                        img.natural_w = probe.width;
                        img.natural_h = probe.height;
                        array_push(&out->images, img);
                        p.image_ref = (int)out->images.len - 1;
                    }
                    image_data_free(&probe);
                }
                str_free(&img_bytes);
            }
            str_free(&href);
            array_push(&out->paragraphs, p);
        } else if (cstr_is(name, "text:list")) {
            collect_odt_body_paragraphs(child, styles, true, zip_bytes, zip_len, out);
        } else if (cstr_is(name, "text:list-item")) {
            collect_odt_body_paragraphs(child, styles, in_list, zip_bytes, zip_len, out);
        } else if (cstr_is(name, "table:table")) {
            OfficeTable t = parse_odt_table(child, styles);
            array_push(&out->tables, t);
            OfficePara anchor;
            office_para_init(&anchor);
            anchor.table_ref = (int)out->tables.len - 1;
            array_push(&out->paragraphs, anchor);
        }
        // Other body children (sections, TOC) skipped.
    }
}

bool office_load_odt(const unsigned char *bytes, size_t len, OfficeDocument *out, Str *error) {
    Str content_bytes = STR_INIT;
    if (!office_read_zip_entry(bytes, len, "content.xml", &content_bytes)) {
        str_set(error, SV_LIT("not a valid .odt (missing content.xml)"));
        return false;
    }
    XmlDocument content_doc;
    xml_document_init(&content_doc);
    Str desc = STR_INIT;
    const bool parsed = xml_document_load(&content_doc, content_bytes.ptr, content_bytes.len, &desc);
    str_free(&content_bytes);
    if (!parsed) {
        str_set(error, SV_LIT("malformed content.xml: "));
        str_append(error, str_view(&desc));
        str_free(&desc);
        xml_document_free(&content_doc);
        return false;
    }
    str_free(&desc);

    // Merges content.xml's <office:automatic-styles> (direct/local
    // formatting -- most real-world formatting lives here) with
    // styles.xml's <office:styles> (named styles, referenced as
    // style:parent-style-name from the automatic ones) into one lookup
    // table. styles.xml is optional -- its absence just means named-style
    // fallback resolution silently finds nothing, not a load failure.
    StyleMap styles;
    strmap_init(&styles, sizeof(OdtStyle));
    const XmlNode *doc_content = xml_node_child(content_doc.root, "office:document-content");
    const XmlNode *auto_styles = xml_node_child(doc_content, "office:automatic-styles");
    if (auto_styles) collect_styles(auto_styles, &styles);
    Str styles_bytes = STR_INIT;
    if (office_read_zip_entry(bytes, len, "styles.xml", &styles_bytes)) {
        XmlDocument styles_doc;
        xml_document_init(&styles_doc);
        if (xml_document_load(&styles_doc, styles_bytes.ptr, styles_bytes.len, NULL)) {
            const XmlNode *doc_styles = xml_node_child(styles_doc.root, "office:document-styles");
            const XmlNode *office_styles = xml_node_child(doc_styles, "office:styles");
            if (office_styles) collect_styles(office_styles, &styles);
            const XmlNode *auto2 = xml_node_child(doc_styles, "office:automatic-styles");
            if (auto2) collect_styles(auto2, &styles);
        }
        xml_document_free(&styles_doc);
    }
    str_free(&styles_bytes);

    const XmlNode *body = xml_node_child(xml_node_child(doc_content, "office:body"), "office:text");
    bool ok = body != NULL;
    if (!ok) {
        str_set(error, SV_LIT("content.xml has no <office:text> body"));
    } else {
        office_doc_clear(out);
        str_set(&out->source_format, SV_LIT("odt"));
        collect_odt_body_paragraphs(body, &styles, false, bytes, len, out);
        if (out->paragraphs.len == 0) {  // never render a zero-paragraph doc
            OfficePara p;
            office_para_init(&p);
            array_push(&out->paragraphs, p);
        }
    }
    free_styles(&styles);
    xml_document_free(&content_doc);
    return ok;
}

// ============================================================================
// ODT save-back
// ============================================================================

// Unlike DOCX's inline w:rPr toggles, ODF formatting is always a named
// style reference -- these two helpers get-or-create one
// <style:style style:family="text"|"paragraph"> per distinct format/
// alignment combination actually used (cached by a key string -- widened
// from a packed-bitfield int once DocFormat grew fields (font family/size/
// color) an int can't cleanly encode), so a document with many runs of the
// same formatting doesn't grow one style per run. (The key leaves out
// color_b and highlight_b, as it always has: two formats differing only
// there share a style.)
/**
 * @brief Builds a string key from a DocFormat's fields, for deduplicating generated text styles.
 * @param fmt The format to encode.
 * @param buf Receives the key.
 * @param size The size of `buf`.
 */
static void doc_format_cache_key(const DocFormat *fmt, char *buf, size_t size) {
    snprintf(buf, size, "%d%d%d%d%d%d%d%d%.1f%d%d%d%d%d%d", fmt->bold, fmt->italic, fmt->underline, fmt->strike,
             fmt->superscript, fmt->subscript, fmt->math, (int)fmt->font_family, (double)fmt->font_size_pt,
             fmt->has_color, fmt->color_r, fmt->color_g, fmt->has_highlight, fmt->highlight_r, fmt->highlight_g);
}

// The style-naming state one save threads through: format key -> text
// style name, alignment -> paragraph style name, and the counters the
// names are made from.
typedef struct OdtStyleCache {
    XmlNode *auto_styles;
    StrMap text;  // key -> Str name
    Str para[4];  // by DocAlign; empty until created
    int text_counter, para_counter;
} OdtStyleCache;

/**
 * @brief Looks up (or creates and registers) a <style:style style:family="text"> for a given DocFormat.
 * @param cache The style cache (its <office:automatic-styles> node gets a new style, if needed).
 * @param fmt The format to represent as a text style.
 * @return The style name to reference via text:style-name, or "" if `fmt` is the default format (owned by the cache).
 */
static const char *get_or_create_text_style(OdtStyleCache *cache, const DocFormat *fmt) {
    if (format_is_default(fmt)) return "";
    char key[64];
    doc_format_cache_key(fmt, key, sizeof key);
    bool added = false;
    Str *slot = (Str *)strmap_put(&cache->text, sv_from_cstr(key), &added);
    if (!added) return str_cstr(slot);
    *slot = str_printf("MepT%d", ++cache->text_counter);
    XmlNode *style = xml_node_append_element(cache->auto_styles, "style:style");
    set_attr(style, "style:name", str_cstr(slot));
    set_attr(style, "style:family", "text");
    XmlNode *tp = xml_node_append_element(style, "style:text-properties");
    if (fmt->font_family != DOC_FONT_SANS) {
        const char *fam = fmt->font_family == DOC_FONT_SERIF ? "Liberation Serif" : "Liberation Mono";
        set_attr(tp, "style:font-name", fam);
        set_attr(tp, "fo:font-family", fam);
    }
    if (fmt->bold) set_attr(tp, "fo:font-weight", "bold");
    if (fmt->italic) set_attr(tp, "fo:font-style", "italic");
    if (fmt->underline) set_attr(tp, "style:text-underline-style", "solid");
    if (fmt->strike) set_attr(tp, "style:text-line-through-style", "solid");
    if (fmt->superscript) set_attr(tp, "style:text-position", "super 58%");
    else if (fmt->subscript) set_attr(tp, "style:text-position", "sub 58%");
    if (fmt->font_size_pt > 0.0f) {
        char sz[16];
        snprintf(sz, sizeof(sz), "%.1fpt", (double)fmt->font_size_pt);
        set_attr(tp, "fo:font-size", sz);
    }
    if (fmt->has_color) {
        char hex[8];
        snprintf(hex, sizeof(hex), "#%02X%02X%02X", fmt->color_r, fmt->color_g, fmt->color_b);
        set_attr(tp, "fo:color", hex);
    }
    if (fmt->has_highlight) {
        char hex[8];
        snprintf(hex, sizeof(hex), "#%02X%02X%02X", fmt->highlight_r, fmt->highlight_g, fmt->highlight_b);
        set_attr(tp, "fo:background-color", hex);
    }
    return str_cstr(slot);
}

/**
 * @brief Looks up (or creates and registers) a <style:style style:family="paragraph"> for a given alignment.
 * @param cache The style cache (its <office:automatic-styles> node gets a new style, if needed).
 * @param align The alignment to represent as a paragraph style.
 * @return The style name to reference via text:style-name, or "" if `align` is Left (owned by the cache).
 */
static const char *get_or_create_para_style(OdtStyleCache *cache, DocAlign align) {
    if (align == DOC_ALIGN_LEFT) return "";
    Str *slot = &cache->para[(int)align & 3];
    if (slot->len) return str_cstr(slot);
    str_free(slot);
    *slot = str_printf("MepP%d", ++cache->para_counter);
    XmlNode *style = xml_node_append_element(cache->auto_styles, "style:style");
    set_attr(style, "style:name", str_cstr(slot));
    set_attr(style, "style:family", "paragraph");
    XmlNode *pp = xml_node_append_element(style, "style:paragraph-properties");
    const char *val = align == DOC_ALIGN_CENTER ? "center" : align == DOC_ALIGN_RIGHT ? "end" : "justify";
    set_attr(pp, "fo:text-align", val);
    return str_cstr(slot);
}

// Appends text[s,e) to `parent` as pcdata pieces split on embedded
// '\t'/'\n' into <text:tab/>/<text:line-break/> siblings -- the reverse of
// collect_odt_inline's mapping.
static void append_odt_text_segments(XmlNode *parent, StrView text, size_t s, size_t e) {
    size_t seg_start = s;
    for (size_t i = s; i <= e; i++) {
        bool at_end = i == e;
        bool is_tab = !at_end && text.ptr[i] == '\t';
        bool is_br = !at_end && text.ptr[i] == '\n';
        if (is_tab || is_br || at_end) {
            if (i > seg_start) {
                Str seg = str_from(sv_sub(text, seg_start, i - seg_start));
                xml_node_set_value(xml_node_append_child(parent, XML_NODE_PCDATA), str_cstr(&seg));
                str_free(&seg);
            }
            if (is_tab) xml_node_append_element(parent, "text:tab");
            else if (is_br) xml_node_append_element(parent, "text:line-break");
            seg_start = i + 1;
        }
    }
}

/**
 * @brief Appends one run covering [s,e) of `p->text` as a <text:span> (or bare text), with tab/break splitting.
 * @param p The paragraph being serialized.
 * @param p_node The paragraph node to append onto.
 * @param cache The style cache.
 * @param s Start offset into `p->text`.
 * @param e End offset into `p->text` (no-op if e<=s).
 * @param fmt The format to render as this run's text style, if non-default.
 */
static void emit_odt_run(const OfficePara *p, XmlNode *p_node, OdtStyleCache *cache, int s, int e, const DocFormat *fmt) {
    if (e <= s) return;
    const char *tstyle = get_or_create_text_style(cache, fmt);
    XmlNode *parent = p_node;
    if (*tstyle) {
        parent = xml_node_append_element(p_node, "text:span");
        set_attr(parent, "text:style-name", tstyle);
    }
    append_odt_text_segments(parent, str_view(&p->text), (size_t)s, (size_t)e);
}

// Builds `p_node`'s attributes/children from `p`: an alignment automatic
// style referenced via text:style-name (bullets are dropped on save --
// see office_save_odt's own comment), then a <text:span>-wrapped (or bare,
// for the default format) segment per format run, splitting embedded
// '\t'/'\n' into <text:tab/>/<text:line-break/> siblings -- the reverse of
// collect_odt_inline's mapping.
/**
 * @brief Builds a <text:p>/<text:h> node's alignment attribute and format-run children from an OfficePara.
 * @param p The paragraph to serialize.
 * @param cache The style cache passed through to the style get-or-create helpers.
 * @param p_node The <text:p> or <text:h> XML node to append attributes/children onto.
 */
static void serialize_odt_paragraph(const OfficePara *p, OdtStyleCache *cache, XmlNode *p_node) {
    const char *pstyle = get_or_create_para_style(cache, p->align);
    if (*pstyle) set_attr(p_node, "text:style-name", pstyle);

    DocFormat def;
    doc_format_init(&def);
    int pos = 0;
    for (size_t i = 0; i < p->spans.len; i++) {
        const DocSpan *sp = &p->spans.items[i];
        if (sp->start > pos) emit_odt_run(p, p_node, cache, pos, sp->start, &def);
        emit_odt_run(p, p_node, cache, sp->start, sp->end, &sp->fmt);
        pos = max_int(pos, sp->end);
    }
    if (pos < (int)p->text.len) emit_odt_run(p, p_node, cache, pos, (int)p->text.len, &def);
}

// Builds a <table:table> from an OfficeTable, applying `cell_style_name` (a
// single shared style with visible borders, registered once by the caller
// -- see office_save_odt -- rather than per-cell, since OfficeTable has no
// per-cell style data of its own to preserve) to every cell so the grid
// mep itself always draws is visible when the file is reopened elsewhere
// too. Each cell gets exactly one <text:p> (ODF tolerates an empty one),
// with the same '\t'/'\n'-segmented plain-text emission
// serialize_odt_paragraph uses for a run's own text, but with no
// <text:span> since table cells carry no formatting.
/**
 * @brief Builds a <table:table> node from an OfficeTable, applying a shared bordered cell style to every cell.
 * @param t The table to serialize.
 * @param table_node The <table:table> XML node to append children onto.
 * @param table_name The value for the table's table:name attribute.
 * @param cell_style_name The pre-registered table-cell style name to apply to every cell.
 */
static void serialize_odt_table(const OfficeTable *t, XmlNode *table_node, const char *table_name,
                                const char *cell_style_name) {
    set_attr(table_node, "table:name", table_name);
    for (int c = 0; c < t->cols; c++) xml_node_append_element(table_node, "table:table-column");
    for (int r = 0; r < t->rows; r++) {
        XmlNode *tr = xml_node_append_element(table_node, "table:table-row");
        for (int c = 0; c < t->cols; c++) {
            XmlNode *tc = xml_node_append_element(tr, "table:table-cell");
            set_attr(tc, "table:style-name", cell_style_name);
            set_attr(tc, "office:value-type", "string");
            XmlNode *p_node = xml_node_append_element(tc, "text:p");
            const Str *txt = office_table_cell(t, r, c);
            append_odt_text_segments(p_node, str_view(txt), 0, txt->len);
        }
    }
}

// Builds a <draw:frame><draw:image .../></draw:frame> inside `p_node` (the
// paragraph it's anchored to) referencing `href` (already the full
// package-root-relative zip path, e.g. "Pictures/mepimage1.png"). Width/
// height are converted px -> cm at a 96 DPI assumption, capped to 16cm
// wide (~6.3in, matching serialize_docx_drawing's own 6in cap) -- the same
// "no per-image size model, always natural-size-capped-to-content-width"
// simplification OfficeImage's own scope note describes. text:anchor-type
// "as-char" flows the frame inline with the paragraph's own text, mirroring
// how DOCX's wp:inline anchors a drawing.
/**
 * @brief Builds a <draw:frame><draw:image .../></draw:frame> anchored inline inside a paragraph node.
 * @param img The image whose natural dimensions size the frame (converted px -> cm, capped to 16cm wide).
 * @param p_node The paragraph node to append the frame onto.
 * @param href The package-root-relative zip path to the image part (e.g. "Pictures/mepimage1.png").
 * @param frame_index Used to generate a unique draw:name for the frame.
 */
static void serialize_odt_draw_frame(const OfficeImage *img, XmlNode *p_node, const char *href, int frame_index) {
    const double kCmPerPx = 2.54 / 96.0;
    const double kMaxWidthCm = 16.0;
    double w = (double)img->natural_w * kCmPerPx;
    double h = (double)img->natural_h * kCmPerPx;
    if (w > kMaxWidthCm && w > 0.0) {
        h = h * kMaxWidthCm / w;
        w = kMaxWidthCm;
    }
    char w_buf[32], h_buf[32], name[32];
    snprintf(w_buf, sizeof(w_buf), "%.3fcm", 0.01 < w ? w : 0.01);
    snprintf(h_buf, sizeof(h_buf), "%.3fcm", 0.01 < h ? h : 0.01);
    snprintf(name, sizeof name, "Image%d", frame_index);

    XmlNode *frame = xml_node_append_element(p_node, "draw:frame");
    set_attr(frame, "draw:name", name);
    set_attr(frame, "svg:width", w_buf);
    set_attr(frame, "svg:height", h_buf);
    set_attr(frame, "text:anchor-type", "as-char");
    XmlNode *image_node = xml_node_append_element(frame, "draw:image");
    set_attr(image_node, "xlink:href", href);
    set_attr(image_node, "xlink:type", "simple");
    set_attr(image_node, "xlink:show", "embed");
    set_attr(image_node, "xlink:actuate", "onLoad");
}

static void push_xml_entry(ZipEntries *entries, const char *name, const XmlDocument *doc) {
    Str s = STR_INIT;
    xml_document_save(doc, &s);
    zip_entries_push(entries, sv_from_cstr(name), str_view(&s), false);
    str_free(&s);
}

// "Pictures/mepimage<i+1>.<ext>": image i's fresh part this save.
static Str odt_image_href(const OfficeDocument *doc, size_t i) {
    return str_printf("Pictures/mepimage%zu.%s", i + 1, office_sniff_image_ext(str_view(&doc->images.items[i].bytes)));
}

bool office_save_odt(const OfficeDocument *doc, const unsigned char *original_bytes, size_t original_len, Str *out,
                     Str *error) {
    Str xml_bytes = STR_INIT;
    if (!office_read_zip_entry(original_bytes, original_len, "content.xml", &xml_bytes)) {
        str_set(error, SV_LIT("not a valid .odt (missing content.xml)"));
        return false;
    }
    XmlDocument xml;
    xml_document_init(&xml);
    Str desc = STR_INIT;
    const bool parsed = xml_document_load(&xml, xml_bytes.ptr, xml_bytes.len, &desc);
    str_free(&xml_bytes);
    XmlNode *doc_content = NULL, *body_el = NULL, *text_body = NULL;
    const char *fail = NULL;
    if (!parsed) {
        str_set(error, SV_LIT("malformed content.xml: "));
        str_append(error, str_view(&desc));
    } else if (!(doc_content = xml_node_child(xml.root, "office:document-content"))) {
        fail = "content.xml has no <office:document-content>";
    } else if (!(body_el = xml_node_child(doc_content, "office:body"))) {
        fail = "content.xml has no <office:body>";
    } else if (!(text_body = xml_node_child(body_el, "office:text"))) {
        fail = "content.xml has no <office:text>";
    }
    str_free(&desc);
    if (fail) str_set(error, sv_from_cstr(fail));
    if (!text_body) {
        xml_document_free(&xml);
        return false;
    }
    XmlNode *auto_styles = xml_node_child(doc_content, "office:automatic-styles");
    if (!auto_styles) auto_styles = xml_node_insert_element_before(doc_content, "office:automatic-styles", body_el);

    // Removes every existing paragraph/heading/list/table child -- a
    // bulleted list's <text:list> wrapping is dropped here (v1 doesn't
    // track a list-style definition to regenerate it, so a round-tripped
    // bullet paragraph becomes a plain paragraph, a known, documented loss
    // rather than emitting a <text:list> ODF can't resolve a style for).
    for (XmlNode *child = xml_node_first_child(text_body); child;) {
        XmlNode *next = xml_node_next_sibling(child);
        const char *name = xml_node_name(child);
        if (cstr_is(name, "text:p") || cstr_is(name, "text:h") || cstr_is(name, "text:list") || cstr_is(name, "table:table"))
            xml_node_remove_child(text_body, child);
        child = next;
    }

    // One shared bordered cell style for every table in the document (see
    // serialize_odt_table's own comment) -- registered once here rather than
    // per-table/per-cell since OfficeTable carries no per-cell style to
    // preserve. Only added when the document actually has a table, so a
    // table-less document's automatic-styles stays untouched.
    const char *table_cell_style_name = "";
    if (doc->tables.len) {
        table_cell_style_name = "MepTableCellBordered";
        XmlNode *cell_style = xml_node_append_element(auto_styles, "style:style");
        set_attr(cell_style, "style:name", table_cell_style_name);
        set_attr(cell_style, "style:family", "table-cell");
        XmlNode *tc_props = xml_node_append_element(cell_style, "style:table-cell-properties");
        set_attr(tc_props, "fo:border", "0.5pt solid #000000");
    }

    // Every image in doc->images gets a fresh Pictures/ part this save, in
    // index order, "mep"-prefixed for the same collision-avoidance reason
    // office_save_docx's word/media/ naming is -- see its own comment for
    // why a pre-existing (unchanged) image is simply re-added rather than
    // reusing its original part (odt_image_href names them).
    const size_t nimg = doc->images.len;

    OdtStyleCache cache;
    memset(&cache, 0, sizeof cache);
    cache.auto_styles = auto_styles;
    strmap_init(&cache.text, sizeof(Str));
    int table_counter = 0, image_counter = 0;
    for (size_t i = 0; i < doc->paragraphs.len; i++) {
        const OfficePara *p = &doc->paragraphs.items[i];
        XmlNode *p_node = xml_node_append_element(text_body, p->heading_level > 0 ? "text:h" : "text:p");
        if (p->heading_level > 0) {
            char lvl[16];
            snprintf(lvl, sizeof lvl, "%d", clamp_int(p->heading_level, 1, 6));
            set_attr(p_node, "text:outline-level", lvl);
        }
        serialize_odt_paragraph(p, &cache, p_node);
        if (p->table_ref >= 0 && p->table_ref < (int)doc->tables.len) {
            XmlNode *table_node = xml_node_append_element(text_body, "table:table");
            char table_name[32];
            snprintf(table_name, sizeof table_name, "Table%d", ++table_counter);
            serialize_odt_table(&doc->tables.items[p->table_ref], table_node, table_name, table_cell_style_name);
        }
        if (p->image_ref >= 0 && p->image_ref < (int)nimg) {
            Str href = odt_image_href(doc, (size_t)p->image_ref);
            serialize_odt_draw_frame(&doc->images.items[p->image_ref], p_node, str_cstr(&href), ++image_counter);
            str_free(&href);
        }
    }
    for (size_t i = 0; i < strmap_len(&cache.text); i++) str_free((Str *)strmap_value_at(&cache.text, i));
    strmap_free(&cache.text);
    for (int i = 0; i < 4; i++) str_free(&cache.para[i]);

    ZipEntries entries = {NULL, 0, 0};
    push_xml_entry(&entries, "content.xml", &xml);
    xml_document_free(&xml);

    if (nimg) {
        // META-INF/manifest.xml: every part in an ODF package (besides the
        // package root's own "/" entry) must be declared here with its
        // media type -- add one <manifest:file-entry> per new Pictures/
        // part.
        Str manifest_bytes = STR_INIT;
        XmlDocument manifest_doc;
        xml_document_init(&manifest_doc);
        XmlNode *manifest_root = NULL;
        if (office_read_zip_entry(original_bytes, original_len, "META-INF/manifest.xml", &manifest_bytes) &&
            xml_document_load(&manifest_doc, manifest_bytes.ptr, manifest_bytes.len, NULL))
            manifest_root = xml_node_child(manifest_doc.root, "manifest:manifest");
        str_free(&manifest_bytes);
        if (manifest_root) {
            for (size_t i = 0; i < nimg; i++) {
                Str href = odt_image_href(doc, i);
                XmlNode *entry = xml_node_append_element(manifest_root, "manifest:file-entry");
                set_attr(entry, "manifest:full-path", str_cstr(&href));
                const char *ext = office_sniff_image_ext(str_view(&doc->images.items[i].bytes));
                set_attr(entry, "manifest:media-type", office_mime_for_image_ext(sv_from_cstr(ext)));
                str_free(&href);
            }
            push_xml_entry(&entries, "META-INF/manifest.xml", &manifest_doc);
        }
        xml_document_free(&manifest_doc);

        for (size_t i = 0; i < nimg; i++) {
            Str href = odt_image_href(doc, i);
            zip_entries_push(&entries, str_view(&href), str_view(&doc->images.items[i].bytes), false);
            str_free(&href);
        }
    }

    const bool ok = office_write_zip_replacing_entries(original_bytes, original_len, entries.items, entries.len, out, error);
    zip_entries_free(&entries);
    return ok;
}
