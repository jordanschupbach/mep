// mepml -> Markdown, Org and plain text. See mepml_export.h.
#include "mepml_export.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "mepml_export_internal.h"

// --- shared helpers ---------------------------------------------------------

static StrView sv_of(const Str *s) { return sv_make(s->ptr, s->len); }

static void str_put_n(Str *out, char c, size_t n) {
    for (size_t i = 0; i < n; i++) str_push(out, c);
}

// std::getline over a stream of `*rest`: each '\n'-ended piece, and the
// last piece when it is not empty.
bool mepml_ex_next_line(StrView *rest, StrView *line) {
    if (rest->len == 0) return false;
    const size_t nl = sv_find_char(*rest, '\n', 0);
    if (nl == SV_NPOS) {
        *line = *rest;
        *rest = sv_make(rest->ptr + rest->len, 0);
    } else {
        *line = sv_make(rest->ptr, nl);
        *rest = sv_tail(*rest, nl + 1);
    }
    return true;
}

static bool is_trim_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

StrView mepml_ex_trim(StrView s) {
    size_t a = 0;
    while (a < s.len && is_trim_space(s.ptr[a])) a++;
    if (a == s.len) return sv_make(s.ptr, 0);
    size_t b = s.len;
    while (b > a && is_trim_space(s.ptr[b - 1])) b--;
    return sv_sub(s, a, b - a);
}

static void lower_into(Str *out, StrView s) {
    str_clear(out);
    for (size_t i = 0; i < s.len; i++) str_push(out, (char)tolower((unsigned char)s.ptr[i]));
}

bool mepml_ex_lower_eq(StrView s, const char *lower) {
    const size_t n = strlen(lower);
    if (s.len != n) return false;
    for (size_t i = 0; i < n; i++)
        if ((char)tolower((unsigned char)s.ptr[i]) != lower[i]) return false;
    return true;
}

// `//? Build:` and `//? Post:` say how the .mepml is built, not what the
// document is: the exports leave them out.
bool mepml_ex_is_build_key(StrView key) { return mepml_ex_lower_eq(key, "build") || mepml_ex_lower_eq(key, "post"); }

// The options that made a code block's code a file's: an export writes
// that code out, so it leaves them off the fence.
static bool is_include_option(StrView name) {
    return mepml_ex_lower_eq(name, "include") || mepml_ex_lower_eq(name, "lines") || mepml_ex_lower_eq(name, "region") || mepml_ex_lower_eq(name, "dedent");
}

bool mepml_ex_is_tab(const MepmlBlock *b) {
    return b->kind == MEPML_BLOCK_LAYOUT_BEGIN && sv_eq_cstr(sv_of(&b->keyword), "tab") && b->caption.len > 0;
}

// Soft line breaks inside a paragraph as spaces.
void mepml_ex_unwrap(Str *s) {
    for (size_t i = 0; i < s->len; i++)
        if (s->ptr[i] == '\n') s->ptr[i] = ' ';
}

// Code points: what a monospace column of this text is wide.
static size_t utf8_width(StrView s) {
    size_t n = 0;
    for (size_t i = 0; i < s.len; i++) n += ((unsigned char)s.ptr[i] & 0xc0) != 0x80;
    return n;
}

void mepml_ex_join(Str *out, const StrList *v, const char *sep) {
    for (size_t i = 0; i < v->len; ++i) {
        if (i) str_append_cstr(out, sep);
        str_append(out, sv_of(&v->items[i]));
    }
}

static void strlist_push_take(StrList *l, Str *s) {
    strlist_push(l, sv_of(s));
    str_free(s);
}

const MepmlCitation *mepml_ex_find_citation(const MepmlDocument *doc, StrView key) {
    size_t lo = 0, hi = doc->citations.len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const int c = sv_cmp(sv_of(&doc->citations.items[mid].key), key);
        if (c == 0) return &doc->citations.items[mid];
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return NULL;
}

// A tab's title (\tab(Title,)), bold.
void mepml_ex_tab_title(const MepmlBlock *b, MepmlInlines *out) {
    if (b->caption_inlines.len == 1 && b->caption_inlines.items[0].kind == MEPML_INLINE_BOLD) {
        mepml_inlines_copy(out, &b->caption_inlines);
        return;
    }
    MepmlInline bold;
    mepml_inline_init(&bold);
    bold.kind = MEPML_INLINE_BOLD;
    mepml_inlines_copy(&bold.children, &b->caption_inlines);
    if (bold.children.len == 0) {
        MepmlInline t;
        mepml_inline_init(&t);
        str_set(&t.text, sv_of(&b->caption));
        array_push(&bold.children, t);
    }
    array_push(out, bold);
}

// The text an HTML block shows a reader: its tags, comments, scripts and
// styles left out, runs of white space one space, the commonest entities
// read.
static void markup_text(StrView html, Str *squeezed) {
    Str out = STR_INIT;
    size_t i = 0;
    Str low = STR_INIT;
    while (i < html.len) {
        if (sv_starts_with(sv_tail(html, i), sv_from_cstr("<!--"))) {
            lower_into(&low, sv_tail(html, i));
            const size_t e = sv_find(sv_of(&low), sv_from_cstr("-->"), 0);
            i = e == SV_NPOS ? html.len : i + e + 3;
            continue;
        }
        if (html.ptr[i] == '<') {
            Str head = STR_INIT;
            lower_into(&head, sv_sub(html, i, 8));
            const bool script = sv_starts_with(sv_of(&head), sv_from_cstr("<script"));
            const bool style = sv_starts_with(sv_of(&head), sv_from_cstr("<style"));
            str_free(&head);
            const char *ends[3] = {">", script ? "</script>" : NULL, style ? "</style>" : NULL};
            for (int k = 0; k < 3; k++) {
                if (!ends[k]) continue;
                lower_into(&low, sv_tail(html, i < html.len ? i : html.len));
                const size_t e = sv_find(sv_of(&low), sv_from_cstr(ends[k]), 0);
                i = e == SV_NPOS ? html.len : i + e + strlen(ends[k]);
            }
            str_push(&out, ' ');
            continue;
        }
        if (html.ptr[i] == '&') {
            static const char *kEntities[][2] = {{"&amp;", "&"}, {"&lt;", "<"},   {"&gt;", ">"},
                                                 {"&quot;", "\""}, {"&#39;", "'"}, {"&nbsp;", " "}};
            bool done = false;
            for (size_t k = 0; k < sizeof(kEntities) / sizeof(kEntities[0]); k++) {
                if (sv_starts_with(sv_tail(html, i), sv_from_cstr(kEntities[k][0]))) {
                    str_append_cstr(&out, kEntities[k][1]);
                    i += strlen(kEntities[k][0]);
                    done = true;
                    break;
                }
            }
            if (done) continue;
        }
        str_push(&out, html.ptr[i++]);
    }
    str_clear(squeezed);
    for (size_t k = 0; k < out.len; k++) {
        const char c = out.ptr[k];
        const bool space = c == ' ' || c == '\t' || c == '\n' || c == '\r';
        if (space && (squeezed->len == 0 || squeezed->ptr[squeezed->len - 1] == ' ')) continue;
        str_push(squeezed, space ? ' ' : c);
    }
    while (squeezed->len > 0 && squeezed->ptr[squeezed->len - 1] == ' ') str_truncate(squeezed, squeezed->len - 1);
    str_free(&low);
    str_free(&out);
}

// What a format with no place for SVG or HTML says of such a block: an
// HTML block's text; an SVG's \alttext, in brackets ("[SVG]" for none).
void mepml_ex_markup_stand_in(const MepmlBlock *b, Str *out) {
    if (b->kind == MEPML_BLOCK_HTML) {
        markup_text(sv_of(&b->code), out);
        if (out->len > 0) return;
    }
    str_clear(out);
    if (b->alt.len > 0) {
        str_push(out, '[');
        str_append(out, sv_of(&b->alt));
        str_push(out, ']');
        return;
    }
    str_append_cstr(out, b->kind == MEPML_BLOCK_SVG ? "[SVG]" : "[HTML]");
}

// An html result as readable text, for the formats that cannot hold HTML:
// the markup's words, one line per block element, table cells two spaces
// apart; scripts and styles dropped.
static void html_result_text(StrView html, StrList *out) {
    Str text = STR_INIT, lower = STR_INIT;
    lower_into(&lower, html);
    const StrView lw = sv_of(&lower);
    size_t i = 0;
    while (i < html.len) {
        if (html.ptr[i] != '<') {
            if (html.ptr[i] == '&') {
                static const char *kEnt[][2] = {{"&amp;", "&"}, {"&lt;", "<"},   {"&gt;", ">"},   {"&quot;", "\""},
                                                {"&#39;", "'"}, {"&apos;", "'"}, {"&nbsp;", " "}};
                bool done = false;
                for (size_t k = 0; k < sizeof(kEnt) / sizeof(kEnt[0]); k++) {
                    if (sv_starts_with(sv_tail(lw, i), sv_from_cstr(kEnt[k][0]))) {
                        str_append_cstr(&text, kEnt[k][1]);
                        i += strlen(kEnt[k][0]);
                        done = true;
                        break;
                    }
                }
                if (done) continue;
            }
            const char c = html.ptr[i];
            str_push(&text, (c == '\n' || c == '\t' || c == '\r') ? ' ' : c);
            ++i;
            continue;
        }
        const size_t gt = sv_find_char(html, '>', i);
        if (gt == SV_NPOS) break;
        StrView tag = sv_sub(lw, i + 1, gt - i - 1);
        const bool closing = tag.len > 0 && tag.ptr[0] == '/';
        if (closing) tag = sv_tail(tag, 1);
        const size_t cut = sv_find_any(tag, " \t\n/", 0);
        if (cut != SV_NPOS) tag.len = cut;
        i = gt + 1;
        // Whatever a script, style or head holds is not text.
        if (!closing && (sv_eq_cstr(tag, "script") || sv_eq_cstr(tag, "style") || sv_eq_cstr(tag, "head") || sv_eq_cstr(tag, "title"))) {
            Str close = STR_INIT;
            str_append_cstr(&close, "</");
            str_append(&close, tag);
            const size_t end = sv_find(lw, sv_of(&close), i);
            str_free(&close);
            if (end == SV_NPOS) {
                i = html.len;
            } else {
                // (find('>') == npos + 1 wraps to 0, as the C++ did.)
                const size_t g = sv_find_char(lw, '>', end);
                i = g + 1;
            }
            continue;
        }
        static const char *kBlock[] = {"p",   "div",     "br",     "tr",     "li",         "ul",     "ol",         "table", "h1", "h2",
                                       "h3",  "h4",      "h5",     "h6",     "pre",        "hr",     "section",    "article",
                                       "header", "footer", "blockquote", "figure", "figcaption", "thead", "tbody", "dl", "dt", "dd",
                                       "caption"};
        bool block = false;
        for (size_t k = 0; k < sizeof(kBlock) / sizeof(kBlock[0]); k++) block = block || sv_eq_cstr(tag, kBlock[k]);
        if (block) str_push(&text, '\n');
        else if (closing && (sv_eq_cstr(tag, "td") || sv_eq_cstr(tag, "th"))) str_append_cstr(&text, "  ");
    }
    StrView rest = sv_of(&text), l;
    while (mepml_ex_next_line(&rest, &l)) {
        Str t = STR_INIT;
        for (size_t k = 0; k < l.len; k++) {
            const char c = l.ptr[k];
            if (c == ' ' && t.len > 0 && t.ptr[t.len - 1] == ' ' && t.len > 1 && t.ptr[t.len - 2] == ' ') continue;  // keep a cell gap, fold the rest
            str_push(&t, c);
        }
        const StrView tt = mepml_ex_trim(sv_of(&t));
        if (tt.len > 0) strlist_push(out, tt);
        str_free(&t);
    }
    str_free(&lower);
    str_free(&text);
}

// A code block's results as lines of text: an html result as its text.
// Markdown results have none of their own.
void mepml_ex_result_text_lines(const MepmlBlock *b, StrList *out) {
    if (sv_eq_cstr(sv_of(&b->result_format), "markdown")) return;
    if (sv_eq_cstr(sv_of(&b->result_format), "html")) {
        Str joined = STR_INIT;
        mepml_ex_join(&joined, &b->result_lines, "\n");
        html_result_text(sv_of(&joined), out);
        str_free(&joined);
        return;
    }
    for (size_t i = 0; i < b->result_lines.len; i++) strlist_push(out, sv_of(&b->result_lines.items[i]));
}

bool mepml_ex_result_image(StrView line, Str *img) {
    str_clear(img);
    return mepml_result_image_path(line, img, NULL);
}

// Replaces every `from` found scanning from `at`, resuming `skip` after
// each replacement's start (as the C++ loops did).
static void replace_scan(Str *v, const char *from, size_t from_len, const char *to, size_t skip) {
    for (size_t at = sv_find(sv_of(v), sv_make(from, strlen(from)), 0); at != SV_NPOS;
         at = sv_find(sv_of(v), sv_make(from, strlen(from)), at + skip)) {
        str_erase(v, at, from_len);
        str_insert(v, at, sv_from_cstr(to));
    }
}

// The document's \citation entries as mepml source, for formats whose
// importer can find them again in a comment (Markdown, Org).
static void citations_mepml(const MepmlDocument *doc, Str *into) {
    Str whole = STR_INIT, *c = &whole;
    for (size_t ci = 0; ci < doc->citations.len; ci++) {
        const MepmlCitation *cit = &doc->citations.items[ci];
        Str fields = STR_INIT;
        for (size_t f = 0; f < cit->field_order.len; ++f) {
            const StrView name = sv_of(&cit->field_order.items[f]);
            const Str *fv = mepml_fields_get(&cit->fields, name);
            Str v = fv ? str_from(sv_of(fv)) : (Str)STR_INIT;
            // Nothing in a value may end the comment it travels in.
            replace_scan(&v, "--", 2, "-\\-", 2);
            replace_scan(&v, "#+end", 1, "\\#", 2);
            str_append_cstr(&fields, "\n  ");
            str_append(&fields, name);
            str_append_cstr(&fields, " = {");
            str_append(&fields, sv_of(&v));
            str_push(&fields, '}');
            if (f + 1 < cit->field_order.len) str_push(&fields, ',');
            str_free(&v);
        }
        // `\citation(key, fields)`, unless a parenthesis in a value would
        // end the group early; the older `@citation{key}{fields}` then.
        int depth = 0;
        for (size_t k = 0; k < fields.len; k++) depth += fields.ptr[k] == '(' ? 1 : fields.ptr[k] == ')' ? -1 : 0;
        const bool paren = depth == 0 && sv_find_char(sv_of(&fields), ')', 0) == SV_NPOS;
        if (c->len > 0) str_push(c, '\n');
        str_append_cstr(c, paren ? "\\citation(" : "@citation{");
        str_append(c, sv_of(&cit->key));
        str_append_cstr(c, paren ? "," : "}{");
        str_append(c, sv_of(&fields));
        str_append_cstr(c, paren ? "\n)" : "\n}");
        str_free(&fields);
    }
    str_append(into, sv_of(&whole));
    str_free(&whole);
}

typedef struct Footnote {
    int number;
    Str text;
} Footnote;

typedef struct Writer {
    const MepmlDocument *doc;
    ARRAY(Footnote) footnotes;
    StrList labels;
    MepmlBools hidden;
} Writer;

static void writer_init(Writer *w, const MepmlDocument *doc) {
    memset(w, 0, sizeof(*w));
    w->doc = doc;
    mepml_block_labels(doc, &w->labels);
    mepml_export_hidden(doc, &w->hidden);
}

static void writer_free(Writer *w) {
    for (size_t i = 0; i < w->footnotes.len; i++) str_free(&w->footnotes.items[i].text);
    array_free(&w->footnotes);
    strlist_free(&w->labels);
    free(w->hidden.items);
}

static void writer_footnote(Writer *w, int number, Str *text) {
    mepml_ex_unwrap(text);
    Footnote f = {number, *text};
    *text = (Str)STR_INIT;
    array_push(&w->footnotes, f);
}

static bool block_hidden(const Writer *w, size_t bi) { return bi < w->hidden.len && w->hidden.items[bi]; }

static const Str *block_label(const Writer *w, size_t bi) { return &w->labels.items[bi]; }

static void code_exports(const Writer *w, const MepmlBlock *b, bool *show_code, bool *show_results) {
    *show_code = true;
    *show_results = true;
    if (b->kind == MEPML_BLOCK_CODE) mepml_code_exports(w->doc, b, show_code, show_results, sv_from_cstr("both"));
}

// ===========================================================================
// Markdown
// ===========================================================================

static void md_esc(Str *o, StrView s) {
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        if (strchr("\\`*_[]<>#|@$^~", c)) str_push(o, '\\');
        str_push(o, c);
    }
}

static void md_ticks(Str *o, StrView code) {
    size_t run = 0, best = 0;
    for (size_t i = 0; i < code.len; i++) {
        run = code.ptr[i] == '`' ? run + 1 : 0;
        if (run > best) best = run;
    }
    const bool pad = code.len > 0 && (code.ptr[0] == '`' || code.ptr[code.len - 1] == '`');
    str_put_n(o, '`', best + 1);
    if (pad) str_push(o, ' ');
    str_append(o, code);
    if (pad) str_push(o, ' ');
    str_put_n(o, '`', best + 1);
}

// A figure in Markdown: a picture as `![alt](path)`, a video as the HTML
// element Markdown lets through.
static void md_figure(Str *o, StrView path, StrView alt) {
    if (!mepml_is_video_path(path)) {
        str_append_cstr(o, "![");
        str_append(o, alt);
        str_append_cstr(o, "](");
        str_append(o, path);
        str_push(o, ')');
        return;
    }
    str_append_cstr(o, "<video controls src=\"");
    str_append(o, path);
    str_push(o, '"');
    if (alt.len > 0) {
        str_append_cstr(o, " aria-label=\"");
        for (size_t i = 0; i < alt.len; i++) {
            const char c = alt.ptr[i];
            if (c == '"') str_append_cstr(o, "&quot;");
            else if (c == '<') str_append_cstr(o, "&lt;");
            else if (c == '&') str_append_cstr(o, "&amp;");
            else str_push(o, c);
        }
        str_push(o, '"');
    }
    str_append_cstr(o, "></video>");
}

static void md_inl(Writer *w, const MepmlInlines *ins, Str *o);

static void md_wrap(Str *o, const char *open, const Str *in, const char *close) {
    str_append_cstr(o, open);
    str_append(o, sv_of(in));
    str_append_cstr(o, close);
}

static void md_node(Writer *w, const MepmlInline *x, Str *o) {
    Str in = STR_INIT;
    md_inl(w, &x->children, &in);
    switch (x->kind) {
        case MEPML_INLINE_TEXT: md_esc(o, sv_of(&x->text)); break;
        case MEPML_INLINE_BOLD: md_wrap(o, "**", &in, "**"); break;
        case MEPML_INLINE_ITALIC: md_wrap(o, "*", &in, "*"); break;
        case MEPML_INLINE_UNDERLINE: md_wrap(o, "<u>", &in, "</u>"); break;
        case MEPML_INLINE_SUPERSCRIPT: md_wrap(o, "<sup>", &in, "</sup>"); break;
        case MEPML_INLINE_SUBSCRIPT: md_wrap(o, "<sub>", &in, "</sub>"); break;
        case MEPML_INLINE_SMALL: md_wrap(o, "<small>", &in, "</small>"); break;
        case MEPML_INLINE_BIG: md_wrap(o, "<big>", &in, "</big>"); break;
        case MEPML_INLINE_MONO: md_wrap(o, "<code>", &in, "</code>"); break;
        case MEPML_INLINE_HIGHLIGHT: md_wrap(o, "<mark>", &in, "</mark>"); break;
        case MEPML_INLINE_STRIKE: md_wrap(o, "~~", &in, "~~"); break;
        case MEPML_INLINE_INSERT: md_wrap(o, "<ins>", &in, "</ins>"); break;
        case MEPML_INLINE_DELETE: md_wrap(o, "<del>", &in, "</del>"); break;
        case MEPML_INLINE_VERBATIM: md_ticks(o, sv_of(&x->text)); break;
        case MEPML_INLINE_LINK: {
            Str target = STR_INIT;
            mepml_link_target(sv_of(&x->arg), &target);
            str_push(o, '[');
            str_append(o, sv_of(&in));
            str_append_cstr(o, "](");
            str_append(o, sv_of(&target));
            str_push(o, ')');
            str_free(&target);
            break;
        }
        case MEPML_INLINE_FONT:
            str_append_cstr(o, "<span style=\"font-family:");
            str_append(o, sv_of(&x->arg));
            md_wrap(o, "\">", &in, "</span>");
            break;
        case MEPML_INLINE_FONT_SIZE:
            str_append_cstr(o, "<span style=\"font-size:");
            str_append(o, sv_of(&x->arg));
            md_wrap(o, "pt\">", &in, "</span>");
            break;
        case MEPML_INLINE_COLOR:
            str_append_cstr(o, "<span style=\"color:");
            str_append(o, sv_of(&x->arg));
            md_wrap(o, "\">", &in, "</span>");
            break;
        case MEPML_INLINE_CLASS:
            if (mepml_is_box_kind_name(sv_of(&x->arg))) {
                str_append_cstr(o, "<span class=\"mep-");
                str_append(o, sv_of(&x->arg));
                md_wrap(o, "\">", &in, "</span>");
            } else {
                str_append(o, sv_of(&in));
            }
            break;
        case MEPML_INLINE_FOOTNOTE:
            writer_footnote(w, x->number, &in);
            str_appendf(o, "[^%d]", x->number);
            break;
        case MEPML_INLINE_CITE:
            str_push(o, '@');
            str_append(o, sv_of(&x->text));
            break;
        case MEPML_INLINE_CITEP:
            str_append_cstr(o, "[@");
            str_append(o, sv_of(&x->text));
            str_push(o, ']');
            break;
        case MEPML_INLINE_MATH: {
            const char *d = sv_eq_cstr(sv_of(&x->arg), "display") ? "$$" : "$";
            str_append_cstr(o, d);
            str_append(o, sv_of(&x->text));
            str_append_cstr(o, d);
            break;
        }
        case MEPML_INLINE_COMMENT: break;
        case MEPML_INLINE_RAW: str_append(o, sv_of(&x->text)); break;  // for this export: as it is
        case MEPML_INLINE_COMMAND: {
            Str call = STR_INIT;  // no \define: as written
            str_push(&call, '\\');
            str_append(&call, sv_of(&x->arg));
            str_push(&call, '(');
            str_append(&call, sv_of(&x->text));
            str_push(&call, ')');
            md_esc(o, sv_of(&call));
            str_free(&call);
            break;
        }
    }
    str_free(&in);
}

static void md_inl(Writer *w, const MepmlInlines *ins, Str *o) {
    for (size_t i = 0; i < ins->len; i++) md_node(w, &ins->items[i], o);
}

// `body`, then the caption in italics after a blank line, when there is one.
static void md_captioned(Str *o, StrView body, const Str *caption, const Str *label) {
    str_append(o, body);
    if (caption->len == 0) return;
    str_append_cstr(o, "\n\n*");
    if (label->len > 0) {
        str_append(o, sv_of(label));
        str_append_cstr(o, ": ");
    }
    str_append(o, sv_of(caption));
    str_push(o, '*');
}

static void para_append(Str *out, StrView more) {
    if (out->len > 0) str_append_cstr(out, "\n\n");
    str_append(out, more);
}

static void md_code_block(const MepmlBlock *b, bool show_code, bool show_results, const Str *caption, const Str *label,
                          StrList *blocks) {
    Str opts = STR_INIT;
    for (size_t i = 0; i < b->options.len; i++) {
        const MepmlOption *op = &b->options.items[i];
        if (b->include.len > 0 && is_include_option(sv_of(&op->name))) continue;  // (the code is written out)
        if (opts.len > 0) str_append_cstr(&opts, ", ");
        str_append(&opts, sv_of(&op->name));
        str_append_cstr(&opts, "=\"");
        str_append(&opts, sv_of(&op->value.s));
        str_push(&opts, '"');
    }
    Str fence = str_from_cstr("```");
    while (sv_find(sv_of(&b->code), sv_of(&fence), 0) != SV_NPOS) str_push(&fence, '`');
    Str out = STR_INIT;
    if (show_code) {
        str_append(&out, sv_of(&fence));
        str_append(&out, sv_of(&b->lang));
        if (opts.len > 0) {
            str_append_cstr(&out, " {");
            str_append(&out, sv_of(&opts));
            str_push(&out, '}');
        }
        str_push(&out, '\n');
        str_append(&out, sv_of(&b->code));
        str_push(&out, '\n');
        str_append(&out, sv_of(&fence));
    }
    StrList text = STRLIST_INIT;
    const bool md_results = sv_eq_cstr(sv_of(&b->result_format), "markdown");
    Str img = STR_INIT;
    // (Markdown results are the blocks that follow.)
    if (!md_results && show_results) {
        for (size_t i = 0; i < b->result_lines.len; i++) {
            const StrView l = sv_of(&b->result_lines.items[i]);
            if (b->result_format.len > 0 || !mepml_ex_result_image(l, &img)) strlist_push(&text, l);
        }
    }
    Str piece = STR_INIT;
    bool done = false;
    if (b->result_line_start >= 0 && text.len > 0 && sv_eq_cstr(sv_of(&b->result_format), "html")) {
        // HTML the block produced: Markdown's own raw HTML, between markers
        // mep's importer reads it back from.
        str_append_cstr(&piece, "<!-- mepml:results html -->\n");
        mepml_ex_join(&piece, &text, "\n");
        str_append_cstr(&piece, "\n<!-- /mepml:results -->");
        para_append(&out, sv_of(&piece));
    } else if (b->result_line_start >= 0 && show_results && b->result_format.len == 0 && b->result_images.len > 0) {
        // Pictures among the output: the lot between markers, in the order
        // it was printed.
        Str region = str_from_cstr("<!-- mepml:results -->"), run = STR_INIT;
        for (size_t i = 0; i < b->result_lines.len; i++) {
            const StrView l = sv_of(&b->result_lines.items[i]);
            if (mepml_ex_result_image(l, &img)) {
                if (run.len > 0) {
                    str_append_cstr(&region, "\n\n```output\n");
                    str_append(&region, sv_of(&run));
                    str_append_cstr(&region, "\n```");
                }
                str_clear(&run);
                str_append_cstr(&region, "\n\n");
                md_figure(&region, sv_of(&img), sv_of(&b->alt));
            } else {
                if (run.len > 0) str_push(&run, '\n');
                str_append(&run, l);
            }
        }
        if (run.len > 0) {
            str_append_cstr(&region, "\n\n```output\n");
            str_append(&region, sv_of(&run));
            str_append_cstr(&region, "\n```");
        }
        str_append_cstr(&region, "\n\n<!-- /mepml:results -->");
        para_append(&out, sv_of(&region));
        if (caption->len > 0) {
            str_clear(&piece);
            str_push(&piece, '*');
            if (label->len > 0) {
                str_append(&piece, sv_of(label));
                str_append_cstr(&piece, ": ");
            }
            str_append(&piece, sv_of(caption));
            str_push(&piece, '*');
            para_append(&out, sv_of(&piece));
        }
        if (out.len > 0) strlist_push(blocks, sv_of(&out));
        str_free(&region);
        str_free(&run);
        done = true;
    } else if (b->result_line_start >= 0 && text.len > 0) {
        str_append_cstr(&piece, "```output\n");
        mepml_ex_join(&piece, &text, "\n");
        str_append_cstr(&piece, "\n```");
        para_append(&out, sv_of(&piece));
    }
    if (!done) {
        Str figs = STR_INIT;
        if (show_results) {
            for (size_t i = 0; i < b->result_images.len; i++) {
                if (figs.len > 0) str_push(&figs, '\n');
                md_figure(&figs, sv_of(&b->result_images.items[i].text), sv_of(&b->alt));
            }
        }
        if (figs.len > 0) {
            str_clear(&piece);
            md_captioned(&piece, sv_of(&figs), caption, label);
            para_append(&out, sv_of(&piece));
        } else if (caption->len > 0 && out.len > 0) {
            str_clear(&piece);
            str_push(&piece, '*');
            str_append(&piece, sv_of(caption));
            str_push(&piece, '*');
            para_append(&out, sv_of(&piece));
        }
        if (out.len > 0) strlist_push(blocks, sv_of(&out));
        str_free(&figs);
    }
    str_free(&piece);
    str_free(&img);
    strlist_free(&text);
    str_free(&out);
    str_free(&fence);
    str_free(&opts);
}

static void md_table(Writer *w, const MepmlBlock *b, const Str *caption, const Str *label, StrList *blocks) {
    if (b->rows.len == 0) return;
    // Columns padded to their widest cell, and the delimiter row's dashes
    // filling each column, so every row's pipes line up.
    size_t cols = 0;
    for (size_t r = 0; r < b->rows.len; r++)
        if (b->rows.items[r].len > cols) cols = b->rows.items[r].len;
    StrList cells = STRLIST_INIT;  // row-major, `cols` per row
    size_t *width = calloc(cols ? cols : 1, sizeof(size_t));
    for (size_t c = 0; c < cols; c++) width[c] = 3;
    for (size_t r = 0; r < b->rows.len; r++) {
        const MepmlTableRow *row = &b->rows.items[r];
        for (size_t c = 0; c < cols; ++c) {
            Str cell = STR_INIT;
            if (c < row->len) {
                md_inl(w, &row->items[c].content, &cell);
                mepml_ex_unwrap(&cell);
            }
            const size_t wd = utf8_width(sv_of(&cell));
            if (wd > width[c]) width[c] = wd;
            strlist_push_take(&cells, &cell);
        }
    }
    StrList lines = STRLIST_INIT;
    for (size_t r = 0; r < b->rows.len; r++) {
        Str o = str_from_cstr("|");
        for (size_t c = 0; c < cols; ++c) {
            const StrView cell = sv_of(&cells.items[r * cols + c]);
            str_push(&o, ' ');
            str_append(&o, cell);
            str_put_n(&o, ' ', width[c] - utf8_width(cell));
            str_append_cstr(&o, " |");
        }
        strlist_push_take(&lines, &o);
        if (r == 0) {
            Str sep = str_from_cstr("|");
            for (size_t c = 0; c < cols; ++c) {
                const MepmlAlign a = c < b->aligns.len ? b->aligns.items[c] : MEPML_ALIGN_DEFAULT;
                const bool l = a == MEPML_ALIGN_LEFT || a == MEPML_ALIGN_CENTER, rr = a == MEPML_ALIGN_RIGHT || a == MEPML_ALIGN_CENTER;
                str_push(&sep, l ? ':' : '-');
                str_put_n(&sep, '-', width[c]);
                str_push(&sep, rr ? ':' : '-');
                str_push(&sep, '|');
            }
            strlist_push_take(&lines, &sep);
        }
    }
    Str joined = STR_INIT, block = STR_INIT;
    mepml_ex_join(&joined, &lines, "\n");
    md_captioned(&block, sv_of(&joined), caption, label);
    strlist_push(blocks, sv_of(&block));
    str_free(&block);
    str_free(&joined);
    strlist_free(&lines);
    strlist_free(&cells);
    free(width);
}

// An item keeps the source's line breaks; its continuation lines sit under
// its text (indented by the marker). `item_text` is the rendered content.
static void list_item_lines(StrList *lines, StrView item_text, const Str *lead_marker, size_t indent, bool push_bare_marker) {
    Str lead = STR_INIT;
    str_put_n(&lead, ' ', indent);
    StrView rest = item_text, l;
    bool first = true;
    while (mepml_ex_next_line(&rest, &l)) {
        const StrView t = mepml_ex_trim(l);
        Str line = STR_INIT;
        if (first) {
            str_append(&line, sv_of(&lead));
            str_append(&line, sv_of(lead_marker));
            str_append(&line, t);
            strlist_push_take(lines, &line);
        } else if (t.len > 0) {
            str_append(&line, sv_of(&lead));
            str_put_n(&line, ' ', lead_marker->len);
            str_append(&line, t);
            strlist_push_take(lines, &line);
        }
        first = false;
    }
    if (first && push_bare_marker) {
        Str line = STR_INIT;
        str_append(&line, sv_of(&lead));
        str_append(&line, sv_of(lead_marker));
        strlist_push_take(lines, &line);
    }
    str_free(&lead);
}

static void list_marker(const MepmlListItem *it, const char *bullet, const char *checked, Str *m) {
    str_clear(m);
    if (it->ordered) str_appendf(m, "%d. ", it->number);
    else str_append_cstr(m, bullet);
    if (it->checkbox >= 0) str_append_cstr(m, it->checkbox ? checked : "[ ] ");
}

static void md_write(Writer *w, Str *result) {
    const MepmlDocument *doc = w->doc;
    StrList blocks = STRLIST_INIT;
    // Front matter: the title and every other //? key.
    {
        Str fm = STR_INIT, key = STR_INIT;
        for (size_t i = 0; i < doc->meta.len; i++) {
            const StrView name = sv_of(&doc->meta.items[i].name);
            // An export has its imports' content inlined already.
            if (name.len == 0 || mepml_ex_lower_eq(name, "import") || mepml_ex_is_build_key(name)) continue;
            lower_into(&key, name);
            Str v = str_from(sv_of(&doc->meta.items[i].value));
            if (sv_eq_cstr(sv_of(&key), "option")) {
                const size_t eq = sv_find_char(sv_of(&v), '=', 0);
                if (eq == SV_NPOS) {
                    str_free(&v);
                    continue;
                }
                str_set(&key, mepml_ex_trim(sv_sub(sv_of(&v), 0, eq)));
                MepmlValue val;
                mepml_value_init(&val);
                mepml_value_parse(sv_tail(sv_of(&v), eq + 1), &val);
                str_set(&v, sv_of(&val.s));
                mepml_value_free(&val);
            }
            str_append(&fm, sv_of(&key));
            str_append_cstr(&fm, ": \"");
            for (size_t k = 0; k < v.len; k++) {
                if (v.ptr[k] == '"') str_append_cstr(&fm, "\\\"");
                else str_push(&fm, v.ptr[k]);
            }
            str_append_cstr(&fm, "\"\n");
            str_free(&v);
        }
        if (fm.len > 0) {
            Str b = str_from_cstr("---\n");
            str_append(&b, sv_of(&fm));
            str_append_cstr(&b, "---");
            strlist_push_take(&blocks, &b);
        }
        str_free(&fm);
        str_free(&key);
    }
    for (size_t bi = 0; bi < doc->blocks.len; ++bi) {
        const MepmlBlock *b = &doc->blocks.items[bi];
        if (block_hidden(w, bi)) continue;
        bool show_code, show_results;
        code_exports(w, b, &show_code, &show_results);
        Str caption = STR_INIT;
        if (b->caption_inlines.len > 0) md_inl(w, &b->caption_inlines, &caption);
        const Str *label = block_label(w, bi);
        Str o = STR_INIT;
        switch (b->kind) {
            case MEPML_BLOCK_PARAGRAPH:
                md_inl(w, &b->inlines, &o);
                strlist_push(&blocks, sv_of(&o));
                break;
            case MEPML_BLOCK_HEADING: {
                Str t = STR_INIT;
                md_inl(w, &b->inlines, &t);
                mepml_ex_unwrap(&t);
                str_put_n(&o, '#', (size_t)b->level);
                str_push(&o, ' ');
                str_append(&o, sv_of(&t));
                strlist_push(&blocks, sv_of(&o));
                str_free(&t);
                break;
            }
            case MEPML_BLOCK_MATH_BLOCK:
                str_append_cstr(&o, "$$\n");
                str_append(&o, sv_of(&b->code));
                str_append_cstr(&o, "\n$$");
                strlist_push(&blocks, sv_of(&o));
                break;
            case MEPML_BLOCK_CODE: md_code_block(b, show_code, show_results, &caption, label, &blocks); break;
            case MEPML_BLOCK_IMAGE:
            case MEPML_BLOCK_VIDEO: {
                Str fig = STR_INIT;
                md_figure(&fig, sv_of(&b->value), sv_of(&b->alt));
                md_captioned(&o, sv_of(&fig), &caption, label);
                strlist_push(&blocks, sv_of(&o));
                str_free(&fig);
                break;
            }
            // Markdown keeps HTML as it is -- up to a blank line, which ends
            // it there: so the markup's own blank lines go.
            case MEPML_BLOCK_SVG:
            case MEPML_BLOCK_HTML: {
                Str markup = STR_INIT;
                StrView rest = sv_of(&b->code), l;
                while (mepml_ex_next_line(&rest, &l)) {
                    bool blank = true;
                    for (size_t k = 0; k < l.len; k++)
                        if (l.ptr[k] != ' ' && l.ptr[k] != '\t' && l.ptr[k] != '\r') blank = false;
                    if (blank) continue;
                    if (markup.len > 0) str_push(&markup, '\n');
                    str_append(&markup, l);
                }
                md_captioned(&o, sv_of(&markup), &caption, label);
                strlist_push(&blocks, sv_of(&o));
                str_free(&markup);
                break;
            }
            case MEPML_BLOCK_TABLE: md_table(w, b, &caption, label, &blocks); break;
            case MEPML_BLOCK_LIST: {
                StrList lines = STRLIST_INIT;
                Str m = STR_INIT;
                for (size_t i = 0; i < b->items.len; i++) {
                    const MepmlListItem *it = &b->items.items[i];
                    list_marker(it, "- ", "[x] ", &m);
                    Str content = STR_INIT;
                    md_inl(w, &it->content, &content);
                    list_item_lines(&lines, sv_of(&content), &m, (size_t)it->indent, true);
                    str_free(&content);
                }
                mepml_ex_join(&o, &lines, "\n");
                strlist_push(&blocks, sv_of(&o));
                str_free(&m);
                strlist_free(&lines);
                break;
            }
            case MEPML_BLOCK_RULE: strlist_push_cstr(&blocks, "---"); break;
            case MEPML_BLOCK_BIBLIOGRAPHY: {
                // The markers are invisible in rendered Markdown; mep's
                // importer turns them back into \bibliography / \toc.
                str_append_cstr(&o, "<!-- mepml:bibliography -->\n## References\n");
                int n = 0;
                for (size_t k = 0; k < doc->cite_order.len; k++) {
                    const MepmlCitation *c = mepml_ex_find_citation(doc, sv_of(&doc->cite_order.items[k]));
                    if (!c) abort();  // (std::map::at threw)
                    MepmlBibEntryParts e = {STR_INIT, STR_INIT, STR_INIT};
                    mepml_bib_entry(c, &e);
                    str_appendf(&o, "\n%d. ", ++n);
                    md_esc(&o, sv_of(&e.lead));
                    if (e.title.len > 0) {
                        str_push(&o, '*');
                        md_esc(&o, sv_of(&e.title));
                        str_push(&o, '*');
                    }
                    md_esc(&o, sv_of(&e.rest));
                    mepml_bib_entry_parts_free(&e);
                }
                strlist_push(&blocks, sv_of(&o));
                break;
            }
            case MEPML_BLOCK_TABLE_OF_CONTENTS: {
                str_append_cstr(&o, "<!-- mepml:toc -->\n## Contents\n");
                for (size_t k = 0; k < doc->blocks.len; k++) {
                    const MepmlBlock *h = &doc->blocks.items[k];
                    if (h->kind != MEPML_BLOCK_HEADING) continue;
                    Str t = STR_INIT, slug = STR_INIT;
                    mepml_inline_plain_text(&h->inlines, &t);
                    for (size_t i = 0; i < t.len; i++) {
                        const char c = (char)tolower((unsigned char)t.ptr[i]);
                        if (isalnum((unsigned char)c)) str_push(&slug, c);
                        else if (c == ' ' || c == '-') str_push(&slug, '-');
                    }
                    str_push(&o, '\n');
                    str_put_n(&o, ' ', (size_t)(2 * (h->level - 1)));
                    str_append_cstr(&o, "- [");
                    md_esc(&o, sv_of(&t));
                    str_append_cstr(&o, "](#");
                    str_append(&o, sv_of(&slug));
                    str_push(&o, ')');
                    str_free(&t);
                    str_free(&slug);
                }
                strlist_push(&blocks, sv_of(&o));
                break;
            }
            case MEPML_BLOCK_ABSTRACT: {
                // Marked like \toc, so mep's importer gets \abstract back.
                str_append_cstr(&o, "<!-- mepml:abstract -->\n**Abstract**");
                MepmlInlinesList paras = {NULL, 0, 0};
                mepml_abstract_paragraphs(b, &paras);
                for (size_t k = 0; k < paras.len; k++) {
                    str_append_cstr(&o, "\n\n");
                    md_inl(w, &paras.items[k], &o);
                }
                mepml_inlines_list_free(&paras);
                str_append_cstr(&o, "\n\n<!-- /mepml:abstract -->");
                strlist_push(&blocks, sv_of(&o));
                break;
            }
            case MEPML_BLOCK_BOX_BEGIN: {
                // Markdown has no box: a bold heading, its content, and
                // markers (holding the title) mep's importer reads back.
                Str title = STR_INIT;
                if (b->caption_inlines.len > 0) {
                    md_inl(w, &b->caption_inlines, &title);
                    mepml_ex_unwrap(&title);
                }
                MepmlBoxLook look = {STR_INIT, STR_INIT, STR_INIT, STR_INIT};
                mepml_export_box_look(doc, sv_of(&b->keyword), &look);
                str_append_cstr(&o, "<!-- mepml:box ");
                str_append(&o, sv_of(&b->keyword));
                if (title.len > 0) {
                    str_push(&o, ' ');
                    str_append(&o, sv_of(&title));
                }
                str_append_cstr(&o, " -->\n**");
                str_append(&o, sv_of(&look.label));
                if (title.len > 0) {
                    str_append_cstr(&o, ": ");
                    str_append(&o, sv_of(&title));
                }
                str_append_cstr(&o, "**");
                strlist_push(&blocks, sv_of(&o));
                if (b->inlines.len > 0) {
                    Str body = STR_INIT;
                    md_inl(w, &b->inlines, &body);
                    strlist_push_take(&blocks, &body);
                }
                if (b->box_closed) strlist_push_cstr(&blocks, "<!-- /mepml:box -->");
                mepml_box_look_free(&look);
                str_free(&title);
                break;
            }
            case MEPML_BLOCK_BOX_END: strlist_push_cstr(&blocks, "<!-- /mepml:box -->"); break;
            case MEPML_BLOCK_LAYOUT_BEGIN:
                if (mepml_ex_is_tab(b)) {
                    MepmlInlines tt = {NULL, 0, 0};
                    mepml_ex_tab_title(b, &tt);
                    md_inl(w, &tt, &o);
                    mepml_inlines_free(&tt);
                    strlist_push(&blocks, sv_of(&o));
                }
                break;
            case MEPML_BLOCK_RAW: strlist_push(&blocks, sv_of(&b->code)); break;
            case MEPML_BLOCK_COMMAND:
                md_esc(&o, sv_of(&b->text));
                strlist_push(&blocks, sv_of(&o));
                break;
            default: break;  // callouts, comments, meta, imports, citations, slides, defines, layout ends
        }
        str_free(&o);
        str_free(&caption);
    }
    // The bibliography's entries, as mepml, in a comment.
    if (doc->citations.len > 0) {
        Str c = str_from_cstr("<!-- mepml\n");
        citations_mepml(doc, &c);
        str_append_cstr(&c, "\n-->");
        strlist_push_take(&blocks, &c);
    }
    mepml_ex_join(result, &blocks, "\n\n");
    if (w->footnotes.len > 0) {
        str_push(result, '\n');
        for (size_t i = 0; i < w->footnotes.len; i++) {
            str_appendf(result, "\n[^%d]: ", w->footnotes.items[i].number);
            str_append(result, sv_of(&w->footnotes.items[i].text));
        }
    }
    str_push(result, '\n');
    strlist_free(&blocks);
}

void mepml_to_markdown(const MepmlDocument *doc, Str *out) {
    Writer w;
    writer_init(&w, doc);
    md_write(&w, out);
    writer_free(&w);
}

// ===========================================================================
// Org
// ===========================================================================

bool mepml_is_org_block_name(StrView name) {
    static const char *const kNames[] = {"src", "example", "quote", "verse", "center", "comment", "export", "abstract"};
    for (size_t i = 0; i < sizeof(kNames) / sizeof(kNames[0]); i++)
        if (sv_eq_cstr(name, kNames[i])) return true;
    return false;
}

// A paragraph keeps its source line breaks, but a line that would start an
// Org element (a footnote definition, a headline, a list item, a keyword, a
// table row, a drawer) joins the line before it.
static void safe_lines(StrView text, Str *out) {
    StrView rest = text, l;
    bool first = true;
    while (mepml_ex_next_line(&rest, &l)) {
        const StrView t = mepml_ex_trim(l);
        size_t d = 0;
        while (d < t.len && isdigit((unsigned char)t.ptr[d])) ++d;
        size_t stars = 0;
        while (stars < t.len && t.ptr[stars] == '*') ++stars;
        const bool starts_element = sv_starts_with(t, sv_from_cstr("[fn:")) || (stars > 0 && stars < t.len && t.ptr[stars] == ' ') ||
                                    sv_starts_with(t, sv_from_cstr("#")) || sv_starts_with(t, sv_from_cstr("- ")) ||
                                    sv_starts_with(t, sv_from_cstr("+ ")) || sv_starts_with(t, sv_from_cstr("|")) ||
                                    sv_starts_with(t, sv_from_cstr(":")) || (d > 0 && d < t.len && (t.ptr[d] == '.' || t.ptr[d] == ')'));
        if (first) {
            str_set(out, l);
        } else {
            str_push(out, starts_element ? ' ' : '\n');
            str_append(out, starts_element ? t : l);
        }
        first = false;
    }
}

static void safe_lines_take(Str *s) {
    Str out = STR_INIT;
    safe_lines(sv_of(s), &out);
    str_free(s);
    *s = out;
}

// The Org special block a box is written as.
static void org_box_name(StrView kind, Str *out) {
    str_clear(out);
    if (!(mepml_find_box_kind(kind) && !mepml_is_org_block_name(kind))) str_append_cstr(out, "box_");
    str_append(out, kind);
}

// Org has no escape character; a zero-width space in front of a marker
// keeps it literal where it could open -- and only where a closing marker
// follows.
static void org_text(Str *o, StrView t) {
    for (size_t i = 0; i < t.len; ++i) {
        const char c = t.ptr[i];
        const bool could_open = strchr("*/_=~+", c) && (i == 0 || strchr(" \t\n-({'\"", t.ptr[i - 1])) && i + 1 < t.len &&
                                t.ptr[i + 1] != ' ' && t.ptr[i + 1] != '\n';
        bool could_close = false;
        for (size_t k = i + 2; could_open && !could_close && k < t.len; ++k)
            could_close = t.ptr[k] == c && !strchr(" \t\n", t.ptr[k - 1]) && (k + 1 == t.len || strchr(" \t\n-.,;:!?')}\"[", t.ptr[k + 1]));
        if (could_open && could_close) str_append_cstr(o, "\xE2\x80\x8B");
        str_push(o, c);
    }
}

static void org_inl(Writer *w, const MepmlInlines *ins, Str *o);

static void org_node(Writer *w, const MepmlInline *x, Str *o) {
    Str in = STR_INIT;
    org_inl(w, &x->children, &in);
    switch (x->kind) {
        case MEPML_INLINE_TEXT: org_text(o, sv_of(&x->text)); break;
        case MEPML_INLINE_BOLD: md_wrap(o, "*", &in, "*"); break;
        case MEPML_INLINE_ITALIC: md_wrap(o, "/", &in, "/"); break;
        case MEPML_INLINE_UNDERLINE: md_wrap(o, "_", &in, "_"); break;
        case MEPML_INLINE_SUPERSCRIPT: md_wrap(o, "^{", &in, "}"); break;
        case MEPML_INLINE_SUBSCRIPT: md_wrap(o, "_{", &in, "}"); break;
        case MEPML_INLINE_STRIKE:
        case MEPML_INLINE_DELETE: md_wrap(o, "+", &in, "+"); break;
        case MEPML_INLINE_MONO: {
            Str plain = STR_INIT;
            mepml_inline_plain_text(&x->children, &plain);
            md_wrap(o, "=", &plain, "=");
            str_free(&plain);
            break;
        }
        // Org cannot escape inside ~code~, so text with a tilde of its own
        // goes in =verbatim= instead.
        case MEPML_INLINE_VERBATIM: {
            const char *m = sv_find_char(sv_of(&x->text), '~', 0) == SV_NPOS ? "~" : "=";
            md_wrap(o, m, &x->text, m);
            break;
        }
        case MEPML_INLINE_LINK:
            str_append_cstr(o, "[[");
            str_append(o, sv_of(&x->arg));
            md_wrap(o, "][", &in, "]]");
            break;
        case MEPML_INLINE_FOOTNOTE:
            writer_footnote(w, x->number, &in);
            str_appendf(o, "[fn:%d]", x->number);
            break;
        case MEPML_INLINE_CITE: md_wrap(o, "[cite/t:@", &x->text, "]"); break;
        case MEPML_INLINE_CITEP: md_wrap(o, "[cite:@", &x->text, "]"); break;
        case MEPML_INLINE_MATH:
            if (sv_eq_cstr(sv_of(&x->arg), "display")) md_wrap(o, "\\[", &x->text, "\\]");
            else md_wrap(o, "\\(", &x->text, "\\)");
            break;
        case MEPML_INLINE_COMMENT: break;
        case MEPML_INLINE_RAW: str_append(o, sv_of(&x->text)); break;
        case MEPML_INLINE_COMMAND: {
            Str call = STR_INIT;
            str_push(&call, '\\');
            str_append(&call, sv_of(&x->arg));
            str_push(&call, '(');
            str_append(&call, sv_of(&x->text));
            str_push(&call, ')');
            org_text(o, sv_of(&call));
            str_free(&call);
            break;
        }
        // No org equivalent: the text, unstyled.
        default: str_append(o, sv_of(&in)); break;
    }
    str_free(&in);
}

// Adjacent text (an escaped marker is a node of its own) is escaped as
// one, so org_text sees what is around each marker.
static void org_inl(Writer *w, const MepmlInlines *ins, Str *o) {
    Str text = STR_INIT;
    for (size_t i = 0; i < ins->len; i++) {
        const MepmlInline *x = &ins->items[i];
        if (x->kind == MEPML_INLINE_TEXT) {
            str_append(&text, sv_of(&x->text));
            continue;
        }
        org_text(o, sv_of(&text));
        org_node(w, x, o);
        str_clear(&text);
    }
    org_text(o, sv_of(&text));
    str_free(&text);
}

static void org_code_block(const MepmlBlock *b, bool show_code, bool show_results, const Str *cap, StrList *blocks) {
    Str args = STR_INIT;
    for (size_t i = 0; i < b->options.len; i++) {
        const MepmlOption *op = &b->options.items[i];
        if (b->include.len == 0 || !is_include_option(sv_of(&op->name))) {
            str_append_cstr(&args, " :");
            str_append(&args, sv_of(&op->name));
            str_push(&args, ' ');
            str_append(&args, sv_of(&op->value.s));
        }
    }
    Str body = STR_INIT;
    StrView rest = sv_of(&b->code), l;
    // Org reads a body line starting with `*` or `#+` as structure unless
    // it is escaped with a comma.
    while (mepml_ex_next_line(&rest, &l)) {
        const StrView t = mepml_ex_trim(l);
        if (t.len > 0 && (t.ptr[0] == '*' || sv_starts_with(t, sv_from_cstr("#+")) || sv_starts_with(t, sv_from_cstr(",*")))) str_push(&body, ',');
        str_append(&body, l);
        str_push(&body, '\n');
    }
    Str out = STR_INIT;
    if (show_code) {
        str_append_cstr(&out, "#+begin_src ");
        if (b->lang.len == 0) str_append_cstr(&out, "text");
        else str_append(&out, sv_of(&b->lang));
        str_append(&out, sv_of(&args));
        str_push(&out, '\n');
        str_append(&out, sv_of(&body));
        str_append_cstr(&out, "#+end_src");
    }
    if (!show_results) {
    } else if (b->result_line_start >= 0 && sv_eq_cstr(sv_of(&b->result_format), "html")) {
        // org-babel's own form for `:results html`.
        if (out.len > 0) str_append_cstr(&out, "\n\n");
        str_append_cstr(&out, "#+RESULTS:\n#+begin_export html\n");
        mepml_ex_join(&out, &b->result_lines, "\n");
        str_append_cstr(&out, "\n#+end_export");
    } else if (b->result_line_start >= 0 && !sv_eq_cstr(sv_of(&b->result_format), "markdown")) {
        if (out.len > 0) str_append_cstr(&out, "\n\n");
        if (b->result_images.len > 0) str_append(&out, sv_of(cap));
        str_append_cstr(&out, "#+RESULTS:");
        Str img = STR_INIT;
        for (size_t i = 0; i < b->result_lines.len; i++) {
            const StrView rl = sv_of(&b->result_lines.items[i]);
            str_push(&out, '\n');
            if (mepml_ex_result_image(rl, &img)) {
                str_append_cstr(&out, "[[file:");
                str_append(&out, sv_of(&img));
                str_append_cstr(&out, "]]");
            } else {
                str_append_cstr(&out, ": ");
                str_append(&out, rl);
            }
        }
        str_free(&img);
    }
    if (out.len > 0) strlist_push(blocks, sv_of(&out));
    str_free(&out);
    str_free(&body);
    str_free(&args);
}

static void org_table(Writer *w, const MepmlBlock *b, const Str *cap, StrList *blocks) {
    // Columns are padded to their widest cell, the way org-mode aligns a
    // table itself.
    ARRAY(size_t) width = ARRAY_INIT;
    StrList cells = STRLIST_INIT;
    ARRAY(size_t) row_start = ARRAY_INIT;
    for (size_t r = 0; r < b->rows.len; r++) {
        const MepmlTableRow *row = &b->rows.items[r];
        array_push(&row_start, cells.len);
        for (size_t c = 0; c < row->len; ++c) {
            Str cell = STR_INIT;
            org_inl(w, &row->items[c].content, &cell);
            mepml_ex_unwrap(&cell);
            if (width.len <= c) array_push(&width, (size_t)0);
            const size_t wd = utf8_width(sv_of(&cell));
            if (wd > width.items[c]) width.items[c] = wd;
            strlist_push_take(&cells, &cell);
        }
    }
    StrList lines = STRLIST_INIT;
    for (size_t r = 0; r < b->rows.len; ++r) {
        const size_t n = b->rows.items[r].len, s = row_start.items[r];
        Str o = str_from_cstr("|");
        for (size_t c = 0; c < n; ++c) {
            const StrView cell = sv_of(&cells.items[s + c]);
            str_push(&o, ' ');
            str_append(&o, cell);
            str_put_n(&o, ' ', width.items[c] - utf8_width(cell));
            str_append_cstr(&o, " |");
        }
        strlist_push_take(&lines, &o);
        if ((int)r + 1 == b->header_rows) {
            Str sep = str_from_cstr("|");
            for (size_t c = 0; c < n; ++c) {
                if (c) str_push(&sep, '+');
                str_put_n(&sep, '-', width.items[c] + 2);
            }
            str_push(&sep, '|');
            strlist_push_take(&lines, &sep);
        }
    }
    Str o = STR_INIT;
    str_append(&o, sv_of(cap));
    mepml_ex_join(&o, &lines, "\n");
    strlist_push_take(blocks, &o);
    strlist_free(&lines);
    strlist_free(&cells);
    array_free(&width);
    array_free(&row_start);
}

static void org_write(Writer *w, Str *result) {
    const MepmlDocument *doc = w->doc;
    StrList blocks = STRLIST_INIT;
    {
        Str head = STR_INIT;
        for (size_t i = 0; i < doc->meta.len; i++) {
            const StrView name = sv_of(&doc->meta.items[i].name);
            if (name.len == 0 || mepml_ex_lower_eq(name, "import") || mepml_ex_is_build_key(name)) continue;  // inlined already
            if (head.len > 0) str_push(&head, '\n');
            str_append_cstr(&head, "#+");
            for (size_t k = 0; k < name.len; k++) str_push(&head, (char)toupper((unsigned char)name.ptr[k]));
            str_append_cstr(&head, ": ");
            str_append(&head, sv_of(&doc->meta.items[i].value));
        }
        if (head.len > 0) strlist_push(&blocks, sv_of(&head));
        str_free(&head);
    }
    for (size_t bi = 0; bi < doc->blocks.len; ++bi) {
        const MepmlBlock *b = &doc->blocks.items[bi];
        if (block_hidden(w, bi)) continue;
        bool show_code, show_results;
        code_exports(w, b, &show_code, &show_results);
        Str cap = STR_INIT;
        if (b->caption_inlines.len > 0) {
            Str c = STR_INIT;
            org_inl(w, &b->caption_inlines, &c);
            mepml_ex_unwrap(&c);
            str_append_cstr(&cap, "#+CAPTION: ");
            str_append(&cap, sv_of(&c));
            str_push(&cap, '\n');
            str_free(&c);
        }
        Str o = STR_INIT;
        switch (b->kind) {
            case MEPML_BLOCK_PARAGRAPH:
                org_inl(w, &b->inlines, &o);
                safe_lines_take(&o);
                strlist_push(&blocks, sv_of(&o));
                break;
            case MEPML_BLOCK_HEADING: {
                Str t = STR_INIT;
                org_inl(w, &b->inlines, &t);
                mepml_ex_unwrap(&t);
                str_put_n(&o, '*', (size_t)b->level);
                str_push(&o, ' ');
                str_append(&o, sv_of(&t));
                strlist_push(&blocks, sv_of(&o));
                str_free(&t);
                break;
            }
            // (A callout -- `// NOTE: ...` -- is a comment like any other.)
            case MEPML_BLOCK_CALLOUT:
            case MEPML_BLOCK_COMMENT: {
                StrView rest = sv_of(&b->text), l;
                bool first = true;
                while (mepml_ex_next_line(&rest, &l)) {
                    if (!first) str_push(&o, '\n');
                    first = false;
                    const size_t p = sv_find(l, sv_from_cstr("//"), 0);
                    str_push(&o, '#');
                    if (p == SV_NPOS) {
                        str_append(&o, l);
                    } else {
                        str_push(&o, ' ');
                        str_append(&o, mepml_ex_trim(sv_tail(l, p + 2)));
                    }
                }
                strlist_push(&blocks, sv_of(&o));
                break;
            }
            case MEPML_BLOCK_MATH_BLOCK:
                str_append(&o, sv_of(&cap));
                str_append_cstr(&o, "\\[\n");
                str_append(&o, sv_of(&b->code));
                str_append_cstr(&o, "\n\\]");
                strlist_push(&blocks, sv_of(&o));
                break;
            case MEPML_BLOCK_CODE: org_code_block(b, show_code, show_results, &cap, &blocks); break;
            // (#+ATTR_HTML's :alt is what Org's own HTML export reads a picture as.)
            case MEPML_BLOCK_IMAGE:
            case MEPML_BLOCK_VIDEO:
                str_append(&o, sv_of(&cap));
                if (b->alt_line >= 0) {
                    str_append_cstr(&o, "#+ATTR_HTML: :alt ");
                    str_append(&o, sv_of(&b->alt));
                    str_push(&o, '\n');
                }
                str_append_cstr(&o, "[[file:");
                str_append(&o, sv_of(&b->value));
                str_append_cstr(&o, "]]");
                strlist_push(&blocks, sv_of(&o));
                break;
            case MEPML_BLOCK_SVG:
            case MEPML_BLOCK_HTML:
                str_append(&o, sv_of(&cap));
                str_append_cstr(&o, "#+begin_export html\n");
                str_append(&o, sv_of(&b->code));
                str_append_cstr(&o, "\n#+end_export");
                strlist_push(&blocks, sv_of(&o));
                break;
            case MEPML_BLOCK_TABLE: org_table(w, b, &cap, &blocks); break;
            case MEPML_BLOCK_LIST: {
                StrList lines = STRLIST_INIT;
                Str m = STR_INIT;
                for (size_t i = 0; i < b->items.len; i++) {
                    const MepmlListItem *it = &b->items.items[i];
                    list_marker(it, "- ", "[X] ", &m);
                    Str content = STR_INIT;
                    org_inl(w, &it->content, &content);
                    safe_lines_take(&content);
                    list_item_lines(&lines, sv_of(&content), &m, (size_t)it->indent, false);
                    str_free(&content);
                }
                mepml_ex_join(&o, &lines, "\n");
                strlist_push(&blocks, sv_of(&o));
                str_free(&m);
                strlist_free(&lines);
                break;
            }
            case MEPML_BLOCK_RULE: strlist_push_cstr(&blocks, "-----"); break;
            case MEPML_BLOCK_BIBLIOGRAPHY: {
                str_append_cstr(&o, "# mepml:bibliography\n* References");
                for (size_t k = 0; k < doc->cite_order.len; k++) {
                    const MepmlCitation *c = mepml_ex_find_citation(doc, sv_of(&doc->cite_order.items[k]));
                    if (!c) abort();  // (std::map::at threw)
                    MepmlBibEntryParts e = {STR_INIT, STR_INIT, STR_INIT};
                    mepml_bib_entry(c, &e);
                    str_append_cstr(&o, "\n1. ");
                    str_append(&o, sv_of(&e.lead));
                    if (e.title.len > 0) {
                        str_push(&o, '/');
                        str_append(&o, sv_of(&e.title));
                        str_push(&o, '/');
                    }
                    str_append(&o, sv_of(&e.rest));
                    mepml_bib_entry_parts_free(&e);
                }
                strlist_push(&blocks, sv_of(&o));
                break;
            }
            case MEPML_BLOCK_TABLE_OF_CONTENTS: strlist_push_cstr(&blocks, "#+TOC: headlines 3"); break;
            case MEPML_BLOCK_ABSTRACT: {
                // Org's own convention (ox-latex makes it LaTeX's abstract).
                str_append_cstr(&o, "#+begin_abstract\n");
                MepmlInlinesList paras = {NULL, 0, 0};
                mepml_abstract_paragraphs(b, &paras);
                for (size_t k = 0; k < paras.len; k++) {
                    if (k) str_append_cstr(&o, "\n\n");
                    Str p = STR_INIT;
                    org_inl(w, &paras.items[k], &p);
                    safe_lines_take(&p);
                    str_append(&o, sv_of(&p));
                    str_free(&p);
                }
                mepml_inlines_list_free(&paras);
                str_append_cstr(&o, "\n#+end_abstract");
                strlist_push(&blocks, sv_of(&o));
                break;
            }
            // Org's special blocks: #+begin_definition Title ... #+end_definition.
            case MEPML_BLOCK_BOX_BEGIN: {
                Str title = STR_INIT, name = STR_INIT;
                if (b->caption_inlines.len > 0) {
                    org_inl(w, &b->caption_inlines, &title);
                    safe_lines_take(&title);
                }
                org_box_name(sv_of(&b->keyword), &name);
                str_append_cstr(&o, "#+begin_");
                str_append(&o, sv_of(&name));
                if (title.len > 0) {
                    str_push(&o, ' ');
                    str_append(&o, sv_of(&title));
                }
                if (b->inlines.len > 0) {
                    Str body = STR_INIT;
                    org_inl(w, &b->inlines, &body);
                    safe_lines_take(&body);
                    str_push(&o, '\n');
                    str_append(&o, sv_of(&body));
                    str_free(&body);
                }
                if (b->box_closed) {
                    str_append_cstr(&o, "\n#+end_");
                    str_append(&o, sv_of(&name));
                }
                strlist_push(&blocks, sv_of(&o));
                str_free(&title);
                str_free(&name);
                break;
            }
            case MEPML_BLOCK_BOX_END: {
                Str name = STR_INIT;
                org_box_name(sv_of(&b->keyword), &name);
                str_append_cstr(&o, "#+end_");
                str_append(&o, sv_of(&name));
                strlist_push(&blocks, sv_of(&o));
                str_free(&name);
                break;
            }
            case MEPML_BLOCK_LAYOUT_BEGIN:
                if (mepml_ex_is_tab(b)) {
                    MepmlInlines tt = {NULL, 0, 0};
                    mepml_ex_tab_title(b, &tt);
                    org_inl(w, &tt, &o);
                    mepml_inlines_free(&tt);
                    strlist_push(&blocks, sv_of(&o));
                }
                break;
            case MEPML_BLOCK_RAW: strlist_push(&blocks, sv_of(&b->code)); break;
            case MEPML_BLOCK_COMMAND: {
                Str t = STR_INIT;
                org_text(&t, sv_of(&b->text));
                safe_lines(sv_of(&t), &o);
                strlist_push(&blocks, sv_of(&o));
                str_free(&t);
                break;
            }
            default: break;
        }
        str_free(&o);
        str_free(&cap);
    }
    if (doc->citations.len > 0) {
        Str c = str_from_cstr("#+begin_comment\nmepml\n");
        citations_mepml(doc, &c);
        str_append_cstr(&c, "\n#+end_comment");
        strlist_push_take(&blocks, &c);
    }
    mepml_ex_join(result, &blocks, "\n\n");
    if (w->footnotes.len > 0) {
        str_append_cstr(result, "\n\n* Footnotes\n");
        for (size_t i = 0; i < w->footnotes.len; i++) {
            str_appendf(result, "\n[fn:%d] ", w->footnotes.items[i].number);
            str_append(result, sv_of(&w->footnotes.items[i].text));
        }
    }
    str_push(result, '\n');
    strlist_free(&blocks);
}

void mepml_to_org(const MepmlDocument *doc, Str *out) {
    Writer w;
    writer_init(&w, doc);
    org_write(&w, out);
    writer_free(&w);
}

// ===========================================================================
// Plain text
// ===========================================================================

static void text_inl(Writer *w, const MepmlInlines *ins, Str *o) {
    for (size_t i = 0; i < ins->len; i++) {
        const MepmlInline *x = &ins->items[i];
        if (x->kind == MEPML_INLINE_TEXT || x->kind == MEPML_INLINE_VERBATIM || x->kind == MEPML_INLINE_RAW) {
            str_append(o, sv_of(&x->text));
        } else if (x->kind == MEPML_INLINE_MATH) {
            str_append(o, sv_of(&x->text));
        } else if (x->kind == MEPML_INLINE_COMMAND) {
            str_push(o, '\\');  // no \define: as written
            str_append(o, sv_of(&x->arg));
            str_push(o, '(');
            str_append(o, sv_of(&x->text));
            str_push(o, ')');
        } else if (x->kind == MEPML_INLINE_FOOTNOTE) {
            Str in = STR_INIT;
            text_inl(w, &x->children, &in);
            writer_footnote(w, x->number, &in);
            str_appendf(o, "[%d]", x->number);
        } else if (x->kind == MEPML_INLINE_CITE || x->kind == MEPML_INLINE_CITEP) {
            Str label = STR_INIT;
            mepml_cite_label(w->doc, sv_of(&x->text), x->kind == MEPML_INLINE_CITEP, &label);
            str_append(o, sv_of(&label));
            str_free(&label);
        } else if (x->kind == MEPML_INLINE_LINK) {
            Str t = STR_INIT, target = STR_INIT;
            text_inl(w, &x->children, &t);
            mepml_link_target(sv_of(&x->arg), &target);
            str_append(o, sv_of(&t));
            if (!sv_eq(sv_of(&t), sv_of(&target))) {
                str_append_cstr(o, " <");
                str_append(o, sv_of(&target));
                str_push(o, '>');
            }
            str_free(&t);
            str_free(&target);
        } else if (x->kind != MEPML_INLINE_COMMENT) {
            text_inl(w, &x->children, o);
        }
    }
}

static void text_table(Writer *w, const MepmlBlock *b, const Str *cap, StrList *blocks) {
    ARRAY(size_t) width = ARRAY_INIT;
    StrList cells = STRLIST_INIT;
    ARRAY(size_t) row_start = ARRAY_INIT;
    for (size_t r = 0; r < b->rows.len; r++) {
        const MepmlTableRow *row = &b->rows.items[r];
        array_push(&row_start, cells.len);
        for (size_t c = 0; c < row->len; ++c) {
            Str cell = STR_INIT;
            text_inl(w, &row->items[c].content, &cell);
            mepml_ex_unwrap(&cell);
            while (width.len <= c) array_push(&width, (size_t)0);
            if (cell.len > width.items[c]) width.items[c] = cell.len;
            strlist_push_take(&cells, &cell);
        }
    }
    StrList lines = STRLIST_INIT;
    for (size_t r = 0; r < b->rows.len; ++r) {
        const size_t n = b->rows.items[r].len, s = row_start.items[r];
        Str o = STR_INIT;
        for (size_t c = 0; c < n; ++c) {
            const Str *cell = &cells.items[s + c];
            if (c) str_append_cstr(&o, "  ");
            str_append(&o, sv_of(cell));
            str_put_n(&o, ' ', width.items[c] - cell->len);
        }
        strlist_push(&lines, mepml_ex_trim(sv_of(&o)));
        str_free(&o);
        if ((int)r + 1 == b->header_rows) {
            Str sep = STR_INIT;
            for (size_t c = 0; c < width.len; ++c) {
                if (c) str_append_cstr(&sep, "  ");
                str_put_n(&sep, '-', width.items[c]);
            }
            strlist_push_take(&lines, &sep);
        }
    }
    Str o = STR_INIT;
    mepml_ex_join(&o, &lines, "\n");
    str_append(&o, sv_of(cap));
    strlist_push_take(blocks, &o);
    strlist_free(&lines);
    strlist_free(&cells);
    array_free(&width);
    array_free(&row_start);
}

static void text_write(Writer *w, Str *result) {
    const MepmlDocument *doc = w->doc;
    StrList blocks = STRLIST_INIT;
    if (doc->title.len > 0) {
        Str t = str_from(sv_of(&doc->title));
        str_push(&t, '\n');
        str_put_n(&t, '=', doc->title.len);
        strlist_push_take(&blocks, &t);
    }
    for (size_t bi = 0; bi < doc->blocks.len; ++bi) {
        const MepmlBlock *b = &doc->blocks.items[bi];
        if (block_hidden(w, bi)) continue;
        bool show_code, show_results;
        code_exports(w, b, &show_code, &show_results);
        Str cap = STR_INIT;
        if (b->caption_inlines.len > 0) {
            const Str *label = block_label(w, bi);
            str_push(&cap, '\n');
            if (label->len > 0) {
                str_append(&cap, sv_of(label));
                str_append_cstr(&cap, ": ");
            }
            text_inl(w, &b->caption_inlines, &cap);
        }
        Str o = STR_INIT;
        switch (b->kind) {
            case MEPML_BLOCK_PARAGRAPH:
                text_inl(w, &b->inlines, &o);
                strlist_push(&blocks, sv_of(&o));
                break;
            case MEPML_BLOCK_HEADING: {
                text_inl(w, &b->inlines, &o);
                mepml_ex_unwrap(&o);
                const size_t n = o.len;
                str_push(&o, '\n');
                str_put_n(&o, b->level == 1 ? '=' : '-', n);
                strlist_push(&blocks, sv_of(&o));
                break;
            }
            case MEPML_BLOCK_MATH_BLOCK:
                str_append_cstr(&o, "    ");
                str_append(&o, sv_of(&b->code));
                str_append(&o, sv_of(&cap));
                strlist_push(&blocks, sv_of(&o));
                break;
            case MEPML_BLOCK_CODE: {
                StrView rest = sv_of(&b->code), l;
                while (show_code && mepml_ex_next_line(&rest, &l)) {
                    str_append_cstr(&o, "    ");
                    str_append(&o, l);
                    str_push(&o, '\n');
                }
                // Without the code, the output is set in as it would be printed.
                const char *lead = show_code ? "    > " : "    ";
                StrList rls = STRLIST_INIT;
                if (show_results) mepml_ex_result_text_lines(b, &rls);
                Str img = STR_INIT;
                for (size_t i = 0; i < rls.len; i++) {
                    const StrView rl = sv_of(&rls.items[i]);
                    str_append_cstr(&o, lead);
                    if (b->result_format.len == 0 && mepml_ex_result_image(rl, &img)) {
                        str_append_cstr(&o, mepml_is_video_path(sv_of(&img)) ? "[video: " : "[figure: ");
                        str_append(&o, sv_of(&img));
                        str_push(&o, ']');
                    } else {
                        str_append(&o, rl);
                    }
                    str_push(&o, '\n');
                }
                str_free(&img);
                strlist_free(&rls);
                if (o.len > 0) str_truncate(&o, o.len - 1);
                if (o.len > 0) {
                    str_append(&o, sv_of(&cap));
                    strlist_push(&blocks, sv_of(&o));
                }
                break;
            }
            case MEPML_BLOCK_IMAGE:
            case MEPML_BLOCK_VIDEO:
                str_append_cstr(&o, b->kind == MEPML_BLOCK_IMAGE ? "[figure: " : "[video: ");
                str_append(&o, sv_of(&b->value));
                str_push(&o, ']');
                str_append(&o, sv_of(&cap));
                strlist_push(&blocks, sv_of(&o));
                break;
            case MEPML_BLOCK_SVG:
                str_append_cstr(&o, "[figure");
                if (b->alt.len > 0) {
                    str_append_cstr(&o, ": ");
                    str_append(&o, sv_of(&b->alt));
                }
                str_push(&o, ']');
                str_append(&o, sv_of(&cap));
                strlist_push(&blocks, sv_of(&o));
                break;
            case MEPML_BLOCK_HTML:
                mepml_ex_markup_stand_in(b, &o);
                str_append(&o, sv_of(&cap));
                if (o.len > 0) strlist_push(&blocks, sv_of(&o));
                break;
            case MEPML_BLOCK_TABLE: text_table(w, b, &cap, &blocks); break;
            case MEPML_BLOCK_LIST: {
                for (size_t i = 0; i < b->items.len; i++) {
                    const MepmlListItem *it = &b->items.items[i];
                    if (i) str_push(&o, '\n');
                    str_put_n(&o, ' ', (size_t)it->indent);
                    if (it->ordered) str_appendf(&o, "%d. ", it->number);
                    else str_append_cstr(&o, "* ");
                    if (it->checkbox >= 0) str_append_cstr(&o, it->checkbox ? "[x] " : "[ ] ");
                    Str content = STR_INIT;
                    text_inl(w, &it->content, &content);
                    mepml_ex_unwrap(&content);
                    str_append(&o, sv_of(&content));
                    str_free(&content);
                }
                strlist_push(&blocks, sv_of(&o));
                break;
            }
            case MEPML_BLOCK_RULE: str_put_n(&o, '-', 40); strlist_push(&blocks, sv_of(&o)); break;
            case MEPML_BLOCK_BIBLIOGRAPHY:
            case MEPML_BLOCK_TABLE_OF_CONTENTS: {
                MepmlRenderedLines lines = {NULL, 0, 0};
                if (b->kind == MEPML_BLOCK_BIBLIOGRAPHY) mepml_render_bibliography(doc, 78, &lines);
                else mepml_render_toc(doc, 78, &lines);
                for (size_t i = 0; i < lines.len; i++) {
                    if (i) str_push(&o, '\n');
                    str_append(&o, sv_of(&lines.items[i].text));
                }
                mepml_rendered_lines_free(&lines);
                strlist_push(&blocks, sv_of(&o));
                break;
            }
            case MEPML_BLOCK_ABSTRACT: {
                str_append_cstr(&o, "Abstract");
                MepmlInlinesList paras = {NULL, 0, 0};
                mepml_abstract_paragraphs(b, &paras);
                for (size_t k = 0; k < paras.len; k++) {
                    str_append_cstr(&o, "\n\n");
                    text_inl(w, &paras.items[k], &o);
                }
                mepml_inlines_list_free(&paras);
                strlist_push(&blocks, sv_of(&o));
                break;
            }
            case MEPML_BLOCK_BOX_BEGIN:
                mepml_box_heading_doc(doc, b, &o);
                if (b->inlines.len > 0) {
                    str_append_cstr(&o, ". ");
                    text_inl(w, &b->inlines, &o);
                }
                strlist_push(&blocks, sv_of(&o));
                break;
            case MEPML_BLOCK_LAYOUT_BEGIN:
                if (mepml_ex_is_tab(b)) {
                    MepmlInlines tt = {NULL, 0, 0};
                    mepml_ex_tab_title(b, &tt);
                    text_inl(w, &tt, &o);
                    mepml_inlines_free(&tt);
                    strlist_push(&blocks, sv_of(&o));
                }
                break;
            case MEPML_BLOCK_RAW: strlist_push(&blocks, sv_of(&b->code)); break;
            case MEPML_BLOCK_COMMAND: strlist_push(&blocks, sv_of(&b->text)); break;
            default: break;
        }
        str_free(&o);
        str_free(&cap);
    }
    mepml_ex_join(result, &blocks, "\n\n");
    if (w->footnotes.len > 0) {
        str_append_cstr(result, "\n\n");
        str_put_n(result, '-', 20);
        for (size_t i = 0; i < w->footnotes.len; i++) {
            str_appendf(result, "\n[%d] ", w->footnotes.items[i].number);
            str_append(result, sv_of(&w->footnotes.items[i].text));
        }
    }
    str_push(result, '\n');
    strlist_free(&blocks);
}

void mepml_to_plain_text(const MepmlDocument *doc, Str *out) {
    Writer w;
    writer_init(&w, doc);
    text_write(&w, out);
    writer_free(&w);
}
