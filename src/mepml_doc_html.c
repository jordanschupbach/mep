// HTML export (mepml_doc.h): mepml_to_html, the slideshow and its slides'
// fragments.

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/mem.h"
#include "base/str.h"
#include "embed/web/mepml.css.h"
#include "embed/web/mepml_slides.css.h"
#include "embed/web/mepml_slides.js.h"
#include "mepml_doc.h"
#include "mepml_doc_internal.h"

// ---------------------------------------------------------------------------
// HTML export

static void Esc(StrView s, Str *o) {
    for (size_t i = 0; i < s.len; i++) {
        switch (s.ptr[i]) {
            case '&': str_append_cstr(o, "&amp;"); break;
            case '<': str_append_cstr(o, "&lt;"); break;
            case '>': str_append_cstr(o, "&gt;"); break;
            case '"': str_append_cstr(o, "&quot;"); break;
            default: str_push(o, s.ptr[i]);
        }
    }
}
static void EscStr(const Str *s, Str *o) { Esc(str_view(s), o); }

static void Slug(StrView s, Str *out) {
    Str o = STR_INIT;
    for (size_t i = 0; i < s.len; i++) {
        const unsigned char c = (unsigned char)s.ptr[i];
        if (isalnum(c)) str_push(&o, (char)tolower(c));
        else if (o.len > 0 && o.ptr[o.len - 1] != '-') str_push(&o, '-');
    }
    while (o.len > 0 && o.ptr[o.len - 1] == '-') str_truncate(&o, o.len - 1);
    if (o.len == 0) str_append_cstr(out, "section");
    else str_append(out, str_view(&o));
    str_free(&o);
}

static void PlainText(const MepmlInlines *ins, Str *o) {
    for (size_t i = 0; i < ins->len; i++) {
        const MepmlInline *x = &ins->items[i];
        if (x->kind == MEPML_INLINE_TEXT || x->kind == MEPML_INLINE_VERBATIM || x->kind == MEPML_INLINE_MATH)
            str_append(o, str_view(&x->text));
        else if (x->kind != MEPML_INLINE_COMMENT && x->kind != MEPML_INLINE_FOOTNOTE)
            PlainText(&x->children, o);
    }
}

// --- std::filesystem's lexical path operations, as Href uses them (POSIX).

// `p` made absolute (the working directory before a relative one) and
// lexically normalised, into *out. False when the working directory
// cannot be read.
static bool AbsoluteNormal(StrView p, Str *out) {
    str_clear(out);
    if (!path_is_absolute(p)) {
        if (!fs_cwd(out)) return false;
        str_push(out, '/');  // (doubled separators fold in the normalisation)
    }
    str_append(out, p);
    path_lexically_normal(out);
    return true;
}

typedef struct PathElems {
    StrView *items;
    size_t len;
    size_t cap;
} PathElems;

// A normalised absolute path's elements as std::filesystem::path iterates
// them: "/", each name, and "" for a trailing separator.
static void Elements(StrView p, PathElems *out) {
    size_t i = 0;
    if (p.len && p.ptr[0] == '/') {
        *array_push_zeroed(out, 1) = sv_make(p.ptr, 1);
        while (i < p.len && p.ptr[i] == '/') i++;
    }
    while (i < p.len) {
        size_t j = i;
        while (j < p.len && p.ptr[j] != '/') j++;
        *array_push_zeroed(out, 1) = sv_make(p.ptr + i, j - i);
        if (j < p.len) {
            while (j < p.len && p.ptr[j] == '/') j++;
            if (j >= p.len) *array_push_zeroed(out, 1) = sv_make(p.ptr + p.len, 0);
        }
        i = j;
    }
}

// path::operator/= for one element (never absolute here).
static void AppendElement(Str *ret, StrView e) {
    if (ret->len && ret->ptr[ret->len - 1] != '/') str_push(ret, '/');
    str_append(ret, e);
}

// to.lexically_relative(from), both normalised absolute paths, into *out
// (empty when there is no relative path).
static void LexicallyRelative(StrView to, StrView from, Str *out) {
    PathElems a = {NULL, 0, 0}, b = {NULL, 0, 0};
    Elements(to, &a);
    Elements(from, &b);
    size_t i = 0;
    while (i < a.len && i < b.len && sv_eq(a.items[i], b.items[i])) i++;
    if (i == a.len && i == b.len) {
        str_append_cstr(out, ".");
    } else {
        int n = 0;
        for (size_t k = i; k < b.len; k++) {
            const StrView e = b.items[k];
            if (sv_eq_cstr(e, "..")) --n;
            else if (e.len && !sv_eq_cstr(e, ".")) ++n;
        }
        if (n == 0 && (i == a.len || a.items[i].len == 0)) {
            str_append_cstr(out, ".");
        } else if (n >= 0) {
            while (n--) AppendElement(out, SV_LIT(".."));
            for (; i < a.len; i++) AppendElement(out, a.items[i]);
        }
    }
    free(a.items);
    free(b.items);
}

static bool HasPrefix(StrView s, const char *lit) { return sv_starts_with(s, sv_from_cstr(lit)); }

typedef struct Footnote {
    int number;
    Str html;
} Footnote;

typedef struct HtmlWriter {
    const MepmlDocument *doc;
    const MepmlHtmlOptions *opts;
    Str out;
    struct {
        Footnote *items;
        size_t len;
        size_t cap;
    } footnotes;  // number, html
    bool in_slide;   // a <section class="slide"> is open
    int open_boxes;  // <div class="mbox">es open
    // Sets of tabs (\tabs) open, innermost last: each one's number in the
    // document (its radio buttons' name) and how many tabs it has had.
    MepmlIntPairs tab_sets;
    int tab_set_count;

    // What the document's style sheets change for a run of text, for the
    // export that reads this HTML's markup rather than its CSS -- LaTeX
    // (doc_export.c): a `mep-style` span round the run says its colour,
    // weight and slant where they differ from mep's built-in look. An
    // HTML page needs none of it (mepml_export_sheet_css).
    MepmlExportTextStyler *cascades;
    MepmlStyleChange block_change;  // ... for the block being written
} HtmlWriter;

static bool HasTag(const MepmlDocument *doc, const char *tag) {
    for (size_t i = 0; i < doc->export_tags.len; i++)
        if (sv_eq_cstr(str_view(&doc->export_tags.items[i]), tag)) return true;
    return false;
}

static void StartStyles(HtmlWriter *w) {
    const bool latex = HasTag(w->doc, "tex");
    if (latex && w->doc->sheets.len > 0) w->cascades = mepml_export_text_styler_new(w->doc);
}

static void WriterInit(HtmlWriter *w, const MepmlDocument *doc, const MepmlHtmlOptions *opts) {
    memset(w, 0, sizeof *w);
    w->doc = doc;
    w->opts = opts;
    mepml_style_change_init(&w->block_change);
    StartStyles(w);
}

static void ClearFootnotes(HtmlWriter *w) {
    for (size_t i = 0; i < w->footnotes.len; i++) str_free(&w->footnotes.items[i].html);
    w->footnotes.len = 0;
}

static void WriterFree(HtmlWriter *w) {
    str_free(&w->out);
    ClearFootnotes(w);
    free(w->footnotes.items);
    free(w->tab_sets.items);
    if (w->cascades) mepml_export_text_styler_free(w->cascades);
    str_free(&w->block_change.color);
}

static void SetBlockChange(HtmlWriter *w, const MepmlBlock *b) {
    str_free(&w->block_change.color);
    mepml_style_change_init(&w->block_change);
    mepml_export_text_styler_for_block(w->cascades, b, &w->block_change);
}

// A `file:` link's path as the page should name it. The document
// writes it relative to itself (opts.base_dir); an export written
// elsewhere (opts.out_dir, the build directory) gets the path from
// there instead, so build/README.html names ../help/mepml.org.
// Absolute paths, URLs and anchors are kept, and so is everything
// when either directory is unknown. Any #fragment or ?query stays.
static void Href(const HtmlWriter *w, StrView p, Str *o) {
    if (p.len == 0 || w->opts->base_dir.len == 0 || w->opts->out_dir.len == 0) {
        str_append(o, p);
        return;
    }
    if (p.ptr[0] == '#' || sv_find(p, SV_LIT("://"), 0) != SV_NPOS || HasPrefix(p, "data:") || HasPrefix(p, "mailto:")) {
        str_append(o, p);
        return;
    }
    const size_t cut = sv_find_any(p, "#?", 0);
    const StrView path = cut == SV_NPOS ? p : sv_make(p.ptr, cut);
    const StrView tail = cut == SV_NPOS ? sv_make(p.ptr + p.len, 0) : sv_tail(p, cut);
    if (path_is_absolute(path)) {
        str_append(o, p);
        return;
    }
    // (std::filesystem::absolute fails only when the working directory
    // cannot be read; then the path is kept.)
    Str from = STR_INIT, to = STR_INIT, base = STR_INIT, rel = STR_INIT;
    bool ok = AbsoluteNormal(w->opts->out_dir, &from);
    if (ok) {
        if (!path_is_absolute(w->opts->base_dir)) ok = fs_cwd(&base) && (str_push(&base, '/'), true);
        str_append(&base, w->opts->base_dir);
        str_set(&to, str_view(&base));
        str_push(&to, '/');
        str_append(&to, path);
        path_lexically_normal(&to);
    }
    if (ok) LexicallyRelative(str_view(&to), str_view(&from), &rel);
    if (!ok || rel.len == 0) {
        str_append(o, p);
    } else {
        str_append(o, str_view(&rel));
        str_append(o, tail);
    }
    str_free(&from);
    str_free(&to);
    str_free(&base);
    str_free(&rel);
}

// A picture's path. One the document names relative to itself, inside
// its own directory (assets/logo.png), is kept as written: the export
// copies the picture into its build directory at that same path
// (mepml_convert.h, CopyPictures), so the page finds it where it is
// written and still after a Post command copies the page beside the
// source. Anything else -- a path that climbs out of the document's
// directory, an absolute one, a URL -- goes through Href.
static void Src(const HtmlWriter *w, StrView p, Str *o) {
    if (p.len == 0 || p.ptr[0] == '/' || sv_find(p, SV_LIT("://"), 0) != SV_NPOS || HasPrefix(p, "data:")) {
        Href(w, p, o);
        return;
    }
    if (path_is_absolute(p)) {
        Href(w, p, o);
        return;
    }
    Str n = str_from(p);
    path_lexically_normal(&n);
    const StrView nv = str_view(&n);
    const bool climbs = nv.len == 0 || sv_eq_cstr(nv, ".") || sv_eq_cstr(nv, "..") || HasPrefix(nv, "../");
    str_free(&n);
    if (climbs) Href(w, p, o);
    else str_append(o, p);
}

static bool ChangeAny(const MepmlStyleChange *ch) { return ch->color.len > 0 || ch->bold >= 0 || ch->italic >= 0; }

static void Styled(StrView html, const MepmlStyleChange *ch, Str *o) {
    if (!ChangeAny(ch) || html.len == 0) {
        str_append(o, html);
        return;
    }
    str_append_cstr(o, "<span class=\"mep-style\"");
    if (ch->color.len) {
        str_append_cstr(o, " data-color=\"");
        str_append(o, str_view(&ch->color));
        str_append_cstr(o, "\"");
    }
    if (ch->bold >= 0) str_append_cstr(o, ch->bold ? " data-bold=\"1\"" : " data-bold=\"0\"");
    if (ch->italic >= 0) str_append_cstr(o, ch->italic ? " data-italic=\"1\"" : " data-italic=\"0\"");
    str_append_cstr(o, ">");
    str_append(o, html);
    str_append_cstr(o, "</span>");
}

static void EndBoxes(HtmlWriter *w) {
    for (; w->open_boxes > 0; --w->open_boxes) str_append_cstr(&w->out, "</div>\n");
    w->tab_sets.len = 0;
}
// Closes the boxes left open, then the open slide's section.
static void EndSlide(HtmlWriter *w) {
    EndBoxes(w);
    if (w->in_slide) str_append_cstr(&w->out, "</section>\n");
    w->in_slide = false;
}

static void Node(HtmlWriter *w, const MepmlInline *x, Str *o);

static void Inlines(HtmlWriter *w, const MepmlInlines *ins, Str *o) {
    for (size_t i = 0; i < ins->len; i++) Node(w, &ins->items[i], o);
}

static void Wrap(HtmlWriter *w, const char *tag, const MepmlInline *x, const char *cls, Str *o) {
    str_append_cstr(o, "<");
    str_append_cstr(o, tag);
    if (cls) {
        str_append_cstr(o, " class=\"");
        str_append_cstr(o, cls);
        str_append_cstr(o, "\"");
    }
    str_append_cstr(o, ">");
    Inlines(w, &x->children, o);
    str_append_cstr(o, "</");
    str_append_cstr(o, tag);
    str_append_cstr(o, ">");
}

// A \raw's text: as it is for HTML; for another format (LaTeX, when this
// HTML is on its way to a .tex) in a mep-raw element that step reads.
static void Raw(const HtmlWriter *w, StrView formats, StrView text, const char *tag, Str *o) {
    const MepmlDocument *doc = w->doc;
    bool html;
    if (doc->export_tags.len == 0) {
        const StrView h = SV_LIT("html");
        html = mepml_formats_match(formats, &h, 1);
    } else {
        StrView *tags = xmalloc(doc->export_tags.len * sizeof *tags);
        for (size_t i = 0; i < doc->export_tags.len; i++) tags[i] = str_view(&doc->export_tags.items[i]);
        html = mepml_formats_match(formats, tags, doc->export_tags.len) && HasTag(doc, "html");
        free(tags);
    }
    if (html) {
        str_append(o, text);
        return;
    }
    // In an attribute, where no step reads `\(...\)` as maths.
    str_append_cstr(o, "<");
    str_append_cstr(o, tag);
    str_append_cstr(o, " class=\"mep-raw\" data-format=\"");
    Esc(formats, o);
    str_append_cstr(o, "\" data-raw=\"");
    Esc(text, o);
    str_append_cstr(o, "\"></");
    str_append_cstr(o, tag);
    str_append_cstr(o, ">");
}

static void NodeHtml(HtmlWriter *w, const MepmlInline *x, Str *o) {
    switch (x->kind) {
        case MEPML_INLINE_TEXT: EscStr(&x->text, o); return;
        case MEPML_INLINE_BOLD: Wrap(w, "strong", x, NULL, o); return;
        case MEPML_INLINE_ITALIC: Wrap(w, "em", x, NULL, o); return;
        case MEPML_INLINE_UNDERLINE: Wrap(w, "u", x, NULL, o); return;
        case MEPML_INLINE_SUPERSCRIPT: Wrap(w, "sup", x, NULL, o); return;
        case MEPML_INLINE_SUBSCRIPT: Wrap(w, "sub", x, NULL, o); return;
        case MEPML_INLINE_SMALL: Wrap(w, "small", x, NULL, o); return;
        case MEPML_INLINE_BIG: Wrap(w, "span", x, "big", o); return;
        case MEPML_INLINE_MONO: Wrap(w, "span", x, "mono", o); return;
        case MEPML_INLINE_HIGHLIGHT: Wrap(w, "mark", x, NULL, o); return;
        case MEPML_INLINE_STRIKE: Wrap(w, "s", x, NULL, o); return;
        case MEPML_INLINE_INSERT: Wrap(w, "ins", x, NULL, o); return;
        case MEPML_INLINE_DELETE: Wrap(w, "del", x, NULL, o); return;
        case MEPML_INLINE_VERBATIM:
            str_append_cstr(o, "<code>");
            EscStr(&x->text, o);
            str_append_cstr(o, "</code>");
            return;
        case MEPML_INLINE_LINK: {
            // A `file:` link names a path beside the document: from
            // where the page is written (Href; a file:// URI is kept).
            Str target = STR_INIT;
            mepml_link_target(str_view(&x->arg), &target);
            if (HasPrefix(str_view(&x->arg), "file:")) {
                Str h = STR_INIT;
                Href(w, str_view(&target), &h);
                str_free(&target);
                target = h;
            }
            str_append_cstr(o, "<a href=\"");
            EscStr(&target, o);
            str_append_cstr(o, "\">");
            str_free(&target);
            Inlines(w, &x->children, o);
            str_append_cstr(o, "</a>");
            return;
        }
        case MEPML_INLINE_FONT:
            str_append_cstr(o, "<span style=\"font-family:");
            EscStr(&x->arg, o);
            str_append_cstr(o, "\">");
            Inlines(w, &x->children, o);
            str_append_cstr(o, "</span>");
            return;
        case MEPML_INLINE_FONT_SIZE:
            str_append_cstr(o, "<span style=\"font-size:");
            EscStr(&x->arg, o);
            str_append_cstr(o, "pt\">");
            Inlines(w, &x->children, o);
            str_append_cstr(o, "</span>");
            return;
        // (A name a style sheet selects: `.name` is the page's `.mep-name`.)
        case MEPML_INLINE_CLASS:
            if (!mepml_is_box_kind_name(str_view(&x->arg))) {
                Inlines(w, &x->children, o);
                return;
            }
            str_append_cstr(o, "<span class=\"mep-");
            EscStr(&x->arg, o);
            str_append_cstr(o, "\">");
            Inlines(w, &x->children, o);
            str_append_cstr(o, "</span>");
            return;
        case MEPML_INLINE_COLOR: {
            uint32_t rgb = 0;
            Str c = str_from(str_view(&x->arg));
            if (mepml_parse_color(str_view(&x->arg), &rgb)) {
                char buf[8];
                snprintf(buf, sizeof buf, "#%06x", rgb);
                str_set(&c, sv_from_cstr(buf));
            }
            str_append_cstr(o, "<span style=\"color:");
            EscStr(&c, o);
            str_append_cstr(o, "\">");
            str_free(&c);
            Inlines(w, &x->children, o);
            str_append_cstr(o, "</span>");
            return;
        }
        case MEPML_INLINE_FOOTNOTE: {
            Str html = STR_INIT;
            Inlines(w, &x->children, &html);
            Footnote *f = array_push_zeroed(&w->footnotes, 1);
            f->number = x->number;
            f->html = html;
            char n[16];
            snprintf(n, sizeof n, "%d", x->number);
            str_appendf(o, "<sup class=\"fnref\" id=\"fnref%s\"><a href=\"#fn%s\">%s</a></sup>", n, n, n);
            return;
        }
        case MEPML_INLINE_CITE:
        case MEPML_INLINE_CITEP: {
            Str raw = STR_INIT, label = STR_INIT;
            mepml_cite_label(w->doc, str_view(&x->text), x->kind == MEPML_INLINE_CITEP, &raw);
            Esc(str_view(&raw), &label);
            str_free(&raw);
            if (!mepml_document_citation(w->doc, str_view(&x->text))) {
                str_append_cstr(o, "<span class=\"cite-missing\">");
                str_append(o, str_view(&label));
                str_append_cstr(o, "</span>");
                str_free(&label);
                return;
            }
            // data-key/data-kind let an HTML import rebuild the \cite.
            str_append_cstr(o, "<a class=\"cite\" data-key=\"");
            EscStr(&x->text, o);
            str_append_cstr(o, "\" data-kind=\"");
            str_append_cstr(o, x->kind == MEPML_INLINE_CITEP ? "citep" : "cite");
            str_append_cstr(o, "\" href=\"#cite-");
            Str slug = STR_INIT;
            Slug(str_view(&x->text), &slug);
            EscStr(&slug, o);
            str_free(&slug);
            str_append_cstr(o, "\">");
            str_append(o, str_view(&label));
            str_append_cstr(o, "</a>");
            str_free(&label);
            return;
        }
        case MEPML_INLINE_MATH: {
            const bool display = sv_eq_cstr(str_view(&x->arg), "display");
            Str m = STR_INIT;
            str_append_cstr(&m, display ? "\\[" : "\\(");
            EscStr(&x->text, &m);
            str_append_cstr(&m, display ? "\\]" : "\\)");
            if (x->alt.len) {
                str_append_cstr(o, "<span class=\"math\" role=\"math\" aria-label=\"");
                EscStr(&x->alt, o);
                str_append_cstr(o, "\">");
                str_append(o, str_view(&m));
                str_append_cstr(o, "</span>");
            } else {
                str_append(o, str_view(&m));
            }
            str_free(&m);
            return;
        }
        case MEPML_INLINE_COMMENT: return;
        case MEPML_INLINE_RAW: Raw(w, str_view(&x->arg), str_view(&x->text), "span", o); return;
        case MEPML_INLINE_COMMAND: {  // no \define: as written
            Str t = STR_INIT;
            str_push(&t, '\\');
            str_append(&t, str_view(&x->arg));
            str_push(&t, '(');
            str_append(&t, str_view(&x->text));
            str_push(&t, ')');
            EscStr(&t, o);
            str_free(&t);
            return;
        }
    }
}

static void Node(HtmlWriter *w, const MepmlInline *x, Str *o) {
    if (!w->cascades || x->kind == MEPML_INLINE_TEXT || x->kind == MEPML_INLINE_MATH || x->kind == MEPML_INLINE_RAW ||
        x->kind == MEPML_INLINE_COMMENT || x->kind == MEPML_INLINE_FOOTNOTE) {
        NodeHtml(w, x, o);
        return;
    }
    MepmlStyleChange mine;
    mepml_style_change_init(&mine);
    mepml_export_text_styler_enter(w->cascades, x, &mine);
    Str html = STR_INIT;
    NodeHtml(w, x, &html);
    mepml_export_text_styler_leave(w->cascades);
    // (Inside the element's own tag, so the tag still means what it did.)
    const StrView h = str_view(&html);
    const size_t open = sv_find_char(h, '>', 0);
    size_t close = SV_NPOS;
    for (size_t i = h.len; i >= 2; i--)
        if (h.ptr[i - 2] == '<' && h.ptr[i - 1] == '/') {
            close = i - 2;
            break;
        }
    if (h.len && h.ptr[0] == '<' && open != SV_NPOS && close != SV_NPOS && close > open) {
        str_append(o, sv_make(h.ptr, open + 1));
        Styled(sv_make(h.ptr + open + 1, close - open - 1), &mine, o);
        str_append(o, sv_tail(h, close));
    } else {
        str_append(o, h);
    }
    str_free(&html);
    str_free(&mine.color);
}

// A paragraph of nothing but \raw text: no <p> around it.
static bool OnlyRaw(const MepmlInlines *ins) {
    bool any = false;
    for (size_t i = 0; i < ins->len; i++) {
        const MepmlInline *x = &ins->items[i];
        if (x->kind == MEPML_INLINE_RAW) any = true;
        else if (x->kind != MEPML_INLINE_TEXT || mepml__trim(str_view(&x->text)).len != 0) return false;
    }
    return any;
}

// A picture's alt attribute: its \alttext; none when the block has
// none (a reader then knows it is not described), and for an empty one
// -- `\alttext()`, a picture that only decorates -- alt="" and the
// role that keeps it out of what is read.
static void ImgAlt(const MepmlBlock *b, Str *o) {
    if (b->alt_line < 0 && b->alt.len == 0) return;
    if (b->alt.len == 0) {
        str_append_cstr(o, " alt=\"\" role=\"presentation\"");
        return;
    }
    str_append_cstr(o, " alt=\"");
    EscStr(&b->alt, o);
    str_append_cstr(o, "\"");
}

// A figure that plays: a <video> with the browser's own controls, its
// \alttext as its accessible name (an empty one hides it from readers,
// as for a picture), and no autoplay -- the reader starts it.
static void VideoTag(const HtmlWriter *w, StrView path, const MepmlBlock *b, Str *o) {
    str_append_cstr(o, "<video controls preload=\"metadata\" src=\"");
    Str src = STR_INIT;
    Src(w, path, &src);
    EscStr(&src, o);
    str_free(&src);
    str_append_cstr(o, "\"");
    if (b->alt_line >= 0 || b->alt.len) {
        if (b->alt.len == 0) {
            str_append_cstr(o, " aria-hidden=\"true\"");
        } else {
            str_append_cstr(o, " aria-label=\"");
            EscStr(&b->alt, o);
            str_append_cstr(o, "\"");
        }
    }
    str_append_cstr(o, "></video>");
}

static void ImgTag(const HtmlWriter *w, StrView path, const MepmlBlock *b, Str *o) {
    str_append_cstr(o, "<img src=\"");
    Str src = STR_INIT;
    Src(w, path, &src);
    EscStr(&src, o);
    str_free(&src);
    str_append_cstr(o, "\"");
    ImgAlt(b, o);
    str_append_cstr(o, ">");
}

static void Caption(HtmlWriter *w, const MepmlBlock *b, Str *o) {
    if (b->caption_inlines.len == 0) return;
    Inlines(w, &b->caption_inlines, o);
}

// `<tag>label: caption</tag>`, the figures' and tables' caption.
static void LabelledCaption(HtmlWriter *w, const char *open, const char *close, StrView label, const MepmlBlock *b, Str *o) {
    str_append_cstr(o, open);
    Esc(label, o);
    str_append_cstr(o, ": ");
    Caption(w, b, o);
    str_append_cstr(o, close);
}

static void ListClose(const MepmlIntPair *top, Str *o) { str_append_cstr(o, top->second ? "</li></ol>" : "</li></ul>"); }

static void Block_(HtmlWriter *w, const MepmlBlock *b, StrView label) {
    const MepmlDocument *doc = w->doc;
    Str *out = &w->out;
    if (w->cascades) SetBlockChange(w, b);
    switch (b->kind) {
        case MEPML_BLOCK_PARAGRAPH:
            if (OnlyRaw(&b->inlines)) {
                Inlines(w, &b->inlines, out);
                str_append_cstr(out, "\n");
            } else {
                Str in = STR_INIT;
                Inlines(w, &b->inlines, &in);
                str_append_cstr(out, "<p>");
                Styled(str_view(&in), &w->block_change, out);
                str_append_cstr(out, "</p>\n");
                str_free(&in);
            }
            break;
        case MEPML_BLOCK_DEFINE: break;  // expanded away before an export
        case MEPML_BLOCK_RAW:
            Raw(w, str_view(&b->lang), str_view(&b->code), "div", out);
            str_append_cstr(out, "\n");
            break;
        case MEPML_BLOCK_COMMAND:
            str_append_cstr(out, "<p>");
            EscStr(&b->text, out);
            str_append_cstr(out, "</p>\n");
            break;
        case MEPML_BLOCK_HEADING: {
            const int lvl = 6 < b->level + 0 ? 6 : b->level + 0;
            Str t = STR_INIT, in = STR_INIT;
            PlainText(&b->inlines, &t);
            str_appendf(out, "<h%d id=\"", lvl);
            Slug(str_view(&t), out);
            str_append_cstr(out, "\">");
            Inlines(w, &b->inlines, &in);
            Styled(str_view(&in), &w->block_change, out);
            str_appendf(out, "</h%d>\n", lvl);
            str_free(&t);
            str_free(&in);
            break;
        }
        case MEPML_BLOCK_COMMENT:
        case MEPML_BLOCK_CALLOUT:  // (a comment: the author's own note, in no export)
        case MEPML_BLOCK_META:
        case MEPML_BLOCK_IMPORT:
        case MEPML_BLOCK_CITATION: break;
        case MEPML_BLOCK_MATH_BLOCK: {
            str_append_cstr(out, "<div class=\"math-display\"");
            if (b->alt.len) {
                str_append_cstr(out, " role=\"math\" aria-label=\"");
                EscStr(&b->alt, out);
                str_append_cstr(out, "\"");
            }
            str_append_cstr(out, ">\\[");
            EscStr(&b->code, out);
            str_append_cstr(out, "\\]");
            if (b->caption_inlines.len) {
                str_append_cstr(out, "<div class=\"caption\">");
                Caption(w, b, out);
                str_append_cstr(out, "</div>");
            }
            str_append_cstr(out, "</div>\n");
            break;
        }
        case MEPML_BLOCK_CODE: {
            bool show_code = true, show_results = true;
            mepml_code_exports(doc, b, &show_code, &show_results, SV_LIT("both"));
            // (Only for HTML itself: the Beamer deck is made from this
            // markup too, and takes the run's picture instead.)
            const bool html_out = doc->export_tags.len == 0 || HasTag(doc, "html");
            if (show_results && html_out && mepml__is_web_page(b)) {
                // A web page (```{html, results=web}): the page itself,
                // live, rather than the picture a run left behind.
                if (show_code) {
                    str_append_cstr(out, "<figure class=\"code\"><figcaption class=\"lang\">html</figcaption><pre><code class=\"language-html\">");
                    EscStr(&b->code, out);
                    str_append_cstr(out, "</code></pre></figure>\n");
                }
                str_append_cstr(out, "<figure class=\"web\"><iframe class=\"web-page\" srcdoc=\"");
                EscStr(&b->code, out);
                str_appendf(out, "\" style=\"width:100%%;height:%dpx;border:0;background:#fff\"></iframe>", mepml__web_page_height(b));
                if (b->caption_inlines.len) LabelledCaption(w, "<figcaption>", "</figcaption>", label, b, out);
                str_append_cstr(out, "</figure>\n");
                break;
            }
            Str fig = STR_INIT;
            if (show_code) {
                if (b->lang.len) {
                    str_append_cstr(&fig, "<figcaption class=\"lang\">");
                    EscStr(&b->lang, &fig);
                    str_append_cstr(&fig, "</figcaption>");
                }
                str_append_cstr(&fig, "<pre><code class=\"language-");
                EscStr(&b->lang, &fig);
                str_append_cstr(&fig, "\">");
                EscStr(&b->code, &fig);
                str_append_cstr(&fig, "</code></pre>");
            }
            if (b->result_line_start >= 0 && show_results) {
                // Text output as one block; figure lines as images.
                Str r = STR_INIT;
                bool any = false;
                for (size_t i = 0; i < b->result_lines.len; i++) {
                    const StrView line = str_view(&b->result_lines.items[i]);
                    Str img = STR_INIT;
                    const bool is_img = b->result_format.len == 0 && mepml_result_image_path(line, &img, NULL);
                    str_free(&img);
                    if (is_img) continue;
                    if (any) str_push(&r, '\n');
                    str_append(&r, line);
                    any = true;
                }
                // HTML the block produced is the page's own markup;
                // Markdown, the blocks that follow it.
                if (sv_eq_cstr(str_view(&b->result_format), "markdown")) any = false;
                if (any && sv_eq_cstr(str_view(&b->result_format), "html")) {
                    str_append_cstr(&fig, "<div class=\"results results-html\">\n");
                    mepml_html_result_fragment(str_view(&r), &fig);
                    str_append_cstr(&fig, "\n</div>");
                } else if (any) {
                    str_append_cstr(&fig, "<pre class=\"results\">");
                    EscStr(&r, &fig);
                    str_append_cstr(&fig, "</pre>");
                }
                str_free(&r);
            }
            if (fig.len) {
                str_append_cstr(out, "<figure class=\"code\">");
                str_append(out, str_view(&fig));
                str_append_cstr(out, "</figure>\n");
            }
            if (b->result_images.len && show_results) {
                // One figure for all of the block's plots, under one caption.
                // (The class tells mep's importer they are the block's results.)
                str_append_cstr(out, "<figure class=\"result-images\">");
                for (size_t i = 0; i < b->result_images.len; i++) {
                    const StrView img = str_view(&b->result_images.items[i].text);
                    if (mepml_is_video_path(img)) VideoTag(w, img, b, out);
                    else ImgTag(w, img, b, out);
                }
                if (b->caption_inlines.len) LabelledCaption(w, "<figcaption>", "</figcaption>", label, b, out);
                str_append_cstr(out, "</figure>\n");
            } else if (b->caption_inlines.len && fig.len) {
                str_append_cstr(out, "<p class=\"caption\">");
                Caption(w, b, out);
                str_append_cstr(out, "</p>\n");
            }
            str_free(&fig);
            break;
        }
        case MEPML_BLOCK_IMAGE:
        case MEPML_BLOCK_VIDEO: {
            str_append_cstr(out, "<figure>");
            if (b->kind == MEPML_BLOCK_VIDEO) VideoTag(w, str_view(&b->value), b, out);
            else ImgTag(w, str_view(&b->value), b, out);
            if (b->caption_inlines.len) LabelledCaption(w, "<figcaption>", "</figcaption>", label, b, out);
            str_append_cstr(out, "</figure>\n");
            break;
        }
        case MEPML_BLOCK_SVG:
        case MEPML_BLOCK_HTML: {
            // The markup as it is -- for HTML; an export on its way
            // through HTML to another format drops it (Raw), and keeps
            // the caption.
            Str markup = STR_INIT;
            Raw(w, SV_LIT("html"), str_view(&b->code), "div", &markup);
            // An SVG's \alttext is the picture's name for a reader who
            // cannot see it (an empty one: decoration); HTML's describes it.
            Str aria = STR_INIT;
            if (b->alt_line >= 0 && b->kind == MEPML_BLOCK_SVG) {
                if (b->alt.len == 0) {
                    str_append_cstr(&aria, " aria-hidden=\"true\"");
                } else {
                    str_append_cstr(&aria, " role=\"img\" aria-label=\"");
                    EscStr(&b->alt, &aria);
                    str_append_cstr(&aria, "\"");
                }
            } else if (b->alt.len) {
                str_append_cstr(&aria, " aria-description=\"");
                EscStr(&b->alt, &aria);
                str_append_cstr(&aria, "\"");
            }
            // (The wrapper's class is how an import finds the markup again.)
            const char *cls = b->kind == MEPML_BLOCK_SVG ? "mepml-svg" : "mepml-html";
            Str inner = STR_INIT;
            str_append_cstr(&inner, "<div class=\"");
            str_append_cstr(&inner, cls);
            str_append_cstr(&inner, "\"");
            str_append(&inner, str_view(&aria));
            str_append_cstr(&inner, ">\n");
            str_append(&inner, str_view(&markup));
            str_append_cstr(&inner, "\n</div>");
            if (b->caption_inlines.len == 0) {
                str_append(out, str_view(&inner));
                str_append_cstr(out, "\n");
            } else {
                str_append_cstr(out, "<figure>");
                str_append(out, str_view(&inner));
                LabelledCaption(w, "<figcaption>", "</figcaption></figure>\n", label, b, out);
            }
            str_free(&inner);
            str_free(&aria);
            str_free(&markup);
            break;
        }
        case MEPML_BLOCK_TABLE: {
            // The wrapper scrolls a table wider than the text column
            // instead of letting it spill past the margin.
            // (Its \alttext says what the table shows to a reader who
            // cannot see it: the table's description.)
            str_append_cstr(out, "<div class=\"table-wrap\"><table");
            if (b->alt.len) {
                str_append_cstr(out, " aria-description=\"");
                EscStr(&b->alt, out);
                str_append_cstr(out, "\"");
            }
            str_append_cstr(out, ">");
            if (b->caption_inlines.len) LabelledCaption(w, "<caption>", "</caption>", label, b, out);
            for (size_t r = 0; r < b->rows.len; ++r) {
                const bool head = (int)r < b->header_rows;
                str_append_cstr(out, "<tr>");
                const MepmlTableRow *row = &b->rows.items[r];
                for (size_t c = 0; c < row->len; ++c) {
                    const char *al = "";
                    if (c < b->aligns.len) {
                        const MepmlAlign a = b->aligns.items[c];
                        al = a == MEPML_ALIGN_CENTER  ? " style=\"text-align:center\""
                             : a == MEPML_ALIGN_RIGHT ? " style=\"text-align:right\""
                             : a == MEPML_ALIGN_LEFT  ? " style=\"text-align:left\""
                                                      : "";
                    }
                    const char *tag = head ? "th scope=\"col\"" : "td";
                    const MepmlTableCell *cell = &row->items[c];
                    str_append_cstr(out, "<");
                    str_append_cstr(out, tag);
                    str_append_cstr(out, al);
                    str_append_cstr(out, ">");
                    if (cell->image.len == 0) {
                        Inlines(w, &cell->content, out);
                    } else {
                        str_append_cstr(out, "<img src=\"");
                        Str src = STR_INIT;
                        Src(w, str_view(&cell->image), &src);
                        EscStr(&src, out);
                        str_free(&src);
                        str_append_cstr(out, "\" alt=\"\">");
                    }
                    str_append_cstr(out, head ? "</th>" : "</td>");
                }
                str_append_cstr(out, "</tr>");
            }
            str_append_cstr(out, "</table></div>\n");
            break;
        }
        case MEPML_BLOCK_LIST: {
            // Nesting by indent.
            MepmlIntPairs stack = {NULL, 0, 0};  // indent, ordered
            for (size_t k = 0; k < b->items.len; k++) {
                const MepmlListItem *it = &b->items.items[k];
                while (stack.len && it->indent < array_last(&stack).first) {
                    ListClose(&array_last(&stack), out);
                    stack.len--;
                }
                // Same depth but switching between bullets and numbers
                // starts a new list rather than continuing this one.
                if (stack.len && it->indent == array_last(&stack).first && (int)it->ordered != array_last(&stack).second) {
                    ListClose(&array_last(&stack), out);
                    stack.len--;
                }
                if (stack.len == 0 || it->indent > array_last(&stack).first) {
                    const MepmlIntPair p = {it->indent, it->ordered ? 1 : 0};
                    array_push(&stack, p);
                    if (it->ordered) {
                        str_append_cstr(out, "<ol");
                        if (it->number != 1) str_appendf(out, " start=\"%d\"", it->number);
                        str_append_cstr(out, "><li>");
                    } else {
                        str_append_cstr(out, "<ul><li>");
                    }
                } else {
                    str_append_cstr(out, "</li><li>");
                }
                if (it->checkbox >= 0) {
                    str_append_cstr(out, "<input type=\"checkbox\" disabled");
                    if (it->checkbox) str_append_cstr(out, " checked");
                    str_append_cstr(out, "> ");
                }
                Inlines(w, &it->content, out);
            }
            while (stack.len) {
                ListClose(&array_last(&stack), out);
                stack.len--;
            }
            free(stack.items);
            str_append_cstr(out, "\n");
            break;
        }
        case MEPML_BLOCK_RULE: str_append_cstr(out, "<hr>\n"); break;
        case MEPML_BLOCK_BIBLIOGRAPHY: {
            str_append_cstr(out, "<section class=\"bibliography\"><h2>References</h2><ol>");
            for (size_t k = 0; k < doc->cite_order.len; k++) {
                const StrView key = str_view(&doc->cite_order.items[k]);
                // (A key every parse has a citation for; HEAD's map::at
                // threw on one without -- here it is skipped.)
                const MepmlCitation *cit = mepml_document_citation(doc, key);
                if (!cit) continue;
                MepmlBibEntryParts e = {STR_INIT, STR_INIT, STR_INIT};
                mepml_bib_entry(cit, &e);
                str_append_cstr(out, "<li id=\"cite-");
                Str slug = STR_INIT;
                Slug(key, &slug);
                EscStr(&slug, out);
                str_free(&slug);
                str_append_cstr(out, "\"");
                // The entry's fields ride along as data-bib-* attributes,
                // so an HTML import gets the \citation back.
                str_append_cstr(out, " data-key=\"");
                Esc(key, out);
                str_append_cstr(out, "\"");
                for (size_t f = 0; f < cit->field_order.len; f++) {
                    const StrView name = str_view(&cit->field_order.items[f]);
                    const Str *value = mepml_fields_get(&cit->fields, name);  // (HEAD: map::at)
                    str_append_cstr(out, " data-bib-");
                    Esc(name, out);
                    str_append_cstr(out, "=\"");
                    if (value) EscStr(value, out);
                    str_append_cstr(out, "\"");
                }
                str_append_cstr(out, ">");
                EscStr(&e.lead, out);
                if (e.title.len) {
                    str_append_cstr(out, "<em>");
                    EscStr(&e.title, out);
                    str_append_cstr(out, "</em>");
                }
                EscStr(&e.rest, out);
                str_append_cstr(out, "</li>");
                mepml_bib_entry_parts_free(&e);
            }
            str_append_cstr(out, "</ol></section>\n");
            break;
        }
        case MEPML_BLOCK_TABLE_OF_CONTENTS: {
            str_append_cstr(out, "<nav class=\"toc\"><h2>Contents</h2><ul>");
            for (size_t k = 0; k < doc->blocks.len; k++) {
                const MepmlBlock *h = &doc->blocks.items[k];
                if (h->kind != MEPML_BLOCK_HEADING) continue;
                Str t = STR_INIT;
                PlainText(&h->inlines, &t);
                str_appendf(out, "<li class=\"toc-%d\"><a href=\"#", h->level);
                Slug(str_view(&t), out);
                str_append_cstr(out, "\">");
                Inlines(w, &h->inlines, out);
                str_append_cstr(out, "</a></li>");
                str_free(&t);
            }
            str_append_cstr(out, "</ul></nav>\n");
            break;
        }
        case MEPML_BLOCK_ABSTRACT: {
            // (ExportHtmlToLatex turns this section into \begin{abstract}.)
            str_append_cstr(out, "<section class=\"abstract\"><p class=\"abstract-title\">Abstract</p>");
            MepmlInlinesList paras = {NULL, 0, 0};
            mepml_abstract_paragraphs(b, &paras);
            for (size_t k = 0; k < paras.len; k++) {
                str_append_cstr(out, "<p>");
                Inlines(w, &paras.items[k], out);
                str_append_cstr(out, "</p>");
            }
            mepml_inlines_list_free(&paras);
            str_append_cstr(out, "</section>\n");
            break;
        }
        case MEPML_BLOCK_SLIDE_BEGIN:
            // A slide left open ends where the next one starts.
            EndSlide(w);
            str_appendf(out, "<section class=\"slide\" id=\"slide-%d\">\n", b->level);
            w->in_slide = true;
            break;
        case MEPML_BLOCK_SLIDE_END: EndSlide(w); break;
        case MEPML_BLOCK_BOX_BEGIN: {
            // (ExportHtmlToLatex makes this a tcolorbox; data-kind lets
            // an HTML import rebuild the box.)
            str_append_cstr(out, "<div class=\"mbox mbox-");
            EscStr(&b->keyword, out);
            str_append_cstr(out, "\" data-kind=\"");
            EscStr(&b->keyword, out);
            str_append_cstr(out, "\"");
            if (w->cascades) {
                // (For LaTeX, which draws the box from these.)
                MepmlBoxLook look = {STR_INIT, STR_INIT, STR_INIT, STR_INIT};
                mepml_export_box_look(doc, str_view(&b->keyword), &look);
                // (The colours are always "#rrggbb": substr(1) drops the '#'.)
                str_append_cstr(out, " data-color=\"");
                if (look.color.len) str_append(out, sv_tail(str_view(&look.color), 1));
                str_append_cstr(out, "\" data-tint=\"");
                if (look.tint.len) str_append(out, sv_tail(str_view(&look.tint), 1));
                str_append_cstr(out, "\" data-end=\"");
                EscStr(&look.end, out);
                str_append_cstr(out, "\"");
                mepml_box_look_free(&look);
            }
            str_append_cstr(out, ">");
            {
                MepmlBoxLook look = {STR_INIT, STR_INIT, STR_INIT, STR_INIT};
                mepml_export_box_look(doc, str_view(&b->keyword), &look);
                str_append_cstr(out, "<p class=\"mbox-title\"><span class=\"mbox-label\">");
                EscStr(&look.label, out);
                str_append_cstr(out, "</span>");
                mepml_box_look_free(&look);
            }
            if (b->caption_inlines.len) {
                str_append_cstr(out, " <span class=\"mbox-name\">");
                Inlines(w, &b->caption_inlines, out);
                str_append_cstr(out, "</span>");
            }
            str_append_cstr(out, "</p>\n");
            if (b->inlines.len) {
                str_append_cstr(out, "<p>");
                Inlines(w, &b->inlines, out);
                str_append_cstr(out, "</p>\n");
            }
            if (b->box_closed) str_append_cstr(out, "</div>\n");
            else ++w->open_boxes;
            break;
        }
        case MEPML_BLOCK_LAYOUT_BEGIN: {
            // (ExportHtmlToLatex makes these Beamer columns, or
            // minipages in an article; data-width is a column's own.)
            const StrView kw = str_view(&b->keyword);
            int pct = 0;
            if (sv_eq_cstr(kw, "tabs")) {
                // A tab strip that needs no script: each tab is a radio
                // button, its label the tab and the panel after it shown
                // while it is checked (BoxCss). The first starts checked.
                const MepmlIntPair p = {++w->tab_set_count, 0};
                array_push(&w->tab_sets, p);
                str_append_cstr(out, "<div class=\"mtabs\">\n");
            } else if (sv_eq_cstr(kw, "tab")) {
                const int set = w->tab_sets.len == 0 ? ++w->tab_set_count : array_last(&w->tab_sets).first;
                const int k = w->tab_sets.len == 0 ? 1 : ++array_last(&w->tab_sets).second;
                char id[64];
                snprintf(id, sizeof id, "mtabs-%d-%d", set, k);
                str_appendf(out, "<input type=\"radio\" class=\"mtab-radio\" name=\"mtabs-%d\" id=\"%s\"%s><label class=\"mtab-label\" for=\"%s\">",
                            set, id, k == 1 ? " checked" : "", id);
                Inlines(w, &b->caption_inlines, out);
                str_append_cstr(out, "</label>\n");
                str_append_cstr(out, "<div class=\"mtab\" data-title=\"");
                EscStr(&b->caption, out);
                str_append_cstr(out, "\">\n");
            } else if (sv_eq_cstr(kw, "columns")) {
                str_append_cstr(out, "<div class=\"mcols\">\n");
            } else if ((pct = mepml_column_percent(b)) != 0) {
                str_appendf(out, "<div class=\"mcol\" data-width=\"%d\" style=\"flex: 0 0 calc(%d%% - 0.75em)\">\n", pct, pct);
            } else {
                str_append_cstr(out, "<div class=\"mcol\">\n");
            }
            ++w->open_boxes;
            break;
        }
        case MEPML_BLOCK_BOX_END:
        case MEPML_BLOCK_LAYOUT_END:
            if (w->open_boxes > 0) {
                str_append_cstr(out, "</div>\n");
                --w->open_boxes;
                if (b->kind == MEPML_BLOCK_LAYOUT_END && sv_eq_cstr(str_view(&b->keyword), "tabs") && w->tab_sets.len)
                    w->tab_sets.len--;
            }
            break;
    }
}

// The boxes' look (\definition and its kin), each kind in its accent:
// a rule down the left, the accent faintly behind the content, and the
// kind's label in small capitals before the title. A proof is set plainer
// and ends with a tombstone.
static void BoxCss(Str *css) {
    str_append_cstr(css,
        ".mbox { --c: #2c7fb8; border-left: 4px solid var(--c); background: color-mix(in srgb, var(--c) 8%, var(--bg)); "
        "border-radius: 4px; padding: .6em 1.1em .7em; margin: 1.2em 0; }\n"
        ".mbox > :last-child { margin-bottom: 0; }\n"
        ".mbox .mbox { margin: .8em 0; }\n"
        ".mbox-title { margin: 0 0 .4em; line-height: 1.35; }\n"
        ".mbox-label { font: 700 .74em system-ui, -apple-system, 'Segoe UI', Roboto, sans-serif; letter-spacing: .08em; "
        "text-transform: uppercase; color: var(--c); }\n"
        ".mbox-name { font-weight: 600; margin-left: .3em; }\n"
        ".mbox-proof { background: none; border-left-color: var(--rule); }\n"
        ".mbox-proof::after { content: \"\\220E\"; display: block; text-align: right; line-height: 1; margin-top: .2em; }\n"
        "@media print { .mbox { break-inside: avoid; -webkit-print-color-adjust: exact; print-color-adjust: exact; } }\n");
    size_t n = 0;
    const MepmlBoxKind *kinds = mepml_box_kinds(&n);
    for (size_t i = 0; i < n; i++) {
        str_append_cstr(css, ".mbox-");
        str_append_cstr(css, kinds[i].name);
        str_append_cstr(css, " { --c: ");
        str_append_cstr(css, kinds[i].color);
        str_append_cstr(css, "; }\n");
    }
    // The proof's own rule stays grey.
    str_append_cstr(css, ".mbox-proof { --c: var(--muted); }\n");
    // Columns (\\columns): side by side, sharing the width equally unless
    // a column names its own; one under another on a narrow screen.
    str_append_cstr(css, ".mcols { display: flex; gap: 1.5em; align-items: flex-start; margin: .6em 0; }\n"
           ".mcol { flex: 1 1 0; min-width: 0; }\n"
           ".mcol > :first-child { margin-top: 0; }\n"
           ".mcol img, .mcol svg { max-width: 100%; height: auto; }\n"
           "@media screen and (max-width: 640px) { body:not(.slides) .mcols { display: block; } }\n");
    // Tabs (\tabs): a strip of labels over the checked tab's panel. The
    // labels and panels are siblings in source order (label, panel, label
    // ...), so the strip is made by ordering: every label first, then the
    // panels, of which only the one after the checked radio is shown.
    // Printed, every panel is shown under its own title.
    str_append_cstr(css, ".mtabs { position: relative; display: flex; flex-wrap: wrap; margin: 1.2em 0; border: 1px solid var(--rule); border-radius: 6px; "
           "overflow: hidden; }\n"
           ".mtab-radio { position: absolute; opacity: 0; pointer-events: none; }\n"
           ".mtab-label { order: 0; cursor: pointer; padding: .45em 1.1em; font: 600 .85em system-ui, -apple-system, 'Segoe UI', "
           "Roboto, sans-serif; color: var(--muted); background: var(--pre-bg); border-bottom: 1px solid var(--rule); "
           "border-right: 1px solid var(--rule); user-select: none; }\n"
           ".mtab-label:hover { color: var(--fg); }\n"
           // The checked label is underlined in the link colour rather than
           // marked by colour alone: a viewer that recolours the page to
           // its own theme (mep's HTML pane) still shows which tab is open.
           ".mtab-radio:checked + .mtab-label { color: var(--fg); background: var(--bg); border-bottom-color: var(--bg); "
           "text-decoration: underline 2px var(--link); text-underline-offset: .45em; }\n"
           ".mtab-radio:focus-visible + .mtab-label { outline: 2px solid var(--link); outline-offset: -2px; }\n"
           ".mtabs::after { content: \"\"; order: 0; flex: 1 1 0; background: var(--pre-bg); border-bottom: 1px solid var(--rule); }\n"
           ".mtab { order: 1; flex: 0 0 100%; min-width: 0; box-sizing: border-box; padding: .4em 1em .6em; display: none; }\n"
           ".mtab-radio:checked + .mtab-label + .mtab { display: block; }\n"
           ".mtab > :first-child { margin-top: .4em; }\n"
           ".mtab > :last-child { margin-bottom: .2em; }\n"
           ".mtab img, .mtab svg { max-width: 100%; height: auto; }\n"
           "@media print { .mtabs { display: block; border: 0; } .mtab-label { display: block; background: none; border: 0; "
           "text-decoration: none; padding: .6em 0 0; color: var(--fg); } .mtab { display: block !important; padding: 0; } "
           ".mtabs::after { display: none; } }\n");
}

// The standalone page's default look: a readable serif column that nothing
// may widen (images scale down, wide tables and display math scroll inside
// it), a light theme (whatever the reader's system prefers -- a document
// reads like paper) with a dark one only on request (<html
// data-theme="dark">), and print rules. Colours are custom properties so a
// user stylesheet can retheme it by overriding :root.
// Never name the results-html class here: mepml_import_html.c finds code
// results by that text in the page (HtmlResultSources).
static const char *const kCss = kEmbed_web_mepml_css;

// ` lang="en-GB"` for the page's <html>, "" for a document that names no language.
static void HtmlLangAttr(const MepmlDocument *doc, Str *o) {
    Str lang = STR_INIT;
    mepml_document_language(doc, &lang);
    if (lang.len) {
        str_append_cstr(o, " lang=\"");
        str_append(o, str_view(&lang));
        str_append_cstr(o, "\"");
    }
    str_free(&lang);
}

// MepmlHtmlOptions::source_lines: gives the first element `b` wrote (the
// markup from `from` on) ` data-line="N"`, plus ` data-line-end="M"` when
// the block spans several lines, both 1-based. A block from an \import is
// left alone: its lines are the imported file's.
static void TagSourceLines(Str *out, size_t from, const MepmlBlock *b) {
    if (b->origin.len || b->line_start < 0) return;
    for (size_t i = sv_find_char(str_view(out), '<', from); i != SV_NPOS; i = sv_find_char(str_view(out), '<', i + 1)) {
        if (i + 1 >= out->len || !isalpha((unsigned char)out->ptr[i + 1])) continue;
        size_t end = i + 1;
        while (end < out->len && (isalnum((unsigned char)out->ptr[end]) || out->ptr[end] == '-')) ++end;
        Str attr = STR_INIT;
        str_appendf(&attr, " data-line=\"%d\"", b->line_start + 1);
        if (b->line_end > b->line_start) str_appendf(&attr, " data-line-end=\"%d\"", b->line_end + 1);
        str_insert(out, end, str_view(&attr));
        str_free(&attr);
        return;
    }
}

static const char kMathJax[] =
    "<script>MathJax = { tex: { inlineMath: [['\\\\(', '\\\\)']] } };</script>\n"
    "<script async src=\"https://cdn.jsdelivr.net/npm/mathjax@4/tex-chtml.js\"></script>\n";

// The page's head up to and including <title>...</title>.
static void PageHead(const MepmlDocument *doc, StrView title, Str *html) {
    str_append_cstr(html, "<!DOCTYPE html>\n<html");
    HtmlLangAttr(doc, html);
    str_append_cstr(html, ">\n<head>\n<meta charset=\"utf-8\">\n<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n<title>");
    Esc(title, html);
    str_append_cstr(html, "</title>\n");
}

void mepml_to_html(const MepmlDocument *doc, const MepmlHtmlOptions *opts, Str *result) {
    HtmlWriter w;
    WriterInit(&w, doc, opts);
    StrList labels = STRLIST_INIT;
    mepml_block_labels(doc, &labels);
    MepmlBools export_hidden = {NULL, 0, 0};
    mepml_export_hidden(doc, &export_hidden);
    for (size_t i = 0; i < doc->blocks.len; ++i) {
        if (i < export_hidden.len && export_hidden.items[i]) continue;
        const size_t at = w.out.len;
        Block_(&w, &doc->blocks.items[i], i < labels.len ? str_view(&labels.items[i]) : sv_make("", 0));
        if (opts->source_lines) TagSourceLines(&w.out, at, &doc->blocks.items[i]);
    }
    EndSlide(&w);
    if (w.footnotes.len) {
        str_append_cstr(&w.out, "<section class=\"footnotes\"><ol>");
        for (size_t i = 0; i < w.footnotes.len; i++) {
            const int n = w.footnotes.items[i].number;
            str_appendf(&w.out, "<li id=\"fn%d\">", n);
            str_append(&w.out, str_view(&w.footnotes.items[i].html));
            str_appendf(&w.out, " <a href=\"#fnref%d\">&#8617;</a></li>", n);
        }
        str_append_cstr(&w.out, "</ol></section>\n");
    }
    if (!opts->standalone) {
        str_append(result, str_view(&w.out));
    } else {
        Str html = STR_INIT;
        PageHead(doc, doc->title.len ? str_view(&doc->title) : SV_LIT("Untitled"), &html);
        str_append_cstr(&html, "<style>");
        str_append_cstr(&html, kCss);
        BoxCss(&html);
        mepml_export_sheet_css(doc, &html);
        str_append_cstr(&html, "</style>\n");
        str_append_cstr(&html, kMathJax);
        str_append_cstr(&html, "</head>\n<body>\n");
        if (doc->title.len) {
            str_append_cstr(&html, "<h1 class=\"title\">");
            EscStr(&doc->title, &html);
            str_append_cstr(&html, "</h1>\n");
        }
        str_append(&html, str_view(&w.out));
        str_append_cstr(&html, "</body>\n</html>\n");
        str_append(result, str_view(&html));
        str_free(&html);
    }
    free(export_hidden.items);
    strlist_free(&labels);
    WriterFree(&w);
}

// The slideshow's own look, over kCss's content styles: 1280x720 slides
// (16:9) on a dark backdrop, the whole deck scaled to the window, one slide
// shown at a time; printing gives each its own page.
static const char *const kSlidesCss = kEmbed_web_mepml_slides_css;

// Stepping through the deck, and fitting it: the deck scales to the
// window, and a slide whose content runs past its bottom has that content
// scaled down until it fits (again once maths and pictures have loaded).
static const char *const kSlidesJs = kEmbed_web_mepml_slides_js;

void mepml_slide_fragments(const MepmlDocument *doc, const MepmlHtmlOptions *opts, MepmlSlideHtmls *out) {
    HtmlWriter w;
    WriterInit(&w, doc, opts);
    StrList labels = STRLIST_INIT;
    mepml_block_labels(doc, &labels);
    MepmlBools export_hidden = {NULL, 0, 0};
    mepml_export_hidden(doc, &export_hidden);
    MepmlSlides slides = {NULL, 0, 0};
    mepml_slides(doc, 0, &slides);
    for (size_t s = 0; s < slides.len; s++) {
        const MepmlSlide *sl = &slides.items[s];
        MepmlSlideHtml *f = array_push_zeroed(out, 1);
        f->number = sl->number;
        str_clear(&w.out);
        ClearFootnotes(&w);
        bool titled = false;
        for (size_t i = sl->first_block; i < sl->last_block; ++i) {
            const MepmlBlock *b = &doc->blocks.items[i];
            if (b->kind == MEPML_BLOCK_SLIDE_BEGIN || b->kind == MEPML_BLOCK_SLIDE_END ||
                (i < export_hidden.len && export_hidden.items[i]))
                continue;
            // The slide's first heading is its title, drawn at the top.
            if (!titled && b->kind == MEPML_BLOCK_HEADING) {
                // (Its colour and weight where LaTeX is to draw them: Styled.)
                if (w.cascades) SetBlockChange(&w, b);
                Str in = STR_INIT;
                Inlines(&w, &b->inlines, &in);
                Styled(str_view(&in), &w.block_change, &f->title);
                str_free(&in);
                titled = true;
                continue;
            }
            Block_(&w, b, i < labels.len ? str_view(&labels.items[i]) : sv_make("", 0));
        }
        EndBoxes(&w);
        if (w.footnotes.len) {
            str_append_cstr(&w.out, "<section class=\"footnotes\"><ol>");
            for (size_t k = 0; k < w.footnotes.len; k++) {
                str_appendf(&w.out, "<li value=\"%d\">", w.footnotes.items[k].number);
                str_append(&w.out, str_view(&w.footnotes.items[k].html));
                str_append_cstr(&w.out, "</li>");
            }
            str_append_cstr(&w.out, "</ol></section>\n");
        }
        str_append(&f->body, str_view(&w.out));
    }
    mepml_slides_free(&slides);
    free(export_hidden.items);
    strlist_free(&labels);
    WriterFree(&w);
}

void mepml_to_slides_html(const MepmlDocument *doc, const MepmlHtmlOptions *opts, Str *result) {
    Str subtitle = STR_INIT, author = STR_INIT, date = STR_INIT;
    mepml_meta_value(doc, SV_LIT("subtitle"), &subtitle);
    mepml_meta_value(doc, SV_LIT("author"), &author);
    mepml_meta_value(doc, SV_LIT("date"), &date);
    Str deck = STR_INIT;
    int number = 0;
    if (doc->title.len || subtitle.len || author.len) {
        ++number;
        str_appendf(&deck, "<section class=\"slide title-slide\" id=\"slide-%d\">", number);
        if (doc->title.len) {
            str_append_cstr(&deck, "<h1>");
            EscStr(&doc->title, &deck);
            str_append_cstr(&deck, "</h1>");
        }
        if (subtitle.len) {
            str_append_cstr(&deck, "<p class=\"subtitle\">");
            EscStr(&subtitle, &deck);
            str_append_cstr(&deck, "</p>");
        }
        if (author.len) {
            str_append_cstr(&deck, "<p class=\"author\">");
            EscStr(&author, &deck);
            str_append_cstr(&deck, "</p>");
        }
        if (date.len) {
            str_append_cstr(&deck, "<p class=\"date\">");
            EscStr(&date, &deck);
            str_append_cstr(&deck, "</p>");
        }
        str_append_cstr(&deck, "</section>\n");
    }
    MepmlSlideHtmls frags = {NULL, 0, 0};
    mepml_slide_fragments(doc, opts, &frags);
    for (size_t i = 0; i < frags.len; i++) {
        const MepmlSlideHtml *f = &frags.items[i];
        ++number;
        str_appendf(&deck, "<section class=\"slide\" id=\"slide-%d\">", number);
        if (f->title.len) {
            str_append_cstr(&deck, "<h2 class=\"slide-title\">");
            str_append(&deck, str_view(&f->title));
            str_append_cstr(&deck, "</h2>");
        }
        str_append_cstr(&deck, "<div class=\"slide-body\">\n");
        str_append(&deck, str_view(&f->body));
        str_appendf(&deck, "</div><div class=\"slide-number\">%d</div></section>\n", number);
    }
    mepml_slide_htmls_free(&frags);
    if (!opts->standalone) {
        str_append(result, str_view(&deck));
    } else {
        Str html = STR_INIT;
        PageHead(doc, doc->title.len ? str_view(&doc->title) : SV_LIT("Slides"), &html);
        str_append_cstr(&html, "<style>");
        str_append_cstr(&html, kCss);
        BoxCss(&html);
        str_append_cstr(&html, kSlidesCss);
        mepml_export_sheet_css(doc, &html);
        str_append_cstr(&html, "</style>\n");
        str_append_cstr(&html, kMathJax);
        str_append_cstr(&html, "</head>\n<body>\n<main class=\"deck\">\n");
        str_append(&html, str_view(&deck));
        str_append_cstr(&html, "</main>\n<div class=\"progress\"></div>\n");
        str_append_cstr(&html, "<nav class=\"nav\"><button class=\"prev\" title=\"Previous (h)\" aria-label=\"Previous slide\">&lt;</button>"
                               "<span class=\"count\"></span>"
                               "<button class=\"next\" title=\"Next (l)\" aria-label=\"Next slide\">&gt;</button></nav>\n");
        str_append_cstr(&html, "<script>");
        str_append_cstr(&html, kSlidesJs);
        str_append_cstr(&html, "</script>\n</body>\n</html>\n");
        str_append(result, str_view(&html));
        str_free(&html);
    }
    str_free(&deck);
    str_free(&subtitle);
    str_free(&author);
    str_free(&date);
}

void mepml_heading_slug(StrView title, Str *out) { Slug(title, out); }
