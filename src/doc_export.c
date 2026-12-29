// HTML -> LaTeX (article and Beamer) and HTML -> ODT. See doc_export.h.
#include "doc_export.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "html_doc.h"
#include "image_doc.h"
#include "math_speech.h"
#include "mepml_doc.h"
#include "path_util.h"
#include "xml_doc.h"
#include "zip_archive.h"

#include "embed/latex/tagging.tex.h"
#include "embed/latex/tagging_article.tex.h"
#include "embed/latex/unicode_fallback.tex.h"

// --- shared DOM-walk helpers -----------------------------------------------

static StrView sv_of(const Str *s) { return sv_make(s->ptr, s->len); }

static bool tag_is(const DomNode *n, const char *t) { return sv_eq_cstr(sv_of(&n->tag), t); }

static bool class_is(const DomNode *n, const char *c) { return sv_eq_cstr(dom_node_class(n), c); }

// The attribute's value, or `fallback` when it is absent.
static StrView attr_or(const DomNode *n, const char *name, StrView fallback) {
    const Str *v = dom_attr(n, name);
    return v ? sv_of(v) : fallback;
}

static StrView attr_or_empty(const DomNode *n, const char *name) { return attr_or(n, name, sv_make("", 0)); }

static void append_int(Str *out, int v) { str_appendf(out, "%d", v); }

// Same resolution rule as ui_html_inline.c's own ResolveHtmlImagePath (the
// in-pane browser's <img> loader). An empty result means "not a readable
// local reference" (an http(s) URL or no src at all).
static void resolve_local_path(StrView src, StrView base_dir, Str *out) {
    str_clear(out);
    if (src.len == 0) return;
    if (sv_starts_with(src, sv_from_cstr("http://")) || sv_starts_with(src, sv_from_cstr("https://"))) return;
    StrView s = src;
    if (sv_starts_with(s, sv_from_cstr("file:"))) s = sv_tail(s, 5);
    if (s.len > 0 && s.ptr[0] == '/') {
        str_set(out, s);
        return;
    }
    if (base_dir.len == 0) {
        str_set(out, s);
        return;
    }
    str_set(out, base_dir);
    str_push(out, '/');
    str_append(out, s);
}

// Recursively concatenates all Text-node content under `node`.
static void collect_raw_text_into(const DomNode *node, Str *out) {
    for (size_t i = 0; i < node->children.len; i++) {
        const DomNode *c = node->children.items[i];
        if (c->type == DOM_TEXT) str_append(out, sv_of(&c->text));
        else collect_raw_text_into(c, out);
    }
}

static Str collect_raw_text(const DomNode *node) {
    Str out = STR_INIT;
    collect_raw_text_into(node, &out);
    return out;
}

// Whether `tag` is "h1".."h6"; *level is set when it is.
static bool is_heading_tag(StrView tag, int *level) {
    if (tag.len == 2 && tag.ptr[0] == 'h' && tag.ptr[1] >= '1' && tag.ptr[1] <= '6') {
        *level = tag.ptr[1] - '0';
        return true;
    }
    return false;
}

static bool is_math_display(const DomNode *node) {
    const Str *v = dom_attr(node, "display");
    return v && sv_eq_cstr(sv_of(v), "1");
}

typedef ARRAY(const DomNode *) ConstNodeList;

// Every <tr> descendant of `node`, looking through thead/tbody/tfoot.
static void collect_table_rows(const DomNode *node, ConstNodeList *rows) {
    for (size_t i = 0; i < node->children.len; i++) {
        const DomNode *c = node->children.items[i];
        if (tag_is(c, "tr")) array_push(rows, c);
        else if (c->type == DOM_ELEMENT) collect_table_rows(c, rows);
    }
}

static size_t table_max_cols(const ConstNodeList *rows) {
    size_t max_cols = 0;
    for (size_t r = 0; r < rows->len; r++) {
        size_t n = 0;
        const DomNode *row = rows->items[r];
        for (size_t i = 0; i < row->children.len; i++) {
            const DomNode *c = row->children.items[i];
            if (tag_is(c, "td") || tag_is(c, "th")) n++;
        }
        if (n > max_cols) max_cols = n;
    }
    return max_cols;
}

// Unwraps a full <html>[<head>...]<body>...</body></html> document down
// to its <body>; a no-op for a bare fragment.
static const DomNode *content_root(const DomNode *root) {
    if (!root) return root;
    const DomNode *cur = root;
    for (size_t i = 0; i < cur->children.len; i++) {
        const DomNode *c = cur->children.items[i];
        if (c->type == DOM_ELEMENT && tag_is(c, "html")) {
            cur = c;
            break;
        }
    }
    for (size_t i = 0; i < cur->children.len; i++) {
        const DomNode *c = cur->children.items[i];
        if (c->type == DOM_ELEMENT && tag_is(c, "body")) return c;
    }
    return cur;
}

// ============================================================================
// LaTeX backend
// ============================================================================

// Prose text with every LaTeX-special character made literal.
static void latex_escape_into(Str *out, StrView s) {
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        switch (c) {
            case '\\': str_append_cstr(out, "\\textbackslash{}"); break;
            case '{': str_append_cstr(out, "\\{"); break;
            case '}': str_append_cstr(out, "\\}"); break;
            case '$': str_append_cstr(out, "\\$"); break;
            case '&': str_append_cstr(out, "\\&"); break;
            case '#': str_append_cstr(out, "\\#"); break;
            case '^': str_append_cstr(out, "\\textasciicircum{}"); break;
            case '_': str_append_cstr(out, "\\_"); break;
            case '~': str_append_cstr(out, "\\textasciitilde{}"); break;
            case '%': str_append_cstr(out, "\\%"); break;
            default: str_push(out, c);
        }
    }
}

// Escapes only what fancyvrb's Verbatim with commandchars=\\\{\} cannot
// render literally: a backslash and the two braces.
static void latex_escape_verbatim_into(Str *out, StrView s) {
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        switch (c) {
            case '\\': str_append_cstr(out, "\\mepbs{}"); break;
            case '{': str_append_cstr(out, "\\mepob{}"); break;
            case '}': str_append_cstr(out, "\\mepcb{}"); break;
            default: str_push(out, c);
        }
    }
}

static const DomNode *find_child_tag(const DomNode *node, const char *tag) {
    for (size_t i = 0; i < node->children.len; i++) {
        const DomNode *c = node->children.items[i];
        if (c->type == DOM_ELEMENT && tag_is(c, tag)) return c;
    }
    return NULL;
}

static void hex_unit(Str *out, unsigned u) {
    static const char *kHex = "0123456789ABCDEF";
    for (int shift = 12; shift >= 0; shift -= 4) str_push(out, kHex[(u >> shift) & 0xF]);
}

// `text` as a PDF text string for a \special: UTF-16BE in hex behind a
// byte-order mark, so nothing in it can be read as TeX or as PDF syntax.
static void pdf_hex_text_into(Str *out, StrView text) {
    str_append_cstr(out, "<FEFF");
    for (size_t i = 0; i < text.len;) {
        const unsigned char c = (unsigned char)text.ptr[i];
        unsigned cp = c;
        size_t n = 1;
        if (c >= 0xF0) cp = c & 0x07u, n = 4;
        else if (c >= 0xE0) cp = c & 0x0Fu, n = 3;
        else if (c >= 0xC0) cp = c & 0x1Fu, n = 2;
        if (i + n > text.len) break;
        for (size_t k = 1; k < n; ++k) cp = (cp << 6) | ((unsigned char)text.ptr[i + k] & 0x3Fu);
        i += n;
        if (cp == '\n' || cp == '\r' || cp == '\t') cp = ' ';
        if (cp >= 0x10000) {
            cp -= 0x10000;
            hex_unit(out, 0xD800 + (cp >> 10));
            hex_unit(out, 0xDC00 + (cp & 0x3FF));
        } else {
            hex_unit(out, cp);
        }
    }
    str_push(out, '>');
}

// Tagged PDF (ISO 32000-1 §14.7-14.8): what makes the PDF readable by a
// screen reader. The LaTeX this file writes says what every piece of the
// page is through three macros the preamble defines over xdvipdfmx's
// specials (kLatexTagging):
//
//   \mepS{id}{parent}{Type}{entries}  a structure element (`entries` its
//                                     /Alt and the like), child of `parent`
//   \mepM{id}{Type} ... \mepE{}       content of element `id` -- a
//                                     marked-content sequence; TeX may
//                                     break it over a page, where it is
//                                     closed and opened again
//   \mepMb{id}{Type} ... \mepEb{}     the same inside a box TeX never
//                                     breaks (a table cell, a display)
//
// The ids are this walker's own, counted from 1 (0 is the Document).
typedef struct TagOpen {
    int id;
    Str type;
    bool implied;  // a paragraph nothing in the HTML asked for: loose text's
} TagOpen;

typedef struct LatexTagger {
    bool on;
    int next_id;
    ARRAY(TagOpen) open;  // innermost last; the Document itself is not on it
    bool mc;              // content of the innermost open element is being written
    bool mc_boxed;
    int boxed;  // inside a box TeX never breaks over a page
} LatexTagger;

static void tagger_init(LatexTagger *tg) {
    memset(tg, 0, sizeof(*tg));
    tg->next_id = 1;
}

static void tagger_truncate(LatexTagger *tg, size_t depth) {
    while (tg->open.len > depth) str_free(&tg->open.items[--tg->open.len].type);
}

static void tagger_free(LatexTagger *tg) {
    tagger_truncate(tg, 0);
    array_free(&tg->open);
}

// Whether an element of this type holds text itself (the rest hold only
// other elements: text straight inside one gets a paragraph).
static bool tag_holds_text(const Str *t) {
    static const char *kTypes[] = {"P", "H1", "H2", "H3", "H4", "H5", "H6", "LBody", "TD", "TH", "Caption",
                                   "Lbl", "Link", "Formula", "Code", "Title", "Note", "Span"};
    for (size_t i = 0; i < sizeof(kTypes) / sizeof(kTypes[0]); i++)
        if (sv_eq_cstr(sv_of(t), kTypes[i])) return true;
    return false;
}

static void tagger_close_mc(LatexTagger *tg, Str *out) {
    if (!tg->mc) return;
    str_append_cstr(out, tg->mc_boxed ? "\\mepEb{}" : "\\mepE{}");
    tg->mc = false;
}

static TagOpen *tagger_back(LatexTagger *tg) { return &tg->open.items[tg->open.len - 1]; }

// Opens an element under the innermost open one; tagger_end(out, depth)
// with what this returns closes it (and any implied paragraph inside it).
static size_t tagger_begin_ex(LatexTagger *tg, Str *out, const char *type, StrView entries, bool implied) {
    if (!tg->on) return 0;
    tagger_close_mc(tg, out);
    const size_t depth = tg->open.len;
    const int id = tg->next_id++;
    str_appendf(out, "\\mepS{%d}{%d}{%s}{", id, tg->open.len == 0 ? 0 : tagger_back(tg)->id, type);
    str_append(out, entries);
    str_push(out, '}');
    TagOpen o = {id, str_from_cstr(type), implied};
    array_push(&tg->open, o);
    return depth;
}

static size_t tagger_begin(LatexTagger *tg, Str *out, const char *type, StrView entries) {
    return tagger_begin_ex(tg, out, type, entries, false);
}

static size_t tagger_begin0(LatexTagger *tg, Str *out, const char *type) {
    return tagger_begin_ex(tg, out, type, sv_make("", 0), false);
}

// Before a block of the page: the text before it is over.
static void tagger_block(LatexTagger *tg, Str *out) {
    if (!tg->on) return;
    tagger_close_mc(tg, out);
    while (tg->open.len > 0 && tagger_back(tg)->implied) tagger_truncate(tg, tg->open.len - 1);
}

static size_t tagger_begin_block(LatexTagger *tg, Str *out, const char *type, StrView entries) {
    tagger_block(tg, out);
    return tagger_begin(tg, out, type, entries);
}

static size_t tagger_begin_block0(LatexTagger *tg, Str *out, const char *type) {
    return tagger_begin_block(tg, out, type, sv_make("", 0));
}

// An element inside a line of text (a link, a formula).
static size_t tagger_begin_inline(LatexTagger *tg, Str *out, const char *type, StrView entries) {
    if (!tg->on) return 0;
    // (An implied paragraph stays open after the element: the text
    // that follows it on the line is the paragraph's too.)
    if (tg->open.len == 0 || !tag_holds_text(&tagger_back(tg)->type)) tagger_begin_ex(tg, out, "P", sv_make("", 0), true);
    return tagger_begin(tg, out, type, entries);
}

static void tagger_end(LatexTagger *tg, Str *out, size_t depth) {
    if (!tg->on) return;
    tagger_close_mc(tg, out);
    if (tg->open.len > depth) tagger_truncate(tg, depth);
}

static int tagger_id(const LatexTagger *tg) { return tg->open.len == 0 ? 0 : tg->open.items[tg->open.len - 1].id; }

// Before text: it is content of the innermost element.
static void tagger_text(LatexTagger *tg, Str *out) {
    if (!tg->on || tg->mc) return;
    if (tg->open.len == 0 || !tag_holds_text(&tagger_back(tg)->type)) tagger_begin_ex(tg, out, "P", sv_make("", 0), true);
    tg->mc_boxed = tg->boxed > 0;
    str_append_cstr(out, tg->mc_boxed ? "\\mepMb{" : "\\mepM{");
    append_int(out, tagger_back(tg)->id);
    str_append_cstr(out, "}{");
    str_append(out, sv_of(&tagger_back(tg)->type));
    str_push(out, '}');
    tg->mc = true;
}

// Content of the innermost element set in a box of its own (a picture,
// a display): tagger_boxed(out) ... tagger_close_mc(out).
static void tagger_boxed(LatexTagger *tg, Str *out) {
    if (!tg->on || tg->open.len == 0) return;
    tagger_close_mc(tg, out);
    tg->mc_boxed = true;
    str_append_cstr(out, "\\mepMb{");
    append_int(out, tagger_back(tg)->id);
    str_append_cstr(out, "}{");
    str_append(out, sv_of(&tagger_back(tg)->type));
    str_push(out, '}');
    tg->mc = true;
}

// Something drawn that says nothing (a rule, a decorative picture): set
// while no content is open, it is an artifact of the page.
static void tagger_artifact(const LatexTagger *tg, Str *out, StrView tex) {
    if (tg->on) str_append_cstr(out, "\\mepA{");
    str_append(out, tex);
    if (tg->on) str_push(out, '}');
}

// Renders a <div class="org-code-block"> as a bordered/headered tcolorbox
// (mepcodebox) around a fancyvrb Verbatim, its <span class="tok-x">
// children as \mepc{x}{...}.
static void render_org_code_block_latex(const DomNode *div_node, LatexTagger *tg, Str *out) {
    const DomNode *pre = find_child_tag(div_node, "pre");
    const DomNode *code = pre ? find_child_tag(pre, "code") : NULL;
    if (!code) return;  // malformed/hand-written input -- degrade to nothing rather than guess
    StrView lang = attr_or_empty(code, "data-lang");
    Str body = STR_INIT;
    for (size_t i = 0; i < code->children.len; i++) {
        const DomNode *c = code->children.items[i];
        if (c->type == DOM_TEXT) {
            latex_escape_verbatim_into(&body, sv_of(&c->text));
        } else if (c->type == DOM_ELEMENT && tag_is(c, "span")) {
            StrView cls = dom_node_class(c);
            StrView tok = sv_starts_with(cls, sv_from_cstr("tok-")) ? sv_tail(cls, 4) : sv_make("", 0);
            Str raw = collect_raw_text(c);
            if (tok.len == 0) {
                latex_escape_verbatim_into(&body, sv_of(&raw));
            } else {
                str_append_cstr(&body, "\\mepc{");
                str_append(&body, tok);
                str_append_cstr(&body, "}{");
                latex_escape_verbatim_into(&body, sv_of(&raw));
                str_append_cstr(&body, "}");
            }
            str_free(&raw);
        }
    }
    // A leading newline right after <code ...> would otherwise become a
    // blank first line inside the Verbatim block.
    if (body.len > 0 && body.ptr[0] == '\n') str_erase(&body, 0, 1);
    str_append_cstr(out, "\n");
    const size_t el = tagger_begin_block0(tg, out, "Code");
    Str lines = STR_INIT;
    if (tg->on) str_appendf(&lines, "\\mepV{%d}", tagger_id(tg));
    tagger_end(tg, out, el);
    str_append_cstr(out, "\\begin{mepcodebox}{");
    latex_escape_into(out, lang.len == 0 ? sv_from_cstr("text") : lang);
    str_append_cstr(out, "}\n\\color{mepCodeFg}\n");
    str_append(out, sv_of(&lines));
    str_append_cstr(out, "\\begin{Verbatim}[commandchars=\\\\\\{\\}]\n");
    str_append(out, sv_of(&body));
    str_append_cstr(out, "\n\\end{Verbatim}\n\\end{mepcodebox}\n");
    str_free(&lines);
    str_free(&body);
}

typedef struct LatexCtx {
    StrView base_dir;
    // Inside a Beamer frame: no sectioning (headings are bold lines),
    // tabulars rather than longtables, pictures sized to the frame,
    // callouts as blocks, and a figure's caption under it.
    bool beamer;
    // How many mepml columns (\columns) the walk is inside: a picture there
    // is set in its column, not floated.
    int columns;
    LatexTagger tag;
} LatexCtx;

static bool is_blank(StrView s) {
    for (size_t i = 0; i < s.len; i++)
        if (!isspace((unsigned char)s.ptr[i])) return false;
    return true;
}

// The text that stands for a formula: the aria-label of the element
// mepml::ToHtml (or any page) wraps it in.
static StrView math_label(const DomNode *node) {
    int hops = 0;
    for (const DomNode *n = node; n && hops < 3; n = n->parent, ++hops) {
        const Str *role = dom_attr(n, "role");
        const Str *label = dom_attr(n, "aria-label");
        if (label && (n == node || (role && sv_eq_cstr(sv_of(role), "math")))) return sv_of(label);
    }
    return sv_make("", 0);
}

// A page's own language: <html lang="...">.
static StrView html_lang(const DomNode *root) {
    if (!root) return sv_make("", 0);
    for (size_t i = 0; i < root->children.len; i++) {
        const DomNode *c = root->children.items[i];
        if (c->type == DOM_ELEMENT && tag_is(c, "html")) return attr_or_empty(c, "lang");
    }
    return sv_make("", 0);
}

static StrView trim_blanks(StrView s) {
    while (s.len > 0 && isspace((unsigned char)s.ptr[s.len - 1])) s.len--;
    size_t i = 0;
    while (i < s.len && isspace((unsigned char)s.ptr[i])) ++i;
    return sv_tail(s, i);
}

static bool is_hex6(StrView v) {
    if (v.len != 6) return false;
    for (size_t i = 0; i < v.len; i++)
        if (!isxdigit((unsigned char)v.ptr[i])) return false;
    return true;
}

static void walk_latex_node(const DomNode *node, LatexCtx *ctx, Str *out);

static void walk_latex_children(const DomNode *node, LatexCtx *ctx, Str *out) {
    for (size_t i = 0; i < node->children.len; i++) walk_latex_node(node->children.items[i], ctx, out);
}

static void append_pdf_alt(Str *entries, const char *prefix, StrView text) {
    str_append_cstr(entries, prefix);
    pdf_hex_text_into(entries, text);
}

// `\includegraphics[options]{resolved}`, as a Figure read as its alt text,
// or as an artifact when the picture only decorates the page.
static void latex_picture(const DomNode *node, LatexTagger *tg, bool decorative, const Str *resolved, const char *options,
                          Str *out) {
    Str tex = STR_INIT;
    str_appendf(&tex, "\\includegraphics[%s]{", options);
    str_append(&tex, sv_of(resolved));
    str_push(&tex, '}');
    if (decorative) {
        tagger_artifact(tg, out, sv_of(&tex));
        str_free(&tex);
        return;
    }
    StrView alt = attr_or_empty(node, "alt");
    Str entries = STR_INIT;
    if (alt.len > 0) append_pdf_alt(&entries, "/Alt ", alt);
    const size_t el = tagger_begin(tg, out, "Figure", sv_of(&entries));
    tagger_boxed(tg, out);
    str_append(out, sv_of(&tex));
    tagger_end(tg, out, el);
    str_free(&entries);
    str_free(&tex);
}

static void ascii_upper_into(Str *out, StrView v) {
    for (size_t i = 0; i < v.len; i++) str_push(out, (char)toupper((unsigned char)v.ptr[i]));
}

static void walk_latex_mbox(const DomNode *node, LatexCtx *ctx, Str *out) {
    LatexTagger *tg = &ctx->tag;
    StrView kind = sv_of(dom_attr(node, "data-kind"));
    Str colour = STR_INIT;
    if (mepml_find_box_kind(kind)) {
        str_append_cstr(&colour, "mepbox");
        str_append(&colour, kind);
    } else {
        str_append_cstr(&colour, "mepboxdefinition");
    }
    // Colours of the document's own (its style sheets': mepml::ToHtml
    // writes them on the box): defined here, where the box is.
    const Str *dc = dom_attr(node, "data-color");
    const Str *dt = dom_attr(node, "data-tint");
    if (dc && dt && is_hex6(sv_of(dc)) && is_hex6(sv_of(dt))) {
        Str c = STR_INIT, t = STR_INIT;
        ascii_upper_into(&c, sv_of(dc));
        ascii_upper_into(&t, sv_of(dt));
        str_clear(&colour);
        str_append_cstr(&colour, "mepboxc");
        str_append(&colour, sv_of(&c));
        str_push(&colour, 't');
        str_append(&colour, sv_of(&t));
        str_append_cstr(out, "\n\\definecolor{");
        str_append(out, sv_of(&colour));
        str_append_cstr(out, "}{HTML}{");
        str_append(out, sv_of(&c));
        str_append_cstr(out, "}\\definecolor{");
        str_append(out, sv_of(&colour));
        str_append_cstr(out, "tint}{HTML}{");
        str_append(out, sv_of(&t));
        str_push(out, '}');
        str_free(&c);
        str_free(&t);
    }
    // What closes it: a proof's tombstone, or the sheets' own mark.
    Str end_mark = STR_INIT;
    if (sv_eq_cstr(kind, "proof")) {
        str_append_cstr(&end_mark, "\\hfill");
        tagger_artifact(tg, &end_mark, sv_from_cstr("\\ensuremath{\\blacksquare}"));
        str_push(&end_mark, '\n');
    }
    const Str *de = dom_attr(node, "data-end");
    if (de) {
        StrView e = sv_of(de);
        str_clear(&end_mark);
        // (The two squares are maths symbols; anything else is text.)
        if (e.len == 0) {
        } else if (sv_eq_cstr(e, "\xE2\x88\x8E")) {
            str_append_cstr(&end_mark, "\\hfill");
            tagger_artifact(tg, &end_mark, sv_from_cstr("\\ensuremath{\\blacksquare}"));
            str_push(&end_mark, '\n');
        } else if (sv_eq_cstr(e, "\xE2\x96\xA1")) {
            str_append_cstr(&end_mark, "\\hfill");
            tagger_artifact(tg, &end_mark, sv_from_cstr("\\ensuremath{\\square}"));
            str_push(&end_mark, '\n');
        } else {
            str_append_cstr(&end_mark, "\\hfill ");
            Str esc = STR_INIT;
            latex_escape_into(&esc, e);
            tagger_artifact(tg, &end_mark, sv_of(&esc));
            str_free(&esc);
            str_push(&end_mark, '\n');
        }
    }
    // The box is a section of the document; its label and title are one
    // line of it, its first.
    Str open_el = STR_INIT, head = STR_INIT, label = STR_INIT, name = STR_INIT, name_end = STR_INIT, body = STR_INIT;
    const size_t el = tagger_begin_block0(tg, &open_el, "Sect");
    for (size_t i = 0; i < node->children.len; i++) {
        const DomNode *c = node->children.items[i];
        if (c->type == DOM_ELEMENT && class_is(c, "mbox-title")) {
            const size_t line = tagger_begin0(tg, &head, "P");
            tagger_text(tg, &head);
            for (size_t j = 0; j < c->children.len; j++) {
                const DomNode *t = c->children.items[j];
                if (t->type != DOM_ELEMENT) continue;
                if (class_is(t, "mbox-label")) {
                    Str raw = collect_raw_text(t);
                    str_clear(&label);
                    latex_escape_into(&label, sv_of(&raw));
                    str_free(&raw);
                } else if (class_is(t, "mbox-name")) {
                    walk_latex_children(t, ctx, &name);
                }
            }
            tagger_end(tg, &name_end, line);
        } else {
            walk_latex_node(c, ctx, &body);
        }
    }
    tagger_end(tg, &body, el);
    str_append_cstr(out, "\n");
    str_append(out, sv_of(&open_el));
    str_append_cstr(out, "\\begin{mepbox}{");
    str_append(out, sv_of(&colour));
    str_append_cstr(out, "}\n");
    str_append(out, sv_of(&head));
    str_append_cstr(out, "{\\sffamily\\bfseries\\footnotesize\\color{");
    str_append(out, sv_of(&colour));
    str_append_cstr(out, "}\\MakeUppercase{");
    str_append(out, sv_of(&label));
    str_append_cstr(out, "}}");
    if (name.len > 0) {
        str_append_cstr(out, "\\enspace\\textbf{");
        str_append(out, sv_of(&name));
        str_push(out, '}');
    }
    str_append(out, sv_of(&name_end));
    str_append_cstr(out, "\\par\\smallskip\n");
    str_append(out, sv_of(&body));
    str_append(out, sv_of(&end_mark));
    str_append_cstr(out, "\\end{mepbox}\n");
    str_free(&open_el);
    str_free(&head);
    str_free(&label);
    str_free(&name);
    str_free(&name_end);
    str_free(&body);
    str_free(&end_mark);
    str_free(&colour);
}

static void walk_latex_columns(const DomNode *node, LatexCtx *ctx, Str *out) {
    ConstNodeList cols = ARRAY_INIT;
    ARRAY(double) widths = ARRAY_INIT;
    double named = 0;
    int unnamed = 0;
    for (size_t i = 0; i < node->children.len; i++) {
        const DomNode *c = node->children.items[i];
        if (c->type != DOM_ELEMENT || !class_is(c, "mcol")) {
            // (Anything written between the columns comes before them.)
            walk_latex_node(c, ctx, out);
            continue;
        }
        const Str *dw = dom_attr(c, "data-width");
        const double w = dw ? atof(str_cstr(dw)) : 0.0;
        array_push(&cols, c);
        array_push(&widths, w);
        named += w;
        unnamed += w > 0 ? 0 : 1;
    }
    if (cols.len == 0) {
        array_free(&cols);
        array_free(&widths);
        return;
    }
    double share = 0.0;
    if (unnamed > 0) {
        share = (100.0 - named) / unnamed;
        if (share < 5.0) share = 5.0;
        // std::max(5.0, x) returns 5.0 when x is NaN; `share < 5.0` is
        // false for NaN, so match it.
        if (share != share) share = 5.0;
    }
    double total = 0;
    for (size_t i = 0; i < widths.len; i++) {
        if (widths.items[i] <= 0) widths.items[i] = share;
        total += widths.items[i];
    }
    // (A gap of 4% of the line between neighbours.)
    const double usable = 1.0 - 0.04 * (double)(cols.len - 1);
    str_append_cstr(out, ctx->beamer ? "\n\\begin{columns}[T,onlytextwidth]\n" : "\n\\par\\medskip\\noindent\n");
    ++ctx->columns;
    for (size_t i = 0; i < cols.len; ++i) {
        char frac[32];
        snprintf(frac, sizeof(frac), "%.3f", widths.items[i] / total * usable);
        if (ctx->beamer) str_appendf(out, "\\begin{column}{%s\\textwidth}\n", frac);
        else str_appendf(out, "\\begin{minipage}[t]{%s\\linewidth}\n", frac);
        walk_latex_children(cols.items[i], ctx, out);
        str_append_cstr(out, ctx->beamer           ? "\n\\end{column}\n"
                             : i + 1 < cols.len ? "\n\\end{minipage}\\hfill\n"
                                                : "\n\\end{minipage}\\par\\medskip\n");
    }
    --ctx->columns;
    if (ctx->beamer) str_append_cstr(out, "\\end{columns}\n");
    array_free(&cols);
    array_free(&widths);
}

static void walk_latex_img(const DomNode *node, LatexCtx *ctx, Str *out) {
    LatexTagger *tg = &ctx->tag;
    const Str *src = dom_attr(node, "src");
    Str resolved = STR_INIT;
    if (src) resolve_local_path(sv_of(src), ctx->base_dir, &resolved);
    FILE *probe_f = resolved.len > 0 ? fopen(str_cstr(&resolved), "rb") : NULL;
    const bool probe = probe_f != NULL;
    if (probe_f) fclose(probe_f);
    // A picture is a Figure read as its alt text; one whose alt text is
    // empty (alt="", mepml's `\alttext()`) only decorates the page.
    const Str *alt = dom_attr(node, "alt");
    const bool decorative = alt && is_blank(sv_of(alt));
    tagger_close_mc(tg, out);
    const bool ok = resolved.len > 0 && probe;
    if (ok && tg->boxed > 0) {
        // (In a table's cell: no float, no display.)
        latex_picture(node, tg, decorative, &resolved, "width=0.2\\linewidth,keepaspectratio", out);
    } else if (ok && ctx->beamer) {
        str_append_cstr(out, "\n\\begin{center}");
        latex_picture(node, tg, decorative, &resolved, "width=\\linewidth,height=0.62\\textheight,keepaspectratio", out);
        str_append_cstr(out, "\\end{center}\n");
    } else if (ok && ctx->columns > 0) {
        // (No float in a column's minipage.)
        str_append_cstr(out, "\n\\begin{center}");
        latex_picture(node, tg, decorative, &resolved, "width=\\linewidth,keepaspectratio", out);
        str_append_cstr(out, "\\end{center}\n");
    } else if (ok) {
        // (Tagged, the figure stays where it is written -- [H] --: one
        // that floated would be read out of place.)
        str_append_cstr(out, "\n\\begin{figure}[");
        str_append_cstr(out, tg->on ? "H" : "h");
        str_append_cstr(out, "]\n\\centering\n");
        latex_picture(node, tg, decorative, &resolved, "width=0.9\\linewidth", out);
        str_append_cstr(out, "\n\\end{figure}\n");
    } else {
        str_append_cstr(out, "\n% [image not found: ");
        latex_escape_into(out, src ? sv_of(src) : sv_from_cstr("?"));
        str_append_cstr(out, "]\n");
    }
    str_free(&resolved);
}

static void walk_latex_table(const DomNode *node, LatexCtx *ctx, Str *out) {
    LatexTagger *tg = &ctx->tag;
    ConstNodeList rows = ARRAY_INIT;
    collect_table_rows(node, &rows);
    const size_t max_cols = table_max_cols(&rows);
    if (max_cols == 0) {
        array_free(&rows);
        return;
    }
    // What the table shows, for a reader who cannot see it: its /Summary.
    StrView summary = attr_or_empty(node, "aria-description");
    if (summary.len == 0) summary = attr_or_empty(node, "summary");
    str_append_cstr(out, "\n");
    Str entries = STR_INIT;
    if (summary.len > 0) {
        append_pdf_alt(&entries, "/A << /O /Table /Summary ", summary);
        str_append_cstr(&entries, " >>");
    }
    const size_t table_el = tagger_begin_block(tg, out, "Table", sv_of(&entries));
    str_free(&entries);
    // A table's <caption> goes above it.
    const DomNode *cap = find_child_tag(node, "caption");
    if (cap) {
        str_append_cstr(out, "\\par{\\centering\\footnotesize\\color{mepCodeMuted}");
        const size_t el = tagger_begin0(tg, out, "Caption");
        walk_latex_children(cap, ctx, out);
        tagger_end(tg, out, el);
        str_append_cstr(out, "\\par}\n");
    }
    str_append_cstr(out, ctx->beamer ? "\\begin{center}\\small\\begin{tabular}{|" : "\\begin{longtable}{|");
    for (size_t i = 0; i < max_cols; i++) str_append_cstr(out, "l|");
    str_append_cstr(out, "}\n\\hline\n");
    ++tg->boxed;
    for (size_t ri = 0; ri < rows.len; ri++) {
        const DomNode *r = rows.items[ri];
        // A header cell heads its column in a row of them, its row otherwise.
        bool header_row = true;
        for (size_t i = 0; i < r->children.len; i++)
            if (tag_is(r->children.items[i], "td")) header_row = false;
        const size_t row_el = tagger_begin0(tg, out, "TR");
        bool first = true;
        for (size_t i = 0; i < r->children.len; i++) {
            const DomNode *c = r->children.items[i];
            if (!tag_is(c, "td") && !tag_is(c, "th")) continue;
            if (!first) str_append_cstr(out, " & ");
            first = false;
            const bool th = tag_is(c, "th");
            const size_t cell_el =
                tagger_begin(tg, out, th ? "TH" : "TD",
                             th ? sv_from_cstr(header_row ? "/A << /O /Table /Scope /Column >>" : "/A << /O /Table /Scope /Row >>")
                                : sv_make("", 0));
            if (th) {
                Str raw = collect_raw_text(c);
                if (!is_blank(sv_of(&raw))) tagger_text(tg, out);
                str_free(&raw);
                str_append_cstr(out, "\\textbf{");
            }
            walk_latex_children(c, ctx, out);
            if (th) str_append_cstr(out, "}");
            tagger_end(tg, out, cell_el);
        }
        tagger_end(tg, out, row_el);
        str_append_cstr(out, " \\\\\n\\hline\n");
    }
    --tg->boxed;
    tagger_end(tg, out, table_el);
    str_append_cstr(out, ctx->beamer ? "\\end{tabular}\\end{center}\n" : "\\end{longtable}\n");
    array_free(&rows);
}

// `cmd{` children `}` behind the text's opening.
static void walk_latex_wrapped(const DomNode *node, LatexCtx *ctx, Str *out, const char *open, const char *close) {
    tagger_text(&ctx->tag, out);
    str_append_cstr(out, open);
    walk_latex_children(node, ctx, out);
    str_append_cstr(out, close);
}

// A code box (mepcodebox) around `src` (already Verbatim-escaped) titled `title`.
static void latex_code_box(LatexTagger *tg, Str *out, const char *title_escaped, StrView src) {
    str_append_cstr(out, "\n");
    const size_t el = tagger_begin_block0(tg, out, "Code");
    Str lines = STR_INIT;
    if (tg->on) str_appendf(&lines, "\\mepV{%d}", tagger_id(tg));
    tagger_end(tg, out, el);
    str_appendf(out, "\\begin{mepcodebox}{%s}\n\\color{mepCodeFg}\n", title_escaped);
    str_append(out, sv_of(&lines));
    str_append_cstr(out, "\\begin{Verbatim}[commandchars=\\\\\\{\\}]\n");
    str_append(out, src);
    str_append_cstr(out, "\n\\end{Verbatim}\n\\end{mepcodebox}\n");
    str_free(&lines);
}

// Recursively walks one DOM node and its descendants, appending the
// equivalent LaTeX markup to `out`.
static void walk_latex_node(const DomNode *node, LatexCtx *ctx, Str *out) {
    LatexTagger *tg = &ctx->tag;
    if (node->type == DOM_TEXT) {
        // (Blanks between blocks are not text of any element.)
        if (!is_blank(sv_of(&node->text))) tagger_text(tg, out);
        latex_escape_into(out, sv_of(&node->text));
        return;
    }
    const StrView tag = sv_of(&node->tag);
    if (tag_is(node, "script") || tag_is(node, "style") || tag_is(node, "head") || tag_is(node, "title")) return;
    // An element that is a block of the page ends the line of text before it.
    {
        static const char *kBlocks[] = {"p",  "div", "section", "figure", "figcaption", "table", "ul",      "ol",  "li",
                                        "blockquote", "pre", "hr", "h1", "h2", "h3", "h4", "h5", "h6", "nav", "caption",
                                        "article", "header", "footer", "aside", "dl", "dt", "dd"};
        for (size_t i = 0; i < sizeof(kBlocks) / sizeof(kBlocks[0]); i++) {
            if (sv_eq_cstr(tag, kBlocks[i])) {
                tagger_block(tg, out);
                break;
            }
        }
    }
    const StrView cls = dom_node_class(node);
    // A mepml \raw(tex, ...): its text is LaTeX, written as it is.
    if ((tag_is(node, "span") || tag_is(node, "div")) && sv_eq_cstr(cls, "mep-raw")) {
        const Str *data_raw = dom_attr(node, "data-raw");
        Str raw = data_raw ? str_from(sv_of(data_raw)) : collect_raw_text(node);
        if (tag_is(node, "span") && !is_blank(sv_of(&raw))) tagger_text(tg, out);
        if (tag_is(node, "div")) {
            str_push(out, '\n');
            str_append(out, sv_of(&raw));
            str_push(out, '\n');
        } else {
            str_append(out, sv_of(&raw));
        }
        str_free(&raw);
        return;
    }

    int level;
    if (ctx->beamer && is_heading_tag(tag, &level)) {
        str_append_cstr(out, "\n\\par");
        char type[16];
        snprintf(type, sizeof(type), "H%d", level + 1 < 6 ? level + 1 : 6);
        const size_t el = tagger_begin_block0(tg, out, type);
        tagger_text(tg, out);
        str_append_cstr(out, level <= 2 ? "{\\large\\bfseries " : "{\\bfseries ");
        walk_latex_children(node, ctx, out);
        str_append_cstr(out, "}");
        tagger_end(tg, out, el);
        str_append_cstr(out, "\\par\\smallskip\n");
        return;
    }
    if (ctx->beamer) {
        // A code block's language label says nothing on a slide.
        if (tag_is(node, "figcaption") && sv_eq_cstr(cls, "lang")) return;
        if (tag_is(node, "figcaption") || ((tag_is(node, "div") || tag_is(node, "p")) && sv_eq_cstr(cls, "caption"))) {
            str_append_cstr(out, "\n\\par{\\centering\\footnotesize\\color{mepCodeMuted}");
            const size_t el = tagger_begin_block0(tg, out, "Caption");
            walk_latex_children(node, ctx, out);
            tagger_end(tg, out, el);
            str_append_cstr(out, "\\par}\n");
            return;
        }
        // mepml's callouts (`// NOTE: ...`): a titled block.
        if (tag_is(node, "div") && sv_starts_with(cls, sv_from_cstr("callout "))) {
            // (Its title is set in a box of the block's own.)
            Str open_el = STR_INIT, title = STR_INIT, text = STR_INIT;
            const size_t el = tagger_begin_block0(tg, &open_el, "Note");
            for (size_t i = 0; i < node->children.len; i++) {
                const DomNode *c = node->children.items[i];
                if (c->type != DOM_ELEMENT || !class_is(c, "callout-title")) continue;
                ++tg->boxed;
                walk_latex_node(c, ctx, &title);
                tagger_close_mc(tg, &title);
                --tg->boxed;
            }
            for (size_t i = 0; i < node->children.len; i++) {
                const DomNode *c = node->children.items[i];
                if (c->type != DOM_ELEMENT || !class_is(c, "callout-title")) walk_latex_node(c, ctx, &text);
            }
            tagger_end(tg, &text, el);
            str_append_cstr(out, "\n");
            str_append(out, sv_of(&open_el));
            str_append_cstr(out, "\\begin{block}{");
            str_append(out, sv_of(&title));
            str_append_cstr(out, "}\n");
            str_append(out, sv_of(&text));
            str_append_cstr(out, "\n\\end{block}\n");
            str_free(&open_el);
            str_free(&title);
            str_free(&text);
            return;
        }
        if (tag_is(node, "pre")) {
            Str raw = collect_raw_text(node);
            if (raw.len > 0 && raw.ptr[0] == '\n') str_erase(&raw, 0, 1);
            while (raw.len > 0 && raw.ptr[raw.len - 1] == '\n') str_truncate(&raw, raw.len - 1);
            const size_t el = tagger_begin_block0(tg, out, "Code");
            if (tg->on) str_appendf(out, "\\mepV{%d}", tagger_id(tg));
            tagger_end(tg, out, el);
            str_append_cstr(out, "\n\\begin{Verbatim}[fontsize=\\footnotesize,frame=single,rulecolor=\\color{mepCodeBorder}");
            if (sv_eq_cstr(cls, "results")) str_append_cstr(out, ",formatcom=\\color{mepCodeMuted}");
            str_append_cstr(out, ",commandchars=\\\\\\{\\}]\n");
            latex_escape_verbatim_into(out, sv_of(&raw));
            str_append_cstr(out, "\n\\end{Verbatim}\n");
            str_free(&raw);
            return;
        }
    }
    if (is_heading_tag(tag, &level)) {
        // article class only goes 5 deep (section..subparagraph) --
        // clamp h5/h6 both to subparagraph rather than erroring.
        static const char *kCmds[] = {"section", "section",       "subsection",    "subsubsection",
                                      "paragraph", "subparagraph", "subparagraph"};
        char type[8];
        snprintf(type, sizeof(type), "H%d", level < 1 ? 1 : level > 6 ? 6 : level);
        const size_t el = tagger_begin_block0(tg, out, type);
        Str title = STR_INIT;
        if (tg->on) {
            str_appendf(out, "\\mepH{%d}{", tagger_id(tg));
            str_append(out, sv_of(&tagger_back(tg)->type));
            str_push(out, '}');
            str_append_cstr(&title, "\\mepHs{}");
            tg->mc = true;
            tg->mc_boxed = false;
        }
        walk_latex_children(node, ctx, &title);
        tagger_end(tg, &title, el);
        str_append_cstr(out, "\n\\");
        str_append_cstr(out, kCmds[level < 6 ? level : 6]);
        if (tg->on) {
            Str raw = collect_raw_text(node);
            str_append_cstr(out, "[{");
            latex_escape_into(out, trim_blanks(sv_of(&raw)));
            str_append_cstr(out, "}]");
            str_free(&raw);
        }
        str_push(out, '{');
        str_append(out, sv_of(&title));
        str_append_cstr(out, "}\n");
        str_free(&title);
        return;
    }
    if (tag_is(node, "math")) {
        Str latex = collect_raw_text(node);
        // A formula is read as its \alttext; one without, as its TeX said
        // aloud ("theta hat 1 equals a over b": math_speech.h).
        const StrView label = math_label(node);
        Str spoken = label.len == 0 ? math_speak(sv_of(&latex)) : str_from(label);
        if (spoken.len == 0) str_set(&spoken, trim_blanks(sv_of(&latex)));
        Str entries = STR_INIT;
        append_pdf_alt(&entries, "/Alt ", sv_of(&spoken));
        if (is_math_display(node)) {
            const size_t el = tagger_begin(tg, out, "Formula", sv_of(&entries));
            str_append_cstr(out, "\n\\[");
            tagger_boxed(tg, out);
            str_append(out, sv_of(&latex));
            tagger_end(tg, out, el);
            str_append_cstr(out, "\\]\n");
        } else {
            const size_t el = tagger_begin_inline(tg, out, "Formula", sv_of(&entries));
            tagger_text(tg, out);
            str_push(out, '$');
            str_append(out, sv_of(&latex));
            str_push(out, '$');
            tagger_end(tg, out, el);
        }
        str_free(&entries);
        str_free(&spoken);
        str_free(&latex);
        return;
    }
    // A mepml @abstract: LaTeX's own abstract.
    if ((tag_is(node, "section") || tag_is(node, "div")) && sv_eq_cstr(cls, "abstract")) {
        str_append_cstr(out, "\n");
        const size_t el = tagger_begin_block0(tg, out, "Sect");
        if (tg->on) {
            // (The environment sets its heading itself.)
            const size_t head = tagger_begin0(tg, out, "H2");
            const int id = tagger_id(tg);
            tagger_end(tg, out, head);
            str_appendf(out, "\\renewcommand{\\abstractname}{\\mepM{%d}{H2}Abstract\\mepE{}}", id);
        }
        str_append_cstr(out, "\\begin{abstract}\n");
        for (size_t i = 0; i < node->children.len; i++) {
            const DomNode *c = node->children.items[i];
            if (!class_is(c, "abstract-title")) walk_latex_node(c, ctx, out);
        }
        tagger_end(tg, out, el);
        str_append_cstr(out, "\\end{abstract}\n");
        return;
    }
    // mepml's tabs: each tab's content in turn under its title in bold.
    if (tag_is(node, "div") && sv_eq_cstr(cls, "mtabs")) {
        str_append_cstr(out, "\n");
        for (size_t i = 0; i < node->children.len; i++) {
            const DomNode *c = node->children.items[i];
            if (c->type != DOM_ELEMENT || tag_is(c, "input")) continue;
            if (class_is(c, "mtab-label")) {
                // (One line of the document, tagged as the box titles are.)
                Str head = STR_INIT, title = STR_INIT, title_end = STR_INIT;
                const size_t line = tagger_begin0(tg, &head, "P");
                tagger_text(tg, &head);
                walk_latex_children(c, ctx, &title);
                tagger_end(tg, &title_end, line);
                str_append_cstr(out, "\n\\par\\medskip\\noindent");
                str_append(out, sv_of(&head));
                str_append_cstr(out, "\\textbf{");
                str_append(out, sv_of(&title));
                str_push(out, '}');
                str_append(out, sv_of(&title_end));
                str_append_cstr(out, "\\par\\nopagebreak\\smallskip\n");
                str_free(&head);
                str_free(&title);
                str_free(&title_end);
            } else if (class_is(c, "mtab")) {
                walk_latex_children(c, ctx, out);
            } else {
                walk_latex_node(c, ctx, out);
            }
        }
        str_append_cstr(out, "\\par\\medskip\n");
        return;
    }
    // mepml's columns: Beamer's own on a slide, minipages in an article.
    if (tag_is(node, "div") && sv_eq_cstr(cls, "mcols")) {
        walk_latex_columns(node, ctx, out);
        return;
    }
    // A mepml box (\definition and its kin): a tcolorbox in the kind's colours.
    if (tag_is(node, "div") && dom_has_attr(node, "data-kind") && sv_starts_with(cls, sv_from_cstr("mbox"))) {
        walk_latex_mbox(node, ctx, out);
        return;
    }
    if (tag_is(node, "div") && sv_eq_cstr(cls, "org-code-block")) {
        render_org_code_block_latex(node, tg, out);
        return;
    }
    if (tag_is(node, "p")) {
        str_append_cstr(out, "\n");
        const size_t el = tagger_begin_block0(tg, out, sv_eq_cstr(cls, "caption") ? "Caption" : "P");
        walk_latex_children(node, ctx, out);
        tagger_end(tg, out, el);
        str_append_cstr(out, "\n\n");
        return;
    }
    if (tag_is(node, "figcaption") || tag_is(node, "caption") || (tag_is(node, "div") && sv_eq_cstr(cls, "caption"))) {
        const size_t el = tagger_begin_block0(tg, out, "Caption");
        walk_latex_children(node, ctx, out);
        tagger_end(tg, out, el);
        return;
    }
    if (tag_is(node, "br")) {
        str_append_cstr(out, " \\\\\n");
        return;
    }
    // A task list's box (mepml's `- [ ]` / `- [x]`).
    if (tag_is(node, "input")) {
        const Str *type = dom_attr(node, "type");
        if (type && sv_eq_cstr(sv_of(type), "checkbox")) {
            tagger_text(tg, out);
            str_append_cstr(out, dom_has_attr(node, "checked") ? "$\\boxtimes$ " : "$\\square$ ");
            return;
        }
    }
    if (tag_is(node, "hr")) {
        str_append_cstr(out, "\n\\par\\noindent");
        tagger_artifact(tg, out, sv_from_cstr("\\rule{\\linewidth}{0.4pt}"));
        str_append_cstr(out, "\\par\n");
        return;
    }
    if (tag_is(node, "b") || tag_is(node, "strong")) {
        walk_latex_wrapped(node, ctx, out, "\\textbf{", "}");
        return;
    }
    if (tag_is(node, "i") || tag_is(node, "em")) {
        walk_latex_wrapped(node, ctx, out, "\\textit{", "}");
        return;
    }
    if (tag_is(node, "u")) {
        walk_latex_wrapped(node, ctx, out, "\\underline{", "}");
        return;
    }
    if (tag_is(node, "s") || tag_is(node, "strike") || tag_is(node, "del")) {
        walk_latex_wrapped(node, ctx, out, "\\sout{", "}");
        return;
    }
    if (tag_is(node, "code") || tag_is(node, "tt")) {
        tagger_text(tg, out);
        Str raw = collect_raw_text(node);
        str_append_cstr(out, "\\texttt{");
        latex_escape_into(out, sv_of(&raw));
        str_push(out, '}');
        str_free(&raw);
        return;
    }
    // What a mepml style sheet changes for a run of text: its colour,
    // weight and slant.
    if (tag_is(node, "span") && sv_eq_cstr(cls, "mep-style")) {
        tagger_text(tg, out);
        Str open = STR_INIT;
        str_push(&open, '{');
        StrView c = attr_or_empty(node, "data-color");
        if (is_hex6(c)) {
            str_append_cstr(&open, "\\color[HTML]{");
            ascii_upper_into(&open, c);
            str_push(&open, '}');
        }
        StrView bold = attr_or_empty(node, "data-bold");
        StrView italic = attr_or_empty(node, "data-italic");
        if (sv_eq_cstr(bold, "1")) str_append_cstr(&open, "\\bfseries");
        else if (sv_eq_cstr(bold, "0")) str_append_cstr(&open, "\\mdseries");
        if (sv_eq_cstr(italic, "1")) str_append_cstr(&open, "\\itshape");
        else if (sv_eq_cstr(italic, "0")) str_append_cstr(&open, "\\upshape");
        str_append(out, sv_of(&open));
        if (open.len > 1) str_push(out, ' ');
        str_free(&open);
        walk_latex_children(node, ctx, out);
        str_append_cstr(out, "}");
        return;
    }
    if (tag_is(node, "span") && sv_starts_with(cls, sv_from_cstr("hl-"))) {
        // <span class="hl-<color>">: the {{{hl(color,text)}}} highlight
        // macro. Unknown color names fall through to the generic container.
        StrView color = sv_tail(cls, 3);
        static const char *kColors[] = {"red", "orange", "yellow", "green", "cyan", "blue", "purple"};
        for (size_t i = 0; i < sizeof(kColors) / sizeof(kColors[0]); i++) {
            if (!sv_eq_cstr(color, kColors[i])) continue;
            tagger_text(tg, out);
            str_append_cstr(out, "\\textcolor{mephl");
            str_append(out, color);
            str_append_cstr(out, "}{\\textbf{");
            walk_latex_children(node, ctx, out);
            str_append_cstr(out, "}}");
            return;
        }
    }
    if (tag_is(node, "pre")) {
        // <pre class="mermaid">: no LaTeX-side mermaid renderer, so the
        // diagram source ships as a titled code box.
        if (sv_eq_cstr(cls, "mermaid")) {
            Str raw = collect_raw_text(node);
            Str src = STR_INIT;
            latex_escape_verbatim_into(&src, sv_of(&raw));
            if (src.len > 0 && src.ptr[0] == '\n') str_erase(&src, 0, 1);
            latex_code_box(tg, out, "mermaid", sv_of(&src));
            str_free(&src);
            str_free(&raw);
            return;
        }
        Str raw = collect_raw_text(node);
        if (raw.len > 0 && raw.ptr[0] == '\n') str_erase(&raw, 0, 1);
        if (tg->on) {
            // (fancyvrb's Verbatim sets a line at a time, so each can be
            // marked as the code's; LaTeX's own verbatim cannot.)
            str_append_cstr(out, "\n");
            const size_t el = tagger_begin_block0(tg, out, "Code");
            str_appendf(out, "\\mepV{%d}", tagger_id(tg));
            tagger_end(tg, out, el);
            str_append_cstr(out, "\\begin{Verbatim}\n");
            str_append(out, sv_of(&raw));
            str_append_cstr(out, "\n\\end{Verbatim}\n");
            str_free(&raw);
            return;
        }
        str_append_cstr(out, "\n\\begin{verbatim}\n");
        str_append(out, sv_of(&raw));
        str_append_cstr(out, "\n\\end{verbatim}\n");
        str_free(&raw);
        return;
    }
    if (tag_is(node, "blockquote")) {
        str_append_cstr(out, "\n");
        const size_t el = tagger_begin_block0(tg, out, "BlockQuote");
        str_append_cstr(out, "\\begin{quote}\n");
        walk_latex_children(node, ctx, out);
        tagger_end(tg, out, el);
        str_append_cstr(out, "\n\\end{quote}\n");
        return;
    }
    if (tag_is(node, "ul") || tag_is(node, "ol")) {
        const bool ul = tag_is(node, "ul");
        str_append_cstr(out, "\n");
        const size_t el = tagger_begin_block(
            tg, out, "L", sv_from_cstr(ul ? "/A << /O /List /ListNumbering /Disc >>" : "/A << /O /List /ListNumbering /Decimal >>"));
        // (\mepLfix: the labels this list sets are its items' /Lbl.)
        str_append_cstr(out, ul ? "\\begin{itemize}" : "\\begin{enumerate}");
        if (tg->on) str_append_cstr(out, "\\mepLfix{}");
        str_append_cstr(out, "\n");
        walk_latex_children(node, ctx, out);
        tagger_end(tg, out, el);
        str_append_cstr(out, ul ? "\\end{itemize}\n" : "\\end{enumerate}\n");
        return;
    }
    if (tag_is(node, "li")) {
        const size_t el = tagger_begin_block0(tg, out, "LI");
        if (tg->on) {
            const size_t lbl = tagger_begin0(tg, out, "Lbl");
            str_appendf(out, "\\mepLbl{%d}", tagger_id(tg));
            tagger_end(tg, out, lbl);
        }
        str_append_cstr(out, "\\item ");
        tagger_begin0(tg, out, "LBody");
        walk_latex_children(node, ctx, out);
        tagger_end(tg, out, el);
        str_append_cstr(out, "\n");
        return;
    }
    if (tag_is(node, "a")) {
        const Str *href = dom_attr(node, "href");
        // A link into the page itself has nowhere to go on paper: its text
        // stays, and a footnote's way back (to "#fnref...") goes.
        if (href && href->len > 0 && href->ptr[0] == '#') {
            if (sv_starts_with(sv_of(href), sv_from_cstr("#fnref"))) return;
            walk_latex_children(node, ctx, out);
            return;
        }
        const size_t el = tagger_begin_inline(tg, out, "Link", sv_make("", 0));
        Str inner = STR_INIT;
        walk_latex_children(node, ctx, &inner);
        tagger_end(tg, &inner, el);
        if (!href || href->len == 0) {
            str_append(out, sv_of(&inner));
        } else {
            // \href's URL argument is passed through as-is.
            str_append_cstr(out, "\\href{");
            str_append(out, sv_of(href));
            str_append_cstr(out, "}{");
            str_append(out, sv_of(&inner));
            str_push(out, '}');
        }
        str_free(&inner);
        return;
    }
    if (tag_is(node, "img")) {
        walk_latex_img(node, ctx, out);
        return;
    }
    if (tag_is(node, "table")) {
        walk_latex_table(node, ctx, out);
        return;
    }
    // Unrecognized container (div/span/body/#document/...) -- recurse
    // with no wrapper.
    walk_latex_children(node, ctx, out);
}

// The tagging macros (see LatexTagger), over xdvipdfmx's pdf: specials.
static const char *kLatexTagging = kEmbed_latex_tagging_tex;
// An article's page number, set where no content is open.
static const char *kLatexTaggingArticle = kEmbed_latex_tagging_article_tex;
// Characters pdfLaTeX has no glyph for.
static const char *kLatexUnicodeFallback = kEmbed_latex_unicode_fallback_tex;

static void xml_escape_into(Str *o, StrView text) {
    for (size_t i = 0; i < text.len; i++) {
        const char c = text.ptr[i];
        if (c == '&') str_append_cstr(o, "&amp;");
        else if (c == '<') str_append_cstr(o, "&lt;");
        else if (c == '>') str_append_cstr(o, "&gt;");
        else str_push(o, c);
    }
}

// \mepDoc for a document in `lang` called `title`: its language and title
// in the catalog and the document information, where a reader looks.
static void latex_tagging_document(Str *out, StrView lang, StrView title) {
    Str tag = STR_INIT;
    for (size_t i = 0; i < lang.len; i++) {
        const char c = lang.ptr[i];
        if (isalnum((unsigned char)c) || c == '-') str_push(&tag, c);
    }
    Str catalog = STR_INIT, info = STR_INIT;
    if (tag.len > 0) {
        str_append_cstr(&catalog, "/Lang (");
        str_append(&catalog, sv_of(&tag));
        str_push(&catalog, ')');
    }
    if (title.len > 0) {
        str_append_cstr(&catalog, " /ViewerPreferences << /DisplayDocTitle true >>");
        str_set(&info, sv_from_cstr("\\special{pdf:docinfo << /Title "));
        pdf_hex_text_into(&info, title);
        str_append_cstr(&info, " >>}");
    }
    // The same as XMP metadata, where newer readers (and PDF/UA) look.
    Str xmp = STR_INIT;
    str_append_cstr(&xmp, "<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n"
                          "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
                          "<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\">");
    if (title.len > 0) {
        str_append_cstr(&xmp, "<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">");
        xml_escape_into(&xmp, title);
        str_append_cstr(&xmp, "</rdf:li></rdf:Alt></dc:title>");
    }
    if (tag.len > 0) {
        str_append_cstr(&xmp, "<dc:language><rdf:Bag><rdf:li>");
        str_append(&xmp, sv_of(&tag));
        str_append_cstr(&xmp, "</rdf:li></rdf:Bag></dc:language>");
    }
    str_append_cstr(&xmp, "</rdf:Description></rdf:RDF></x:xmpmeta>\n<?xpacket end=\"w\"?>");
    static const char *kHex = "0123456789ABCDEF";
    str_append_cstr(&info, "\\special{pdf:stream @mepxmp <");
    for (size_t i = 0; i < xmp.len; i++) {
        const unsigned char c = (unsigned char)xmp.ptr[i];
        str_push(&info, kHex[(c >> 4) & 0xF]);
        str_push(&info, kHex[c & 0xF]);
    }
    str_append_cstr(&info, "> << /Type /Metadata /Subtype /XML >>}"
                           "\\special{pdf:put @catalog << /Metadata @mepxmp >>}");
    str_append_cstr(out, "\\mepDoc{");
    str_append(out, sv_of(&catalog));
    str_append_cstr(out, "}{");
    str_append(out, sv_of(&info));
    str_append_cstr(out, "}\n");
    str_free(&xmp);
    str_free(&catalog);
    str_free(&info);
    str_free(&tag);
}

static void hex_color_upper(Str *out, const char *c) {
    if (c[0] == '#') c++;
    ascii_upper_into(out, sv_from_cstr(c));
}

// The packages and definitions walk_latex_node's output needs. Beamer
// brings hyperref itself and sizes its own pages; longtable is article-only.
static void latex_preamble(Str *out, bool beamer) {
    if (beamer)
        // (usepdftitle=false: the PDF's own title is the plain one \mepDoc
        // writes, not the tagged \title.)
        str_append_cstr(out, "\\documentclass[11pt,aspectratio=169,usepdftitle=false]{beamer}\n"
                             "\\setbeamertemplate{navigation symbols}{}\n"
                             "\\setbeamertemplate{footline}[frame number]\n");
    else
        str_append_cstr(out, "\\documentclass[11pt]{article}\n");
    str_append_cstr(out,
                    "\\usepackage[utf8]{inputenc}\n"
                    "\\usepackage[T1]{fontenc}\n"
                    "\\usepackage{graphicx}\n"
                    "\\usepackage[normalem]{ulem}\n"
                    "\\usepackage{amsmath}\n"
                    "\\usepackage{amssymb}\n"
                    // Code-block styling: xcolor, fancyvrb, tcolorbox; the
                    // meptok<name> colours share their lowercase suffix with
                    // the HTML export's tok-<name> classes.
                    "\\usepackage{xcolor}\n"
                    "\\usepackage{fancyvrb}\n"
                    "\\usepackage[skins,breakable]{tcolorbox}\n"
                    "\\definecolor{meptokcomment}{HTML}{6B7280}\n"
                    "\\definecolor{meptokgreen}{HTML}{1A7F37}\n"
                    "\\definecolor{meptokcyan}{HTML}{0B7285}\n"
                    "\\definecolor{meptokpurple}{HTML}{8250DF}\n"
                    "\\definecolor{meptokblue}{HTML}{0550AE}\n"
                    "\\definecolor{meptokorange}{HTML}{953800}\n"
                    "\\definecolor{meptokred}{HTML}{CF222E}\n"
                    "\\definecolor{meptokyellow}{HTML}{9A6700}\n"
                    // mephl<color>: the {{{hl(color,text)}}} macro's seven colours.
                    "\\definecolor{mephlred}{HTML}{CF222E}\n"
                    "\\definecolor{mephlorange}{HTML}{953800}\n"
                    "\\definecolor{mephlyellow}{HTML}{9A6700}\n"
                    "\\definecolor{mephlgreen}{HTML}{1A7F37}\n"
                    "\\definecolor{mephlcyan}{HTML}{0B7285}\n"
                    "\\definecolor{mephlblue}{HTML}{0550AE}\n"
                    "\\definecolor{mephlpurple}{HTML}{8250DF}\n"
                    "\\definecolor{mepCodeBg}{HTML}{FFFFFF}\n"
                    "\\definecolor{mepCodeFg}{HTML}{24292E}\n"
                    "\\definecolor{mepCodeMuted}{HTML}{57606A}\n"
                    "\\definecolor{mepCodeAccent}{HTML}{6B8AFD}\n"
                    "\\definecolor{mepCodeBorder}{HTML}{D0D7DE}\n"
                    "\\definecolor{mepCodeHeaderBg}{HTML}{F6F8FA}\n"
                    // \mepbs/\mepob/\mepcb print a literal backslash/brace
                    // from inside the Verbatim's commandchars escape; \mepc
                    // colours one highlighted span.
                    "\\newcommand{\\mepbs}{\\textbackslash}\n"
                    "\\newcommand{\\mepob}{\\{}\n"
                    "\\newcommand{\\mepcb}{\\}}\n"
                    "\\newcommand{\\mepc}[2]{\\textcolor{meptok#1}{#2}}\n"
                    "\\newtcolorbox{mepcodebox}[1]{enhanced, breakable, boxrule=0.75pt, arc=2pt, "
                    "colback=mepCodeBg, colframe=mepCodeBorder, borderline west={3pt}{0pt}{mepCodeAccent}, "
                    "fonttitle=\\ttfamily\\small, coltitle=mepCodeMuted, colbacktitle=mepCodeHeaderBg, "
                    "title=#1, left=8pt, right=8pt, top=6pt, bottom=6pt}\n");
    // mepml's boxes (\definition, \theorem ...): each kind's accent and the
    // paper behind it, from mepml_box_kinds like the HTML's.
    size_t count = 0;
    const MepmlBoxKind *kinds = mepml_box_kinds(&count);
    for (size_t i = 0; i < count; i++) {
        str_appendf(out, "\\definecolor{mepbox%s}{HTML}{", kinds[i].name);
        hex_color_upper(out, kinds[i].color);
        str_appendf(out, "}\n\\definecolor{mepbox%stint}{HTML}{", kinds[i].name);
        hex_color_upper(out, kinds[i].tint);
        str_append_cstr(out, "}\n");
    }
    str_append_cstr(out, kLatexTagging);
    str_append_cstr(out, kLatexUnicodeFallback);
    // (On a slide, room is short: smaller text and tighter spacing.)
    str_append_cstr(out, "\\newtcolorbox{mepbox}[1]{enhanced, breakable, meptagged, frame hidden, boxrule=0pt, arc=2pt, colback=#1tint, "
                         "borderline west={3pt}{0pt}{#1}, ");
    str_append_cstr(out, beamer ? "fontupper=\\small, left=6pt, right=6pt, top=2pt, bottom=3pt, before skip=4pt, after skip=4pt}\n"
                                : "left=8pt, right=8pt, top=5pt, bottom=6pt, before skip=8pt, after skip=8pt}\n");
    if (!beamer)
        str_append_cstr(out, "\\usepackage{longtable}\n\\usepackage{float}\n\\usepackage[margin=1in]{geometry}\n\\usepackage{hyperref}\n");
    if (!beamer) str_append_cstr(out, kLatexTaggingArticle);
}

static void latex_ctx_init(LatexCtx *ctx, StrView base_dir) {
    memset(ctx, 0, sizeof(*ctx));
    ctx->base_dir = base_dir;
    tagger_init(&ctx->tag);
    ctx->tag.on = true;
}

// \mepS{id}{0}{type}{}\m{id}{type}text\e{}
static void latex_tagged_line(Str *out, int id, const char *type, const char *m, const char *e, StrView title_text) {
    str_appendf(out, "\\mepS{%d}{0}{%s}{}\\%s{%d}{%s}", id, type, m, id, type);
    latex_escape_into(out, title_text);
    str_appendf(out, "\\%s{}", e);
}

Str doc_export_html_to_latex(StrView html, StrView title, StrView author, StrView base_dir, StrView lang) {
    HtmlDoc doc;
    html_doc_init(&doc);
    // The LaTeX walker reads tags, attributes and text, never a computed style.
    html_parse(html, &doc, true, false);
    const DomNode *root = content_root(doc.root);

    LatexCtx ctx;
    latex_ctx_init(&ctx, base_dir);
    // (\maketitle sets these first, whatever their numbers.)
    const int title_id = ctx.tag.next_id++, author_id = ctx.tag.next_id++;
    Str body = STR_INIT;
    if (root) walk_latex_children(root, &ctx, &body);
    tagger_block(&ctx.tag, &body);

    Str out = STR_INIT;
    latex_preamble(&out, false);
    latex_tagging_document(&out, lang.len == 0 ? html_lang(doc.root) : lang, title);
    if (title.len > 0) {
        str_append_cstr(&out, "\\title{");
        latex_tagged_line(&out, title_id, "Title", "mepM", "mepE", title);
        str_append_cstr(&out, "}\n");
    }
    // (The author is set in a tabular: a box.)
    if (author.len > 0) {
        str_append_cstr(&out, "\\author{");
        latex_tagged_line(&out, author_id, "P", "mepMb", "mepEb", author);
        str_append_cstr(&out, "}\n");
    }
    str_append_cstr(&out, "\\date{}\n\\begin{document}\n");
    if (title.len > 0) str_append_cstr(&out, "\\maketitle\n");
    str_append(&out, sv_of(&body));
    str_append_cstr(&out, "\n\\end{document}\n");
    str_free(&body);
    tagger_free(&ctx.tag);
    html_doc_free(&doc);
    return out;
}

// A fragment's own content, walked as the article backend walks a page.
static void beamer_walk(StrView html, LatexCtx *ctx, Str *out) {
    HtmlDoc doc;
    html_doc_init(&doc);
    html_parse(html, &doc, true, false);
    const DomNode *root = content_root(doc.root);
    if (root) walk_latex_children(root, ctx, out);
    html_doc_free(&doc);
}

// One line of the title slide: [{plain}]{tagged}.
static void beamer_cover_line(LatexTagger *tg, Str *out, const char *type, StrView text) {
    Str plain = STR_INIT;
    latex_escape_into(&plain, text);
    if (!tg->on) {
        str_push(out, '{');
        str_append(out, sv_of(&plain));
        str_push(out, '}');
        str_free(&plain);
        return;
    }
    Str o = STR_INIT;
    const size_t el = tagger_begin0(tg, &o, type);
    tagger_boxed(tg, &o);
    str_append(&o, sv_of(&plain));
    tagger_end(tg, &o, el);
    str_append_cstr(out, "[{");
    str_append(out, sv_of(&plain));
    str_append_cstr(out, "}]{");
    str_append(out, sv_of(&o));
    str_push(out, '}');
    str_free(&o);
    str_free(&plain);
}

Str doc_export_html_slides_to_beamer(const DocBeamerFrame *frames, size_t frame_count, StrView title, StrView subtitle,
                                     StrView author, StrView date, StrView base_dir, StrView lang) {
    LatexCtx ctx;
    latex_ctx_init(&ctx, base_dir);
    ctx.beamer = true;
    LatexTagger *tg = &ctx.tag;
    Str out = STR_INIT;
    latex_preamble(&out, true);
    latex_tagging_document(&out, lang, title);
    // (Beamer's hyperref writes the PDF's title last: it is told the plain one.)
    if (title.len > 0) {
        str_append_cstr(&out, "\\hypersetup{pdftitle={");
        latex_escape_into(&out, title);
        str_append_cstr(&out, "}}\n");
    }
    // The title slide's lines, each set in a box of the title page.
    Str cover = STR_INIT;
    const size_t cover_el = tagger_begin_block0(tg, &cover, "Sect");
    if (title.len > 0) {
        str_append_cstr(&out, "\\title");
        beamer_cover_line(tg, &out, "Title", title);
        str_append_cstr(&out, "\n");
    }
    if (subtitle.len > 0) {
        str_append_cstr(&out, "\\subtitle");
        beamer_cover_line(tg, &out, "P", subtitle);
        str_append_cstr(&out, "\n");
    }
    if (author.len > 0) {
        str_append_cstr(&out, "\\author");
        beamer_cover_line(tg, &out, "P", author);
        str_append_cstr(&out, "\n");
    }
    str_append_cstr(&out, "\\date");
    if (date.len == 0) str_append_cstr(&out, "{}");
    else beamer_cover_line(tg, &out, "P", date);
    str_append_cstr(&out, "\n\\begin{document}\n");
    tagger_end(tg, &cover, cover_el);
    if (title.len > 0 || subtitle.len > 0 || author.len > 0) {
        str_append(&out, sv_of(&cover));
        str_append_cstr(&out, "\\begin{frame}\n\\titlepage\n\\end{frame}\n\n");
    }
    for (size_t fi = 0; fi < frame_count; fi++) {
        const DocBeamerFrame *f = &frames[fi];
        // fragile: a frame may hold verbatim code. Each frame is a section
        // of the deck, its title the heading.
        Str frame_el = STR_INIT, t = STR_INIT;
        const size_t el = tagger_begin_block0(tg, &frame_el, "Sect");
        const bool titled = !is_blank(f->title_html);
        const size_t head = titled ? tagger_begin0(tg, &t, "H1") : 0;
        ++tg->boxed;
        beamer_walk(f->title_html, &ctx, &t);
        --tg->boxed;
        if (titled) tagger_end(tg, &t, head);
        while (t.len > 0 && (t.ptr[t.len - 1] == '\n' || t.ptr[t.len - 1] == ' ')) str_truncate(&t, t.len - 1);
        size_t lead = 0;
        while (lead < t.len && (t.ptr[lead] == '\n' || t.ptr[lead] == ' ')) lead++;
        str_erase(&t, 0, lead);
        Str body = STR_INIT;
        beamer_walk(f->body_html, &ctx, &body);
        tagger_end(tg, &body, el);
        str_append(&out, sv_of(&frame_el));
        str_append_cstr(&out, "\\begin{frame}[fragile]");
        if (t.len > 0) {
            str_push(&out, '{');
            str_append(&out, sv_of(&t));
            str_push(&out, '}');
        }
        str_append_cstr(&out, "\n");
        str_append(&out, sv_of(&body));
        str_append_cstr(&out, "\n\\end{frame}\n\n");
        str_free(&frame_el);
        str_free(&t);
        str_free(&body);
    }
    str_append_cstr(&out, "\\end{document}\n");
    str_free(&cover);
    tagger_free(tg);
    return out;
}

// ============================================================================
// ODT backend
// ============================================================================

typedef struct OdtImage {
    Str zip_name;
    Str bytes;
} OdtImage;

typedef struct OdtCtx {
    StrView base_dir;
    int image_counter;
    int table_counter;
    ARRAY(OdtImage) images;
} OdtCtx;

static XmlNode *el_append(XmlNode *parent, const char *name) { return xml_node_append_element(parent, name); }

static void attr_set(XmlNode *n, const char *name, const char *value) {
    const size_t idx = xml_node_append_attribute(n, name);
    xml_attr_set_value(n, idx, value);
}

static void attr_set_int(XmlNode *n, const char *name, int value) {
    char buf[16];
    snprintf(buf, sizeof(buf), "%d", value);
    attr_set(n, name, buf);
}

static void pcdata_append(XmlNode *parent, StrView text) {
    // (The value is a C string: like the C++ writer's c_str(), it ends at a NUL.)
    Str tmp = str_from(text);
    xml_node_set_value(xml_node_append_child(parent, XML_NODE_PCDATA), str_cstr(&tmp));
    str_free(&tmp);
}

// Appends `text` as pcdata, with tabs as <text:tab/> and runs of 2+
// spaces as one space plus ODF's <text:s text:c="N-1"/>.
static void append_text_run(XmlNode *parent, StrView text) {
    size_t i = 0, n = text.len;
    size_t seg_start = 0;
    while (i < n) {
        if (text.ptr[i] == '\t') {
            if (i > seg_start) pcdata_append(parent, sv_sub(text, seg_start, i - seg_start));
            el_append(parent, "text:tab");
            i++;
            seg_start = i;
            continue;
        }
        if (text.ptr[i] == ' ') {
            const size_t run_start = i;
            while (i < n && text.ptr[i] == ' ') i++;
            const size_t count = i - run_start;
            if (count >= 2) {
                if (run_start > seg_start) pcdata_append(parent, sv_sub(text, seg_start, run_start - seg_start));
                pcdata_append(parent, sv_from_cstr(" "));
                XmlNode *s = el_append(parent, "text:s");
                char buf[32];
                snprintf(buf, sizeof(buf), "%u", (unsigned int)(count - 1));
                attr_set(s, "text:c", buf);
                seg_start = i;
            }
            continue;
        }
        i++;
    }
    if (n > seg_start) pcdata_append(parent, sv_sub(text, seg_start, n - seg_start));
}

static void append_odt_image_frame(const DomNode *node, OdtCtx *ctx, XmlNode *container);

static void walk_odt_inline(const DomNode *node, OdtCtx *ctx, XmlNode *container);

static void walk_odt_inline_children(const DomNode *node, OdtCtx *ctx, XmlNode *container) {
    for (size_t i = 0; i < node->children.len; i++) walk_odt_inline(node->children.items[i], ctx, container);
}

// An inline-context node (text, formatting, links, maths, images) as ODT text runs.
static void walk_odt_inline(const DomNode *node, OdtCtx *ctx, XmlNode *container) {
    if (node->type == DOM_TEXT) {
        append_text_run(container, sv_of(&node->text));
        return;
    }
    if (tag_is(node, "script") || tag_is(node, "style") || tag_is(node, "head") || tag_is(node, "title")) return;
    if (tag_is(node, "br")) {
        el_append(container, "text:line-break");
        return;
    }
    if (tag_is(node, "math")) {
        // No OpenDocument Formula support: its raw LaTeX in monospace.
        Str latex = collect_raw_text(node);
        XmlNode *span = el_append(container, "text:span");
        attr_set(span, "text:style-name", "MepSrc");
        Str text = STR_INIT;
        const bool display = is_math_display(node);
        str_push(&text, display ? '[' : '$');
        str_append(&text, sv_of(&latex));
        str_push(&text, display ? ']' : '$');
        append_text_run(span, sv_of(&text));
        str_free(&text);
        str_free(&latex);
        return;
    }
    if (tag_is(node, "code") || tag_is(node, "tt")) {
        XmlNode *span = el_append(container, "text:span");
        attr_set(span, "text:style-name", "MepSrc");
        Str raw = collect_raw_text(node);
        append_text_run(span, sv_of(&raw));
        str_free(&raw);
        return;
    }
    if (tag_is(node, "a")) {
        const Str *href = dom_attr(node, "href");
        XmlNode *link = el_append(container, "text:a");
        attr_set(link, "xlink:type", "simple");
        attr_set(link, "xlink:href", href ? str_cstr(href) : "");
        walk_odt_inline_children(node, ctx, link);
        return;
    }
    const char *style = NULL;
    if (tag_is(node, "b") || tag_is(node, "strong")) style = "MepBold";
    else if (tag_is(node, "i") || tag_is(node, "em")) style = "MepItalic";
    else if (tag_is(node, "u")) style = "MepUnderline";
    else if (tag_is(node, "s") || tag_is(node, "strike") || tag_is(node, "del")) style = "MepStrike";
    if (style) {
        XmlNode *span = el_append(container, "text:span");
        attr_set(span, "text:style-name", style);
        walk_odt_inline_children(node, ctx, span);
        return;
    }
    if (tag_is(node, "img")) {
        append_odt_image_frame(node, ctx, container);
        return;
    }
    // Unrecognized inline container (span/whatever) -- recurse unwrapped.
    walk_odt_inline_children(node, ctx, container);
}

// One <draw:frame><draw:image/></draw:frame>, sized from the decoded
// image's aspect ratio (15cm wide); a placeholder when it cannot be read.
static void append_odt_image_frame(const DomNode *node, OdtCtx *ctx, XmlNode *container) {
    const Str *src = dom_attr(node, "src");
    Str resolved = STR_INIT;
    if (src) resolve_local_path(sv_of(src), ctx->base_dir, &resolved);
    Str bytes = STR_INIT;
    bool ok = resolved.len > 0 && fs_read_file(str_cstr(&resolved), &bytes);
    ImageData decoded;
    image_data_init(&decoded);
    if (ok) ok = image_data_load(&decoded, (const unsigned char *)bytes.ptr, bytes.len);
    if (!ok) {
        Str msg = STR_INIT;
        str_append_cstr(&msg, "[image not found: ");
        str_append(&msg, src ? sv_of(src) : sv_from_cstr("?"));
        str_push(&msg, ']');
        append_text_run(container, sv_of(&msg));
        str_free(&msg);
        image_data_free(&decoded);
        str_free(&bytes);
        str_free(&resolved);
        return;
    }
    Str ext = path_util_lower_ext(sv_of(&resolved));
    if (ext.len == 0) str_set(&ext, sv_from_cstr("png"));
    OdtImage img;
    img.zip_name = str_printf("Pictures/img%d.", ctx->image_counter++);
    str_append(&img.zip_name, sv_of(&ext));
    img.bytes = bytes;
    array_push(&ctx->images, img);

    const double width_cm = 15.0;
    const double height_cm = decoded.width > 0 ? width_cm * (double)decoded.height / decoded.width : width_cm;
    char width_buf[32], height_buf[32], name_buf[32];
    snprintf(width_buf, sizeof(width_buf), "%.2fcm", width_cm);
    snprintf(height_buf, sizeof(height_buf), "%.2fcm", height_cm);
    snprintf(name_buf, sizeof(name_buf), "MepImage%d", ctx->image_counter);

    XmlNode *frame = el_append(container, "draw:frame");
    attr_set(frame, "draw:name", name_buf);
    attr_set(frame, "text:anchor-type", "as-char");
    attr_set(frame, "svg:width", width_buf);
    attr_set(frame, "svg:height", height_buf);
    XmlNode *img_el = el_append(frame, "draw:image");
    attr_set(img_el, "xlink:href", str_cstr(&img.zip_name));
    attr_set(img_el, "xlink:type", "simple");
    attr_set(img_el, "xlink:show", "embed");
    attr_set(img_el, "xlink:actuate", "onLoad");
    str_free(&ext);
    image_data_free(&decoded);
    str_free(&resolved);
}

static void append_odt_table(const DomNode *node, OdtCtx *ctx, XmlNode *text_body) {
    ConstNodeList rows = ARRAY_INIT;
    collect_table_rows(node, &rows);
    const size_t max_cols = table_max_cols(&rows);
    if (max_cols == 0) {
        array_free(&rows);
        return;
    }
    XmlNode *table = el_append(text_body, "table:table");
    char name[32];
    snprintf(name, sizeof(name), "MepTable%d", ctx->table_counter++);
    attr_set(table, "table:name", name);
    for (size_t i = 0; i < max_cols; i++) el_append(table, "table:table-column");
    for (size_t ri = 0; ri < rows.len; ri++) {
        const DomNode *r = rows.items[ri];
        XmlNode *trow = el_append(table, "table:table-row");
        for (size_t i = 0; i < r->children.len; i++) {
            const DomNode *c = r->children.items[i];
            if (!tag_is(c, "td") && !tag_is(c, "th")) continue;
            XmlNode *cell = el_append(trow, "table:table-cell");
            attr_set(cell, "office:value-type", "string");
            XmlNode *p = el_append(cell, "text:p");
            if (tag_is(c, "th")) attr_set(p, "text:style-name", "MepTableHeading");
            walk_odt_inline_children(c, ctx, p);
        }
    }
    array_free(&rows);
}

static bool is_ws_only(StrView s) {
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') return false;
    }
    return true;
}

static void walk_odt_block_children(const DomNodeList *children, OdtCtx *ctx, XmlNode *text_body);

// A block-context node (heading, paragraph, list, table, quote, pre,
// image, or generic container) as ODT body content.
static void walk_odt_block(const DomNode *node, OdtCtx *ctx, XmlNode *text_body) {
    if (node->type == DOM_TEXT) {
        if (!is_ws_only(sv_of(&node->text))) {
            XmlNode *p = el_append(text_body, "text:p");
            append_text_run(p, sv_of(&node->text));
        }
        return;
    }
    if (tag_is(node, "script") || tag_is(node, "style") || tag_is(node, "head") || tag_is(node, "title")) return;
    // A code block's language label / Copy header has no ODT equivalent.
    if (tag_is(node, "div") && class_is(node, "org-code-header")) return;

    int level;
    if (is_heading_tag(sv_of(&node->tag), &level)) {
        XmlNode *h = el_append(text_body, "text:h");
        attr_set_int(h, "text:outline-level", level);
        char style[32];
        snprintf(style, sizeof(style), "MepHeading%d", level);
        attr_set(h, "text:style-name", style);
        walk_odt_inline_children(node, ctx, h);
        return;
    }
    if (tag_is(node, "p")) {
        XmlNode *p = el_append(text_body, "text:p");
        walk_odt_inline_children(node, ctx, p);
        return;
    }
    if (tag_is(node, "hr")) {
        attr_set(el_append(text_body, "text:p"), "text:style-name", "MepHr");
        return;
    }
    if (tag_is(node, "pre")) {
        Str raw = collect_raw_text(node);
        if (raw.len > 0 && raw.ptr[0] == '\n') str_erase(&raw, 0, 1);
        const StrView rv = sv_of(&raw);
        size_t start = 0;
        const size_t n = rv.len;
        while (start <= n) {
            const size_t nl = sv_find_char(rv, '\n', start);
            const size_t end = nl == SV_NPOS ? n : nl;
            XmlNode *p = el_append(text_body, "text:p");
            attr_set(p, "text:style-name", "MepPreformatted");
            append_text_run(p, sv_sub(rv, start, end - start));
            if (nl == SV_NPOS) break;
            start = nl + 1;
        }
        str_free(&raw);
        return;
    }
    if (tag_is(node, "blockquote")) {
        for (size_t i = 0; i < node->children.len; i++) {
            const DomNode *c = node->children.items[i];
            if (c->type == DOM_ELEMENT && tag_is(c, "p")) {
                XmlNode *p = el_append(text_body, "text:p");
                attr_set(p, "text:style-name", "MepQuote");
                walk_odt_inline_children(c, ctx, p);
            } else {
                walk_odt_block(c, ctx, text_body);
            }
        }
        return;
    }
    if (tag_is(node, "ul") || tag_is(node, "ol")) {
        XmlNode *list = el_append(text_body, "text:list");
        attr_set(list, "text:style-name", tag_is(node, "ul") ? "MepBulletList" : "MepNumberList");
        for (size_t i = 0; i < node->children.len; i++) {
            const DomNode *c = node->children.items[i];
            if (!tag_is(c, "li")) continue;
            XmlNode *item = el_append(list, "text:list-item");
            XmlNode *p = el_append(item, "text:p");
            for (size_t j = 0; j < c->children.len; j++) {
                const DomNode *gc = c->children.items[j];
                if (gc->type == DOM_ELEMENT && (tag_is(gc, "ul") || tag_is(gc, "ol")))
                    walk_odt_block(gc, ctx, item);  // nested list, sibling of the <text:p> above
                else
                    walk_odt_inline(gc, ctx, p);
            }
        }
        return;
    }
    if (tag_is(node, "table")) {
        append_odt_table(node, ctx, text_body);
        return;
    }
    if (tag_is(node, "img")) {
        append_odt_image_frame(node, ctx, el_append(text_body, "text:p"));
        return;
    }
    // Unrecognized container: walk its children as a sequence, so bare
    // inline content inside it is coalesced into real paragraphs.
    walk_odt_block_children(&node->children, ctx, text_body);
}

// A block container's children: each block-level sibling through
// walk_odt_block, each run of inline siblings coalesced into one <text:p>.
static void walk_odt_block_children(const DomNodeList *children, OdtCtx *ctx, XmlNode *text_body) {
    XmlNode *open_p = NULL;  // until a run of inline content opens one
    for (size_t i = 0; i < children->len; i++) {
        const DomNode *c = children->items[i];
        const bool is_block = c->type == DOM_ELEMENT && c->style.block;
        if (is_block) {
            open_p = NULL;
            walk_odt_block(c, ctx, text_body);
            continue;
        }
        const bool blank_text = c->type == DOM_TEXT && is_ws_only(sv_of(&c->text));
        if (!open_p) {
            if (blank_text) continue;  // whitespace between block siblings
            open_p = el_append(text_body, "text:p");
        }
        walk_odt_inline(c, ctx, open_p);
    }
}

static void odt_text_style(XmlNode *auto_styles, const char *name, bool bold, bool italic, bool underline, bool strike, bool mono) {
    XmlNode *s = el_append(auto_styles, "style:style");
    attr_set(s, "style:name", name);
    attr_set(s, "style:family", "text");
    XmlNode *tp = el_append(s, "style:text-properties");
    if (bold) attr_set(tp, "fo:font-weight", "bold");
    if (italic) attr_set(tp, "fo:font-style", "italic");
    if (underline) attr_set(tp, "style:text-underline-style", "solid");
    if (strike) attr_set(tp, "style:text-line-through-style", "solid");
    if (mono) attr_set(tp, "style:font-name", "mep Mono");
}

static void odt_para_style(XmlNode *auto_styles, const char *name, double font_pt, bool bold, double margin_top,
                           double margin_bottom, bool mono, bool italic) {
    XmlNode *s = el_append(auto_styles, "style:style");
    attr_set(s, "style:name", name);
    attr_set(s, "style:family", "paragraph");
    XmlNode *pp = el_append(s, "style:paragraph-properties");
    char buf[32];
    snprintf(buf, sizeof(buf), "%.3fin", margin_top);
    attr_set(pp, "fo:margin-top", buf);
    snprintf(buf, sizeof(buf), "%.3fin", margin_bottom);
    attr_set(pp, "fo:margin-bottom", buf);
    XmlNode *tp = el_append(s, "style:text-properties");
    char fbuf[16];
    snprintf(fbuf, sizeof(fbuf), "%.0fpt", font_pt);
    attr_set(tp, "fo:font-size", fbuf);
    if (bold) attr_set(tp, "fo:font-weight", "bold");
    if (italic) attr_set(tp, "fo:font-style", "italic");
    if (mono) attr_set(tp, "style:font-name", "mep Mono");
}

static void odt_list_label_alignment(XmlNode *lvl) {
    XmlNode *lp = el_append(lvl, "style:list-level-properties");
    attr_set(lp, "text:list-level-position-and-space-mode", "label-alignment");
    XmlNode *la = el_append(lp, "style:list-level-label-alignment");
    attr_set(la, "text:label-followed-by", "listtab");
    attr_set(la, "text:list-tab-stop-position", "0.5in");
    attr_set(la, "fo:text-indent", "-0.25in");
    attr_set(la, "fo:margin-left", "0.5in");
}

// Every named style content.xml references, as automatic styles.
static void append_odt_automatic_styles(XmlNode *auto_styles) {
    odt_text_style(auto_styles, "MepBold", true, false, false, false, false);
    odt_text_style(auto_styles, "MepItalic", false, true, false, false, false);
    odt_text_style(auto_styles, "MepUnderline", false, false, true, false, false);
    odt_text_style(auto_styles, "MepStrike", false, false, false, true, false);
    odt_text_style(auto_styles, "MepSrc", false, false, false, false, true);

    static const double kHeadingSizes[6] = {24, 20, 16, 13, 12, 11};
    for (int i = 1; i <= 6; i++) {
        char name[32];
        snprintf(name, sizeof(name), "MepHeading%d", i);
        odt_para_style(auto_styles, name, kHeadingSizes[i - 1], true, 0.15, 0.08, false, false);
    }
    odt_para_style(auto_styles, "MepPreformatted", 10, false, 0.05, 0.05, true, false);
    odt_para_style(auto_styles, "MepQuote", 11, false, 0.1, 0.1, false, true);

    // Horizontal rule: a paragraph with a bottom border and no text.
    XmlNode *hr = el_append(auto_styles, "style:style");
    attr_set(hr, "style:name", "MepHr");
    attr_set(hr, "style:family", "paragraph");
    XmlNode *hr_pp = el_append(hr, "style:paragraph-properties");
    attr_set(hr_pp, "style:border-line-width-bottom", "0.0008in 0.0008in 0.0008in");
    attr_set(hr_pp, "fo:border-bottom", "0.5pt solid #000000");
    attr_set(hr_pp, "fo:padding", "0in");
    attr_set(hr_pp, "fo:margin-top", "0.1in");
    attr_set(hr_pp, "fo:margin-bottom", "0.1in");

    XmlNode *th = el_append(auto_styles, "style:style");
    attr_set(th, "style:name", "MepTableHeading");
    attr_set(th, "style:family", "paragraph");
    attr_set(el_append(th, "style:text-properties"), "fo:font-weight", "bold");

    // List styles -- one level only.
    XmlNode *bl = el_append(auto_styles, "text:list-style");
    attr_set(bl, "style:name", "MepBulletList");
    XmlNode *blvl = el_append(bl, "text:list-level-style-bullet");
    attr_set(blvl, "text:level", "1");
    attr_set(blvl, "text:bullet-char", "\xe2\x80\xa2");  // U+2022 BULLET
    odt_list_label_alignment(blvl);

    XmlNode *ls = el_append(auto_styles, "text:list-style");
    attr_set(ls, "style:name", "MepNumberList");
    XmlNode *lvl = el_append(ls, "text:list-level-style-number");
    attr_set(lvl, "text:level", "1");
    attr_set(lvl, "style:num-format", "1");
    attr_set(lvl, "style:num-suffix", ".");
    attr_set(lvl, "text:display-levels", "1");
    odt_list_label_alignment(lvl);
}

static void xml_declaration(XmlDocument *doc) {
    XmlNode *decl = xml_node_append_child(doc->root, XML_NODE_DECLARATION);
    attr_set(decl, "version", "1.0");
    attr_set(decl, "encoding", "UTF-8");
}

static void xml_save_and_free(XmlDocument *doc, Str *out) {
    xml_document_save(doc, out);
    xml_document_free(doc);
}

// A minimal-but-valid styles.xml: the default page layout only.
static void build_odt_styles_xml(Str *out) {
    XmlDocument doc;
    xml_document_init(&doc);
    xml_declaration(&doc);
    XmlNode *root = el_append(doc.root, "office:document-styles");
    attr_set(root, "xmlns:office", "urn:oasis:names:tc:opendocument:xmlns:office:1.0");
    attr_set(root, "xmlns:style", "urn:oasis:names:tc:opendocument:xmlns:style:1.0");
    attr_set(root, "xmlns:fo", "urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0");
    attr_set(root, "office:version", "1.2");
    XmlNode *styles = el_append(root, "office:styles");
    XmlNode *standard = el_append(styles, "style:style");
    attr_set(standard, "style:name", "Standard");
    attr_set(standard, "style:family", "paragraph");
    attr_set(standard, "style:class", "text");

    XmlNode *master_styles = el_append(root, "office:master-styles");
    XmlNode *master = el_append(master_styles, "style:master-page");
    attr_set(master, "style:name", "Standard");
    attr_set(master, "style:page-layout-name", "MepPageLayout");

    XmlNode *auto_styles = el_append(root, "office:automatic-styles");
    XmlNode *layout = el_append(auto_styles, "style:page-layout");
    attr_set(layout, "style:name", "MepPageLayout");
    XmlNode *lp = el_append(layout, "style:page-layout-properties");
    attr_set(lp, "fo:margin-top", "1in");
    attr_set(lp, "fo:margin-bottom", "1in");
    attr_set(lp, "fo:margin-left", "1in");
    attr_set(lp, "fo:margin-right", "1in");
    xml_save_and_free(&doc, out);
}

static void meta_text(XmlNode *meta, const char *name, StrView text) {
    pcdata_append(el_append(meta, name), text);
}

static void build_odt_meta_xml(Str *out, StrView title, StrView author) {
    XmlDocument doc;
    xml_document_init(&doc);
    xml_declaration(&doc);
    XmlNode *root = el_append(doc.root, "office:document-meta");
    attr_set(root, "xmlns:office", "urn:oasis:names:tc:opendocument:xmlns:office:1.0");
    attr_set(root, "xmlns:dc", "http://purl.org/dc/elements/1.1/");
    attr_set(root, "xmlns:meta", "urn:oasis:names:tc:opendocument:xmlns:meta:1.0");
    attr_set(root, "office:version", "1.2");
    XmlNode *meta = el_append(root, "office:meta");
    if (title.len > 0) meta_text(meta, "dc:title", title);
    if (author.len > 0) meta_text(meta, "dc:creator", author);
    meta_text(meta, "meta:generator", sv_from_cstr("mep"));
    xml_save_and_free(&doc, out);
}

static void manifest_entry(XmlNode *root, const char *path, const char *media_type) {
    XmlNode *e = el_append(root, "manifest:file-entry");
    attr_set(e, "manifest:full-path", path);
    attr_set(e, "manifest:media-type", media_type);
}

static void build_odt_manifest_xml(Str *out, const OdtCtx *ctx) {
    XmlDocument doc;
    xml_document_init(&doc);
    xml_declaration(&doc);
    XmlNode *root = el_append(doc.root, "manifest:manifest");
    attr_set(root, "xmlns:manifest", "urn:oasis:names:tc:opendocument:xmlns:manifest:1.0");
    attr_set(root, "manifest:version", "1.2");
    manifest_entry(root, "/", "application/vnd.oasis.opendocument.text");
    manifest_entry(root, "content.xml", "text/xml");
    manifest_entry(root, "styles.xml", "text/xml");
    manifest_entry(root, "meta.xml", "text/xml");
    for (size_t i = 0; i < ctx->images.len; i++) {
        const OdtImage *img = &ctx->images.items[i];
        Str ext = path_util_lower_ext(sv_of(&img->zip_name));
        Str media = STR_INIT;
        if (sv_eq_cstr(sv_of(&ext), "jpg") || sv_eq_cstr(sv_of(&ext), "jpeg")) {
            str_append_cstr(&media, "image/jpeg");
        } else {
            str_append_cstr(&media, "image/");
            str_append(&media, sv_of(&ext));
        }
        manifest_entry(root, str_cstr(&img->zip_name), str_cstr(&media));
        str_free(&media);
        str_free(&ext);
    }
    xml_save_and_free(&doc, out);
}

bool doc_export_html_to_odt(StrView html, const char *out_path, StrView title, StrView author, StrView base_dir,
                            Str *error) {
    HtmlDoc doc;
    html_doc_init(&doc);
    html_parse(html, &doc, true, true);
    const DomNode *root = content_root(doc.root);

    OdtCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.base_dir = base_dir;

    XmlDocument content_doc;
    xml_document_init(&content_doc);
    xml_declaration(&content_doc);
    XmlNode *content_root_el = el_append(content_doc.root, "office:document-content");
    attr_set(content_root_el, "xmlns:office", "urn:oasis:names:tc:opendocument:xmlns:office:1.0");
    attr_set(content_root_el, "xmlns:text", "urn:oasis:names:tc:opendocument:xmlns:text:1.0");
    attr_set(content_root_el, "xmlns:table", "urn:oasis:names:tc:opendocument:xmlns:table:1.0");
    attr_set(content_root_el, "xmlns:style", "urn:oasis:names:tc:opendocument:xmlns:style:1.0");
    attr_set(content_root_el, "xmlns:fo", "urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0");
    attr_set(content_root_el, "xmlns:draw", "urn:oasis:names:tc:opendocument:xmlns:drawing:1.0");
    attr_set(content_root_el, "xmlns:svg", "urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0");
    attr_set(content_root_el, "xmlns:xlink", "http://www.w3.org/1999/xlink");
    attr_set(content_root_el, "office:version", "1.2");

    append_odt_automatic_styles(el_append(content_root_el, "office:automatic-styles"));

    XmlNode *body_el = el_append(content_root_el, "office:body");
    XmlNode *text_body = el_append(body_el, "office:text");
    if (root) walk_odt_block_children(&root->children, &ctx, text_body);
    html_doc_free(&doc);

    Str content_xml = STR_INIT, styles_xml = STR_INIT, meta_xml = STR_INIT, manifest_xml = STR_INIT;
    xml_save_and_free(&content_doc, &content_xml);
    build_odt_styles_xml(&styles_xml);
    build_odt_meta_xml(&meta_xml, title, author);
    build_odt_manifest_xml(&manifest_xml, &ctx);
    // "mimetype" must be the first entry and stored uncompressed.
    ZipEntries entries = {NULL, 0, 0};
    zip_entries_push(&entries, sv_from_cstr("mimetype"), sv_from_cstr("application/vnd.oasis.opendocument.text"), true);
    zip_entries_push(&entries, sv_from_cstr("META-INF/manifest.xml"), sv_of(&manifest_xml), false);
    zip_entries_push(&entries, sv_from_cstr("content.xml"), sv_of(&content_xml), false);
    zip_entries_push(&entries, sv_from_cstr("styles.xml"), sv_of(&styles_xml), false);
    zip_entries_push(&entries, sv_from_cstr("meta.xml"), sv_of(&meta_xml), false);
    for (size_t i = 0; i < ctx.images.len; i++)
        zip_entries_push(&entries, sv_of(&ctx.images.items[i].zip_name), sv_of(&ctx.images.items[i].bytes), true);
    Str archive = STR_INIT;
    zip_build_archive(entries.items, entries.len, &archive);
    zip_entries_free(&entries);
    str_free(&content_xml);
    str_free(&styles_xml);
    str_free(&meta_xml);
    str_free(&manifest_xml);
    for (size_t i = 0; i < ctx.images.len; i++) {
        str_free(&ctx.images.items[i].zip_name);
        str_free(&ctx.images.items[i].bytes);
    }
    array_free(&ctx.images);

    bool ok = true;
    FILE *f = fopen(out_path, "wb");
    if (!f) {
        str_set(error, sv_from_cstr("failed to write "));
        str_append_cstr(error, out_path);
        ok = false;
    } else {
        if (archive.len > 0) fwrite(archive.ptr, 1, archive.len, f);
        fclose(f);
    }
    str_free(&archive);
    return ok;
}
