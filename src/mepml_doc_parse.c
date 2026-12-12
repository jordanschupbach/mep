// mepml's block parser (mepml_doc.h): the line classifiers, the parser
// that turns a document's lines into blocks, and the passes after it
// (citations, user commands, footnote numbers); with the small queries on
// a parsed document that sit beside it (headers, slides, figures, labels).
// The inline parser it calls is mepml_doc.c's (mepml__parse_range).

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/str.h"
#include "mepml_doc.h"
#include "mepml_doc_internal.h"

// ---------------------------------------------------------------------------
// Small helpers over views.

static StrView V(const Str *s) { return str_view(s); }
static bool starts(StrView s, const char *lit) { return sv_starts_with(s, sv_from_cstr(lit)); }
static bool eq(StrView s, const char *lit) { return sv_eq_cstr(s, lit); }
static int Len(StrView s) { return (int)s.len; }
static char At(StrView s, int i) { return mepml__at(s, i); }
static StrView Sub(StrView s, int b, int e) { return mepml__sub(s, b, e); }
static StrView Trim(StrView s) { return mepml__trim(s); }
static bool IsSpace(char c) { return mepml__is_space(c); }
static bool IsDigit(char c) { return mepml__is_digit(c); }
static bool IsAlpha(char c) { return mepml__is_alpha(c); }
static bool IsUpper(char c) { return mepml__is_upper(c); }
static int Indent(StrView s) { return mepml__indent(s); }
// std::string::find of a C string from `from` (npos past the end).
static size_t find_str(StrView s, const char *needle, size_t from) { return sv_find(s, sv_from_cstr(needle), from); }
// s[pos, end): std::string::substr(pos) with pos <= size.
static StrView tail(StrView s, size_t pos) { return sv_tail(s, pos); }
static bool in_set(StrView s, const char *const *set, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (eq(s, set[i])) return true;
    return false;
}
static bool lower_in_set(StrView s, const char *const *set, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (mepml__lower_eq(s, set[i])) return true;
    return false;
}
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

// ---------------------------------------------------------------------------
// Block parser

static bool IsBibtexType(StrView name) {
    static const char *const k[] = {"article",   "book",          "booklet",      "conference",
                                    "inbook",    "incollection",  "inproceedings", "manual",
                                    "mastersthesis", "misc",      "phdthesis",    "proceedings",
                                    "techreport", "unpublished",  "online",       "software"};
    return lower_in_set(name, k, COUNT(k));
}

static int HeadingLevel(StrView line) {
    int n = 0;
    while (n < Len(line) && line.ptr[n] == '>') ++n;
    if (n == 0 || n > 6) return 0;
    if (n == Len(line)) return n;  // an empty heading still reads as one
    return line.ptr[n] == ' ' || line.ptr[n] == '\t' ? n : 0;
}

static bool IsRule(StrView t) {
    if (t.len < 3) return false;
    char c = t.ptr[0];
    if (c != '-' && c != '=' && c != '_' && c != '*') return false;
    for (size_t k = 0; k < t.len; k++)
        if (t.ptr[k] != c) return false;
    return true;
}

static bool IsFence(StrView t) { return starts(t, "```"); }

static bool IsTableRow(StrView t) { return t.len >= 2 && t.ptr[0] == '|' && t.ptr[t.len - 1] == '|'; }

// --- SVG and HTML written into the document (MEPML_BLOCK_SVG / _HTML).

static bool IsTagNameChar(char c) { return IsAlpha(c) || IsDigit(c) || c == '-' || c == ':'; }

// Elements that have no closing tag: their opening tag is the whole element.
static bool IsVoidTag(StrView tag) {
    static const char *const k[] = {"area", "base", "br",   "col",   "embed",  "hr",    "img",
                                    "input", "link", "meta", "param", "source", "track", "wbr"};
    return in_set(tag, k, COUNT(k));
}

// The tag a line opens a markup block with: "svg", or an HTML element that
// stands as a block of its own (CommonMark's HTML block tags, with the
// media and raw-text elements) -- "div", "table", "details" ...; a doctype
// opens an "html" one. "" for any other line, which leaves `<x>` (small
// text) and inline tags in prose alone. Appended to *out.
static void MarkupTagAt(StrView line, Str *out) {
    static const char *const k[] = {
        "address", "article",  "aside",    "audio",    "base",     "basefont", "blockquote", "body",    "canvas",
        "caption", "center",   "col",      "colgroup", "dd",       "details",  "dialog",     "dir",     "div",
        "dl",      "dt",       "embed",    "fieldset", "figcaption", "figure", "footer",     "form",    "frame",
        "frameset", "h1",      "h2",       "h3",       "h4",       "h5",       "h6",         "head",    "header",
        "hr",      "html",     "iframe",   "img",      "legend",   "li",       "link",       "main",    "menu",
        "menuitem", "nav",     "noframes", "object",   "ol",       "optgroup", "option",     "p",       "param",
        "picture", "pre",      "script",   "search",   "section",  "style",    "summary",    "table",   "tbody",
        "td",      "textarea", "tfoot",    "th",       "thead",    "title",    "tr",         "track",   "ul",
        "video",
    };
    const int at = Indent(line);
    if (At(line, at) != '<') return;
    if (mepml__lower_eq(Sub(line, at, at + 9), "<!doctype")) {
        str_append_cstr(out, "html");
        return;
    }
    int e = at + 1;
    while (IsTagNameChar(At(line, e))) ++e;
    Str tag = STR_INIT;
    mepml__lower(Sub(line, at + 1, e), &tag);
    const char next = At(line, e);
    if (next != '\0' && next != '>' && next != '/' && !IsSpace(next)) {
        str_free(&tag);
        return;
    }
    if (eq(V(&tag), "svg") || in_set(V(&tag), k, COUNT(k))) str_append(out, V(&tag));
    str_free(&tag);
}
static bool HasMarkupTag(StrView line) {
    Str t = STR_INIT;
    MarkupTagAt(line, &t);
    const bool has = t.len > 0;
    str_free(&t);
    return has;
}

// Where a markup block opened on lines[first] with `tag` ends: the line on
// which its element closes -- its `</tag>` balancing every `<tag` inside it
// (comments and quoted attribute values skipped), or its opening tag itself
// for an `<x/>` or a void element. -1 when it never closes.
static int MarkupBlockEnd(const StrView *lines, size_t nlines, int first, StrView tag) {
    int depth = 0;
    bool in_comment = false, in_tag = false, closing = false, counted = false;
    char quote = 0, prev = 0;
    for (int k = first; k < (int)nlines; ++k) {
        const StrView s = lines[k];
        for (int p = 0; p < Len(s); ++p) {
            const char c = s.ptr[p];
            if (in_comment) {
                if (c == '>' && p >= 2 && s.ptr[p - 1] == '-' && s.ptr[p - 2] == '-') in_comment = false;
                continue;
            }
            if (in_tag) {
                // Inside one of our tags, up to its `>`.
                if (quote) {
                    if (c == quote) quote = 0;
                } else if (c == '"' || c == '\'') {
                    quote = c;
                } else if (c == '>') {
                    in_tag = false;
                    if (closing) --depth;
                    else if (prev != '/' && !IsVoidTag(tag)) ++depth;
                    if (depth <= 0) return k;
                }
                if (!IsSpace(c)) prev = c;
                continue;
            }
            if (c != '<') continue;
            if (mepml__starts_at(s, p, "<!--")) {
                in_comment = true;
                p += 3;
                continue;
            }
            const bool close = At(s, p + 1) == '/';
            int e = p + 1 + (close ? 1 : 0);
            const int name_at = e;
            while (IsTagNameChar(At(s, e))) ++e;
            const char next = At(s, e);
            Str low = STR_INIT;
            mepml__lower(Sub(s, name_at, e), &low);
            const bool same = sv_eq(V(&low), tag);
            str_free(&low);
            if (!same || (next != '\0' && next != '>' && next != '/' && !IsSpace(next))) continue;
            // A stray `</tag>` before the element opens is not its end.
            if (close && !counted) continue;
            counted = true;
            in_tag = true;
            closing = close;
            prev = 0;
            p = e - 1;
        }
    }
    return -1;
}

// A `|---|:--:|` row: at least one pipe, and every cell dashes (or `=`)
// with optional alignment colons.
static bool IsDelimiterRow(StrView s, size_t *cells_out) {
    MepmlIntPairs cells = {NULL, 0, 0};
    mepml_table_cells(s, &cells);
    bool ok = cells.len > 0;
    for (size_t i = 0; ok && i < cells.len; i++) {
        const StrView t = Trim(Sub(s, cells.items[i].first, cells.items[i].second));
        if (t.len == 0) ok = false;
        for (size_t k = 0; ok && k < t.len; k++)
            if (t.ptr[k] != '-' && t.ptr[k] != ':' && t.ptr[k] != '=') ok = false;
    }
    if (ok && cells_out) *cells_out = cells.len;
    free(cells.items);
    return ok;
}
static size_t CellCount(StrView s) {
    MepmlIntPairs cells = {NULL, 0, 0};
    mepml_table_cells(s, &cells);
    const size_t n = cells.len;
    free(cells.items);
    return n;
}

// A list item's marker: "- ", "* ", "+ ", "12. ", "3) ". Returns the byte
// length of indent+marker+space, 0 if not an item.
static int ListMarker(StrView line, bool *ordered, int *number) {
    int i = Indent(line);
    char c = At(line, i);
    int j = i;
    if (c == '-' || c == '*' || c == '+') {
        j = i + 1;
        *ordered = false;
    } else if (IsDigit(c)) {
        while (IsDigit(At(line, j))) ++j;
        if (j - i > 9 || (At(line, j) != '.' && At(line, j) != ')')) return 0;
        char buf[16];
        memcpy(buf, line.ptr + i, (size_t)(j - i));
        buf[j - i] = '\0';
        *number = atoi(buf);
        *ordered = true;
        ++j;
    } else {
        return 0;
    }
    if (At(line, j) != ' ' && At(line, j) != '\t') return 0;
    while (At(line, j) == ' ' || At(line, j) == '\t') ++j;
    return j;
}

static bool IsListItem(StrView line) {
    bool o = false;
    int n = 0;
    return !IsRule(Trim(line)) && ListMarker(line, &o, &n) > 0;
}

// "// KEYWORD:" -> KEYWORD (a view into `line`), else "".
static StrView CalloutKeyword(StrView line) {
    const StrView none = sv_make("", 0);
    StrView t = Trim(line);
    if (!starts(t, "//") || starts(t, "//?")) return none;
    size_t k = 2;
    while (k < t.len && t.ptr[k] == ' ') ++k;
    size_t w = k;
    while (w < t.len && IsUpper(t.ptr[w])) ++w;
    if (w == k || w >= t.len || t.ptr[w] != ':') return none;
    StrView kw = sv_sub(t, k, w - k);
    size_t n = 0;
    const char *const *kws = mepml_callout_keywords(&n);
    return in_set(kw, kws, n) ? kw : none;
}

static bool IsComment(StrView line) { return starts(Trim(line), "//"); }
static bool IsMetaLine(StrView line) { return starts(Trim(line), "//?"); }
// `// result_begin:` optionally followed by the results' kind (`html`,
// `markdown`; `md` is read as `markdown`), which replaces *format (when
// not NULL).
static bool IsResultBegin(StrView line, Str *format) {
    StrView t = Trim(line);
    StrView rest;
    if (starts(t, "// result_begin")) rest = tail(t, 15);
    else if (starts(t, "//result_begin")) rest = tail(t, 14);
    else return false;
    if (rest.len > 0 && rest.ptr[0] == ':') rest = tail(rest, 1);
    rest = Trim(rest);
    for (size_t k = 0; k < rest.len; k++)
        if (!IsAlpha(rest.ptr[k])) return false;
    Str low = STR_INIT;
    mepml__lower(rest, &low);
    if (eq(V(&low), "md")) str_set(&low, SV_LIT("markdown"));
    if (format) str_set(format, V(&low));
    str_free(&low);
    return true;
}
static bool IsResultEnd(StrView line) {
    StrView t = Trim(line);
    return eq(t, "// result_end") || eq(t, "// result_end:") || eq(t, "//result_end");
}

static bool IsKnownDirective(StrView name) {
    return eq(name, "import") || eq(name, "citation") || eq(name, "image") || eq(name, "video") || eq(name, "caption") ||
           eq(name, "alttext") || eq(name, "bibliography") || eq(name, "printbibliography") || eq(name, "toc") ||
           eq(name, "abstract") || IsBibtexType(name);
}

// `\slide(` (or `\slide{`, `@slide{`) at the start of a line: the column
// just past its bracket, with *close the bracket that ends the slide; -1
// for any other line.
static int SlideOpener(StrView line, char *close) {
    const int i = Indent(line);
    const char c = At(line, i);
    if ((c != '\\' && c != '@') || !mepml__starts_at(line, i + 1, "slide")) return -1;
    const char b = At(line, i + 6);
    if (b != '{' && (b != '(' || c != '\\')) return -1;
    if (close) *close = b == '(' ? ')' : '}';
    return i + 7;
}
// `\definition(` (any box kind's name) at the start of a line: the column
// of its `(`, with *kind the name; -1 for any other line.
// `\boxed(kind, ` opens a box of any kind: *body is then where its title
// starts, past the kind and its comma (just past the `(` for a kind with a
// command of its own).
static int BoxOpener(StrView line, StrView *kind, int *body) {
    const int i = Indent(line);
    if (At(line, i) != '\\') return -1;
    int j = i + 1;
    while (IsAlpha(At(line, j))) ++j;
    if (At(line, j) != '(') return -1;
    const StrView name = Sub(line, i + 1, j);
    if (eq(name, "boxed")) {
        int k = j + 1;
        while (At(line, k) == ' ') ++k;
        int e = k;
        while (isalnum((unsigned char)At(line, e)) || At(line, e) == '-') ++e;
        const StrView named = Sub(line, k, e);
        while (At(line, e) == ' ') ++e;
        // `\boxed(kind,` or `\boxed(kind)`: anything else is not a box.
        if (!mepml_is_box_kind_name(named) || (At(line, e) != ',' && At(line, e) != ')')) return -1;
        if (kind) *kind = named;
        // (Past the comma and the blanks after it: the opener is all of
        // `\boxed(axiom, `.)
        if (At(line, e) == ',') {
            ++e;
            while (At(line, e) == ' ') ++e;
        }
        if (body) *body = e;
        return j;
    }
    if (!mepml_find_box_kind(name)) return -1;
    if (kind) *kind = name;
    if (body) *body = j + 1;
    return j;
}
// `\columns(`, `\column(`, `\tabs(` or `\tab(` at the start of a line:
// the column of its `(`, with *kind the name; -1 for any other line.
static int LayoutOpener(StrView line, StrView *kind) {
    const int i = Indent(line);
    if (At(line, i) != '\\') return -1;
    int j = i + 1;
    while (IsAlpha(At(line, j))) ++j;
    if (At(line, j) != '(') return -1;
    const StrView name = Sub(line, i + 1, j);
    if (!eq(name, "columns") && !eq(name, "column") && !eq(name, "tabs") && !eq(name, "tab")) return -1;
    if (kind) *kind = name;
    return j;
}
// A line that ends a slide opened with `close`: that bracket on its own,
// perhaps with a `// comment` after it.
static bool IsSlideCloser(StrView line, char close) {
    const StrView t = Trim(line);
    if (close == 0 || t.len == 0 || t.ptr[0] != close) return false;
    const StrView rest = Trim(tail(t, 1));
    return rest.len == 0 || starts(rest, "//");
}

// `\name(...)` (or the older `@name{...}`) at the start of a trimmed line;
// *sigil gets the `\` or `@`. A backslash starts a directive only for a
// directive's own name followed by its `(` (or nothing, `\toc`), so a
// paragraph may start with an inline command; BibTeX entries are `@` only.
// The name is a view into `line` ("" for none).
static StrView DirectiveName(StrView line, char *sigil) {
    const StrView none = sv_make("", 0);
    int i = Indent(line);
    const char c = At(line, i);
    if (c != '@' && c != '\\') return none;
    int j = i + 1;
    while (IsAlpha(At(line, j))) ++j;
    StrView name = Sub(line, i + 1, j);
    if (c == '\\') {
        const char next = At(line, j);
        if (!IsKnownDirective(name) || IsBibtexType(name) || eq(name, "printbibliography") ||
            (next != '(' && next != '\0' && !IsSpace(next)))
            return none;
    }
    if (sigil) *sigil = c;
    return name;
}

// `\name(` at the start of a line, for \define, \raw and user commands
// (\when and \otherwise included): the name, with *paren the column of
// its `(`; "" for any other line.
static StrView LineCommand(StrView line, int *paren) {
    const StrView none = sv_make("", 0);
    const int i = Indent(line);
    if (At(line, i) != '\\') return none;
    int j = i + 1;
    while (IsAlpha(At(line, j))) ++j;
    const StrView name = Sub(line, i + 1, j);
    if (At(line, j) != '(') return none;
    if (!eq(name, "define") && !eq(name, "raw") && !mepml__is_user_command_name(name)) return none;
    *paren = j;
    return name;
}

// A command's identifier: a letter or `_`, then letters, digits and `_`.
static bool IsIdentifier(StrView s) {
    if (s.len == 0 || !(IsAlpha(s.ptr[0]) || s.ptr[0] == '_')) return false;
    for (size_t k = 0; k < s.len; k++)
        if (!(IsAlpha(s.ptr[k]) || IsDigit(s.ptr[k]) || s.ptr[k] == '_')) return false;
    return true;
}

// Parses "k = v, k = {v}, k = "v"" fields out of a citation body: fields
// sorted by name (mepml_fields_*), each new name appended to *order.
static void ParseFields(StrView body, MepmlAttrs *fields, StrList *order, bool preserve_values) {
    size_t k = 0;
    while (k < body.len) {
        while (k < body.len && (IsSpace(body.ptr[k]) || body.ptr[k] == ',')) ++k;
        size_t name_b = k;
        while (k < body.len && body.ptr[k] != '=' && body.ptr[k] != ',' && body.ptr[k] != '\n') ++k;
        if (k >= body.len || body.ptr[k] != '=') {
            // Not a field; skip the rest of this line.
            while (k < body.len && body.ptr[k] != '\n') ++k;
            continue;
        }
        Str name = STR_INIT;
        mepml__lower(Trim(sv_sub(body, name_b, k - name_b)), &name);
        ++k;
        while (k < body.len && (body.ptr[k] == ' ' || body.ptr[k] == '\t')) ++k;
        StrView value;
        if (k < body.len && body.ptr[k] == '{') {
            int g = mepml__read_group(body, (int)k, Len(body), false);
            if (g < 0) g = Len(body);
            // (substr(k + 1, (g - 1) - (k + 1)): a count that wraps reads to the end.)
            value = sv_sub(body, k + 1, (size_t)(g - 1) - (k + 1));
            k = (size_t)g;
        } else if (k < body.len && body.ptr[k] == '"') {
            size_t e = k + 1;
            while (e < body.len && body.ptr[e] != '"') e += body.ptr[e] == '\\' ? 2 : 1;
            value = sv_sub(body, k + 1, (e < body.len ? e : body.len) - (k + 1));
            k = e + 1;
        } else {
            size_t e = k;
            while (e < body.len && body.ptr[e] != ',' && body.ptr[e] != '\n') ++e;
            value = Trim(sv_sub(body, k, e - k));
            k = e;
        }
        // Collapse inner whitespace/newlines so multi-line titles read as one.
        Str flat = STR_INIT;
        bool sp = false;
        for (size_t q = 0; q < value.len; q++) {
            const char c = value.ptr[q];
            if (IsSpace(c)) {
                sp = true;
                continue;
            }
            if (sp && flat.len > 0) str_push(&flat, ' ');
            sp = false;
            if (c != '{' && c != '}') str_push(&flat, c);
        }
        if (preserve_values || eq(V(&name), "file")) str_set(&flat, value);
        if (name.len > 0) {
            if (!mepml_fields_get(fields, V(&name))) strlist_push(order, V(&name));
            str_set(mepml_fields_put(fields, V(&name)), V(&flat));
        }
        str_free(&flat);
        str_free(&name);
    }
}

// ---------------------------------------------------------------------------
// The parser.

typedef struct Parser {
    const StrView *lines;
    size_t nlines;
    MepmlDocument doc;
    int footnotes;
    int n;
    bool preserve_citation_fields;
    // The `// result_end` lines closing `results=markdown` regions. Their
    // content is parsed as blocks of the document, so the closing marker
    // is skipped rather than read as a comment, and a caption under it
    // still reaches the table (or other block) the results end with.
    // (One flag per line.)
    bool *markdown_result_ends;
    // The boxes open now, innermost last, as indices into doc.blocks of
    // their BoxBegin blocks.
    MepmlSizes open_boxes;
    // The slide open now (its closing bracket, 0 when none is), the line
    // that opened it, and how many slides have opened so far.
    char slide_close;
    int slide_line;
    int slides;
} Parser;

static StrView L(const Parser *p, int i) { return p->lines[i]; }
static bool MarkdownEnd(const Parser *p, int i) { return i >= 0 && i < p->n && p->markdown_result_ends[i]; }

// Takes *msg.
static void Diag(Parser *p, MepmlSeverity sev, int line, int cb, int ce, Str *msg) {
    MepmlDiagnostic *d = array_push_zeroed(&p->doc.diagnostics, 1);
    d->severity = sev;
    d->line = line;
    d->col_start = cb;
    d->col_end = ce;
    d->message = *msg;
    str_init(msg);
}
static void DiagC(Parser *p, MepmlSeverity sev, int line, int cb, int ce, const char *msg) {
    Str m = str_from_cstr(msg);
    Diag(p, sev, line, cb, ce, &m);
}

static void SetText(const Parser *p, MepmlBlock *b) {
    str_clear(&b->text);
    array_clear(&b->line_offsets);
    for (int k = b->line_start; k <= b->line_end; ++k) {
        if (k > b->line_start) str_push(&b->text, '\n');
        array_push(&b->line_offsets, (int)b->text.len);
        str_append(&b->text, L(p, k));
    }
}
// *b is not initialized beforehand.
static void MakeBlock(const Parser *p, MepmlBlock *b, MepmlBlockKind kind, int first, int last) {
    mepml_block_init(b);
    b->kind = kind;
    b->line_start = first;
    b->line_end = last;
    SetText(p, b);
}
static void PushBlock(Parser *p, MepmlBlock *b) { array_push(&p->doc.blocks, *b); }
static MepmlBlock *Back(Parser *p) { return &p->doc.blocks.items[p->doc.blocks.len - 1]; }
// The inlines of b->text over [from, to), appended to *out.
static void Inlines(Parser *p, const MepmlBlock *b, int from, int to, MepmlInlines *out) {
    mepml__parse_range(V(&b->text), from, to, &p->footnotes, out);
}

// How a directive is written, for messages: `\image(...)`, `@image{...}`.
static void Form(char sigil, StrView name, Str *out) {
    str_append_cstr(out, sigil == '@' ? "@" : "\\");
    str_append(out, name);
    str_append_cstr(out, sigil == '@' ? "{...}" : "(...)");
}

// Text after a directive's groups must be empty or a `// comment`.
static void CheckTrailing(Parser *p, int line, int col) {
    StrView rest = Trim(Sub(L(p, line), col, Len(L(p, line))));
    if (rest.len > 0 && !starts(rest, "//"))
        DiagC(p, MEPML_SEVERITY_WARNING, line, col, Len(L(p, line)), "unexpected text after directive");
}

// A directive group on one line: `@name{arg}`. Returns arg; `*after`
// is the column past the closing brace, -1 when unbalanced.
static StrView OneLineGroup(Parser *p, int line, int col, int *after) {
    const StrView s = L(p, line);
    int g = mepml__read_group(s, col, Len(s), false);
    *after = g;
    if (g < 0) return sv_make("", 0);
    return Sub(s, col + 1, g - 1);
}

// A directive group which may run over several lines: `@name{` on line
// `line` at column `col`, closed by its balancing `}` on that line or
// any later one before a blank line. Returns the closing line, with
// *after the column past its `}`; -1 when it never closes.
static int MultiLineGroup(Parser *p, int line, int col, int *after) {
    Str joined = STR_INIT;
    int start = 0;
    for (int k = line; k < p->n; ++k) {
        if (k > line && Trim(L(p, k)).len == 0) break;
        if (k > line) str_push(&joined, '\n');
        start = (int)joined.len;
        str_append(&joined, L(p, k));
        const int g = mepml__read_group(V(&joined), col, (int)joined.len, false);
        if (g > 0) {
            *after = g - start;
            str_free(&joined);
            return k;
        }
    }
    str_free(&joined);
    *after = -1;
    return -1;
}

// Line breaks (and the indentation after them) in a caption's text
// runs read as one space, as they would in a paragraph. Appended to *out.
static void OneSpaced(StrView t, Str *out) {
    bool space = false;
    for (size_t k = 0; k < t.len; k++) {
        const char c = t.ptr[k];
        if (c == '\n' || c == '\r' || ((c == ' ' || c == '\t') && space)) {
            if (!space) str_push(out, ' ');
            space = true;
            continue;
        }
        space = c == ' ' || c == '\t';
        str_push(out, c);
    }
}
static void OneSpacedInlines(MepmlInlines *ins) {
    for (size_t k = 0; k < ins->len; k++) {
        MepmlInline *x = &ins->items[k];
        if (x->kind == MEPML_INLINE_TEXT) {
            Str o = STR_INIT;
            OneSpaced(V(&x->text), &o);
            str_free(&x->text);
            x->text = o;
        }
        OneSpacedInlines(&x->children);
    }
}

// Blocks a caption/alttext line may attach to. Returns the last line
// the directive covers: -1 when there is nothing to attach to, -2 when
// its group never closes (reported here).
static int Attach(Parser *p, int i, StrView name, char sigil) {
    if (p->doc.blocks.len == 0) return -1;
    MepmlBlock *b = Back(p);
    const int prev = MarkdownEnd(p, i - 1) ? i - 2 : i - 1;
    if (b->line_end != prev) return -1;
    if (b->kind != MEPML_BLOCK_IMAGE && b->kind != MEPML_BLOCK_VIDEO && b->kind != MEPML_BLOCK_TABLE &&
        b->kind != MEPML_BLOCK_MATH_BLOCK && b->kind != MEPML_BLOCK_CODE && b->kind != MEPML_BLOCK_SVG &&
        b->kind != MEPML_BLOCK_HTML)
        return -1;
    int col = Indent(L(p, i)) + 1 + Len(name);
    int after = -1;
    const int last = MultiLineGroup(p, i, col, &after);
    if (last < 0) {
        Str m = str_from_cstr("unterminated ");
        Form(sigil, name, &m);
        Diag(p, MEPML_SEVERITY_ERROR, i, 0, Len(L(p, i)), &m);
        return -2;
    }
    CheckTrailing(p, last, after);
    b = Back(p);
    b->line_end = last;
    SetText(p, b);
    // The group's content, less the blanks (and line breaks) just
    // inside its braces.
    int from = b->line_offsets.items[i - b->line_start] + col + 1;
    int to = b->line_offsets.items[last - b->line_start] + after - 1;
    while (from < to && isspace((unsigned char)b->text.ptr[from])) ++from;
    while (to > from && isspace((unsigned char)b->text.ptr[to - 1])) --to;
    Str arg = STR_INIT;
    OneSpaced(Sub(V(&b->text), from, to), &arg);
    if (eq(name, "caption")) {
        str_free(&b->caption);
        b->caption = arg;
        b->caption_line = i;
        b->caption_line_end = last;
        b->caption_close_col = after - 1;
        mepml_inlines_free(&b->caption_inlines);
        memset(&b->caption_inlines, 0, sizeof b->caption_inlines);
        Inlines(p, b, from, to, &b->caption_inlines);
        OneSpacedInlines(&b->caption_inlines);
    } else {
        str_free(&b->alt);
        b->alt = arg;
        b->alt_line = i;
        b->alt_line_end = last;
        b->alt_close_col = after - 1;
    }
    return last;
}

static int ParseCode(Parser *p, int fence, int opts_from);

static int ParseMetaRun(Parser *p, int i) {
    int j = i;
    while (j < p->n && IsMetaLine(L(p, j))) ++j;
    // Directly followed by a code fence: the options belong to it.
    if (j < p->n && IsFence(Trim(L(p, j)))) return ParseCode(p, j, i);
    for (int k = i; k < j; ++k) {
        MepmlBlock b;
        MakeBlock(p, &b, MEPML_BLOCK_META, k, k);
        StrView body = Trim(tail(Trim(L(p, k)), 3));
        size_t colon = sv_find_char(body, ':', 0);
        if (colon == SV_NPOS) {
            str_set(&b.keyword, body);
        } else {
            str_set(&b.keyword, Trim(sv_sub(body, 0, colon)));
            str_set(&b.value, Trim(tail(body, colon + 1)));
        }
        mepml_attrs_push(&p->doc.meta, V(&b.keyword), V(&b.value));
        if (mepml__lower_eq(V(&b.keyword), "style") && b.value.len > 0) {
            MepmlStyleRef *r = array_push_zeroed(&p->doc.styles, 1);
            r->path = str_from(V(&b.value));
            r->line = k;
        }
        if (mepml__lower_eq(V(&b.keyword), "title")) {
            str_set(&p->doc.title, V(&b.value));
        } else if (mepml__lower_eq(V(&b.keyword), "import")) {
            if (Trim(V(&b.value)).len == 0) DiagC(p, MEPML_SEVERITY_ERROR, k, 0, Len(L(p, k)), "Import: needs a path");
        } else if (mepml__lower_eq(V(&b.keyword), "option")) {
            MepmlOption o;
            mepml_option_init(&o);
            if (mepml__parse_assignment(V(&b.value), &o)) {
                o.line = k;
                MepmlOption *c1 = array_push_zeroed(&b.options, 1);
                mepml_option_init(c1);
                mepml_option_copy(c1, &o);
                MepmlOption *c2 = array_push_zeroed(&p->doc.options, 1);
                mepml_option_init(c2);
                mepml_option_copy(c2, &o);
            } else {
                DiagC(p, MEPML_SEVERITY_WARNING, k, 0, Len(L(p, k)), "Option: expects Name=value");
            }
            mepml_option_free(&o);
        }
        PushBlock(p, &b);
    }
    return j;
}

static int ParseCode(Parser *p, int fence, int opts_from) {
    StrView head = tail(Trim(L(p, fence)), 3);
    MepmlBlock b;
    mepml_block_init(&b);
    b.kind = MEPML_BLOCK_CODE;
    for (int k = opts_from; k < fence; ++k) {
        StrView body = Trim(tail(Trim(L(p, k)), 3));
        size_t colon = sv_find_char(body, ':', 0);
        StrView key = colon == SV_NPOS ? body : Trim(sv_sub(body, 0, colon));
        StrView val = colon == SV_NPOS ? sv_make("", 0) : Trim(tail(body, colon + 1));
        MepmlOption o;
        mepml_option_init(&o);
        o.line = k;
        if (mepml__lower_eq(key, "option")) {
            if (!mepml__parse_assignment(val, &o)) {
                DiagC(p, MEPML_SEVERITY_WARNING, k, 0, Len(L(p, k)), "Option: expects Name=value");
                mepml_option_free(&o);
                continue;
            }
        } else {
            str_set(&o.name, key);
            mepml_value_parse(val, &o.value);
        }
        array_push(&b.options, o);
    }
    // Header: {lang, k=v, ...} | lang | lang {k=v}
    StrView h = Trim(head);
    StrView opts = sv_make("", 0);
    if (h.len > 0 && h.ptr[0] == '{') {
        size_t close = sv_rfind_char(h, '}');
        opts = sv_sub(h, 1, close == SV_NPOS ? SV_NPOS : close - 1);
    } else {
        size_t brace = sv_find_char(h, '{', 0);
        str_set(&b.lang, Trim(sv_sub(h, 0, brace)));
        if (brace != SV_NPOS) {
            size_t close = sv_rfind_char(h, '}');
            opts = sv_sub(h, brace + 1, close == SV_NPOS || close < brace ? SV_NPOS : close - brace - 1);
        }
    }
    if (opts.len > 0 || (h.len > 0 && h.ptr[0] == '{')) {
        StrList parts = STRLIST_INIT;
        mepml__split_options(opts, &parts);
        for (size_t k = 0; k < parts.len; ++k) {
            MepmlOption o;
            mepml_option_init(&o);
            o.line = fence;
            if (mepml__parse_assignment(V(&parts.items[k]), &o)) {
                array_push(&b.options, o);
                continue;
            } else if (k == 0 && b.lang.len == 0) {
                str_set(&b.lang, V(&parts.items[k]));
            } else if (parts.items[k].len > 0) {
                // A bare flag: `{python, eval}` == eval=true.
                str_set(&o.name, V(&parts.items[k]));
                mepml_value_parse(SV_LIT("true"), &o.value);
                array_push(&b.options, o);
                continue;
            }
            mepml_option_free(&o);
        }
        strlist_free(&parts);
    }
    int j = fence + 1;
    while (j < p->n && !eq(Trim(L(p, j)), "```")) ++j;
    b.code_line_start = fence + 1;
    b.code_line_end = j - 1;
    for (int k = fence + 1; k < j && k < p->n; ++k) {
        if (k > fence + 1) str_push(&b.code, '\n');
        str_append(&b.code, L(p, k));
    }
    if (j >= p->n) {
        DiagC(p, MEPML_SEVERITY_ERROR, fence, 0, Len(L(p, fence)), "code block is never closed with ```");
        j = p->n - 1;
    }
    int last = j;
    if (j + 1 < p->n && IsResultBegin(L(p, j + 1), &b.result_format) && eq(V(&b.result_format), "markdown")) {
        // Markdown the block printed (`results=markdown`): written out
        // raw, not commented, and read as part of the document -- a
        // table it printed is a table here, numbered and captioned like
        // one typed in. The block owns only the markers; what lies
        // between them is left for Run() to parse.
        int r = j + 2;
        while (r < p->n && !IsResultEnd(L(p, r)) && !IsFence(Trim(L(p, r))) && !HeadingLevel(L(p, r))) ++r;
        b.result_line_start = j + 1;
        if (r < p->n && IsResultEnd(L(p, r))) {
            b.result_line_end = r;
            p->markdown_result_ends[r] = true;
        } else {
            DiagC(p, MEPML_SEVERITY_ERROR, j + 1, 0, Len(L(p, j + 1)), "results region has no // result_end");
            b.result_line_end = r - 1;
        }
        for (int k = j + 2; k < r; ++k) strlist_push(&b.result_lines, L(p, k));
        b.line_start = opts_from;
        b.line_end = j + 1;
        SetText(p, &b);
        PushBlock(p, &b);
        return j + 2;
    }
    if (j + 1 < p->n && IsResultBegin(L(p, j + 1), &b.result_format)) {
        int r = j + 2;
        while (r < p->n && !IsResultEnd(L(p, r)) && IsComment(L(p, r))) ++r;
        b.result_line_start = j + 1;
        if (r < p->n && IsResultEnd(L(p, r))) {
            b.result_line_end = r;
        } else {
            DiagC(p, MEPML_SEVERITY_ERROR, j + 1, 0, Len(L(p, j + 1)), "results region has no // result_end");
            b.result_line_end = r - 1;
        }
        for (int k = j + 2; k < b.result_line_end || (k == b.result_line_end && !IsResultEnd(L(p, k))); ++k) {
            StrView t = L(p, k);
            size_t at = find_str(t, "//", 0);
            t = at == SV_NPOS ? t : tail(t, at + 2);
            if (t.len > 0 && t.ptr[0] == ' ') t = tail(t, 1);
            Str img = STR_INIT;
            if (b.result_format.len == 0 && mepml_result_image_path(t, &img, NULL)) {
                MepmlLineText *ri = array_push_zeroed(&b.result_images, 1);
                ri->line = k;
                ri->text = img;
                str_init(&img);
            }
            str_free(&img);
            strlist_push(&b.result_lines, t);
        }
        last = b.result_line_end;
    }
    b.line_start = opts_from;
    b.line_end = last;
    SetText(p, &b);
    PushBlock(p, &b);
    return last + 1;
}

static int ParseComment(Parser *p, int i) {
    StrView kw = CalloutKeyword(L(p, i));
    int j = i + 1;
    if (kw.len > 0) {
        while (j < p->n && IsComment(L(p, j)) && !IsMetaLine(L(p, j)) && CalloutKeyword(L(p, j)).len == 0 &&
               !IsResultBegin(L(p, j), NULL))
            ++j;
        MepmlBlock b;
        MakeBlock(p, &b, MEPML_BLOCK_CALLOUT, i, j - 1);
        str_set(&b.keyword, kw);
        // Body: the first line after "KEYWORD:", the rest after "//",
        // parsed as one run the way a paragraph's lines are -- so a
        // formula or *emphasis* wrapped across lines (gq does that) is
        // still one. The continuation lines' leaders are blanked to
        // spaces for the parse, which keeps every offset where it is.
        Str body = str_from(V(&b.text));
        for (int k = i + 1; k < j; ++k) {
            const size_t off = (size_t)b.line_offsets.items[k - i];
            const size_t lead = find_str(L(p, k), "//", 0) + 2;
            for (size_t q = 0; q < lead; ++q) body.ptr[off + q] = ' ';
        }
        const StrView first = L(p, i);
        const int from = (int)sv_find_char(first, ':', find_str(first, "//", 0) + 2) + 1;
        int to = (int)body.len;
        while (to > from && IsSpace(body.ptr[to - 1])) --to;
        mepml__parse_range(V(&body), from, to, &p->footnotes, &b.inlines);
        str_free(&body);
        PushBlock(p, &b);
        return j;
    }
    if (IsResultBegin(L(p, i), NULL) || IsResultEnd(L(p, i)))
        DiagC(p, MEPML_SEVERITY_WARNING, i, 0, Len(L(p, i)), "results marker not attached to a code block");
    while (j < p->n && IsComment(L(p, j)) && !IsMetaLine(L(p, j)) && CalloutKeyword(L(p, j)).len == 0) ++j;
    MepmlBlock b;
    MakeBlock(p, &b, MEPML_BLOCK_COMMENT, i, j - 1);
    PushBlock(p, &b);
    return j;
}

static int ParseDisplayMath(Parser *p, int i) {
    StrView t = Trim(L(p, i));
    bool dollars = starts(t, "$$");
    const char *close = dollars ? "$$" : "\\]";
    int ind = Indent(L(p, i));
    int j = i;
    size_t found = find_str(L(p, i), close, (size_t)(ind + 2));
    if (found == SV_NPOS) {
        for (j = i + 1; j < p->n; ++j) {
            found = find_str(L(p, j), close, 0);
            if (found != SV_NPOS) break;
        }
    }
    if (j >= p->n) {
        Str m = str_from_cstr("display math is never closed with ");
        str_append_cstr(&m, close);
        Diag(p, MEPML_SEVERITY_ERROR, i, 0, Len(L(p, i)), &m);
        j = p->n - 1;
    }
    MepmlBlock b;
    MakeBlock(p, &b, MEPML_BLOCK_MATH_BLOCK, i, j);
    int from = b.line_offsets.items[0] + ind + 2;
    int to = found == SV_NPOS ? (int)b.text.len : b.line_offsets.items[j - i] + (int)found;
    str_set(&b.code, Trim(Sub(V(&b.text), from, to)));
    if (found != SV_NPOS) CheckTrailing(p, j, (int)found + 2);
    PushBlock(p, &b);
    return j + 1;
}

static int ParseAbstract(Parser *p, int i, int col);
static int ParseParagraph(Parser *p, int i);

static int ParseDirective(Parser *p, int i, StrView name, char sigil) {
    const StrView s = L(p, i);
    int col = Indent(s) + 1 + Len(name);
    if (eq(name, "caption") || eq(name, "alttext")) {
        const int last = Attach(p, i, name, sigil);
        if (last < 0) {
            if (last == -1) {
                Str m = STR_INIT;
                str_push(&m, sigil);
                str_append(&m, name);
                str_append_cstr(&m, " must directly follow an image, table, code block or display math");
                Diag(p, MEPML_SEVERITY_WARNING, i, 0, Len(s), &m);
            }
            int after = -1;
            const int g = MultiLineGroup(p, i, col, &after);
            const int end = i > g ? i : g;
            MepmlBlock b;
            MakeBlock(p, &b, MEPML_BLOCK_COMMENT, i, end);
            PushBlock(p, &b);
            return end + 1;
        }
        return last + 1;
    }
    if (eq(name, "printbibliography"))
        DiagC(p, MEPML_SEVERITY_INFO, i, Indent(s), col, "@printbibliography is now \\bibliography");
    if (eq(name, "bibliography") || eq(name, "printbibliography") || eq(name, "toc")) {
        CheckTrailing(p, i, col);
        MepmlBlock b;
        MakeBlock(p, &b, eq(name, "toc") ? MEPML_BLOCK_TABLE_OF_CONTENTS : MEPML_BLOCK_BIBLIOGRAPHY, i, i);
        PushBlock(p, &b);
        return i + 1;
    }
    if (eq(name, "import") || eq(name, "image") || eq(name, "video")) {
        int after = -1;
        StrView arg = OneLineGroup(p, i, col, &after);
        if (after < 0) {
            Str m = str_from_cstr("unterminated ");
            Form(sigil, name, &m);
            Diag(p, MEPML_SEVERITY_ERROR, i, 0, Len(s), &m);
            MepmlBlock b;
            MakeBlock(p, &b, MEPML_BLOCK_PARAGRAPH, i, i);
            PushBlock(p, &b);
            return i + 1;
        }
        CheckTrailing(p, i, after);
        MepmlBlock b;
        MakeBlock(p, &b,
                  eq(name, "import")  ? MEPML_BLOCK_IMPORT
                  : eq(name, "video") ? MEPML_BLOCK_VIDEO
                                      : MEPML_BLOCK_IMAGE,
                  i, i);
        str_set(&b.value, Trim(arg));
        if (b.value.len == 0) {
            Str m = STR_INIT;
            str_push(&m, sigil);
            str_append(&m, name);
            str_append_cstr(&m, " needs a path");
            Diag(p, MEPML_SEVERITY_ERROR, i, 0, Len(s), &m);
        }
        PushBlock(p, &b);
        return i + 1;
    }
    if (eq(name, "abstract")) {
        if (sigil == '\\') return ParseAbstract(p, i, col);
        DiagC(p, MEPML_SEVERITY_ERROR, i, Indent(s), col, "@abstract{...} is now \\abstract(...)");
        return ParseParagraph(p, i);
    }
    // \citation(key, fields), @citation{key}{fields} or bibtex @article{key, fields}
    const bool paren = sigil == '\\';
    Str joined = STR_INIT;
    MepmlInts offs = {NULL, 0, 0};
    int j = i;
    int g1 = -1, g2 = -1;
    for (; j < p->n && j < i + 500; ++j) {
        array_push(&offs, (int)joined.len);
        str_append(&joined, L(p, j));
        str_push(&joined, '\n');
        g1 = mepml__read_group(V(&joined), col, (int)joined.len, paren);
        if (g1 < 0) continue;
        if (!eq(name, "citation") || paren) break;
        int k = g1;
        while (k < (int)joined.len && IsSpace(joined.ptr[k])) ++k;
        if (k >= (int)joined.len) continue;
        g2 = mepml__read_group(V(&joined), k, (int)joined.len, false);
        if (g2 >= 0) break;
    }
    if (j >= p->n || j >= i + 500 || g1 < 0 || (eq(name, "citation") && !paren && g2 < 0)) {
        Str m = str_from_cstr("unterminated ");
        str_push(&m, sigil);
        str_append(&m, name);
        str_append_cstr(&m, " entry");
        Diag(p, MEPML_SEVERITY_ERROR, i, 0, Len(s), &m);
        MepmlBlock b;
        MakeBlock(p, &b, MEPML_BLOCK_PARAGRAPH, i, i);
        PushBlock(p, &b);
        str_free(&joined);
        free(offs.items);
        return i + 1;
    }
    MepmlBlock b;
    MakeBlock(p, &b, MEPML_BLOCK_CITATION, i, j);
    const StrView jv = V(&joined);
    StrView body = sv_make("", 0);
    const int offs_back = offs.items[offs.len - 1];
    if (paren) {
        MepmlInts comma = {NULL, 0, 0};
        mepml__arg_commas(jv, col + 1, g1 - 1, 1, &comma);
        const int key_end = comma.len == 0 ? g1 - 1 : comma.items[0];
        str_set(&b.value, Trim(Sub(jv, col + 1, key_end)));
        body = comma.len == 0 ? sv_make("", 0) : Sub(jv, key_end + 1, g1 - 1);
        free(comma.items);
        CheckTrailing(p, j, g1 - offs_back);
    } else if (eq(name, "citation")) {
        str_set(&b.value, Trim(Sub(jv, col + 1, g1 - 1)));
        int k = g1;
        while (IsSpace(At(jv, k))) ++k;
        body = Sub(jv, k + 1, g2 - 1);
        CheckTrailing(p, j, g2 - offs_back);
    } else {
        StrView inner = Sub(jv, col + 1, g1 - 1);
        size_t comma = sv_find_char(inner, ',', 0);
        str_set(&b.value, Trim(sv_sub(inner, 0, comma)));
        body = comma == SV_NPOS ? sv_make("", 0) : tail(inner, comma + 1);
        mepml__lower(name, &b.keyword);
        CheckTrailing(p, j, g1 - offs_back);
    }
    ParseFields(body, &b.fields, &b.field_order, p->preserve_citation_fields);
    if (b.value.len == 0) {
        DiagC(p, MEPML_SEVERITY_ERROR, i, 0, Len(s), "citation has no key");
    } else {
        if (mepml_document_citation(&p->doc, V(&b.value))) {
            Str m = str_from_cstr("duplicate citation key '");
            str_append(&m, V(&b.value));
            str_append_cstr(&m, "'");
            Diag(p, MEPML_SEVERITY_WARNING, i, 0, Len(s), &m);
        }
        MepmlCitation c;
        mepml_citation_init(&c);
        str_set(&c.key, V(&b.value));
        mepml_attrs_copy(&c.fields, &b.fields);
        for (size_t k = 0; k < b.field_order.len; k++) strlist_push(&c.field_order, V(&b.field_order.items[k]));
        c.line = i;
        mepml_citation_copy(mepml_document_citation_put(&p->doc, V(&c.key)), &c);
        mepml_citation_free(&c);
    }
    PushBlock(p, &b);
    str_free(&joined);
    free(offs.items);
    return j + 1;
}

// The group opened at (line, paren), over as many lines as it takes --
// blank lines included: its closing line (-1 when it never closes)
// with *after the column past its `)`.
static int GroupEnd(Parser *p, int line, int paren, int *after) {
    Str joined = STR_INIT;
    for (int k = line; k < p->n; ++k) {
        if (k > line) str_push(&joined, '\n');
        const int start = (int)joined.len;
        str_append(&joined, L(p, k));
        const int g = mepml__read_group(V(&joined), paren, (int)joined.len, false);
        if (g >= 0) {
            *after = g - start;
            str_free(&joined);
            return k;
        }
    }
    str_free(&joined);
    *after = -1;
    return -1;
}
// Whether the command opened at (line, paren) is a block of its own:
// its group closes at the end of a line (a `// comment` may follow).
static bool CommandBlockAt(Parser *p, int line, int paren, int *last, int *after) {
    *last = GroupEnd(p, line, paren, after);
    if (*last < 0) return false;
    const StrView rest = Trim(Sub(L(p, *last), *after, Len(L(p, *last))));
    return rest.len == 0 || starts(rest, "//");
}

// \define(name(p1, p2), template): the template is everything after
// the first top-level comma, over any number of lines (blank ones
// too), read as text -- not parsed -- until a call expands it.
static int ParseDefine(Parser *p, int i, int paren) {
    const StrView s = L(p, i);
    int after = -1;
    int last = GroupEnd(p, i, paren, &after);
    if (last < 0) {
        DiagC(p, MEPML_SEVERITY_ERROR, i, Indent(s), paren + 1, "\\define is never closed with )");
        last = p->n - 1;
    } else {
        CheckTrailing(p, last, after);
    }
    MepmlBlock b;
    MakeBlock(p, &b, MEPML_BLOCK_DEFINE, i, last);
    const StrView text = V(&b.text);
    const int close = after < 0 ? Len(text) : b.line_offsets.items[b.line_offsets.len - 1] + after - 1;
    MepmlInts comma = {NULL, 0, 0};
    mepml__arg_commas(text, paren + 1, close, 1, &comma);
    const int sig_end = comma.len == 0 ? close : comma.items[0];
    const StrView sig = Trim(Sub(text, paren + 1, sig_end));
    // name, or name(p1, p2)
    const size_t open = sv_find_char(sig, '(', 0);
    str_set(&b.keyword, Trim(sv_sub(sig, 0, open)));
    bool ok = b.keyword.len > 0;
    for (size_t k = 0; k < b.keyword.len; k++) ok = ok && IsAlpha(b.keyword.ptr[k]);
    if (!ok) {
        DiagC(p, MEPML_SEVERITY_ERROR, i, Indent(s), Len(s), "\\define needs a name of letters: \\define(name(params), template)");
        str_clear(&b.keyword);
    } else if (mepml__is_builtin_command_name(V(&b.keyword))) {
        Str m = str_from_cstr("\\");
        str_append(&m, V(&b.keyword));
        str_append_cstr(&m, " is built in; a \\define cannot replace it");
        Diag(p, MEPML_SEVERITY_ERROR, i, Indent(s), Len(s), &m);
        str_clear(&b.keyword);
    } else if (eq(V(&b.keyword), "when") || eq(V(&b.keyword), "otherwise")) {
        Str m = str_from_cstr("\\");
        str_append(&m, V(&b.keyword));
        str_append_cstr(&m, " chooses text by export; a \\define cannot replace it");
        Diag(p, MEPML_SEVERITY_ERROR, i, Indent(s), Len(s), &m);
        str_clear(&b.keyword);
    }
    if (open != SV_NPOS) {
        if (sig.ptr[sig.len - 1] != ')') {
            DiagC(p, MEPML_SEVERITY_ERROR, i, Indent(s), Len(s), "\\define's parameters end with ): \\define(name(p1, p2), template)");
        } else {
            const StrView plist = sv_sub(sig, open + 1, sig.len - open - 2);
            size_t k = 0;
            while (Trim(plist).len > 0 && k <= plist.len) {
                size_t c = sv_find_char(plist, ',', k);
                const StrView pn = Trim(sv_sub(plist, k, c == SV_NPOS ? SV_NPOS : c - k));
                bool twice = false;
                for (size_t q = 0; q < b.field_order.len; q++) twice = twice || sv_eq(V(&b.field_order.items[q]), pn);
                if (!IsIdentifier(pn)) {
                    Str m = str_from_cstr("\\define: '");
                    str_append(&m, pn);
                    str_append_cstr(&m, "' is not a parameter name (letters, digits, _)");
                    Diag(p, MEPML_SEVERITY_ERROR, i, Indent(s), Len(s), &m);
                } else if (twice) {
                    Str m = str_from_cstr("\\define: parameter '");
                    str_append(&m, pn);
                    str_append_cstr(&m, "' is named twice");
                    Diag(p, MEPML_SEVERITY_ERROR, i, Indent(s), Len(s), &m);
                } else {
                    strlist_push(&b.field_order, pn);
                }
                if (c == SV_NPOS) break;
                k = c + 1;
            }
        }
    }
    // The template: from after the comma (and the line break, when the
    // template starts on the next line), less trailing blanks.
    int from = comma.len == 0 ? close : comma.items[0] + 1;
    while (from < close && (text.ptr[from] == ' ' || text.ptr[from] == '\t')) ++from;
    if (from < close && text.ptr[from] == '\n') ++from;
    int to = close;
    while (to > from && IsSpace(text.ptr[to - 1])) --to;
    str_set(&b.code, Sub(text, from, to));
    if (to > from) {
        b.code_line_start = mepml_block_offset_to_pos(&b, from).line;
        b.code_line_end = mepml_block_offset_to_pos(&b, to - 1).line;
    }
    if (comma.len == 0 && b.keyword.len > 0) {
        Str m = str_from_cstr("\\define(");
        str_append(&m, V(&b.keyword));
        str_append_cstr(&m, ") has no template: its calls expand to nothing");
        Diag(p, MEPML_SEVERITY_WARNING, i, Indent(s), Len(s), &m);
    }
    free(comma.items);
    if (b.keyword.len > 0)
        for (size_t k = 0; k < p->doc.blocks.len; k++) {
            const MepmlBlock *o = &p->doc.blocks.items[k];
            if (o->kind == MEPML_BLOCK_DEFINE && o->origin.len == 0 && sv_eq(V(&o->keyword), V(&b.keyword))) {
                Str m = str_from_cstr("\\");
                str_append(&m, V(&b.keyword));
                str_appendf(&m, " is defined again (line %d); the later one wins", o->line_start + 1);
                Diag(p, MEPML_SEVERITY_WARNING, i, Indent(s), Len(s), &m);
            }
        }
    PushBlock(p, &b);
    return last + 1;
}

// Prose over [from, body_end) of b->text into b->inlines, a paragraph per
// run of lines with any text (blank lines split them), each starting at
// an index in b->paragraph_starts.
static void ParagraphInlines(Parser *p, MepmlBlock *b, int from, int body_end) {
    const StrView text = V(&b->text);
    while (from < body_end) {
        while (from < body_end && IsSpace(text.ptr[from])) ++from;
        if (from >= body_end) break;
        int to = from;
        while (to < body_end) {
            size_t nl = sv_find_char(text, '\n', (size_t)to);
            if (nl == SV_NPOS || (int)nl >= body_end) {
                to = body_end;
                break;
            }
            int k = (int)nl + 1;
            int e = k;
            while (e < body_end && text.ptr[e] != '\n' && IsSpace(text.ptr[e])) ++e;
            if (e >= body_end || text.ptr[e] == '\n') {
                to = (int)nl;  // a blank line ends the paragraph
                break;
            }
            to = k;
        }
        int end = to;
        while (end > from && IsSpace(text.ptr[end - 1])) --end;
        array_push(&b->paragraph_starts, b->inlines.len);
        Inlines(p, b, from, end, &b->inlines);
        from = to;
    }
}

// \raw(formats, text) or a user command's call, on lines of its own
// (`last`/`after`: where its group closes).
static int ParseCommandBlock(Parser *p, int i, StrView name, int paren, int last, int after) {
    MepmlBlock b;
    MakeBlock(p, &b, eq(name, "raw") ? MEPML_BLOCK_RAW : MEPML_BLOCK_COMMAND, i, last);
    CheckTrailing(p, last, after);
    const StrView text = V(&b.text);
    const int from = paren + 1;
    const int to = b.line_offsets.items[b.line_offsets.len - 1] + after - 1;
    if (eq(name, "raw")) {
        MepmlInts comma = {NULL, 0, 0};
        mepml__arg_commas(text, from, to, 1, &comma);
        if (comma.len == 0) {
            DiagC(p, MEPML_SEVERITY_ERROR, i, Indent(L(p, i)), Len(L(p, i)), "\\raw needs the formats it is for: \\raw(html, text)");
            str_set(&b.code, Trim(Sub(text, from, to)));
        } else {
            str_set(&b.lang, Trim(Sub(text, from, comma.items[0])));
            str_set(&b.code, Trim(Sub(text, comma.items[0] + 1, to)));
        }
        free(comma.items);
    } else {
        str_set(&b.keyword, name);
        str_set(&b.value, Sub(text, from, to));
        ParagraphInlines(p, &b, from, to);  // blank lines split its prose, as in \abstract
    }
    PushBlock(p, &b);
    return last + 1;
}

// \abstract( ... ): prose up to the matching parenthesis, over any
// number of lines; a blank line inside starts a new paragraph.
static int ParseAbstract(Parser *p, int i, int col) {
    const StrView s = L(p, i);
    if (At(s, col) != '(') {
        DiagC(p, MEPML_SEVERITY_ERROR, i, Indent(s), Len(s), "\\abstract needs a (...) body");
        MepmlBlock b;
        MakeBlock(p, &b, MEPML_BLOCK_PARAGRAPH, i, i);
        PushBlock(p, &b);
        return i + 1;
    }
    Str joined = STR_INIT;
    int j = i, g = -1;
    for (; j < p->n; ++j) {
        if (j > i) str_push(&joined, '\n');
        str_append(&joined, L(p, j));
        g = mepml__read_group(V(&joined), col, (int)joined.len, false);
        if (g >= 0) break;
    }
    str_free(&joined);
    if (g < 0) {
        DiagC(p, MEPML_SEVERITY_ERROR, i, Indent(s), Len(s), "\\abstract is never closed with )");
        j = p->n - 1;
    }
    MepmlBlock b;
    MakeBlock(p, &b, MEPML_BLOCK_ABSTRACT, i, j);
    const int body_end = g < 0 ? (int)b.text.len : g - 1;
    if (g >= 0) CheckTrailing(p, j, g - b.line_offsets.items[b.line_offsets.len - 1]);
    ParagraphInlines(p, &b, col + 1, body_end);
    if (b.paragraph_starts.len == 0) DiagC(p, MEPML_SEVERITY_WARNING, i, Indent(s), Len(s), "empty \\abstract");
    for (size_t k = 0; k < p->doc.blocks.len; k++) {
        const MepmlBlock *o = &p->doc.blocks.items[k];
        if (o->kind == MEPML_BLOCK_ABSTRACT && o->origin.len == 0)
            DiagC(p, MEPML_SEVERITY_WARNING, i, Indent(s), col, "a document has one \\abstract; this is a second");
    }
    PushBlock(p, &b);
    return j + 1;
}

static bool IsCloser(const Parser *p, StrView s);
static bool GfmRowAt(Parser *p, int j);

// A GitHub-flavoured Markdown table starts at `i`: a line with a pipe,
// over a delimiter row with as many cells. Its rows need no outer pipes.
// The header is not some other block (a list item, a directive), and
// the delimiter row is not a list item (`- | -`).
static bool GfmTableAt(Parser *p, int i) {
    if (i + 1 >= p->n || !GfmRowAt(p, i) || IsListItem(L(p, i + 1))) return false;
    size_t delim = 0;
    return IsDelimiterRow(L(p, i + 1), &delim) && delim == CellCount(L(p, i));
}

// A table starts at `i`: a mepml row (`|` at both ends), or a GFM table.
static bool TableStartAt(Parser *p, int i) { return IsTableRow(Trim(L(p, i))) || GfmTableAt(p, i); }

// Line `j` goes on with a GFM table: any line with a cell pipe that
// does not start some other block.
static bool GfmRowAt(Parser *p, int j) {
    const StrView s = L(p, j);
    const StrView t = Trim(s);
    if (t.len == 0 || CellCount(s) == 0) return false;
    if (HeadingLevel(s) || IsFence(t) || IsComment(s) || IsListItem(s)) return false;
    if (starts(t, "$$") || starts(t, "\\[")) return false;
    const StrView d = DirectiveName(s, NULL);
    return d.len == 0 || !IsKnownDirective(d);
}

static int ParseTable(Parser *p, int i) {
    // mepml's own tables are the lines with a pipe at both ends; a GFM
    // table (header over a delimiter row) also takes rows without them.
    const bool gfm = GfmTableAt(p, i);
    int j = i + 1;
    while (j < p->n && (gfm ? GfmRowAt(p, j) : IsTableRow(Trim(L(p, j))))) ++j;
    MepmlBlock b;
    MakeBlock(p, &b, MEPML_BLOCK_TABLE, i, j - 1);
    b.rows_end = j - 1;
    for (int k = i; k < j; ++k) {
        const StrView s = L(p, k);
        int off = b.line_offsets.items[k - i];
        MepmlIntPairs cells = {NULL, 0, 0};
        mepml_table_cells(s, &cells);
        bool sep = cells.len > 0;
        for (size_t c = 0; c < cells.len; c++) {
            const StrView t = Trim(Sub(s, cells.items[c].first, cells.items[c].second));
            bool ok = t.len > 0;
            for (size_t q = 0; q < t.len; q++)
                if (t.ptr[q] != '-' && t.ptr[q] != ':' && t.ptr[q] != '=') ok = false;
            if (!ok) sep = false;
        }
        if (sep && b.separator_line < 0 && k > i) {
            b.separator_line = k;
            b.header_rows = (int)b.rows.len;
            for (size_t c = 0; c < cells.len; c++) {
                const StrView t = Trim(Sub(s, cells.items[c].first, cells.items[c].second));
                bool l = t.ptr[0] == ':', r = t.ptr[t.len - 1] == ':';
                MepmlAlign a = l && r ? MEPML_ALIGN_CENTER : r ? MEPML_ALIGN_RIGHT : l ? MEPML_ALIGN_LEFT : MEPML_ALIGN_DEFAULT;
                array_push(&b.aligns, a);
            }
            free(cells.items);
            continue;
        }
        MepmlTableRow *row = array_push_zeroed(&b.rows, 1);
        for (size_t c = 0; c < cells.len; c++) {
            MepmlTableCell *tc = array_push_zeroed(row, 1);
            int cs = cells.items[c].first, ce = cells.items[c].second;
            while (cs < ce && IsSpace(s.ptr[cs])) ++cs;
            while (ce > cs && IsSpace(s.ptr[ce - 1])) --ce;
            tc->start = off + cs;
            tc->end = off + ce;
            Inlines(p, &b, tc->start, tc->end, &tc->content);
            mepml_result_image_path(Sub(s, cs, ce), &tc->image, NULL);
        }
        free(cells.items);
    }
    PushBlock(p, &b);
    return j;
}

// `<svg ...>` or an HTML block tag at the start of line `i`: the markup
// up to where its element closes (see MEPML_BLOCK_SVG).
static int ParseMarkup(Parser *p, int i, StrView tag) {
    int last = MarkupBlockEnd(p->lines, p->nlines, i, tag);
    if (last < 0) {
        last = i;
        while (last + 1 < p->n && Trim(L(p, last + 1)).len > 0 && !IsCloser(p, L(p, last + 1))) ++last;
        const StrView s = L(p, i);
        Str m = str_from_cstr("<");
        str_append(&m, tag);
        str_append_cstr(&m, "> is never closed with </");
        str_append(&m, tag);
        str_append_cstr(&m, ">: it ends at the blank line");
        Diag(p, MEPML_SEVERITY_WARNING, i, Indent(s), Len(s), &m);
    }
    MepmlBlock b;
    MakeBlock(p, &b, eq(tag, "svg") ? MEPML_BLOCK_SVG : MEPML_BLOCK_HTML, i, last);
    str_set(&b.keyword, tag);
    str_set(&b.code, V(&b.text));
    b.code_line_start = i;
    b.code_line_end = last;
    PushBlock(p, &b);
    return last + 1;
}

static int ParseList(Parser *p, int i) {
    int j = i;
    int base_indent = Indent(L(p, i));
    while (j < p->n) {
        const StrView s = L(p, j);
        if (Trim(s).len == 0 || IsCloser(p, s)) break;
        if (j > i && !IsListItem(s) && Indent(s) <= base_indent) break;
        ++j;
    }
    MepmlBlock b;
    MakeBlock(p, &b, MEPML_BLOCK_LIST, i, j - 1);
    for (int k = i; k < j; ++k) {
        const StrView s = L(p, k);
        int off = b.line_offsets.items[k - i];
        MepmlListItem it;
        mepml_list_item_init(&it);
        int mlen = ListMarker(s, &it.ordered, &it.number);
        if (mlen == 0 || IsRule(Trim(s))) {
            // Continuation line of the previous item.
            if (b.items.len > 0) b.items.items[b.items.len - 1].content_end = off + Len(s);
            mepml_list_item_free(&it);
            continue;
        }
        it.line = k;
        it.indent = Indent(s);
        int cs = mlen;
        if (mepml__starts_at(s, cs, "[ ]") || mepml__starts_at(s, cs, "[x]") || mepml__starts_at(s, cs, "[X]")) {
            it.checkbox = At(s, cs + 1) == ' ' ? 0 : 1;
            cs += 3;
            while (At(s, cs) == ' ') ++cs;
        }
        it.content_start = off + cs;
        it.content_end = off + Len(s);
        array_push(&b.items, it);
    }
    for (size_t k = 0; k < b.items.len; k++) {
        MepmlListItem *it = &b.items.items[k];
        Inlines(p, &b, it->content_start, it->content_end, &it->content);
    }
    PushBlock(p, &b);
    return j;
}

static bool StartsBlock(Parser *p, int j) {
    const StrView s = L(p, j);
    StrView t = Trim(s);
    if (t.len == 0) return true;
    if (HeadingLevel(s) || IsFence(t) || IsComment(s) || IsRule(t) || TableStartAt(p, j) || IsListItem(s)) return true;
    if (HasMarkupTag(s)) return true;
    if (starts(t, "$$") || starts(t, "\\[")) return true;
    if (SlideOpener(s, NULL) >= 0 || IsCloser(p, s) || BoxOpener(s, NULL, NULL) >= 0 || LayoutOpener(s, NULL) >= 0)
        return true;
    int paren = -1, last = -1, after = -1;
    const StrView cmd = LineCommand(s, &paren);
    if (eq(cmd, "define") || (cmd.len > 0 && CommandBlockAt(p, j, paren, &last, &after))) return true;
    StrView d = DirectiveName(s, NULL);
    return d.len > 0 && IsKnownDirective(d);
}

static int ParseParagraph(Parser *p, int i) {
    int j = i + 1;
    while (j < p->n && !StartsBlock(p, j)) ++j;
    MepmlBlock b;
    MakeBlock(p, &b, MEPML_BLOCK_PARAGRAPH, i, j - 1);
    Inlines(p, &b, 0, (int)b.text.len, &b.inlines);
    PushBlock(p, &b);
    return j;
}

// A line that ends what is open: a box's `)`, else the slide's bracket.
static bool IsCloser(const Parser *p, StrView s) {
    return (p->open_boxes.len > 0 && IsSlideCloser(s, ')')) || IsSlideCloser(s, p->slide_close);
}

// Boxes still open where a slide ends or another starts, or the
// document ends: each reported, and closed there.
static void BoxesNeverClosed(Parser *p) {
    for (size_t k = 0; k < p->open_boxes.len; k++) {
        const MepmlBlock *b = &p->doc.blocks.items[p->open_boxes.items[k]];
        const StrView s = L(p, b->line_start);
        Str m = str_from_cstr("\\");
        str_append(&m, V(&b->keyword));
        str_append_cstr(&m, " is never closed with a line holding just )");
        Diag(p, MEPML_SEVERITY_ERROR, b->line_start, Indent(s), Len(s), &m);
    }
    array_clear(&p->open_boxes);
}

// `\definition(Title,` (any box kind): see MEPML_BLOCK_BOX_BEGIN.
// (`body` is where the title starts: past `\boxed(`'s kind.)
static int ParseBoxOpen(Parser *p, int i, StrView kind, int paren, int body) {
    const StrView s = L(p, i);
    // Where the group closes, if it does on this line.
    const int g = mepml__read_group(s, paren, Len(s), false);
    MepmlInts comma = {NULL, 0, 0};
    mepml__arg_commas(s, body, g < 0 ? Len(s) : g - 1, 1, &comma);
    int title_to = comma.len == 0 ? (g < 0 ? Len(s) : body) : comma.items[0];
    int lead_from = comma.len == 0 ? (g < 0 ? Len(s) : body) : comma.items[0] + 1;
    int last = i;
    bool closed = g >= 0;
    if (closed) {
        CheckTrailing(p, i, g);
    } else if (Trim(Sub(s, lead_from, Len(s))).len > 0) {
        // Text after the title: the box's first paragraph, running on
        // over the lines that follow until a block starts, or until the
        // box's own `)` ends one of them.
        int depth = 0;
        for (int q = paren; q < Len(s); ++q) {
            const char c = s.ptr[q];
            if (c == '\\') {
                ++q;
                continue;
            }
            if (c == '(') ++depth;
            if (c == ')') --depth;
        }
        // (A line of just `)` is this box's own end, as anywhere else.)
        for (int k = i + 1; k < p->n && !StartsBlock(p, k) && !IsSlideCloser(L(p, k), ')'); ++k) {
            last = k;
            const StrView t = L(p, k);
            for (int q = 0; q < Len(t); ++q) {
                const char c = t.ptr[q];
                if (c == '\\') {
                    ++q;
                    continue;
                }
                if (c == '(') ++depth;
                if (c == ')') --depth;
            }
            const StrView rest = Trim(t);
            if (depth == 0 && rest.len > 0 && rest.ptr[rest.len - 1] == ')') {
                closed = true;
                break;
            }
        }
    }
    MepmlBlock b;
    MakeBlock(p, &b, MEPML_BLOCK_BOX_BEGIN, i, last);
    str_set(&b.keyword, kind);
    b.box_closed = closed;
    b.level = (int)p->open_boxes.len + 1;
    const StrView text = V(&b.text);
    // The text's end: the closing `)`, when the box closes here.
    int text_end = Len(text);
    if (closed) {
        text_end = last == i ? g - 1 : (int)sv_rfind_char(text, ')');
        title_to = title_to < text_end ? title_to : text_end;
        lead_from = lead_from < text_end ? lead_from : text_end;
    }
    // `\remark(text)`: no comma, closed on its line -- all text.
    int title_from = body;
    if (closed && comma.len == 0) title_from = title_to = body, lead_from = body;
    free(comma.items);
    while (title_from < title_to && IsSpace(text.ptr[title_from])) ++title_from;
    while (title_to > title_from && IsSpace(text.ptr[title_to - 1])) --title_to;
    OneSpaced(Sub(text, title_from, title_to), &b.caption);
    if (title_to > title_from) Inlines(p, &b, title_from, title_to, &b.caption_inlines);
    while (lead_from < text_end && IsSpace(text.ptr[lead_from])) ++lead_from;
    int lead_to = text_end;
    while (lead_to > lead_from && IsSpace(text.ptr[lead_to - 1])) --lead_to;
    if (lead_to > lead_from) Inlines(p, &b, lead_from, lead_to, &b.inlines);
    if (b.caption.len == 0 && b.inlines.len == 0 && closed) {
        Str m = str_from_cstr("empty \\");
        if (mepml_find_box_kind(kind)) str_append(&m, kind);
        else str_append_cstr(&m, "boxed");
        Diag(p, MEPML_SEVERITY_WARNING, i, Indent(s), Len(s), &m);
    }
    const size_t at = p->doc.blocks.len;
    PushBlock(p, &b);
    if (!closed) array_push(&p->open_boxes, at);
    return last + 1;
}

// `\columns(` / `\column(` (see MEPML_BLOCK_LAYOUT_BEGIN): open until a
// line holding just `)`, like a box. A column may name its width
// (`\column(40%,`); nothing else goes on either line.
static int ParseLayoutOpen(Parser *p, int i, StrView kind, int paren) {
    const StrView s = L(p, i);
    MepmlBlock b;
    MakeBlock(p, &b, MEPML_BLOCK_LAYOUT_BEGIN, i, i);
    str_set(&b.keyword, kind);
    b.level = (int)p->open_boxes.len + 1;
    StrView rest = Trim(Sub(s, paren + 1, Len(s)));
    const size_t cm = find_str(rest, "//", 0);
    if (cm != SV_NPOS) rest = Trim(sv_sub(rest, 0, cm));
    if (rest.len > 0 && rest.ptr[rest.len - 1] == ',') rest = Trim(sv_sub(rest, 0, rest.len - 1));
    const MepmlBlock *top = p->open_boxes.len > 0 ? &p->doc.blocks.items[p->open_boxes.items[p->open_boxes.len - 1]] : NULL;
    const bool in_columns = top && top->kind == MEPML_BLOCK_LAYOUT_BEGIN && eq(V(&top->keyword), "columns");
    const bool in_tabs = top && top->kind == MEPML_BLOCK_LAYOUT_BEGIN && eq(V(&top->keyword), "tabs");
    if (eq(kind, "tab")) {
        // `\tab(Title,`: the title is everything up to the comma (or a
        // `// comment`), and may hold inline markup.
        int from = paren + 1, to = Len(s);
        const size_t c = find_str(s, "//", (size_t)from);
        if (c != SV_NPOS) to = (int)c;
        while (to > from && IsSpace(s.ptr[to - 1])) --to;
        if (to > from && s.ptr[to - 1] == ',') --to;
        while (from < to && IsSpace(s.ptr[from])) ++from;
        while (to > from && IsSpace(s.ptr[to - 1])) --to;
        OneSpaced(Sub(s, from, to), &b.caption);
        str_set(&b.value, V(&b.caption));
        if (to > from) Inlines(p, &b, from, to, &b.caption_inlines);
        if (b.caption.len == 0)
            DiagC(p, MEPML_SEVERITY_WARNING, i, Indent(s), Len(s), "a tab needs a title (\\tab(Python,); its content goes on the lines after");
        if (!in_tabs) DiagC(p, MEPML_SEVERITY_WARNING, i, Indent(s), Len(s), "\\tab outside \\tabs: it is not one of a set of tabs");
    } else if (eq(kind, "tabs")) {
        if (rest.len > 0)
            DiagC(p, MEPML_SEVERITY_WARNING, i, paren + 1, Len(s), "\\tabs holds \\tab(Title, ... ) blocks, on the lines after its opener");
        if (in_tabs) DiagC(p, MEPML_SEVERITY_WARNING, i, Indent(s), Len(s), "\\tabs directly inside \\tabs: put it in a \\tab");
    } else if (eq(kind, "column")) {
        str_set(&b.value, rest);
        if (rest.len > 0 && mepml_column_percent(&b) <= 0)
            DiagC(p, MEPML_SEVERITY_WARNING, i, paren + 1, Len(s),
                  "a column's width is a percentage (\\column(40%,); its content goes on the lines after");
        if (!in_columns) DiagC(p, MEPML_SEVERITY_WARNING, i, Indent(s), Len(s), "\\column outside \\columns: it is not set beside anything");
    } else {
        if (rest.len > 0)
            DiagC(p, MEPML_SEVERITY_WARNING, i, paren + 1, Len(s), "\\columns holds \\column( ... ) blocks, on the lines after its opener");
        if (in_columns) DiagC(p, MEPML_SEVERITY_WARNING, i, Indent(s), Len(s), "\\columns directly inside \\columns: put it in a \\column");
    }
    array_push(&p->open_boxes, p->doc.blocks.len);
    PushBlock(p, &b);
    return i + 1;
}

static void SlideNeverClosed(Parser *p) {
    const StrView s = L(p, p->slide_line);
    Str m = str_from_cstr("\\slide is never closed with a line holding just ");
    str_push(&m, p->slide_close);
    Diag(p, MEPML_SEVERITY_ERROR, p->slide_line, Indent(s), Len(s), &m);
}

// \slide( on a line of its own: the slide's content is the blocks that
// follow, up to a line holding just its `)`. Slides do not nest: one
// opening while another is open ends that one there (reported).
static int ParseSlideOpen(Parser *p, int i, int col, char close) {
    if (p->slide_close) SlideNeverClosed(p);
    MepmlBlock b;
    MakeBlock(p, &b, MEPML_BLOCK_SLIDE_BEGIN, i, i);
    b.level = ++p->slides;
    const StrView rest = Trim(Sub(L(p, i), col, Len(L(p, i))));
    if (rest.len > 0 && !starts(rest, "//")) {
        Str m = str_from_cstr("a slide's content goes on the lines after its opener, up to a line holding just ");
        str_push(&m, close);
        Diag(p, MEPML_SEVERITY_WARNING, i, col, Len(L(p, i)), &m);
    }
    PushBlock(p, &b);
    p->slide_close = close;
    p->slide_line = i;
    return i + 1;
}

// `//? Export:` names a format the Run button can make; a Beamer deck
// needs slides to hold.
static void ExportChecks(Parser *p) {
    size_t nf = 0;
    const MepmlExportFormat *formats = mepml_export_formats(&nf);
    for (size_t k = 0; k < p->doc.blocks.len; k++) {
        const MepmlBlock *b = &p->doc.blocks.items[k];
        if (b->kind != MEPML_BLOCK_META || !mepml__lower_eq(V(&b->keyword), "export")) continue;
        Str f = STR_INIT;
        mepml__lower(Trim(V(&b->value)), &f);
        if (f.len > 0 && f.ptr[0] == '.') str_erase(&f, 0, 1);
        bool known = false;
        for (size_t e = 0; e < nf; e++) known = known || eq(V(&f), formats[e].name);
        const int line = b->line_start;
        if (!known) {
            Str m = str_from_cstr("unknown export format '");
            str_append(&m, V(&f));
            str_append_cstr(&m, "' (");
            for (size_t e = 0; e < nf; e++) {
                if (e) str_push(&m, ' ');
                str_append_cstr(&m, formats[e].name);
            }
            str_append_cstr(&m, ")");
            Diag(p, MEPML_SEVERITY_WARNING, line, 0, Len(L(p, line)), &m);
        } else if (eq(V(&f), "beamer") && p->slides == 0) {
            DiagC(p, MEPML_SEVERITY_WARNING, line, 0, Len(L(p, line)), "a Beamer export with no \\slide: the deck is empty");
        }
        str_free(&f);
    }
}

// `//? Type:`: an unknown kind is flagged, and in a presentation so is
// what its slide exports leave out -- content on no slide.
static void PresentationChecks(Parser *p) {
    int type_line = -1;
    Str type = STR_INIT;
    for (size_t k = 0; k < p->doc.blocks.len; k++) {
        const MepmlBlock *b = &p->doc.blocks.items[k];
        if (b->kind == MEPML_BLOCK_META && mepml__lower_eq(V(&b->keyword), "type")) {
            str_clear(&type);
            mepml__lower(Trim(V(&b->value)), &type);
            type_line = b->line_start;
        }
    }
    if (type_line < 0 || eq(V(&type), "document")) {
        str_free(&type);
        return;
    }
    if (!eq(V(&type), "presentation") && !eq(V(&type), "slides")) {
        Str m = str_from_cstr("unknown document type '");
        str_append(&m, V(&type));
        str_append_cstr(&m, "' (presentation or document)");
        Diag(p, MEPML_SEVERITY_WARNING, type_line, 0, Len(L(p, type_line)), &m);
        str_free(&type);
        return;
    }
    str_free(&type);
    if (p->slides == 0) {
        DiagC(p, MEPML_SEVERITY_WARNING, type_line, 0, Len(L(p, type_line)), "a presentation with no \\slide: its slide exports are empty");
        return;
    }
    bool on_slide = false;
    for (size_t k = 0; k < p->doc.blocks.len; k++) {
        const MepmlBlock *b = &p->doc.blocks.items[k];
        const MepmlBlockKind kind = b->kind;
        const int line = b->line_start;
        if (kind == MEPML_BLOCK_SLIDE_BEGIN) on_slide = true;
        else if (kind == MEPML_BLOCK_SLIDE_END) on_slide = false;
        else if (!on_slide && kind != MEPML_BLOCK_META && kind != MEPML_BLOCK_COMMENT && kind != MEPML_BLOCK_CALLOUT &&
                 kind != MEPML_BLOCK_IMPORT && kind != MEPML_BLOCK_CITATION && kind != MEPML_BLOCK_DEFINE)
            DiagC(p, MEPML_SEVERITY_INFO, line, 0, Len(L(p, line)), "not on any slide: a presentation's slide exports leave it out");
    }
}

static void Run(Parser *p) {
    int i = 0;
    while (i < p->n) {
        const StrView s = L(p, i);
        StrView t = Trim(s);
        if (t.len == 0 || MarkdownEnd(p, i)) {
            ++i;
            continue;
        }
        char close = 0;
        StrView box_kind = sv_make("", 0);
        int box_body = 0;
        StrView layout_kind = sv_make("", 0);
        int col, box_paren, layout_paren, lvl;
        if (p->open_boxes.len > 0 && IsSlideCloser(s, ')')) {
            const MepmlBlock *open = &p->doc.blocks.items[p->open_boxes.items[p->open_boxes.len - 1]];
            const bool layout = open->kind == MEPML_BLOCK_LAYOUT_BEGIN;
            MepmlBlock b;
            MakeBlock(p, &b, layout ? MEPML_BLOCK_LAYOUT_END : MEPML_BLOCK_BOX_END, i, i);
            str_set(&b.keyword, V(&open->keyword));
            b.level = (int)p->open_boxes.len;
            PushBlock(p, &b);
            p->open_boxes.len--;
            ++i;
        } else if (IsSlideCloser(s, p->slide_close)) {
            BoxesNeverClosed(p);
            MepmlBlock b;
            MakeBlock(p, &b, MEPML_BLOCK_SLIDE_END, i, i);
            b.level = p->slides;
            PushBlock(p, &b);
            p->slide_close = 0;
            ++i;
        } else if ((col = SlideOpener(s, &close)) >= 0) {
            BoxesNeverClosed(p);
            i = ParseSlideOpen(p, i, col, close);
        } else if ((box_paren = BoxOpener(s, &box_kind, &box_body)) >= 0) {
            i = ParseBoxOpen(p, i, box_kind, box_paren, box_body);
        } else if ((layout_paren = LayoutOpener(s, &layout_kind)) >= 0) {
            i = ParseLayoutOpen(p, i, layout_kind, layout_paren);
        } else if (IsMetaLine(s)) {
            i = ParseMetaRun(p, i);
        } else if (IsComment(s)) {
            i = ParseComment(p, i);
        } else if ((lvl = HeadingLevel(s)) != 0) {
            MepmlBlock b;
            MakeBlock(p, &b, MEPML_BLOCK_HEADING, i, i);
            b.level = lvl;
            int c = lvl;
            while (c < Len(s) && IsSpace(s.ptr[c])) ++c;
            Inlines(p, &b, c, Len(s), &b.inlines);
            PushBlock(p, &b);
            ++i;
        } else if (IsFence(t)) {
            i = ParseCode(p, i, i);
        } else if (starts(t, "$$") || starts(t, "\\[")) {
            i = ParseDisplayMath(p, i);
        } else if (IsRule(t)) {
            MepmlBlock b;
            MakeBlock(p, &b, MEPML_BLOCK_RULE, i, i);
            PushBlock(p, &b);
            ++i;
        } else {
            Str tag = STR_INIT;
            MarkupTagAt(s, &tag);
            int paren = -1, last = -1, after = -1;
            StrView cmd;
            if (tag.len > 0) {
                i = ParseMarkup(p, i, V(&tag));
            } else if (TableStartAt(p, i)) {
                i = ParseTable(p, i);
            } else if (IsListItem(s)) {
                i = ParseList(p, i);
            } else if (eq(LineCommand(s, &paren), "define")) {
                i = ParseDefine(p, i, paren);
            } else if ((cmd = LineCommand(s, &paren)).len > 0 && CommandBlockAt(p, i, paren, &last, &after)) {
                i = ParseCommandBlock(p, i, cmd, paren, last, after);
            } else {
                char sigil = 0;
                StrView d = DirectiveName(s, &sigil);
                if (d.len > 0 && IsKnownDirective(d)) {
                    i = ParseDirective(p, i, d, sigil);
                } else {
                    if (d.len > 0) {
                        Str m = str_from_cstr("unknown directive @");
                        str_append(&m, d);
                        Diag(p, MEPML_SEVERITY_WARNING, i, Indent(s), Indent(s) + 1 + Len(d), &m);
                    }
                    i = ParseParagraph(p, i);
                }
            }
            str_free(&tag);
        }
    }
    BoxesNeverClosed(p);
    if (p->slide_close) SlideNeverClosed(p);
    PresentationChecks(p);
    ExportChecks(p);
}

// ---------------------------------------------------------------------------
// After the parse: citations, commands, footnotes.

static void CollectCites(const MepmlInlines *ins, const MepmlBlock *b, MepmlDocument *doc, StrMap *seen) {
    for (size_t k = 0; k < ins->len; k++) {
        const MepmlInline *x = &ins->items[k];
        if (x->kind == MEPML_INLINE_CITE || x->kind == MEPML_INLINE_CITEP) {
            if (!mepml_document_citation(doc, V(&x->text))) {
                if (b->origin.len == 0) {
                    const MepmlPos ps = mepml_block_offset_to_pos(b, x->start);
                    const MepmlPos q = mepml_block_offset_to_pos(b, x->end);
                    MepmlDiagnostic *d = array_push_zeroed(&doc->diagnostics, 1);
                    d->severity = MEPML_SEVERITY_WARNING;
                    d->line = ps.line;
                    d->col_start = ps.col;
                    d->col_end = q.line == ps.line ? q.col : ps.col + 1;
                    str_append_cstr(&d->message, "unknown citation key '");
                    str_append(&d->message, V(&x->text));
                    str_append_cstr(&d->message, "'");
                }
            } else if (!strmap_has(seen, V(&x->text))) {
                strmap_put(seen, V(&x->text), NULL);
                strlist_push(&doc->cite_order, V(&x->text));
            }
        }
        CollectCites(&x->children, b, doc, seen);
    }
}

// Names in a \when / \raw format list that no export is tagged with,
// appended to *out.
static void UnknownFormatsFlush(Str *w, StrList *out) {
    Str t = STR_INIT;
    mepml__lower(V(w), &t);
    str_clear(w);
    if (t.len > 0 && t.ptr[0] == '!') str_erase(&t, 0, 1);
    if (t.len == 0 || eq(V(&t), "*")) {
        str_free(&t);
        return;
    }
    size_t n = 0;
    const char *const *known = mepml_known_format_tags(&n);
    if (!in_set(V(&t), known, n)) strlist_push(out, V(&t));
    str_free(&t);
}
static void UnknownFormats(StrView formats, StrList *out) {
    Str w = STR_INIT;
    for (size_t k = 0; k < formats.len; k++) {
        const char c = formats.ptr[k];
        if (IsSpace(c) || c == '|') UnknownFormatsFlush(&w, out);
        else str_push(&w, c);
    }
    UnknownFormatsFlush(&w, out);
    str_free(&w);
}

// What CheckCommands' passes share.
typedef struct CommandCheck {
    MepmlDocument *doc;
    Str known;  // the format tags, space-separated
} CommandCheck;

static void CheckDiag(CommandCheck *cc, const MepmlBlock *b, int from, int to, MepmlSeverity sev, Str *msg) {
    const MepmlPos ps = mepml_block_offset_to_pos(b, from);
    const MepmlPos q = mepml_block_offset_to_pos(b, to);
    MepmlDiagnostic *d = array_push_zeroed(&cc->doc->diagnostics, 1);
    d->severity = sev;
    d->line = ps.line;
    d->col_start = ps.col;
    d->col_end = q.line == ps.line ? q.col : ps.col + 1;
    d->message = *msg;
    str_init(msg);
}
static void CheckFormats(CommandCheck *cc, const MepmlBlock *b, int from, int to, StrView list) {
    StrList unknown = STRLIST_INIT;
    UnknownFormats(list, &unknown);
    for (size_t k = 0; k < unknown.len; k++) {
        Str m = str_from_cstr("no export is tagged '");
        str_append(&m, V(&unknown.items[k]));
        str_append_cstr(&m, "' (");
        str_append(&m, V(&cc->known));
        str_append_cstr(&m, ")");
        CheckDiag(cc, b, from, to, MEPML_SEVERITY_INFO, &m);
    }
    strlist_free(&unknown);
}
// A call named `name` with arguments `args`, over [from, to) of b->text.
static void CheckCall(CommandCheck *cc, const MepmlBlock *b, int from, int to, StrView name, StrView args) {
    if (eq(name, "otherwise")) return;
    if (eq(name, "when")) {
        MepmlInts c = {NULL, 0, 0};
        mepml__arg_commas(args, 0, Len(args), 1, &c);
        if (c.len == 0) {
            Str m = str_from_cstr("missing argument: \\when(formats, text)");
            CheckDiag(cc, b, from, to, MEPML_SEVERITY_WARNING, &m);
        } else {
            CheckFormats(cc, b, from, to, Sub(args, 0, c.items[0]));
        }
        free(c.items);
        return;
    }
    const MepmlUserCommand *cmd = mepml_commands_get(&cc->doc->commands, name);
    if (!cmd) {
        Str m = str_from_cstr("unknown command \\");
        str_append(&m, name);
        str_append_cstr(&m, ": no \\define(");
        str_append(&m, name);
        str_append_cstr(&m, "(...), ...) for it");
        CheckDiag(cc, b, from, to, MEPML_SEVERITY_WARNING, &m);
        return;
    }
    const StrList *params = &cmd->params;
    size_t given = 0;
    if (Trim(args).len > 0) {
        MepmlInts c = {NULL, 0, 0};
        mepml__arg_commas(args, 0, Len(args), params->len == 0 ? 1 : params->len - 1, &c);
        given = c.len + 1;
        free(c.items);
    }
    Str sig = STR_INIT;
    for (size_t k = 0; k < params->len; k++) {
        if (sig.len > 0) str_append_cstr(&sig, ", ");
        str_append(&sig, V(&params->items[k]));
    }
    if (given < params->len) {
        Str m = str_from_cstr("missing argument: \\");
        str_append(&m, name);
        str_push(&m, '(');
        str_append(&m, V(&sig));
        str_appendf(&m, ") takes %zu", params->len);
        CheckDiag(cc, b, from, to, MEPML_SEVERITY_WARNING, &m);
    } else if (params->len == 0 && given > 0) {
        Str m = str_from_cstr("missing argument: \\");
        str_append(&m, name);
        str_append_cstr(&m, " takes no arguments (write \\");
        str_append(&m, name);
        str_append_cstr(&m, "())");
        CheckDiag(cc, b, from, to, MEPML_SEVERITY_WARNING, &m);
    }
    str_free(&sig);
}
static void CheckWalk(CommandCheck *cc, const MepmlBlock *b, const MepmlInlines *ins) {
    for (size_t k = 0; k < ins->len; k++) {
        const MepmlInline *x = &ins->items[k];
        if (x->kind == MEPML_INLINE_COMMAND) CheckCall(cc, b, x->start, x->end, V(&x->arg), V(&x->text));
        if (x->kind == MEPML_INLINE_RAW) CheckFormats(cc, b, x->start, x->end, V(&x->arg));
        CheckWalk(cc, b, &x->children);
    }
}

// Calls of user commands (and \when, and \raw's formats) in this
// document's own blocks: unknown commands, missing arguments, formats no
// export has. Regenerated on every Finish, like the citation checks.
static void CheckCommands(MepmlDocument *doc) {
    CommandCheck cc;
    cc.doc = doc;
    str_init(&cc.known);
    size_t n = 0;
    const char *const *tags = mepml_known_format_tags(&n);
    for (size_t k = 0; k < n; k++) {
        if (cc.known.len > 0) str_push(&cc.known, ' ');
        str_append_cstr(&cc.known, tags[k]);
    }
    // (Blocks are not added while this runs: only diagnostics.)
    for (size_t k = 0; k < doc->blocks.len; k++) {
        const MepmlBlock *b = &doc->blocks.items[k];
        if (b->origin.len > 0) continue;
        if (b->kind == MEPML_BLOCK_COMMAND) CheckCall(&cc, b, 0, (int)b->text.len, V(&b->keyword), V(&b->value));
        if (b->kind == MEPML_BLOCK_RAW) CheckFormats(&cc, b, 0, (int)b->text.len, V(&b->lang));
        // Every inline run the block holds: its prose, caption, list items, cells.
        CheckWalk(&cc, b, &b->inlines);
        CheckWalk(&cc, b, &b->caption_inlines);
        for (size_t q = 0; q < b->items.len; q++) CheckWalk(&cc, b, &b->items.items[q].content);
        for (size_t r = 0; r < b->rows.len; r++)
            for (size_t c = 0; c < b->rows.items[r].len; c++) CheckWalk(&cc, b, &b->rows.items[r].items[c].content);
    }
    str_free(&cc.known);
}

static void Renumber(MepmlInlines *ins, int *fn) {
    for (size_t k = 0; k < ins->len; k++) {
        MepmlInline *x = &ins->items[k];
        if (x->kind == MEPML_INLINE_FOOTNOTE) x->number = ++*fn;
        Renumber(&x->children, fn);
    }
}

static bool RegeneratedDiagnostic(const MepmlDiagnostic *d) {
    const StrView m = V(&d->message);
    return starts(m, "unknown citation key") || starts(m, "unknown command \\") || starts(m, "missing argument: ") ||
           starts(m, "no export is tagged ");
}

void mepml__finish(MepmlDocument *doc) {
    StrMap seen;
    strmap_init(&seen, 1);
    strlist_free(&doc->cite_order);
    doc->footnote_count = 0;
    // Diagnostics about unknown keys are regenerated here.
    size_t kept = 0;
    for (size_t k = 0; k < doc->diagnostics.len; k++) {
        if (RegeneratedDiagnostic(&doc->diagnostics.items[k])) {
            str_free(&doc->diagnostics.items[k].message);
            continue;
        }
        doc->diagnostics.items[kept++] = doc->diagnostics.items[k];
    }
    doc->diagnostics.len = kept;
    // Commands: every \define, in document order (imports' where they are
    // imported), the later of two with one name winning.
    mepml_commands_free(&doc->commands);
    memset(&doc->commands, 0, sizeof doc->commands);
    for (size_t k = 0; k < doc->blocks.len; k++) {
        const MepmlBlock *b = &doc->blocks.items[k];
        if (b->kind != MEPML_BLOCK_DEFINE || b->keyword.len == 0) continue;
        MepmlUserCommand c;
        mepml_user_command_init(&c);
        str_set(&c.name, V(&b->keyword));
        for (size_t q = 0; q < b->field_order.len; q++) strlist_push(&c.params, V(&b->field_order.items[q]));
        str_set(&c.body, V(&b->code));
        c.line = b->line_start;
        str_set(&c.origin, V(&b->origin));
        mepml_user_command_copy(mepml_commands_put(&doc->commands, V(&c.name)), &c);
        mepml_user_command_free(&c);
    }
    CheckCommands(doc);
    int fn = 0;
    for (size_t k = 0; k < doc->blocks.len; k++) {
        MepmlBlock *b = &doc->blocks.items[k];
        Renumber(&b->inlines, &fn);
        Renumber(&b->caption_inlines, &fn);
        for (size_t q = 0; q < b->items.len; q++) Renumber(&b->items.items[q].content, &fn);
        for (size_t r = 0; r < b->rows.len; r++)
            for (size_t c = 0; c < b->rows.items[r].len; c++) Renumber(&b->rows.items[r].items[c].content, &fn);
        CollectCites(&b->inlines, b, doc, &seen);
        CollectCites(&b->caption_inlines, b, doc, &seen);
        for (size_t q = 0; q < b->items.len; q++) CollectCites(&b->items.items[q].content, b, doc, &seen);
        for (size_t r = 0; r < b->rows.len; r++)
            for (size_t c = 0; c < b->rows.items[r].len; c++) CollectCites(&b->rows.items[r].items[c].content, b, doc, &seen);
    }
    doc->footnote_count = fn;
    strmap_free(&seen);
}

// ---------------------------------------------------------------------------
// Public functions.

int mepml_line_heading_level(StrView line) { return HeadingLevel(line); }

void mepml_meta_value(const MepmlDocument *doc, StrView key, Str *out) {
    Str k = STR_INIT, v = STR_INIT, low = STR_INIT;
    mepml__lower(key, &k);
    for (size_t i = 0; i < doc->meta.len; i++) {
        str_clear(&low);
        mepml__lower(V(&doc->meta.items[i].name), &low);
        if (sv_eq(V(&low), V(&k))) str_set(&v, Trim(V(&doc->meta.items[i].value)));
    }
    str_append(out, V(&v));
    str_free(&k);
    str_free(&v);
    str_free(&low);
}

void mepml_document_language(const MepmlDocument *doc, Str *out) {
    Str v = STR_INIT;
    mepml_meta_value(doc, SV_LIT("lang"), &v);
    if (v.len == 0) mepml_meta_value(doc, SV_LIT("language"), &v);
    for (size_t k = 0; k < v.len; k++) {
        char c = v.ptr[k];
        if (c == '_') c = '-';
        if (isalnum((unsigned char)c) || c == '-') str_push(out, c);
        else break;
    }
    str_free(&v);
}

bool mepml_is_presentation(const MepmlDocument *doc) {
    Str t = STR_INIT;
    mepml_meta_value(doc, SV_LIT("type"), &t);
    const bool yes = mepml__lower_eq(V(&t), "presentation") || mepml__lower_eq(V(&t), "slides");
    str_free(&t);
    return yes;
}

const MepmlExportFormat *mepml_export_formats(size_t *count) {
    static const MepmlExportFormat v[] = {
        {"html", "HTML (the default); a presentation's is a slideshow"},
        {"pdf", "PDF, LaTeX compiled by tectonic; a presentation's is a Beamer deck"},
        {"beamer", "a Beamer slide deck as PDF, whatever the document's Type"},
        {"docx", "Word"},
        {"odt", "OpenDocument text"},
        {"rtf", "Rich Text"},
        {"md", "Markdown"},
        {"org", "Org"},
        {"tex", "LaTeX source; a presentation's is a Beamer deck"},
        {"txt", "plain text"},
        {"pptx", "PowerPoint slides"},
        {"odp", "Impress slides"},
        {"markdown", "Markdown (md)"},
        {"latex", "LaTeX source (tex)"},
        {"text", "plain text (txt)"},
        {"powerpoint", "PowerPoint slides (pptx)"},
        {"impress", "Impress slides (odp)"},
    };
    *count = COUNT(v);
    return v;
}

void mepml_slides(const MepmlDocument *doc, int line_count, MepmlSlides *out) {
    bool open = false;
    for (size_t i = 0; i < doc->blocks.len; ++i) {
        const MepmlBlock *b = &doc->blocks.items[i];
        if (b->origin.len > 0) continue;
        if (b->kind == MEPML_BLOCK_SLIDE_BEGIN) {
            if (open) {
                out->items[out->len - 1].line_end = b->line_start - 1;
                out->items[out->len - 1].last_block = i;
            }
            MepmlSlide *sl = array_push_zeroed(out, 1);
            sl->number = b->level;
            sl->line_start = b->line_start;
            sl->line_end = -1;
            sl->first_block = i;
            open = true;
        } else if (open && b->kind == MEPML_BLOCK_SLIDE_END) {
            MepmlSlide *sl = &out->items[out->len - 1];
            sl->line_end = b->line_start;
            sl->closed = true;
            sl->last_block = i + 1;
            open = false;
        } else if (open && b->kind == MEPML_BLOCK_HEADING && out->items[out->len - 1].title.len == 0) {
            MepmlSlide *sl = &out->items[out->len - 1];
            str_clear(&sl->title);
            mepml_inline_plain_text(&b->inlines, &sl->title);
        }
    }
    if (open) {
        MepmlSlide *sl = &out->items[out->len - 1];
        sl->line_end = sl->line_start > line_count - 1 ? sl->line_start : line_count - 1;
        sl->last_block = doc->blocks.len;
    }
}

void mepml_abstract_paragraphs(const MepmlBlock *b, MepmlInlinesList *out) {
    for (size_t k = 0; k < b->paragraph_starts.len; ++k) {
        size_t from = b->paragraph_starts.items[k];
        size_t to = k + 1 < b->paragraph_starts.len ? b->paragraph_starts.items[k + 1] : b->inlines.len;
        if (to > b->inlines.len) to = b->inlines.len;
        // (A range the parser never makes -- past the end, or backwards --
        // is empty rather than undefined.)
        if (from > to) from = to;
        MepmlInlines *run = array_push_zeroed(out, 1);
        for (size_t q = from; q < to; q++) {
            MepmlInline *x = array_push_zeroed(run, 1);
            mepml_inline_init(x);
            mepml_inline_copy(x, &b->inlines.items[q]);
        }
    }
}

bool mepml_result_image_path(StrView text, Str *path, bool *video) {
    StrView t = Trim(text);
    const char last = t.len ? t.ptr[t.len - 1] : '\0';
    const bool image = (starts(t, "\\image(") && last == ')') || (starts(t, "@image{") && last == '}');
    const bool vid = (starts(t, "\\video(") && last == ')') || (starts(t, "@video{") && last == '}');
    if (!image && !vid) return false;
    str_set(path, Trim(sv_sub(t, 7, t.len - 8)));
    if (video) *video = vid;
    return path->len > 0;
}

bool mepml_is_video_path(StrView path) {
    size_t dot = sv_rfind_char(path, '.');
    if (dot == SV_NPOS || sv_find_any(path, "/\\", dot) != SV_NPOS) return false;
    Str ext = STR_INIT;
    mepml__lower(tail(path, dot + 1), &ext);
    // (A URL's query string is not part of the extension.)
    const size_t q = sv_find_any(V(&ext), "?#", 0);
    if (q != SV_NPOS) str_truncate(&ext, q);
    static const char *const kExts[] = {"mp4", "m4v", "mov", "webm", "mkv", "avi", "ogv"};
    const bool yes = in_set(V(&ext), kExts, COUNT(kExts));
    str_free(&ext);
    return yes;
}

void mepml_markup_block_tag(StrView line, Str *out) { MarkupTagAt(line, out); }

int mepml_markup_block_close(const StrView *lines, size_t n, int first) {
    if (first < 0 || first >= (int)n) return -1;
    Str tag = STR_INIT;
    MarkupTagAt(lines[first], &tag);
    const int r = tag.len == 0 ? -1 : MarkupBlockEnd(lines, n, first, V(&tag));
    str_free(&tag);
    return r;
}

bool mepml_is_figure(const MepmlBlock *b) {
    return b->kind == MEPML_BLOCK_IMAGE || b->kind == MEPML_BLOCK_VIDEO || b->kind == MEPML_BLOCK_SVG ||
           (b->kind == MEPML_BLOCK_HTML && b->caption_line >= 0);
}

void mepml_block_labels(const MepmlDocument *doc, StrList *out) {
    const size_t base = out->len;
    for (size_t i = 0; i < doc->blocks.len; i++) strlist_push(out, sv_make("", 0));
    int figures = 0, tables = 0;
    // What the exports leave out is not numbered, in the editor either, so
    // "Table 3" in the prose means the same table everywhere.
    MepmlBools hidden = {NULL, 0, 0};
    mepml_export_hidden(doc, &hidden);
    for (size_t i = 0; i < doc->blocks.len; ++i) {
        const MepmlBlock *b = &doc->blocks.items[i];
        if (hidden.items[i]) continue;
        bool code = true, results = true;
        if (b->kind == MEPML_BLOCK_CODE) mepml_code_exports(doc, b, &code, &results, SV_LIT("both"));
        if (mepml_is_figure(b) || (b->kind == MEPML_BLOCK_CODE && b->result_images.len > 0 && results))
            str_appendf(&out->items[base + i], "Figure %d", ++figures);
        else if (b->kind == MEPML_BLOCK_TABLE)
            str_appendf(&out->items[base + i], "Table %d", ++tables);
    }
    free(hidden.items);
}

int mepml_line_heading_markup_len(StrView line) {
    int lvl = HeadingLevel(line);
    if (lvl == 0) return 0;
    int c = lvl;
    while (c < Len(line) && (line.ptr[c] == ' ' || line.ptr[c] == '\t')) ++c;
    return c;
}

void mepml__parse_raw(const StrView *lines, size_t n, bool preserve_citation_fields, MepmlDocument *out) {
    Parser p;
    memset(&p, 0, sizeof p);
    p.lines = lines;
    p.nlines = n;
    p.n = (int)n;
    mepml_document_init(&p.doc);
    p.preserve_citation_fields = preserve_citation_fields;
    p.markdown_result_ends = (bool *)xcalloc(n ? n : 1, sizeof(bool));
    p.slide_line = -1;
    Run(&p);
    free(p.markdown_result_ends);
    free(p.open_boxes.items);
    mepml_document_free(out);
    *out = p.doc;
}

void mepml_parse(const StrView *lines, size_t n, bool preserve_citation_fields, MepmlDocument *out) {
    mepml__parse_raw(lines, n, preserve_citation_fields, out);
    mepml__finish(out);
}
