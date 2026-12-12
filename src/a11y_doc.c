#include "a11y_doc.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"

// --- Lifetimes -------------------------------------------------------------

void a11y_node_init(A11yNode *n) {
    memset(n, 0, sizeof *n);
    n->role = A11Y_GROUP;
    n->page = -1;
    n->line = -1;
}

void a11y_node_free(A11yNode *n) {
    str_free(&n->tag);
    str_free(&n->text);
    str_free(&n->alt);
    str_free(&n->summary);
    str_free(&n->scope);
    str_free(&n->lang);
    for (size_t i = 0; i < n->nchildren; i++) a11y_node_free(&n->children[i]);
    free(n->children);
    a11y_node_init(n);
}

A11yNode *a11y_node_push(A11yNode *parent) {
    parent->children = (A11yNode *)array_grow_(parent->children, &parent->children_cap, parent->nchildren + 1, sizeof(A11yNode));
    A11yNode *c = &parent->children[parent->nchildren++];
    a11y_node_init(c);
    return c;
}

void a11y_document_init(A11yDocument *d) {
    memset(d, 0, sizeof *d);
    d->tagged = true;
    d->spaced = true;
    a11y_node_init(&d->root);
}

void a11y_document_free(A11yDocument *d) {
    str_free(&d->format);
    str_free(&d->title);
    str_free(&d->lang);
    a11y_node_free(&d->root);
    a11y_document_init(d);
}

void a11y_lines_free(A11yLines *lines) {
    for (size_t i = 0; i < lines->len; i++) str_free(&lines->items[i].text);
    array_free(lines);
}

void a11y_issues_free(A11yIssues *issues) {
    for (size_t i = 0; i < issues->len; i++) str_free(&issues->items[i].message);
    array_free(issues);
}

// --- Text helpers ----------------------------------------------------------

static bool is_space(char c) { return isspace((unsigned char)c) != 0; }

static bool is_blank(StrView s) {
    for (size_t i = 0; i < s.len; i++)
        if (!is_space(s.ptr[i])) return false;
    return true;
}

// Runs of blanks as one space, none at either end (appended to *out,
// which starts empty for the "none at the start" rule).
static void squeeze_into(StrView s, Str *out) {
    const size_t start = out->len;
    bool gap = false;
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        if (is_space(c)) {
            gap = out->len > start;
        } else {
            if (gap) str_push(out, ' ');
            gap = false;
            str_push(out, c);
        }
    }
}

static Str squeeze(StrView s) {
    Str out = STR_INIT;
    squeeze_into(s, &out);
    return out;
}

// `s` cut to `cols` bytes plus "..." (not inside a UTF-8 sequence),
// appended to *out.
static void cut_into(StrView s, int cols, Str *out) {
    if (cols <= 0 || s.len <= (size_t)cols) {
        str_append(out, s);
        return;
    }
    size_t n = (size_t)cols;
    while (n > 0 && ((unsigned char)s.ptr[n] & 0xC0) == 0x80) --n;
    str_append(out, sv_sub(s, 0, n));
    str_append_cstr(out, "...");
}

// Appends a piece of a line: glyph runs (a PDF's) take a space between
// them unless the next starts with closing punctuation.
static void join(const A11yDocument *doc, Str *line, StrView piece) {
    if (piece.len == 0) return;
    if (!doc->spaced && line->len > 0 && !is_space(line->ptr[line->len - 1]) && !is_space(piece.ptr[0])) {
        if (!strchr(".,;:!?)]}", piece.ptr[0]) && !strchr("([{", line->ptr[line->len - 1])) str_push(line, ' ');
    }
    str_append(line, piece);
}

static void join_squeezed(const A11yDocument *doc, Str *line, StrView s, const char *before, const char *after) {
    Str piece = str_from_cstr(before);
    squeeze_into(s, &piece);
    // squeeze_into's "none at the start" counts from where it began, so a
    // prefix does not make a leading blank count.
    str_append_cstr(&piece, after);
    join(doc, line, str_view(&piece));
    str_free(&piece);
}

static void inline_text(const A11yDocument *doc, const A11yNode *n, Str *line);

static void inline_text(const A11yDocument *doc, const A11yNode *n, Str *line) {
    switch (n->role) {
        case A11Y_TEXT: join(doc, line, str_view(&n->text)); return;
        case A11Y_FIGURE:
            if (n->decorative) return;
            if (n->has_alt && n->alt.len > 0) join_squeezed(doc, line, str_view(&n->alt), "[figure: ", "]");
            else join(doc, line, SV_LIT("[figure]"));
            return;
        case A11Y_FORMULA:
            if (n->has_alt && n->alt.len > 0) {
                join_squeezed(doc, line, str_view(&n->alt), "", "");
                return;
            }
            break;
        case A11Y_LABEL: {
            Str label = STR_INIT;
            for (size_t i = 0; i < n->nchildren; i++) inline_text(doc, &n->children[i], &label);
            if (!is_blank(str_view(&label))) join_squeezed(doc, line, str_view(&label), "", " ");
            str_free(&label);
            return;
        }
        default: break;
    }
    if (n->has_alt && n->alt.len > 0 && n->role != A11Y_TABLE) {
        join_squeezed(doc, line, str_view(&n->alt), "", "");
        return;
    }
    // (A caption is a line of its own under what it captions.)
    for (size_t i = 0; i < n->nchildren; i++)
        if (n->children[i].role != A11Y_CAPTION) inline_text(doc, &n->children[i], line);
}

void a11y_inline_text(const A11yDocument *doc, const A11yNode *node, Str *out) { inline_text(doc, node, out); }

static bool is_block_role(A11yRole r) {
    switch (r) {
        case A11Y_TEXT:
        case A11Y_LINK:
        case A11Y_LABEL:
        case A11Y_GROUP: return false;
        default: return true;
    }
}

// Whether a node holds blocks (it is then walked) rather than a line of text.
static bool holds_blocks(const A11yNode *n) {
    for (size_t i = 0; i < n->nchildren; i++) {
        const A11yNode *c = &n->children[i];
        if (c->role == A11Y_FORMULA || c->role == A11Y_FIGURE) continue;  // inline in a line of text
        if (is_block_role(c->role)) return true;
        if (c->role == A11Y_GROUP && holds_blocks(c)) return true;
    }
    return false;
}

// --- Read --------------------------------------------------------------------

typedef struct NodeRefs {
    const A11yNode **items;
    size_t len, cap;
} NodeRefs;

typedef struct Reader {
    const A11yDocument *doc;
    A11yLines *out;
} Reader;

// Emits a line (taking `text`).
static void emit(Reader *r, const A11yNode *n, int depth, Str *text) {
    A11yLine l;
    l.text = *text;
    *text = (Str)STR_INIT;
    l.depth = depth;
    l.page = n ? n->page : -1;
    l.line = n ? n->line : -1;
    array_push(r->out, l);
}

static void emit_cstr(Reader *r, const A11yNode *n, int depth, const char *text) {
    Str s = str_from_cstr(text);
    emit(r, n, depth, &s);
}

// The squeezed inline text of a node, appended to *out.
static void text_of(Reader *r, const A11yNode *n, Str *out) {
    Str line = STR_INIT;
    inline_text(r->doc, n, &line);
    squeeze_into(str_view(&line), out);
    str_free(&line);
}

// "prefix" + text_of(n).
static Str prefixed_text(Reader *r, const char *prefix, const A11yNode *n) {
    Str s = str_from_cstr(prefix);
    Str t = STR_INIT;
    text_of(r, n, &t);
    str_append(&s, str_view(&t));
    str_free(&t);
    return s;
}

static void collect_cells(const A11yNode *n, NodeRefs *cells) {
    for (size_t i = 0; i < n->nchildren; i++) {
        const A11yNode *c = &n->children[i];
        if (c->role == A11Y_CELL || c->role == A11Y_HEADER_CELL) array_push(cells, c);
        else if (c->role == A11Y_GROUP) collect_cells(c, cells);
    }
}

static void collect_rows(const A11yNode *n, NodeRefs *rows) {
    for (size_t i = 0; i < n->nchildren; i++) {
        const A11yNode *c = &n->children[i];
        if (c->role == A11Y_ROW) array_push(rows, c);
        else if (c->role == A11Y_GROUP) collect_rows(c, rows);
    }
}

static void walk(Reader *r, const A11yNode *n, int depth);

static void read_table(Reader *r, const A11yNode *n, int depth) {
    NodeRefs rows = {0};
    collect_rows(n, &rows);
    size_t cols = 0;
    NodeRefs *grid = (NodeRefs *)xcalloc(rows.len ? rows.len : 1, sizeof(NodeRefs));
    for (size_t i = 0; i < rows.len; i++) {
        collect_cells(rows.items[i], &grid[i]);
        if (grid[i].len > cols) cols = grid[i].len;
    }
    Str head = STR_INIT;
    str_appendf(&head, "Table: %zu%s%zu%s", rows.len, rows.len == 1 ? " row, " : " rows, ", cols, cols == 1 ? " column." : " columns.");
    if (n->summary.len > 0) {
        str_push(&head, ' ');
        squeeze_into(str_view(&n->summary), &head);
    }
    emit(r, n, depth, &head);
    for (size_t i = 0; i < n->nchildren; i++) {
        if (n->children[i].role != A11Y_CAPTION) continue;
        Str s = prefixed_text(r, "Caption: ", &n->children[i]);
        emit(r, &n->children[i], depth + 1, &s);
    }
    // The column headers: the first row, when every cell of it is one.
    StrList headers = STRLIST_INIT;
    size_t first = 0;
    bool all_headers = rows.len > 0 && grid[0].len > 0;
    for (size_t c = 0; all_headers && c < grid[0].len; c++) all_headers = grid[0].items[c]->role == A11Y_HEADER_CELL;
    if (all_headers) {
        Str line = str_from_cstr("Columns: ");
        for (size_t c = 0; c < grid[0].len; c++) {
            Str t = STR_INIT;
            text_of(r, grid[0].items[c], &t);
            strlist_push(&headers, str_view(&t));
            if (c) str_append_cstr(&line, ", ");
            if (t.len == 0) str_append_cstr(&line, "(empty)");
            else str_append(&line, str_view(&t));
            str_free(&t);
        }
        emit(r, rows.items[0], depth + 1, &line);
        first = 1;
    }
    for (size_t row = first; row < rows.len; ++row) {
        Str line = STR_INIT;
        str_appendf(&line, "Row %zu: ", row - first + 1);
        for (size_t c = 0; c < grid[row].len; ++c) {
            Str cell = STR_INIT;
            text_of(r, grid[row].items[c], &cell);
            if (cell.len == 0) str_set(&cell, SV_LIT("(empty)"));
            if (c) str_append_cstr(&line, "; ");
            if (c < headers.len && headers.items[c].len > 0) {
                str_append(&line, str_view(&headers.items[c]));
                str_append_cstr(&line, ": ");
            }
            str_append(&line, str_view(&cell));
            str_free(&cell);
        }
        emit(r, rows.items[row], depth + 1, &line);
    }
    strlist_free(&headers);
    for (size_t i = 0; i < rows.len; i++) array_free(&grid[i]);
    free(grid);
    array_free(&rows);
}

static int count_items(const A11yNode *n) {
    int count = 0;
    for (size_t i = 0; i < n->nchildren; i++) {
        if (n->children[i].role == A11Y_LIST_ITEM) ++count;
        else if (n->children[i].role == A11Y_GROUP) count += count_items(&n->children[i]);
    }
    return count;
}

static void read_item(Reader *r, const A11yNode *n, int depth);

static void read_items(Reader *r, const A11yNode *n, int depth) {
    for (size_t i = 0; i < n->nchildren; i++) {
        const A11yNode *c = &n->children[i];
        if (c->role == A11Y_GROUP) read_items(r, c, depth);
        else if (c->role == A11Y_LIST_ITEM) read_item(r, c, depth);
        else walk(r, c, depth);
    }
}

static void read_list(Reader *r, const A11yNode *n, int depth) {
    const int count = count_items(n);
    Str s = STR_INIT;
    str_appendf(&s, "List of %d%s", count, count == 1 ? " item" : " items");
    emit(r, n, depth, &s);
    read_items(r, n, depth + 1);
}

// An item's label and the text straight in it on one line, then the
// blocks it holds (a list inside it, a paragraph). `skip_labels`: leave
// out the node's own Label children (the item's label, read first).
static void item_parts(Reader *r, const A11yNode *n, bool skip_labels, Str *line, NodeRefs *blocks) {
    for (size_t i = 0; i < n->nchildren; i++) {
        const A11yNode *c = &n->children[i];
        if (skip_labels && c->role == A11Y_LABEL) continue;
        if (c->role == A11Y_GROUP) {
            item_parts(r, c, false, line, blocks);
        } else if (c->role == A11Y_PARAGRAPH && blocks->len == 0 && is_blank(str_view(line))) {
            inline_text(r->doc, c, line);  // (an item whose text is a paragraph)
        } else if (is_block_role(c->role) && c->role != A11Y_FORMULA && c->role != A11Y_FIGURE) {
            array_push(blocks, c);
        } else {
            inline_text(r->doc, c, line);
        }
    }
}

static void read_item(Reader *r, const A11yNode *n, int depth) {
    Str line = STR_INIT;
    NodeRefs blocks = {0};
    Str label = STR_INIT;
    for (size_t i = 0; i < n->nchildren; i++)
        if (n->children[i].role == A11Y_LABEL) inline_text(r->doc, &n->children[i], &label);
    item_parts(r, n, true, &line, &blocks);
    Str s = STR_INIT;
    squeeze_into(str_view(&label), &s);
    if (s.len == 0) str_push(&s, '-');
    str_push(&s, ' ');
    // (the squeezed line, its own "none at the start")
    Str sl = squeeze(str_view(&line));
    str_append(&s, str_view(&sl));
    str_free(&sl);
    emit(r, n, depth, &s);
    for (size_t i = 0; i < blocks.len; i++) walk(r, blocks.items[i], depth + 1);
    array_free(&blocks);
    str_free(&line);
    str_free(&label);
}

static void walk_caption_children(Reader *r, const A11yNode *n, int depth) {
    for (size_t i = 0; i < n->nchildren; i++)
        if (n->children[i].role == A11Y_CAPTION) walk(r, &n->children[i], depth);
}

static void walk(Reader *r, const A11yNode *n, int depth) {
    switch (n->role) {
        case A11Y_TEXT:
        case A11Y_LINK:
        case A11Y_LABEL: {
            Str t = STR_INIT;
            text_of(r, n, &t);
            if (t.len > 0) emit(r, n, depth, &t);
            str_free(&t);
            return;
        }
        case A11Y_TITLE: {
            Str s = prefixed_text(r, "Title: ", n);
            emit(r, n, depth, &s);
            return;
        }
        case A11Y_HEADING: {
            Str s = STR_INIT;
            str_appendf(&s, "Heading level %d: ", n->level > 1 ? n->level : 1);
            text_of(r, n, &s);
            emit(r, n, depth, &s);
            return;
        }
        case A11Y_FIGURE:
            if (n->decorative) return;
            if (n->has_alt && n->alt.len > 0) {
                Str s = str_from_cstr("Figure: ");
                squeeze_into(str_view(&n->alt), &s);
                emit(r, n, depth, &s);
            } else {
                emit_cstr(r, n, depth, "Figure with no description.");
            }
            walk_caption_children(r, n, depth + 1);
            return;
        case A11Y_FORMULA: {
            Str t = STR_INIT;
            text_of(r, n, &t);
            if (t.len == 0) {
                emit_cstr(r, n, depth, "Formula with no description.");
            } else {
                Str s = str_from_cstr("Formula: ");
                str_append(&s, str_view(&t));
                emit(r, n, depth, &s);
            }
            str_free(&t);
            walk_caption_children(r, n, depth + 1);
            return;
        }
        case A11Y_CAPTION: {
            Str s = prefixed_text(r, "Caption: ", n);
            emit(r, n, depth, &s);
            return;
        }
        case A11Y_TABLE: read_table(r, n, depth); return;
        case A11Y_LIST: read_list(r, n, depth); return;
        case A11Y_LIST_ITEM: read_item(r, n, depth); return;
        case A11Y_CODE: {
            // Code is read as written: line by line.
            Str text = STR_INIT;
            for (size_t i = 0; i < n->nchildren; i++) {
                if (n->children[i].role != A11Y_TEXT) continue;
                str_append(&text, str_view(&n->children[i].text));
                if (!r->doc->spaced) str_push(&text, '\n');
            }
            emit_cstr(r, n, depth, "Code:");
            const StrView t = str_view(&text);
            size_t at = 0;
            while (at <= t.len) {
                size_t nl = sv_find_char(t, '\n', at);
                if (nl == SV_NPOS) nl = t.len;
                const StrView l = sv_sub(t, at, nl - at);
                if (!(nl == t.len && is_blank(l))) {
                    Str s = str_from(l);
                    emit(r, n, depth + 1, &s);
                }
                at = nl + 1;
            }
            str_free(&text);
            for (size_t i = 0; i < n->nchildren; i++)
                if (n->children[i].role != A11Y_TEXT) walk(r, &n->children[i], depth + 1);
            return;
        }
        default: break;
    }
    // A container. One that holds only a line of text reads as that
    // line; otherwise its own text first, then its blocks.
    const char *lead = n->role == A11Y_QUOTE ? "Quote: " : n->role == A11Y_NOTE ? "Note: " : "";
    if (!holds_blocks(n)) {
        Str t = STR_INIT;
        text_of(r, n, &t);
        if (t.len > 0) {
            Str s = str_from_cstr(lead);
            str_append(&s, str_view(&t));
            emit(r, n, depth, &s);
        }
        str_free(&t);
        return;
    }
    int inner = depth;
    if (n->role == A11Y_QUOTE || n->role == A11Y_NOTE) {
        emit_cstr(r, n, depth, n->role == A11Y_QUOTE ? "Quote:" : "Note:");
        inner = depth + 1;
    }
    // Runs of inline children between the blocks read as lines of their own.
    Str run = STR_INIT;
    const A11yNode *run_first = NULL;
    for (size_t i = 0; i <= n->nchildren; i++) {
        const A11yNode *c = i < n->nchildren ? &n->children[i] : NULL;
        if (!c || is_block_role(c->role) || (c->role == A11Y_GROUP && holds_blocks(c))) {
            // flush
            Str t = squeeze(str_view(&run));
            if (t.len > 0 && run_first) emit(r, run_first, inner, &t);
            str_free(&t);
            str_clear(&run);
            run_first = NULL;
            if (c) walk(r, c, inner);
        } else {
            if (!run_first) run_first = c;
            inline_text(r->doc, c, &run);
        }
    }
    str_free(&run);
}

void a11y_read(const A11yDocument *doc, A11yLines *out) {
    Reader r = {doc, out};
    if (doc->title.len == 0) {
        emit_cstr(&r, NULL, 0, "Document with no title.");
    } else {
        Str s = str_from_cstr("Document: ");
        squeeze_into(str_view(&doc->title), &s);
        emit(&r, NULL, 0, &s);
    }
    if (doc->lang.len > 0) {
        Str s = str_from_cstr("Language: ");
        str_append(&s, str_view(&doc->lang));
        emit(&r, NULL, 0, &s);
    }
    if (!doc->tagged) emit_cstr(&r, NULL, 0, "No structure to read: the text follows in page order.");
    for (size_t i = 0; i < doc->root.nchildren; i++) walk(&r, &doc->root.children[i], 0);
}

// --- Outline -----------------------------------------------------------------

// ` key="cut squeezed value"`.
static void append_cut_attr(Str *s, const char *key, StrView value, int cols) {
    str_append_cstr(s, key);
    Str sq = squeeze(value);
    cut_into(str_view(&sq), cols, s);
    str_free(&sq);
    str_push(s, '"');
}

static void outline_walk(const A11yNode *n, int depth, int cols, A11yLines *out) {
    A11yLine l;
    l.text = (Str)STR_INIT;
    l.depth = depth;
    l.page = n->page;
    l.line = n->line;
    if (n->role == A11Y_TEXT) {
        Str t = squeeze(str_view(&n->text));
        if (t.len == 0) {
            str_free(&t);
            return;
        }
        str_push(&l.text, '"');
        cut_into(str_view(&t), cols, &l.text);
        str_push(&l.text, '"');
        str_free(&t);
        array_push(out, l);
        return;
    }
    str_append_cstr(&l.text, a11y_role_name(n->role));
    if (n->role == A11Y_HEADING) str_appendf(&l.text, " %d", n->level);
    if (n->tag.len > 0 && !sv_eq(str_view(&n->tag), str_view(&l.text))) {
        str_append_cstr(&l.text, " <");
        str_append(&l.text, str_view(&n->tag));
        str_push(&l.text, '>');
    }
    if (n->decorative) str_append_cstr(&l.text, " (decorative)");
    else if (n->has_alt) append_cut_attr(&l.text, " alt=\"", str_view(&n->alt), cols);
    if (n->summary.len > 0) append_cut_attr(&l.text, " summary=\"", str_view(&n->summary), cols);
    if (n->scope.len > 0) {
        str_append_cstr(&l.text, " scope=");
        str_append(&l.text, str_view(&n->scope));
    }
    if (n->lang.len > 0) {
        str_append_cstr(&l.text, " lang=");
        str_append(&l.text, str_view(&n->lang));
    }
    array_push(out, l);
    for (size_t i = 0; i < n->nchildren; i++) outline_walk(&n->children[i], depth + 1, cols, out);
}

void a11y_outline(const A11yDocument *doc, int text_cols, A11yLines *out) {
    A11yLine head;
    head.text = str_from_cstr("Document");
    head.depth = 0;
    head.page = -1;
    head.line = -1;
    if (doc->title.len > 0) append_cut_attr(&head.text, " title=\"", str_view(&doc->title), text_cols);
    if (doc->lang.len > 0) {
        str_append_cstr(&head.text, " lang=");
        str_append(&head.text, str_view(&doc->lang));
    }
    if (!doc->tagged) str_append_cstr(&head.text, " (no structure)");
    array_push(out, head);
    for (size_t i = 0; i < doc->root.nchildren; i++) outline_walk(&doc->root.children[i], 1, text_cols, out);
}

// --- Check -------------------------------------------------------------------

typedef struct Checker {
    const A11yDocument *doc;
    A11yIssues *out;
    int last_heading;
    int headings;
    int blocks;
    int formulas_without_alt;
    size_t first_formula;  // index into `out` of the note about them
} Checker;

// Adds an issue (taking `message`).
static void add(Checker *c, A11ySeverity s, const char *code, Str *message, const A11yNode *n) {
    A11yIssue i;
    i.severity = s;
    i.code = code;
    i.message = *message;
    *message = (Str)STR_INIT;
    i.page = n ? n->page : -1;
    i.line = n ? n->line : -1;
    array_push(c->out, i);
}

static void add_cstr(Checker *c, A11ySeverity s, const char *code, const char *message, const A11yNode *n) {
    Str m = str_from_cstr(message);
    add(c, s, code, &m, n);
}

static bool has_role(const A11yNode *n, A11yRole r) {
    if (n->role == r) return true;
    for (size_t i = 0; i < n->nchildren; i++)
        if (has_role(&n->children[i], r)) return true;
    return false;
}

static bool inline_blank(const A11yDocument *doc, const A11yNode *n) {
    Str t = STR_INIT;
    inline_text(doc, n, &t);
    const bool blank = is_blank(str_view(&t));
    str_free(&t);
    return blank;
}

static void check_walk(Checker *c, const A11yNode *n) {
    if (is_block_role(n->role)) ++c->blocks;
    switch (n->role) {
        case A11Y_FIGURE:
            if (!n->decorative && (!n->has_alt || is_blank(str_view(&n->alt))))
                add_cstr(c, A11Y_ERROR, "figure-alt", "Figure has no alternative text: a reader who cannot see it is told nothing about it", n);
            break;
        case A11Y_FORMULA:
            // (One note for the document, at the first: a paper has dozens.)
            if (!n->has_alt || is_blank(str_view(&n->alt))) {
                if (c->formulas_without_alt++ == 0) c->first_formula = c->out->len;
                if (c->formulas_without_alt == 1)
                    add_cstr(c, A11Y_INFO, "formula-alt", "Formula has no alternative text: it is read from its symbols or its source", n);
            }
            break;
        case A11Y_TABLE: {
            if (!has_role(n, A11Y_HEADER_CELL))
                add_cstr(c, A11Y_WARNING, "table-header", "Table has no header cells: its values are read without what they are values of", n);
            bool caption = false;
            for (size_t i = 0; i < n->nchildren; i++) caption = caption || n->children[i].role == A11Y_CAPTION;
            if (n->summary.len == 0 && !caption)
                add_cstr(c, A11Y_INFO, "table-summary", "Table has neither a caption nor a description of what it shows", n);
            break;
        }
        case A11Y_HEADING: {
            ++c->headings;
            if (inline_blank(c->doc, n)) add_cstr(c, A11Y_WARNING, "heading-empty", "Heading has no text", n);
            if (c->last_heading > 0 && n->level > c->last_heading + 1) {
                Str m = STR_INIT;
                str_appendf(&m, "Heading level %d follows level %d: a level is skipped", n->level, c->last_heading);
                add(c, A11Y_WARNING, "heading-skip", &m, n);
            }
            c->last_heading = n->level;
            break;
        }
        case A11Y_LINK:
            if (inline_blank(c->doc, n)) add_cstr(c, A11Y_WARNING, "link-text", "Link has no text to be read as", n);
            break;
        default: break;
    }
    for (size_t i = 0; i < n->nchildren; i++) check_walk(c, &n->children[i]);
}

void a11y_check(const A11yDocument *doc, A11yIssues *out) {
    // (Indices below are into this call's own issues.)
    A11yIssues mine = {0};
    Checker c = {doc, &mine, 0, 0, 0, 0, 0};
    if (!doc->tagged)
        add_cstr(&c, A11Y_ERROR, "doc-untagged",
                 "The document has no structure (it is not tagged): a screen reader gets only its text, in page order", NULL);
    if (is_blank(str_view(&doc->title))) add_cstr(&c, A11Y_WARNING, "doc-title", "The document has no title", NULL);
    if (is_blank(str_view(&doc->lang)))
        add_cstr(&c, A11Y_WARNING, "doc-lang", "The document does not say what language it is in: a screen reader has to guess its voice",
                 NULL);
    for (size_t i = 0; i < doc->root.nchildren; i++) check_walk(&c, &doc->root.children[i]);
    if (c.formulas_without_alt > 1) {
        Str *m = &mine.items[c.first_formula].message;
        str_clear(m);
        str_appendf(m, "%d formulas have no alternative text: they are read from their symbols or their source (the first is here)",
                    c.formulas_without_alt);
    }
    if (doc->tagged && c.headings == 0 && c.blocks > 12)
        add_cstr(&c, A11Y_INFO, "doc-headings", "The document has no headings to move through it by", NULL);
    for (size_t i = 0; i < mine.len; i++) array_push(out, mine.items[i]);
    array_free(&mine);
}

// --- Names and the report ----------------------------------------------------

const char *a11y_role_name(A11yRole role) {
    switch (role) {
        case A11Y_DOCUMENT: return "Document";
        case A11Y_SECTION: return "Section";
        case A11Y_TITLE: return "Title";
        case A11Y_HEADING: return "Heading";
        case A11Y_PARAGRAPH: return "Paragraph";
        case A11Y_TEXT: return "Text";
        case A11Y_LIST: return "List";
        case A11Y_LIST_ITEM: return "ListItem";
        case A11Y_LABEL: return "Label";
        case A11Y_TABLE: return "Table";
        case A11Y_ROW: return "Row";
        case A11Y_HEADER_CELL: return "HeaderCell";
        case A11Y_CELL: return "Cell";
        case A11Y_FIGURE: return "Figure";
        case A11Y_FORMULA: return "Formula";
        case A11Y_CAPTION: return "Caption";
        case A11Y_CODE: return "Code";
        case A11Y_QUOTE: return "Quote";
        case A11Y_NOTE: return "Note";
        case A11Y_LINK: return "Link";
        case A11Y_GROUP: return "Group";
    }
    return "Group";
}

const char *a11y_severity_name(A11ySeverity s) {
    switch (s) {
        case A11Y_ERROR: return "error";
        case A11Y_WARNING: return "warning";
        case A11Y_INFO: return "info";
    }
    return "info";
}

void a11y_report(const A11yDocument *doc, StrView what, Str *out) {
    if (sv_eq_cstr(what, "check")) {
        A11yIssues issues = {0};
        a11y_check(doc, &issues);
        for (size_t k = 0; k < issues.len; k++) {
            const A11yIssue *i = &issues.items[k];
            str_append_cstr(out, a11y_severity_name(i->severity));
            str_append_cstr(out, ": ");
            str_append(out, str_view(&i->message));
            if (i->page >= 0) str_appendf(out, " (page %lld)", (long long)i->page + 1);
            if (i->line >= 0) str_appendf(out, " (line %lld)", (long long)i->line + 1);
            str_appendf(out, " [%s]\n", i->code);
        }
        if (issues.len == 0) str_append_cstr(out, "No accessibility problems found.\n");
        a11y_issues_free(&issues);
        return;
    }
    A11yLines lines = {0};
    if (sv_eq_cstr(what, "tree")) a11y_outline(doc, 60, &lines);
    else a11y_read(doc, &lines);
    for (size_t k = 0; k < lines.len; k++) {
        for (int s = 0; s < lines.items[k].depth * 2; s++) str_push(out, ' ');
        str_append(out, str_view(&lines.items[k].text));
        str_push(out, '\n');
    }
    a11y_lines_free(&lines);
}
