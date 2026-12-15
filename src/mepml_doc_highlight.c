// mepml: editor highlighting (the spans the editor draws from), the element
// tree as JSON, citation labels and colour names. Part of mepml_doc.h's
// implementation (see mepml_doc_internal.h for how it is split).

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/str.h"
#include "mepml_doc.h"
#include "mepml_doc_internal.h"

// ---------------------------------------------------------------------------
// Small helpers.

// std::string::substr: past the end is out of range (HEAD threw; this aborts
// the same way), a count past the end is clamped.
static StrView substr_sv(StrView s, size_t pos, size_t n) {
    if (pos > s.len) abort();
    if (n > s.len - pos) n = s.len - pos;
    return sv_make(s.ptr + pos, n);
}

// A find's result as an int: npos is -1 (what the C++'s static_cast gave).
static int find_int(size_t at) { return at == SV_NPOS ? -1 : (int)at; }

// ---------------------------------------------------------------------------
// Highlight

static uint32_t flag_for(MepmlInlineKind k) {
    switch (k) {
        case MEPML_INLINE_BOLD: return MEPML_STYLE_BOLD;
        case MEPML_INLINE_ITALIC: return MEPML_STYLE_ITALIC;
        case MEPML_INLINE_UNDERLINE: return MEPML_STYLE_UNDERLINE;
        case MEPML_INLINE_SUPERSCRIPT: return MEPML_STYLE_SUPER;
        case MEPML_INLINE_SUBSCRIPT: return MEPML_STYLE_SUB;
        case MEPML_INLINE_SMALL: return MEPML_STYLE_SMALL;
        case MEPML_INLINE_BIG: return MEPML_STYLE_BIG;
        case MEPML_INLINE_MONO: return MEPML_STYLE_MONO;
        case MEPML_INLINE_HIGHLIGHT: return MEPML_STYLE_HIGHLIGHT;
        case MEPML_INLINE_STRIKE: return MEPML_STYLE_STRIKE;
        case MEPML_INLINE_INSERT: return MEPML_STYLE_INSERT;
        case MEPML_INLINE_DELETE: return MEPML_STYLE_DELETE;
        case MEPML_INLINE_VERBATIM:
        case MEPML_INLINE_RAW: return MEPML_STYLE_VERBATIM;
        case MEPML_INLINE_LINK: return MEPML_STYLE_LINK;
        case MEPML_INLINE_MATH: return MEPML_STYLE_MATH;
        case MEPML_INLINE_COMMENT: return MEPML_STYLE_COMMENT;
        case MEPML_INLINE_FOOTNOTE: return MEPML_STYLE_FOOTNOTE;
        case MEPML_INLINE_CITE:
        case MEPML_INLINE_CITEP: return MEPML_STYLE_CITE;
        default: return 0;
    }
}

static const char *const kSuperDigits[] = {"⁰", "¹", "²", "³", "⁴", "⁵", "⁶", "⁷", "⁸", "⁹"};
// (HEAD indexed the table with any character of the number, a '-' too --
// out of bounds for a negative one, which the parser never numbers; that
// character is skipped here.)
static void super_number(int n, Str *out) {
    char d[16];
    snprintf(d, sizeof d, "%d", n);
    for (const char *c = d; *c; ++c)
        if (*c >= '0' && *c <= '9') str_append_cstr(out, kSuperDigits[*c - '0']);
}

// The element an inline is (docs/mepml-spec/structure.md §2).
void mepml_element_for_inline(const MepmlInline *x, MepmlElement *out) {
    const StrView arg = str_view(&x->arg);
    switch (x->kind) {
        case MEPML_INLINE_TEXT: mepml_element_make(out, SV_LIT("text")); return;
        case MEPML_INLINE_BOLD: mepml_element_make(out, SV_LIT("bold")); return;
        case MEPML_INLINE_ITALIC: mepml_element_make(out, SV_LIT("italic")); return;
        case MEPML_INLINE_UNDERLINE: mepml_element_make(out, SV_LIT("underline")); return;
        case MEPML_INLINE_SUPERSCRIPT: mepml_element_make(out, SV_LIT("superscript")); return;
        case MEPML_INLINE_SUBSCRIPT: mepml_element_make(out, SV_LIT("subscript")); return;
        case MEPML_INLINE_SMALL: mepml_element_make(out, SV_LIT("small")); return;
        case MEPML_INLINE_BIG: mepml_element_make(out, SV_LIT("big")); return;
        case MEPML_INLINE_MONO: mepml_element_make(out, SV_LIT("mono")); return;
        case MEPML_INLINE_HIGHLIGHT: mepml_element_make(out, SV_LIT("highlight")); return;
        case MEPML_INLINE_STRIKE: mepml_element_make(out, SV_LIT("strike")); return;
        case MEPML_INLINE_INSERT: mepml_element_make(out, SV_LIT("insert")); return;
        case MEPML_INLINE_DELETE: mepml_element_make(out, SV_LIT("delete")); return;
        case MEPML_INLINE_VERBATIM: mepml_element_make(out, SV_LIT("verbatim")); return;
        case MEPML_INLINE_LINK: mepml_element_make(out, SV_LIT("link")); return;
        case MEPML_INLINE_FONT: mepml_element_make_attr(out, SV_LIT("font"), SV_LIT("family"), arg); return;
        case MEPML_INLINE_FONT_SIZE: mepml_element_make_attr(out, SV_LIT("font-size"), SV_LIT("pt"), arg); return;
        case MEPML_INLINE_COLOR: mepml_element_make_attr(out, SV_LIT("color"), SV_LIT("value"), arg); return;
        case MEPML_INLINE_CLASS: mepml_element_make_attr(out, SV_LIT("span"), SV_LIT("class"), arg); return;
        case MEPML_INLINE_FOOTNOTE: mepml_element_make(out, SV_LIT("footnote")); return;
        case MEPML_INLINE_CITE: mepml_element_make(out, SV_LIT("cite")); return;
        case MEPML_INLINE_CITEP: mepml_element_make_attr(out, SV_LIT("cite"), SV_LIT("parenthetical"), SV_LIT("")); return;
        case MEPML_INLINE_MATH:
            if (sv_eq_cstr(arg, "display")) mepml_element_make_attr(out, SV_LIT("math"), SV_LIT("display"), SV_LIT(""));
            else mepml_element_make(out, SV_LIT("math"));
            return;
        case MEPML_INLINE_COMMENT: mepml_element_make(out, SV_LIT("comment")); return;
        case MEPML_INLINE_RAW: mepml_element_make_attr(out, SV_LIT("raw"), SV_LIT("formats"), arg); return;
        case MEPML_INLINE_COMMAND: mepml_element_make_attr(out, SV_LIT("command"), SV_LIT("name"), arg); return;
    }
    mepml_element_make(out, SV_LIT("text"));
}

// (From the block parser, mepml_doc_parse.c.)
// A `// KEYWORD:` comment's keyword, "" for any other line. Points into `line`.
static StrView callout_keyword(StrView line) {
    const StrView t = mepml__trim(line);
    const StrView none = sv_make("", 0);
    if (!sv_starts_with(t, SV_LIT("//")) || sv_starts_with(t, SV_LIT("//?"))) return none;
    size_t k = 2;
    while (k < t.len && t.ptr[k] == ' ') ++k;
    size_t w = k;
    while (w < t.len && mepml__is_upper(t.ptr[w])) ++w;
    if (w == k || w >= t.len || t.ptr[w] != ':') return none;
    const StrView kw = sv_make(t.ptr + k, w - k);
    size_t n = 0;
    const char *const *kws = mepml_callout_keywords(&n);
    for (size_t i = 0; i < n; i++)
        if (sv_eq_cstr(kw, kws[i])) return kw;
    return none;
}
static int slide_opener(StrView line) {
    const int i = mepml__indent(line);
    const char c = mepml__at(line, i);
    if ((c != '\\' && c != '@') || !mepml__starts_at(line, i + 1, "slide")) return -1;
    const char b = mepml__at(line, i + 6);
    if (b != '{' && (b != '(' || c != '\\')) return -1;
    return i + 7;
}
// `\definition(` (any box kind's name) at the start of a line: the column
// of its `(`; -1 for any other line. `\boxed(kind, ` opens a box of any
// kind: *body is then where its title starts, past the kind and its comma
// (just past the `(` for a kind with a command of its own).
static int box_opener(StrView line, int *body) {
    const int i = mepml__indent(line);
    if (mepml__at(line, i) != '\\') return -1;
    int j = i + 1;
    while (mepml__is_alpha(mepml__at(line, j))) ++j;
    if (mepml__at(line, j) != '(') return -1;
    const StrView name = mepml__sub(line, i + 1, j);
    if (sv_eq_cstr(name, "boxed")) {
        int k = j + 1;
        while (mepml__at(line, k) == ' ') ++k;
        int e = k;
        while (isalnum((unsigned char)mepml__at(line, e)) || mepml__at(line, e) == '-') ++e;
        const StrView named = mepml__sub(line, k, e);
        while (mepml__at(line, e) == ' ') ++e;
        // `\boxed(kind,` or `\boxed(kind)`: anything else is not a box.
        if (!mepml_is_box_kind_name(named) || (mepml__at(line, e) != ',' && mepml__at(line, e) != ')')) return -1;
        // (Past the comma and the blanks after it: the opener is all of
        // `\boxed(axiom, `.)
        if (mepml__at(line, e) == ',') {
            ++e;
            while (mepml__at(line, e) == ' ') ++e;
        }
        if (body) *body = e;
        return j;
    }
    if (!mepml_find_box_kind(name)) return -1;
    if (body) *body = j + 1;
    return j;
}

// A span as it is built: the strings are views of text that outlives it.
typedef struct Proto {
    int line, col_start, col_end;
    uint32_t style;
    bool markup;
    StrView replace;
    int heading_level;
    StrView color;
    StrView font;
    float font_size;
    StrView callout;
    StrView target;
    int path, source_path;
    int number;
    bool block_end;
} Proto;

// A span of the element at `n` (MepmlSpan's defaults otherwise).
static Proto proto_at(int n) {
    Proto s;
    memset(&s, 0, sizeof s);
    s.replace = s.color = s.font = s.callout = s.target = sv_make("", 0);
    s.path = s.source_path = n;
    return s;
}

typedef struct Emitter {
    const MepmlDocument *doc;
    const MepmlBlock *b;
    MepmlSpans *out;
    // The element tree as the spans see it: every span names its node.
    MepmlElementPaths *paths;
    int container;  // the slide or box (or the document) the current block is in
    int node;       // the current block's element
    // `part` of the element at `n` (a node of its own, under it). Asked
    // for every inline, so remembered rather than interned each time.
    IntMap memo;  // uint64 key -> int
} Emitter;

static void emit(Emitter *em, const Proto *p) {
    MepmlSpan s;
    mepml_span_init(&s);
    s.line = p->line;
    s.col_start = p->col_start;
    s.col_end = p->col_end;
    s.style = p->style;
    s.markup = p->markup;
    str_set(&s.replace, p->replace);
    s.heading_level = p->heading_level;
    str_set(&s.color, p->color);
    str_set(&s.font, p->font);
    s.font_size = p->font_size;
    str_set(&s.callout, p->callout);
    str_set(&s.target, p->target);
    s.path = p->path;
    s.source_path = p->source_path;
    s.number = p->number;
    s.block_end = p->block_end;
    array_push(em->out, s);
}

static int child(Emitter *em, int parent, const MepmlElement *e) { return mepml_element_paths_intern(em->paths, parent, e); }
static int child_named(Emitter *em, int parent, StrView name) {
    MepmlElement e;
    mepml_element_make(&e, name);
    const int id = child(em, parent, &e);
    mepml_element_free(&e);
    return id;
}
static int child_attr(Emitter *em, int parent, StrView name, StrView attr, StrView value) {
    MepmlElement e;
    mepml_element_make_attr(&e, name, attr, value);
    const int id = child(em, parent, &e);
    mepml_element_free(&e);
    return id;
}

static int part(Emitter *em, int n, const char *partname) {
    if (n < 0) return n;
    uint64_t h = 5381;
    for (const char *c = partname; *c; ++c) h = h * 33 + (unsigned char)*c;
    // (Bit 0 tells a part's key from an inline child's.)
    const uint64_t key = ((uint64_t)n << 32) | ((h & 0x7fffffffu) << 1) | 1u;
    const int *hit = (const int *)intmap_get(&em->memo, key);
    if (hit) return *hit;
    MepmlElement e;
    mepml_element_part(&em->paths->nodes.items[(size_t)n].element, sv_from_cstr(partname), &e);
    const int id = mepml_element_paths_intern(em->paths, n, &e);
    mepml_element_free(&e);
    *(int *)intmap_put(&em->memo, key, NULL) = id;
    return id;
}
// The element of an inline with no attributes, under `parent`.
static int inline_child(Emitter *em, int parent, const MepmlInline *x, bool plain) {
    MepmlElement e;
    if (!plain) {
        mepml_element_for_inline(x, &e);
        const int id = child(em, parent, &e);
        mepml_element_free(&e);
        return id;
    }
    const uint64_t key = ((uint64_t)(unsigned)parent << 32) | ((uint64_t)(unsigned)x->kind << 8);
    const int *hit = (const int *)intmap_get(&em->memo, key);
    if (hit) return *hit;
    mepml_element_for_inline(x, &e);
    const int id = child(em, parent, &e);
    mepml_element_free(&e);
    *(int *)intmap_put(&em->memo, key, NULL) = id;
    return id;
}
// A span that is `part` of `n` as rendered and its markup as source.
static Proto shown(Emitter *em, int n, const char *partname) {
    Proto s = proto_at(-1);
    s.path = part(em, n, partname);
    s.source_path = part(em, n, "markup");
    return s;
}

// One span per line crossed by [from, to) of the current block's text.
static void range(Emitter *em, int from, int to, const Proto *proto) {
    if (to <= from) return;
    const MepmlBlock *b = em->b;
    const MepmlPos p = mepml_block_offset_to_pos(b, from);
    const MepmlPos q = mepml_block_offset_to_pos(b, to);
    for (int line = p.line; line <= q.line; ++line) {
        Proto s = *proto;
        s.line = line;
        s.col_start = line == p.line ? p.col : 0;
        if (line == q.line) {
            s.col_end = q.col;
        } else {
            int idx = line - b->line_start;
            int line_len = ((size_t)(idx + 1) < b->line_offsets.len ? b->line_offsets.items[(size_t)(idx + 1)] - 1
                                                                    : (int)b->text.len) -
                           b->line_offsets.items[(size_t)idx];
            s.col_end = line_len;
        }
        if (s.col_end > s.col_start) emit(em, &s);
        // The replacement text belongs to the first piece only.
        if (proto->replace.len) break;
    }
}
static void line_span(Emitter *em, int line, int cb, int ce, const Proto *proto) {
    if (ce <= cb) return;
    Proto s = *proto;
    s.line = line;
    s.col_start = cb;
    s.col_end = ce;
    emit(em, &s);
}

static void node_span(Emitter *em, const MepmlInline *x, const Proto *base);
static void inlines(Emitter *em, const MepmlInlines *ins, const Proto *base) {
    for (size_t i = 0; i < ins->len; i++) node_span(em, &ins->items[i], base);
}

static void node_span(Emitter *em, const MepmlInline *x, const Proto *base) {
    Proto st = *base;
    st.style |= flag_for(x->kind);
    st.markup = false;
    st.replace = sv_make("", 0);
    const bool cite = x->kind == MEPML_INLINE_CITE || x->kind == MEPML_INLINE_CITEP;
    const bool known = cite && mepml_document_citation(em->doc, str_view(&x->text)) != NULL;
    if (cite) {
        MepmlElement e;
        mepml_element_for_inline(x, &e);
        if (!known) mepml_element_with(&e, SV_LIT("missing"), SV_LIT(""));
        st.path = st.source_path = child(em, base->path, &e);
        mepml_element_free(&e);
    } else if (x->kind != MEPML_INLINE_TEXT) {
        const bool plain = x->kind != MEPML_INLINE_FONT && x->kind != MEPML_INLINE_FONT_SIZE && x->kind != MEPML_INLINE_COLOR &&
                           x->kind != MEPML_INLINE_CLASS && x->kind != MEPML_INLINE_RAW && x->kind != MEPML_INLINE_COMMAND &&
                           x->kind != MEPML_INLINE_MATH;
        st.path = st.source_path = inline_child(em, base->path, x, plain);
    }
    if (x->kind == MEPML_INLINE_COLOR) st.color = str_view(&x->arg);
    if (x->kind == MEPML_INLINE_FONT) st.font = str_view(&x->arg);
    if (x->kind == MEPML_INLINE_FONT_SIZE) st.font_size = (float)atof(str_cstr(&x->arg));
    if (x->kind == MEPML_INLINE_LINK) st.target = str_view(&x->arg);
    Proto mk = st;
    mk.markup = true;
    // (A citation is its label, rendered or not: no markup of its own.)
    if (!cite) mk.path = mk.source_path = part(em, st.path, "markup");

    switch (x->kind) {
        case MEPML_INLINE_TEXT:
            if (x->inner_start > x->start) range(em, x->start, x->inner_start, &mk);  // escape backslash
            range(em, x->inner_start, x->inner_end, &st);
            return;
        case MEPML_INLINE_CITE:
        case MEPML_INLINE_CITEP: {
            Str label = STR_INIT;
            mk.target = str_view(&x->text);
            if (!known) mk.style |= MEPML_STYLE_ERROR;
            if (known) {
                mepml_cite_label(em->doc, str_view(&x->text), x->kind == MEPML_INLINE_CITEP, &label);
            } else {
                str_append_cstr(&label, "[?");
                str_append(&label, str_view(&x->text));
                str_push(&label, ']');
            }
            mk.replace = str_view(&label);
            range(em, x->start, x->end, &mk);
            str_free(&label);
            return;
        }
        case MEPML_INLINE_FOOTNOTE: {
            Str num = STR_INIT;
            super_number(x->number, &num);
            str_push(&num, '(');
            Proto open = mk;
            open.replace = str_view(&num);
            open.path = part(em, st.path, "label");
            range(em, x->start, x->inner_start, &open);
            inlines(em, &x->children, &st);
            Proto close = mk;
            close.replace = SV_LIT(")");
            close.path = open.path;
            range(em, x->inner_end, x->end, &close);
            str_free(&num);
            return;
        }
        case MEPML_INLINE_MATH:
        case MEPML_INLINE_VERBATIM:
        case MEPML_INLINE_COMMENT: {
            range(em, x->start, x->inner_start, &mk);
            range(em, x->inner_start, x->inner_end, &st);
            range(em, x->inner_end, x->end, &mk);
            return;
        }
        // `\raw(fmt, ` and `\name(` stay visible (they say what the text
        // is for), in the directive colour.
        case MEPML_INLINE_RAW:
        case MEPML_INLINE_COMMAND: {
            Proto d = *base;
            d.style |= MEPML_STYLE_DIRECTIVE;
            d.target = x->kind == MEPML_INLINE_COMMAND ? str_view(&x->arg) : sv_make("", 0);
            d.path = d.source_path = mk.path;
            range(em, x->start, x->inner_start, &d);
            if (x->kind == MEPML_INLINE_RAW) {
                range(em, x->inner_start, x->inner_end, &st);
            } else {
                Proto inner = *base;
                inner.path = inner.source_path = st.path;
                inlines(em, &x->children, &inner);
            }
            range(em, x->inner_end, x->end, &d);
            return;
        }
        default:
            range(em, x->start, x->inner_start, &mk);
            inlines(em, &x->children, &st);
            range(em, x->inner_end, x->end, &mk);
            return;
    }
}

// The byte length of line `line` of the current block (its index `idx`).
static int block_line_len(const MepmlBlock *b, int idx) {
    return ((size_t)(idx + 1) < b->line_offsets.len ? b->line_offsets.items[(size_t)(idx + 1)] - 1 : (int)b->text.len) -
           b->line_offsets.items[(size_t)idx];
}

// Whole lines of a block in one style.
static void lines_span(Emitter *em, int from, int to, const Proto *proto) {
    for (int line = from; line <= to; ++line) {
        const int len = block_line_len(em->b, line - em->b->line_start);
        line_span(em, line, 0, len, proto);
    }
}
static StrView line_text(const Emitter *em, int line) {
    const MepmlBlock *b = em->b;
    int idx = line - b->line_start;
    int from = b->line_offsets.items[(size_t)idx];
    int to = (size_t)(idx + 1) < b->line_offsets.len ? b->line_offsets.items[(size_t)(idx + 1)] - 1 : (int)b->text.len;
    return substr_sv(str_view(&b->text), (size_t)from, (size_t)(to - from));
}

// Where a directive line's `\` (or `@`) is, and its group's `(` (or
// `{`) after it; -1 for either that is missing.
static int sigil_at(StrView s) {
    const int i = mepml__indent(s);
    return mepml__at(s, i) == '@' || mepml__at(s, i) == '\\' ? i : -1;
}
static int opener_at(StrView s, int at) { return find_int(sv_find_any(s, "{(", (size_t)(at < 0 ? 0 : at))); }

static void trailing_comment(Emitter *em, int line, int col) {
    const StrView s = line_text(em, line);
    const size_t c = sv_find(s, SV_LIT("//"), (size_t)col);
    if (c == SV_NPOS) return;
    Proto cm = proto_at(-1);
    cm.style = MEPML_STYLE_COMMENT;
    const StrView kw = callout_keyword(sv_tail(s, c));
    if (kw.len) {
        cm.style |= MEPML_STYLE_CALLOUT;
        cm.callout = kw;
    }
    if (kw.len) {
        Str low = STR_INIT;
        mepml__lower(kw, &low);
        cm.path = cm.source_path = child_attr(em, em->node, SV_LIT("callout"), SV_LIT("kind"), str_view(&low));
        str_free(&low);
    } else {
        cm.path = cm.source_path = child_named(em, em->node, SV_LIT("comment"));
    }
    line_span(em, line, (int)c, (int)s.len, &cm);
}

// `\name(arg)` directive line: name+parentheses markup, arg styled.
static void directive(Emitter *em, int line, StrView target) {
    const StrView s = line_text(em, line);
    int at = sigil_at(s);
    int brace = opener_at(s, at);
    // (The whole `\name(arg)` line is the element's markup: what it
    // stands for -- a picture, a list of contents -- is drawn elsewhere.)
    Proto d = proto_at(part(em, em->node, "markup"));
    d.style = MEPML_STYLE_DIRECTIVE;
    d.target = target;
    if (at < 0) return;
    if (brace < 0) {
        line_span(em, line, at, (int)s.len, &d);
        return;
    }
    int g = mepml__read_group(s, brace, (int)s.len, false);
    if (g < 0) g = (int)s.len;
    line_span(em, line, at, g, &d);
    trailing_comment(em, line, g);
}
// A \caption(...) / \alttext(...) under a block, over one line or
// several: the `@name{` opener and closing `}` are markup (a caption's
// opener reads "Caption: " concealed), a caption's text is styled
// inline, an alt text's is the directive colour throughout.
static void attribute(Emitter *em, const MepmlBlock *blk, int first, int last, int close_col, bool caption) {
    const StrView s0 = line_text(em, first);
    const int at = sigil_at(s0);
    const int brace = opener_at(s0, at);
    if (at < 0 || brace < 0 || last < first || close_col < 0) return;
    const char *of = "code";
    if (mepml_is_figure(blk) || blk->result_images.len) of = "figure";
    else if (blk->kind == MEPML_BLOCK_TABLE) of = "table";
    else if (blk->kind == MEPML_BLOCK_MATH_BLOCK) of = "math";
    const int attr = caption ? child_attr(em, em->node, SV_LIT("caption"), SV_LIT("of"), sv_from_cstr(of))
                             : child_named(em, em->node, SV_LIT("alt-text"));
    Proto d = proto_at(part(em, attr, "markup"));
    d.style = MEPML_STYLE_DIRECTIVE;
    d.markup = true;
    d.replace = caption ? SV_LIT("Caption: ") : SV_LIT("");
    line_span(em, first, at, brace + 1, &d);
    if (caption) {
        Proto cap = proto_at(attr);
        cap.style = MEPML_STYLE_ITALIC;
        inlines(em, &blk->caption_inlines, &cap);
    } else {
        Proto a = proto_at(attr);
        a.style = MEPML_STYLE_DIRECTIVE;
        for (int line = first; line <= last; ++line) {
            const int from = line == first ? brace + 1 : 0;
            const int to = line == last ? close_col : (int)line_text(em, line).len;
            line_span(em, line, from, to, &a);
        }
    }
    Proto close = d;
    close.replace = sv_make("", 0);
    line_span(em, last, close_col, close_col + 1, &close);
    trailing_comment(em, last, close_col + 1);
}

static void table_spans(Emitter *em, const MepmlBlock *blk, int body_end) {
    for (int line = blk->line_start; line <= body_end; ++line) {
        const StrView s = line_text(em, line);
        Proto t = proto_at(part(em, em->node, "rule"));
        t.style = MEPML_STYLE_TABLE | MEPML_STYLE_TABLE_RULE;
        t.markup = true;
        if (line == blk->separator_line) {
            line_span(em, line, 0, (int)s.len, &t);
            continue;
        }
        // The pipes between (and around) the cells; one inside a cell --
        // a link's `[text|url]` -- is the cell's own text.
        MepmlIntPairs cells = {NULL, 0, 0};
        mepml_table_cells(s, &cells);
        for (size_t k = 0; k < cells.len; ++k) {
            if (k == 0 && cells.items[k].first > 0 && s.ptr[(size_t)(cells.items[k].first - 1)] == '|')
                line_span(em, line, cells.items[k].first - 1, cells.items[k].first, &t);
            if (cells.items[k].second < (int)s.len && s.ptr[(size_t)cells.items[k].second] == '|')
                line_span(em, line, cells.items[k].second, cells.items[k].second + 1, &t);
        }
        free(cells.items);
    }
    for (size_t row_idx = 0; row_idx < blk->rows.len; ++row_idx) {
        const MepmlTableRow *row = &blk->rows.items[row_idx];
        const bool header = (int)row_idx < blk->header_rows;
        const int cell_node = header ? child_attr(em, em->node, SV_LIT("table-cell"), SV_LIT("header"), SV_LIT(""))
                                     : child_named(em, em->node, SV_LIT("table-cell"));
        Proto cell = proto_at(cell_node);
        cell.style = MEPML_STYLE_TABLE;
        if (header) cell.style |= MEPML_STYLE_BOLD;
        for (size_t k = 0; k < row->len; ++k) {
            const MepmlTableCell *c = &row->items[k];
            if (!c->image.len) {
                inlines(em, &c->content, &cell);
                continue;
            }
            // A picture cell reads as one directive (the editor draws
            // the image over it), not as inline markup in a path.
            Proto d = proto_at(part(em, child_named(em, cell_node, SV_LIT("image")), "markup"));
            d.style = MEPML_STYLE_TABLE | MEPML_STYLE_DIRECTIVE;
            d.target = str_view(&c->image);
            range(em, c->start, c->end, &d);
        }
    }
}

static void code_spans(Emitter *em, const MepmlBlock *blk) {
    Proto m = proto_at(child_attr(em, em->node, SV_LIT("meta"), SV_LIT("key"), SV_LIT("option")));
    m.style = MEPML_STYLE_META;
    for (int line = blk->line_start; line < blk->code_line_start - 1; ++line) lines_span(em, line, line, &m);
    Proto fence = proto_at(part(em, em->node, "markup"));
    fence.style = MEPML_STYLE_CODE | MEPML_STYLE_DIRECTIVE;
    lines_span(em, blk->code_line_start - 1, blk->code_line_start - 1, &fence);
    Proto body = proto_at(em->node);
    body.style = MEPML_STYLE_CODE;
    if (blk->code_line_end >= blk->code_line_start) lines_span(em, blk->code_line_start, blk->code_line_end, &body);
    int close = blk->code_line_end + 1;
    if (close <= blk->line_end && close != blk->result_line_start) lines_span(em, close, close, &fence);
    if (blk->result_line_start >= 0) {
        // A block's results are a block of their own beside it.
        const int results = child_attr(em, em->container, SV_LIT("results"), SV_LIT("format"),
                                       blk->result_format.len ? str_view(&blk->result_format) : SV_LIT("text"));
        Proto r = proto_at(results);
        r.style = MEPML_STYLE_RESULT;
        Proto rm = r;
        rm.style |= MEPML_STYLE_COMMENT;
        rm.path = rm.source_path = part(em, results, "markup");
        lines_span(em, blk->result_line_start, blk->result_line_start, &rm);
        // Markdown results are the document's own blocks, styled as such.
        for (int line = blk->result_line_start + 1;
             line < blk->result_line_end && !sv_eq_cstr(str_view(&blk->result_format), "markdown"); ++line) {
            const StrView s = line_text(em, line);
            const size_t p = sv_find(s, SV_LIT("//"), 0);
            if (p == SV_NPOS) {
                lines_span(em, line, line, &r);
                continue;
            }
            int end = (int)p + 2;
            if (end < (int)s.len && s.ptr[(size_t)end] == ' ') ++end;
            Proto pm = rm;
            pm.style = r.style;
            pm.markup = true;
            line_span(em, line, 0, end, &pm);
            // A figure the block produced: the editor draws the image
            // on this row (MepmlSpan::target is its path).
            Proto content = r;
            Str img = STR_INIT;
            if (mepml_result_image_path(substr_sv(s, (size_t)end, SV_NPOS), &img, NULL)) {
                content.style |= MEPML_STYLE_DIRECTIVE;
                content.target = str_view(&img);
            }
            line_span(em, line, end, (int)s.len, &content);
            str_free(&img);
        }
        // (Markdown results end outside the block -- it owns only
        // their opening marker -- so that line's text is not at hand:
        // the marker itself is what there is to colour.)
        if (blk->result_line_end > blk->line_end) line_span(em, blk->result_line_end, 0, (int)strlen("// result_end"), &rm);
        else if (blk->result_line_end > blk->result_line_start) lines_span(em, blk->result_line_end, blk->result_line_end, &rm);
    }
}

static void block_spans(Emitter *em, const MepmlBlock *blk) {
    em->b = blk;
    const Proto none = proto_at(em->node);
    const StrView text = str_view(&blk->text);
    switch (blk->kind) {
        case MEPML_BLOCK_PARAGRAPH:
            inlines(em, &blk->inlines, &none);
            break;
        case MEPML_BLOCK_HEADING: {
            Proto h = proto_at(em->node);
            h.style = MEPML_STYLE_HEADING;
            h.heading_level = blk->level;
            Proto mk = h;
            mk.markup = true;
            mk.path = mk.source_path = part(em, em->node, "markup");
            int c = blk->level;
            while (c < (int)blk->text.len && (blk->text.ptr[(size_t)c] == ' ')) ++c;
            line_span(em, blk->line_start, 0, c, &mk);
            inlines(em, &blk->inlines, &h);
            break;
        }
        case MEPML_BLOCK_COMMENT: {
            Proto c = proto_at(em->node);
            c.style = MEPML_STYLE_COMMENT;
            lines_span(em, blk->line_start, blk->line_end, &c);
            break;
        }
        case MEPML_BLOCK_CALLOUT: {
            Proto c = proto_at(em->node);
            c.style = MEPML_STYLE_CALLOUT;
            c.callout = str_view(&blk->keyword);
            Str badge = STR_INIT;  // " NOTE "
            str_push(&badge, ' ');
            str_append(&badge, str_view(&blk->keyword));
            str_push(&badge, ' ');
            // "// NOTE:" badge on the first line, "//" on the rest.
            for (int line = blk->line_start; line <= blk->line_end; ++line) {
                const StrView s = line_text(em, line);
                int p = find_int(sv_find(s, SV_LIT("//"), 0));
                int end = p + 2;
                if (line == blk->line_start) end = find_int(sv_find_char(s, ':', (size_t)end)) + 1;
                while (end < (int)s.len && s.ptr[(size_t)end] == ' ') ++end;
                Proto mk = c;
                mk.markup = true;
                mk.source_path = part(em, em->node, "markup");
                mk.path = line == blk->line_start ? part(em, em->node, "label") : mk.source_path;
                mk.replace = line == blk->line_start ? str_view(&badge) : SV_LIT(" ");
                line_span(em, line, p, end, &mk);
            }
            inlines(em, &blk->inlines, &c);
            str_free(&badge);
            break;
        }
        case MEPML_BLOCK_META: {
            const StrView s = line_text(em, blk->line_start);
            Proto m = proto_at(em->node);
            m.style = MEPML_STYLE_META;
            line_span(em, blk->line_start, 0, (int)s.len, &m);
            break;
        }
        case MEPML_BLOCK_IMPORT:
            directive(em, blk->line_start, str_view(&blk->value));
            break;
        case MEPML_BLOCK_IMAGE:
        case MEPML_BLOCK_VIDEO:
        case MEPML_BLOCK_TABLE:
        case MEPML_BLOCK_MATH_BLOCK:
        case MEPML_BLOCK_SVG:
        case MEPML_BLOCK_HTML:
        case MEPML_BLOCK_CODE: {
            int body_end = blk->line_end;
            if (blk->caption_line >= 0 && blk->caption_line - 1 < body_end) body_end = blk->caption_line - 1;
            if (blk->alt_line >= 0 && blk->alt_line - 1 < body_end) body_end = blk->alt_line - 1;
            if (blk->kind == MEPML_BLOCK_TABLE && blk->rows_end >= 0 && blk->rows_end < body_end) body_end = blk->rows_end;
            if (blk->kind == MEPML_BLOCK_IMAGE || blk->kind == MEPML_BLOCK_VIDEO) {
                directive(em, blk->line_start, str_view(&blk->value));
            } else if (blk->kind == MEPML_BLOCK_MATH_BLOCK) {
                Proto m = proto_at(em->node);
                m.style = MEPML_STYLE_MATH;
                lines_span(em, blk->line_start, body_end, &m);
            } else if (blk->kind == MEPML_BLOCK_TABLE) {
                table_spans(em, blk, body_end);
            } else if (blk->kind == MEPML_BLOCK_SVG || blk->kind == MEPML_BLOCK_HTML) {
                // The markup is literal text (its look the element's), drawn
                // rendered by an editor wherever it does not show the source.
                Proto m = proto_at(em->node);
                m.style = MEPML_STYLE_CODE;
                lines_span(em, blk->code_line_start, blk->code_line_end, &m);
            } else {
                code_spans(em, blk);
            }
            if (blk->caption_line >= 0) attribute(em, blk, blk->caption_line, blk->caption_line_end, blk->caption_close_col, true);
            if (blk->alt_line >= 0) attribute(em, blk, blk->alt_line, blk->alt_line_end, blk->alt_close_col, false);
            break;
        }
        case MEPML_BLOCK_CITATION: {
            Proto d = proto_at(em->node);
            d.style = MEPML_STYLE_DIRECTIVE;
            d.target = str_view(&blk->value);
            lines_span(em, blk->line_start, blk->line_end, &d);
            break;
        }
        case MEPML_BLOCK_LIST: {
            for (size_t i = 0; i < blk->items.len; i++) {
                const MepmlListItem *it = &blk->items.items[i];
                (void)line_text(em, it->line);  // (as HEAD: its line must be in the block)
                int off = blk->line_offsets.items[(size_t)(it->line - blk->line_start)];
                MepmlElement item;
                mepml_element_make(&item, SV_LIT("list-item"));
                if (it->ordered) mepml_element_with(&item, SV_LIT("ordered"), SV_LIT(""));
                if (it->checkbox >= 0) mepml_element_with(&item, SV_LIT("checked"), it->checkbox ? SV_LIT("true") : SV_LIT("false"));
                const int item_node = child(em, em->node, &item);
                mepml_element_free(&item);
                Proto mk = proto_at(part(em, item_node, "marker"));
                mk.style = MEPML_STYLE_LIST_MARKER;
                mk.markup = true;
                int mend = it->content_start - off;
                const char *marker = "";
                if (it->checkbox >= 0) marker = it->checkbox ? "✓ " : "□ ";
                else if (!it->ordered) marker = "• ";
                if (*marker) {
                    Str rep = STR_INIT;
                    for (int k = 0; k < it->indent; k++) str_push(&rep, ' ');
                    str_append_cstr(&rep, marker);
                    mk.replace = str_view(&rep);
                    line_span(em, it->line, 0, mend, &mk);
                    str_free(&rep);
                } else {
                    Proto om = mk;
                    om.markup = false;
                    line_span(em, it->line, it->indent, mend, &om);
                }
                Proto content = proto_at(item_node);
                if (it->checkbox == 1) content.style |= MEPML_STYLE_STRIKE;
                inlines(em, &it->content, &content);
            }
            break;
        }
        case MEPML_BLOCK_RULE: {
            Proto r = proto_at(em->node);
            r.style = MEPML_STYLE_RULE;
            r.markup = true;
            lines_span(em, blk->line_start, blk->line_end, &r);
            break;
        }
        case MEPML_BLOCK_BIBLIOGRAPHY:
        case MEPML_BLOCK_TABLE_OF_CONTENTS:
            directive(em, blk->line_start, SV_LIT(""));
            break;
        case MEPML_BLOCK_ABSTRACT: {
            // `\abstract(` reads as the section's label -- on a line of
            // its own, or run in before the text that follows it -- and
            // the closing `)` goes away.
            Proto mk = shown(em, em->node, "label");
            mk.style = MEPML_STYLE_DIRECTIVE | MEPML_STYLE_ABSTRACT;
            mk.markup = true;
            const StrView s = line_text(em, blk->line_start);
            int at = sigil_at(s);
            int open = opener_at(s, at);
            if (at < 0 || open < 0) break;
            bool alone = mepml__trim(substr_sv(s, (size_t)open + 1, SV_NPOS)).len == 0;
            mk.replace = alone ? SV_LIT("Abstract") : SV_LIT("Abstract. ");
            line_span(em, blk->line_start, at, open + 1, &mk);
            inlines(em, &blk->inlines, &none);
            int g = mepml__read_group(text, blk->line_offsets.items[0] + open, (int)blk->text.len, false);
            if (g > 0) {
                Proto close = mk;
                close.replace = sv_make("", 0);
                close.path = close.source_path;
                range(em, g - 1, g, &close);
                MepmlPos p = mepml_block_offset_to_pos(blk, g);
                trailing_comment(em, p.line, p.col);
            }
            break;
        }
        case MEPML_BLOCK_DEFINE:
        case MEPML_BLOCK_RAW:
        case MEPML_BLOCK_COMMAND: {
            // `\name(` (a \define's up to its template, a \raw's up to its
            // text) and the closing `)` in the directive colour; a
            // template is code, a \raw's text verbatim, a call's
            // arguments prose.
            const StrView s = line_text(em, blk->line_start);
            const int at = mepml__indent(s);
            const int open = find_int(sv_find_char(s, '(', (size_t)at));
            const int g = open < 0 ? -1 : mepml__read_group(text, open, (int)blk->text.len, false);
            Proto d = proto_at(part(em, em->node, "markup"));
            d.style = MEPML_STYLE_DIRECTIVE;
            d.target = str_view(&blk->keyword);
            int body = open + 1;
            if (blk->kind != MEPML_BLOCK_COMMAND && open >= 0) {
                MepmlInts c = {NULL, 0, 0};
                mepml__arg_commas(text, open + 1, g < 0 ? (int)blk->text.len : g - 1, 1, &c);
                if (c.len) body = c.items[0] + 1;
                free(c.items);
            }
            range(em, at, at > body ? at : body, &d);
            if (blk->kind == MEPML_BLOCK_DEFINE) {
                Proto c = proto_at(em->node);
                c.style = MEPML_STYLE_CODE;
                const int to = g < 0 ? (int)blk->text.len : g - 1;
                range(em, body, to, &c);
            } else if (blk->kind == MEPML_BLOCK_RAW) {
                Proto v = proto_at(em->node);
                v.style = MEPML_STYLE_VERBATIM;
                range(em, body, g < 0 ? (int)blk->text.len : g - 1, &v);
            } else {
                inlines(em, &blk->inlines, &none);
            }
            if (g > 0) {
                range(em, g - 1, g, &d);
                const MepmlPos p = mepml_block_offset_to_pos(blk, g);
                trailing_comment(em, p.line, p.col);
            }
            break;
        }
        case MEPML_BLOCK_LAYOUT_BEGIN:
        case MEPML_BLOCK_LAYOUT_END: {
            // `\columns(`, `\column(40%,` and their `)` are layout, not
            // text: markup, with nothing in its place.
            Proto mk = proto_at(part(em, em->node, "markup"));
            mk.style = MEPML_STYLE_DIRECTIVE;
            mk.markup = true;
            mk.target = str_view(&blk->keyword);
            const StrView s = line_text(em, blk->line_start);
            const int at = mepml__indent(s);
            int to = at + 1;
            if (blk->kind == MEPML_BLOCK_LAYOUT_BEGIN && sv_eq_cstr(str_view(&blk->keyword), "tab")) {
                // `\tab(Title,`: the title stays, bold; `\tab(` and the
                // comma are markup.
                const int paren = find_int(sv_find_char(s, '(', (size_t)at));
                if (paren < 0) break;
                line_span(em, blk->line_start, at, paren + 1, &mk);
                int end = mepml__len(s);
                const size_t c = sv_find(s, SV_LIT("//"), (size_t)paren);
                if (c != SV_NPOS) end = (int)c;
                while (end > paren + 1 && mepml__is_space(s.ptr[(size_t)(end - 1)])) --end;
                int title_end = end;
                if (title_end > paren + 1 && s.ptr[(size_t)(title_end - 1)] == ',') --title_end;
                Proto t = proto_at(em->node);
                t.style = MEPML_STYLE_DIRECTIVE | MEPML_STYLE_BOLD;
                if (title_end > paren + 1) line_span(em, blk->line_start, paren + 1, title_end, &t);
                if (title_end < end) line_span(em, blk->line_start, title_end, end, &mk);
                trailing_comment(em, blk->line_start, end);
                break;
            }
            if (blk->kind == MEPML_BLOCK_LAYOUT_BEGIN) {
                const size_t c = sv_find(s, SV_LIT("//"), (size_t)at);
                to = c == SV_NPOS ? mepml__len(s) : (int)c;
                while (to > at && mepml__is_space(s.ptr[(size_t)(to - 1)])) --to;
            } else {
                mk.block_end = true;
            }
            line_span(em, blk->line_start, at, to, &mk);
            trailing_comment(em, blk->line_start, to);
            break;
        }
        case MEPML_BLOCK_BOX_BEGIN:
        case MEPML_BLOCK_BOX_END: {
            // `\definition(` reads as the box's label ("Definition: "),
            // its title is bold, the comma after it goes (or reads ". "
            // before text on the same line), and the closing `)` goes.
            Proto mk = shown(em, em->node, "label");
            mk.style = MEPML_STYLE_DIRECTIVE | MEPML_STYLE_BOX;
            mk.markup = true;
            mk.target = str_view(&blk->keyword);
            const StrView s = line_text(em, blk->line_start);
            const int at = mepml__indent(s);
            // A proof ends with a tombstone where its `)` was.
            if (blk->kind == MEPML_BLOCK_BOX_END) {
                mk.path = part(em, em->node, "end");
                mk.block_end = true;
                if (sv_eq_cstr(str_view(&blk->keyword), "proof")) mk.replace = SV_LIT("\xE2\x88\x8E");
                line_span(em, blk->line_start, at, at + 1, &mk);
                trailing_comment(em, blk->line_start, at + 1);
                break;
            }
            int body = 0;
            const int paren = box_opener(s, &body);
            if (paren < 0) break;
            Str label = STR_INIT;
            mepml_box_label(str_view(&blk->keyword), &label);
            int close = -1;
            if (blk->box_closed) {
                close = blk->line_start == blk->line_end ? mepml__read_group(text, paren, (int)s.len, false) - 1
                                                         : find_int(sv_rfind_char(text, ')'));
            }
            const int body_end = close >= 0 ? close : (int)s.len;
            MepmlInts comma = {NULL, 0, 0};
            mepml__arg_commas(text, body, body_end, 1, &comma);
            // Text after the title on the opening line itself.
            const bool on_line =
                comma.len && mepml__trim(mepml__sub(s, comma.items[0] + 1, close >= 0 && close < mepml__len(s) ? close : mepml__len(s))).len;
            const bool titled = blk->caption_inlines.len > 0;
            str_append_cstr(&label, titled ? ": " : blk->inlines.len ? ". " : "");
            mk.replace = str_view(&label);
            // (`\boxed(axiom, ` is all the opener: its kind is not text.)
            line_span(em, blk->line_start, at, body < body_end ? body : body_end, &mk);
            Proto title = proto_at(part(em, em->node, "title"));
            title.style = MEPML_STYLE_BOLD | MEPML_STYLE_BOX;
            title.target = str_view(&blk->keyword);
            inlines(em, &blk->caption_inlines, &title);
            if (comma.len) {
                // (The full stop it becomes after a title is the label's:
                // "Definition: Title." reads as one heading.)
                Proto c = mk;
                c.replace = titled && on_line ? (mepml__at(text, comma.items[0] + 1) == ' ' ? SV_LIT(".") : SV_LIT(". "))
                                              : SV_LIT("");
                range(em, comma.items[0], comma.items[0] + 1, &c);
            }
            const Proto para = proto_at(child_named(em, em->node, SV_LIT("paragraph")));
            inlines(em, &blk->inlines, &para);
            if (close >= 0) {
                Proto c = mk;
                c.path = part(em, em->node, "end");
                c.replace = sv_eq_cstr(str_view(&blk->keyword), "proof") ? SV_LIT(" \xE2\x88\x8E") : SV_LIT("");
                range(em, close, close + 1, &c);
                const MepmlPos p = mepml_block_offset_to_pos(blk, close + 1);
                trailing_comment(em, p.line, p.col);
            }
            free(comma.items);
            str_free(&label);
            break;
        }
        case MEPML_BLOCK_SLIDE_BEGIN:
        case MEPML_BLOCK_SLIDE_END: {
            // The opener reads as the slide's "Slide N" label, the
            // closing bracket goes away (the editor draws both as rules).
            const StrView s = line_text(em, blk->line_start);
            const int at = mepml__indent(s);
            const int to = blk->kind == MEPML_BLOCK_SLIDE_BEGIN ? slide_opener(s) : at + 1;
            if (to < 0) break;
            Proto mk = shown(em, em->node, blk->kind == MEPML_BLOCK_SLIDE_BEGIN ? "label" : "end");
            mk.style = MEPML_STYLE_DIRECTIVE | MEPML_STYLE_SLIDE;
            mk.markup = true;
            Str rep = STR_INIT;
            if (blk->kind == MEPML_BLOCK_SLIDE_BEGIN) {
                str_appendf(&rep, "Slide %d", blk->level);
                mk.replace = str_view(&rep);
            }
            mk.number = blk->level;
            mk.block_end = blk->kind == MEPML_BLOCK_SLIDE_END;
            line_span(em, blk->line_start, at, to, &mk);
            trailing_comment(em, blk->line_start, to);
            str_free(&rep);
            break;
        }
    }
}

void mepml_element_for_block(const MepmlBlock *b, MepmlElement *out) {
    char num[16];
    switch (b->kind) {
        case MEPML_BLOCK_PARAGRAPH: mepml_element_make(out, SV_LIT("paragraph")); return;
        case MEPML_BLOCK_HEADING:
            snprintf(num, sizeof num, "%d", b->level);
            mepml_element_make_attr(out, SV_LIT("heading"), SV_LIT("level"), sv_from_cstr(num));
            return;
        case MEPML_BLOCK_COMMENT: mepml_element_make(out, SV_LIT("comment")); return;
        case MEPML_BLOCK_CALLOUT: {
            Str low = STR_INIT;
            mepml__lower(str_view(&b->keyword), &low);
            mepml_element_make_attr(out, SV_LIT("callout"), SV_LIT("kind"), str_view(&low));
            str_free(&low);
            return;
        }
        case MEPML_BLOCK_META: {
            Str low = STR_INIT;
            mepml__lower(str_view(&b->keyword), &low);
            mepml_element_make_attr(out, SV_LIT("meta"), SV_LIT("key"), str_view(&low));
            // An option says what its value is: `Name=1`, `Name=1.5`, `Name="x"`.
            MepmlOption o;
            mepml_option_init(&o);
            if (sv_eq_cstr(str_view(&low), "option") && mepml__parse_assignment(str_view(&b->value), &o))
                mepml_element_with(out, SV_LIT("type"),
                                   o.value.kind == MEPML_VALUE_INT      ? SV_LIT("int")
                                   : o.value.kind == MEPML_VALUE_DOUBLE ? SV_LIT("double")
                                                                        : SV_LIT("string"));
            mepml_option_free(&o);
            str_free(&low);
            return;
        }
        case MEPML_BLOCK_IMPORT: mepml_element_make(out, SV_LIT("import")); return;
        case MEPML_BLOCK_CITATION: mepml_element_make(out, SV_LIT("citation")); return;
        case MEPML_BLOCK_MATH_BLOCK: mepml_element_make(out, SV_LIT("math-block")); return;
        case MEPML_BLOCK_CODE: mepml_element_make_attr(out, SV_LIT("code"), SV_LIT("lang"), str_view(&b->lang)); return;
        case MEPML_BLOCK_IMAGE: mepml_element_make(out, SV_LIT("image")); return;
        case MEPML_BLOCK_VIDEO: mepml_element_make(out, SV_LIT("video")); return;
        case MEPML_BLOCK_SVG: mepml_element_make(out, SV_LIT("svg")); return;
        case MEPML_BLOCK_HTML: mepml_element_make_attr(out, SV_LIT("html"), SV_LIT("tag"), str_view(&b->keyword)); return;
        case MEPML_BLOCK_TABLE: mepml_element_make(out, SV_LIT("table")); return;
        case MEPML_BLOCK_LIST: mepml_element_make(out, SV_LIT("list")); return;
        case MEPML_BLOCK_RULE: mepml_element_make(out, SV_LIT("rule")); return;
        case MEPML_BLOCK_BIBLIOGRAPHY: mepml_element_make(out, SV_LIT("bibliography")); return;
        case MEPML_BLOCK_TABLE_OF_CONTENTS: mepml_element_make(out, SV_LIT("toc")); return;
        case MEPML_BLOCK_ABSTRACT: mepml_element_make(out, SV_LIT("abstract")); return;
        case MEPML_BLOCK_SLIDE_BEGIN:
        case MEPML_BLOCK_SLIDE_END:
            snprintf(num, sizeof num, "%d", b->level);
            mepml_element_make_attr(out, SV_LIT("slide"), SV_LIT("number"), sv_from_cstr(num));
            return;
        case MEPML_BLOCK_DEFINE: mepml_element_make(out, SV_LIT("define")); return;
        case MEPML_BLOCK_RAW: mepml_element_make_attr(out, SV_LIT("raw"), SV_LIT("formats"), str_view(&b->lang)); return;
        case MEPML_BLOCK_COMMAND: mepml_element_make_attr(out, SV_LIT("command"), SV_LIT("name"), str_view(&b->keyword)); return;
        case MEPML_BLOCK_BOX_BEGIN:
        case MEPML_BLOCK_BOX_END: mepml_element_make_attr(out, SV_LIT("box"), SV_LIT("kind"), str_view(&b->keyword)); return;
        case MEPML_BLOCK_LAYOUT_BEGIN:
        case MEPML_BLOCK_LAYOUT_END:
            if (!b->value.len) {
                mepml_element_make(out, str_view(&b->keyword));
                return;
            }
            mepml_element_make_attr(out, str_view(&b->keyword),
                                    sv_eq_cstr(str_view(&b->keyword), "tab") ? SV_LIT("title") : SV_LIT("width"),
                                    str_view(&b->value));
            return;
    }
    mepml_element_make(out, SV_LIT("paragraph"));
}

// ---------------------------------------------------------------------------
// The element tree as JSON.

static void json_string(Str *o, StrView s) {
    str_push(o, '"');
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        switch (c) {
            case '"': str_append_cstr(o, "\\\""); break;
            case '\\': str_append_cstr(o, "\\\\"); break;
            case '\n': str_append_cstr(o, "\\n"); break;
            case '\t': str_append_cstr(o, "\\t"); break;
            case '\r': str_append_cstr(o, "\\r"); break;
            default:
                if ((unsigned char)c < 0x20) str_appendf(o, "\\u%04x", (unsigned)(unsigned char)c);
                else str_push(o, c);
        }
    }
    str_push(o, '"');
}

// `{"name": ..., "attrs": {...}` -- left open for the caller's own fields.
static void json_open(Str *o, const MepmlElement *e) {
    str_append_cstr(o, "{\"name\":");
    json_string(o, str_view(&e->name));
    if (e->attrs.len) {
        str_append_cstr(o, ",\"attrs\":{");
        for (size_t i = 0; i < e->attrs.len; ++i) {
            if (i) str_push(o, ',');
            json_string(o, str_view(&e->attrs.items[i].name));
            str_push(o, ':');
            json_string(o, str_view(&e->attrs.items[i].value));
        }
        str_push(o, '}');
    }
}
static void json_open_attr(Str *o, const char *name, const char *attr, StrView value) {
    MepmlElement e;
    mepml_element_make_attr(&e, sv_from_cstr(name), sv_from_cstr(attr), value);
    json_open(o, &e);
    mepml_element_free(&e);
}

static void json_inlines(Str *o, const MepmlDocument *doc, const MepmlInlines *ins) {
    str_push(o, '[');
    bool first = true;
    for (size_t i = 0; i < ins->len; i++) {
        const MepmlInline *x = &ins->items[i];
        if (!first) str_push(o, ',');
        first = false;
        if (x->kind == MEPML_INLINE_TEXT) {
            str_append_cstr(o, "{\"text\":");
            json_string(o, str_view(&x->text));
            str_push(o, '}');
            continue;
        }
        MepmlElement e;
        mepml_element_for_inline(x, &e);
        const bool cite = x->kind == MEPML_INLINE_CITE || x->kind == MEPML_INLINE_CITEP;
        if (cite) {
            mepml_element_with(&e, SV_LIT("key"), str_view(&x->text));
            if (!mepml_document_citation(doc, str_view(&x->text))) mepml_element_with(&e, SV_LIT("missing"), SV_LIT(""));
        }
        if (x->kind == MEPML_INLINE_LINK) mepml_element_with(&e, SV_LIT("href"), str_view(&x->arg));
        if (x->kind == MEPML_INLINE_FOOTNOTE) {
            char num[16];
            snprintf(num, sizeof num, "%d", x->number);
            mepml_element_with(&e, SV_LIT("number"), sv_from_cstr(num));
        }
        json_open(o, &e);
        mepml_element_free(&e);
        if (!x->children.len) {
            if (x->text.len && !cite) {
                str_append_cstr(o, ",\"text\":");
                json_string(o, str_view(&x->text));
            }
        } else {
            str_append_cstr(o, ",\"children\":");
            json_inlines(o, doc, &x->children);
        }
        if (x->alt.len) {
            str_append_cstr(o, ",\"alt\":");
            json_string(o, str_view(&x->alt));
        }
        str_push(o, '}');
    }
    str_push(o, ']');
}

typedef ARRAY(Str) StrStack;
typedef ARRAY(bool) BoolStack;

// One JSON array of children per open container: the document's, then
// a slide's, then each box's.
static void json_close(StrStack *open, BoolStack *is_box) {
    Str children = array_pop(open);
    (void)array_pop(is_box);
    Str *back = &array_last(open);
    str_append_cstr(back, "\"children\":[");
    str_append(back, str_view(&children));
    str_append_cstr(back, "]}");
    str_free(&children);
}
static void json_add(StrStack *open, StrView json) {
    Str *back = &array_last(open);
    if (back->len) str_push(back, ',');
    str_append(back, json);
}
static void json_kid(Str *kids, StrView json) {
    if (kids->len) str_push(kids, ',');
    str_append(kids, json);
}

void mepml_element_tree_json(const MepmlDocument *doc, Str *result) {
    StrList labels = STRLIST_INIT;
    mepml_block_labels(doc, &labels);
    StrStack open = ARRAY_INIT;
    BoolStack is_box = ARRAY_INIT;
    array_push(&open, (Str)STR_INIT);
    array_push(&is_box, false);  // parallel to `open`
    for (size_t bi = 0; bi < doc->blocks.len; ++bi) {
        const MepmlBlock *b = &doc->blocks.items[bi];
        MepmlElement e;
        mepml_element_for_block(b, &e);
        Str head = STR_INIT;
        json_open(&head, &e);
        mepml_element_free(&e);
        str_appendf(&head, ",\"lines\":[%d,%d]", b->line_start, b->line_end);
        if (b->origin.len) {
            str_append_cstr(&head, ",\"origin\":");
            json_string(&head, str_view(&b->origin));
        }
        if (bi < labels.len && labels.items[bi].len) {
            str_append_cstr(&head, ",\"label\":");
            json_string(&head, str_view(&labels.items[bi]));
        }
        bool done = true;
        switch (b->kind) {
            case MEPML_BLOCK_SLIDE_BEGIN:
                while (open.len > 1) json_close(&open, &is_box);
                json_add(&open, str_view(&head));
                str_push(&array_last(&open), ',');
                array_push(&open, (Str)STR_INIT);
                array_push(&is_box, false);
                break;
            case MEPML_BLOCK_SLIDE_END:
                while (open.len > 1) json_close(&open, &is_box);
                break;
            case MEPML_BLOCK_BOX_BEGIN: {
                Str kids = STR_INIT;
                if (b->inlines.len) {
                    str_append_cstr(&kids, "{\"name\":\"paragraph\",\"children\":");
                    json_inlines(&kids, doc, &b->inlines);
                    str_push(&kids, '}');
                }
                if (b->caption_inlines.len) {
                    str_append_cstr(&head, ",\"title\":");
                    json_inlines(&head, doc, &b->caption_inlines);
                }
                if (b->box_closed) {
                    str_append_cstr(&head, ",\"children\":[");
                    str_append(&head, str_view(&kids));
                    str_append_cstr(&head, "]}");
                    json_add(&open, str_view(&head));
                    str_free(&kids);
                } else {
                    json_add(&open, str_view(&head));
                    str_push(&array_last(&open), ',');
                    array_push(&open, kids);
                    array_push(&is_box, true);
                }
                break;
            }
            case MEPML_BLOCK_LAYOUT_BEGIN:
                json_add(&open, str_view(&head));
                str_push(&array_last(&open), ',');
                array_push(&open, (Str)STR_INIT);
                array_push(&is_box, true);
                break;
            case MEPML_BLOCK_BOX_END:
            case MEPML_BLOCK_LAYOUT_END:
                // (Never the slide's own list: a stray `)` closes nothing.)
                if (array_last(&is_box)) json_close(&open, &is_box);
                break;
            default:
                done = false;
                break;
        }
        if (done) {
            str_free(&head);
            continue;
        }
        Str kids = STR_INIT;
        Str j = STR_INIT;
        switch (b->kind) {
            case MEPML_BLOCK_PARAGRAPH:
            case MEPML_BLOCK_HEADING:
            case MEPML_BLOCK_CALLOUT:
            case MEPML_BLOCK_ABSTRACT:
            case MEPML_BLOCK_COMMAND:
                json_inlines(&j, doc, &b->inlines);
                str_append_n(&kids, j.ptr + 1, j.len - 2);
                break;
            case MEPML_BLOCK_LIST:
                for (size_t i = 0; i < b->items.len; i++) {
                    const MepmlListItem *it = &b->items.items[i];
                    char num[16];
                    MepmlElement item;
                    mepml_element_make(&item, SV_LIT("list-item"));
                    if (it->ordered) {
                        snprintf(num, sizeof num, "%d", it->number);
                        mepml_element_with(mepml_element_with(&item, SV_LIT("ordered"), SV_LIT("")), SV_LIT("number"), sv_from_cstr(num));
                    }
                    if (it->checkbox >= 0) mepml_element_with(&item, SV_LIT("checked"), it->checkbox ? SV_LIT("true") : SV_LIT("false"));
                    snprintf(num, sizeof num, "%d", it->indent);
                    mepml_element_with(&item, SV_LIT("indent"), sv_from_cstr(num));
                    str_clear(&j);
                    json_open(&j, &item);
                    mepml_element_free(&item);
                    str_append_cstr(&j, ",\"children\":");
                    json_inlines(&j, doc, &it->content);
                    str_push(&j, '}');
                    json_kid(&kids, str_view(&j));
                }
                break;
            case MEPML_BLOCK_TABLE:
                for (size_t r = 0; r < b->rows.len; ++r) {
                    for (size_t c = 0; c < b->rows.items[r].len; ++c) {
                        const MepmlTableCell *tc = &b->rows.items[r].items[c];
                        char num[32];
                        MepmlElement cell;
                        mepml_element_make(&cell, SV_LIT("table-cell"));
                        if ((int)r < b->header_rows) mepml_element_with(&cell, SV_LIT("header"), SV_LIT(""));
                        const MepmlAlign al = c < b->aligns.len ? b->aligns.items[c] : MEPML_ALIGN_DEFAULT;
                        if (al != MEPML_ALIGN_DEFAULT)
                            mepml_element_with(&cell, SV_LIT("align"),
                                               al == MEPML_ALIGN_LEFT     ? SV_LIT("left")
                                               : al == MEPML_ALIGN_CENTER ? SV_LIT("center")
                                                                          : SV_LIT("right"));
                        snprintf(num, sizeof num, "%zu", r);
                        mepml_element_with(&cell, SV_LIT("row"), sv_from_cstr(num));
                        snprintf(num, sizeof num, "%zu", c);
                        mepml_element_with(&cell, SV_LIT("column"), sv_from_cstr(num));
                        str_clear(&j);
                        json_open(&j, &cell);
                        mepml_element_free(&cell);
                        if (tc->image.len) {
                            str_append_cstr(&j, ",\"image\":");
                            json_string(&j, str_view(&tc->image));
                        }
                        str_append_cstr(&j, ",\"children\":");
                        json_inlines(&j, doc, &tc->content);
                        str_push(&j, '}');
                        json_kid(&kids, str_view(&j));
                    }
                }
                break;
            case MEPML_BLOCK_CODE:
            case MEPML_BLOCK_MATH_BLOCK:
            case MEPML_BLOCK_SVG:
            case MEPML_BLOCK_HTML:
            case MEPML_BLOCK_DEFINE:
            case MEPML_BLOCK_RAW:
                str_append_cstr(&head, ",\"text\":");
                json_string(&head, str_view(&b->code));
                break;
            case MEPML_BLOCK_META:
            case MEPML_BLOCK_IMPORT:
            case MEPML_BLOCK_IMAGE:
            case MEPML_BLOCK_VIDEO:
            case MEPML_BLOCK_CITATION:
                str_append_cstr(&head, ",\"text\":");
                json_string(&head, str_view(&b->value));
                break;
            default:
                break;
        }
        if (b->kind == MEPML_BLOCK_CODE && b->options.len) {
            str_append_cstr(&head, ",\"options\":{");
            for (size_t i = 0; i < b->options.len; ++i) {
                if (i) str_push(&head, ',');
                json_string(&head, str_view(&b->options.items[i].name));
                str_push(&head, ':');
                json_string(&head, str_view(&b->options.items[i].value.s));
            }
            str_push(&head, '}');
        }
        if (b->caption_line >= 0) {
            const char *of = "code";
            if (mepml_is_figure(b) || b->result_images.len) of = "figure";
            else if (b->kind == MEPML_BLOCK_TABLE) of = "table";
            else if (b->kind == MEPML_BLOCK_MATH_BLOCK) of = "math";
            str_clear(&j);
            json_open_attr(&j, "caption", "of", sv_from_cstr(of));
            str_append_cstr(&j, ",\"children\":");
            json_inlines(&j, doc, &b->caption_inlines);
            str_push(&j, '}');
            json_kid(&kids, str_view(&j));
        }
        if (b->alt_line >= 0) {
            str_clear(&j);
            str_append_cstr(&j, "{\"name\":\"alt-text\",\"text\":");
            json_string(&j, str_view(&b->alt));
            str_push(&j, '}');
            json_kid(&kids, str_view(&j));
        }
        if (kids.len) {
            str_append_cstr(&head, ",\"children\":[");
            str_append(&head, str_view(&kids));
            str_push(&head, ']');
        }
        str_push(&head, '}');
        json_add(&open, str_view(&head));
        // A code block's results are a block of their own after it.
        if (b->kind == MEPML_BLOCK_CODE && b->result_line_start >= 0) {
            Str text = STR_INIT;
            for (size_t i = 0; i < b->result_lines.len; ++i) {
                if (i) str_push(&text, '\n');
                str_append(&text, str_view(&b->result_lines.items[i]));
            }
            str_clear(&j);
            json_open_attr(&j, "results", "format", b->result_format.len ? str_view(&b->result_format) : SV_LIT("text"));
            str_appendf(&j, ",\"lines\":[%d,%d],\"text\":", b->result_line_start, b->result_line_end);
            json_string(&j, str_view(&text));
            if (b->result_images.len) {
                str_append_cstr(&j, ",\"images\":[");
                for (size_t i = 0; i < b->result_images.len; ++i) {
                    if (i) str_push(&j, ',');
                    json_string(&j, str_view(&b->result_images.items[i].text));
                }
                str_push(&j, ']');
            }
            str_push(&j, '}');
            json_add(&open, str_view(&j));
            str_free(&text);
        }
        str_free(&j);
        str_free(&kids);
        str_free(&head);
    }
    while (open.len > 1) json_close(&open, &is_box);
    json_open_attr(result, "document", "type", mepml_is_presentation(doc) ? SV_LIT("presentation") : SV_LIT("document"));
    str_append_cstr(result, ",\"title\":");
    json_string(result, str_view(&doc->title));
    str_append_cstr(result, ",\"children\":[");
    str_append(result, str_view(&open.items[0]));
    str_append_cstr(result, "]}");
    for (size_t i = 0; i < open.len; i++) str_free(&open.items[i]);
    array_free(&open);
    array_free(&is_box);
    strlist_free(&labels);
}

static const char *const kElementNames[] = {
    // Blocks.
    "document", "header", "meta", "heading", "paragraph", "comment", "callout", "abstract", "slide", "box", "columns", "column",
    "tabs", "tab", "list", "list-item", "table", "table-cell", "code", "results", "math-block", "image", "video", "svg", "html",
    "caption", "alt-text", "rule", "toc", "bibliography", "import", "citation", "define", "raw", "command",
    // Inlines (comment, raw and command are both).
    "bold", "italic", "underline", "superscript", "subscript", "small", "big", "mono", "highlight", "strike", "insert", "delete",
    "verbatim", "link", "footnote", "cite", "math", "font", "font-size", "color", "span",
};

const char *const *mepml_element_names(size_t *count) {
    *count = sizeof kElementNames / sizeof kElementNames[0];
    return kElementNames;
}

bool mepml_is_block_element(StrView name) {
    static const char *const k[] = {
        "document", "header",    "meta",  "heading",    "paragraph", "comment", "callout",    "abstract", "slide", "box",
        "columns",  "column",    "tabs",  "tab",
        "list",     "list-item", "table", "table-cell", "code",      "results", "math-block", "image",    "video", "caption", "alt-text",
        "rule",     "toc",       "bibliography", "import", "citation", "define", "svg", "html",
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        if (sv_eq_cstr(name, k[i])) return true;
    return false;
}

// The spans in (line, col_start) order, equal ones as they came: what
// sort_stable by those does, but on 12-byte keys rather than the spans,
// merging the runs the spans arrive in (a highlight emits them nearly in
// order: a handful of runs for thousands of spans).
typedef struct SpanKey {
    int line, col;
    unsigned idx;
} SpanKey;
static bool span_key_le(const SpanKey *x, const SpanKey *y) { return x->line != y->line ? x->line < y->line : x->col <= y->col; }
static void sort_spans(MepmlSpan *a, size_t n) {
    size_t i = 1;
    while (i < n && (a[i - 1].line != a[i].line ? a[i - 1].line < a[i].line : a[i - 1].col_start <= a[i].col_start)) i++;
    if (i >= n) return;  // in order already
    SpanKey *k = (SpanKey *)xmalloc(xmul(n, sizeof *k)), *t = (SpanKey *)xmalloc(xmul(n, sizeof *t));
    for (size_t j = 0; j < n; j++) {
        k[j].line = a[j].line;
        k[j].col = a[j].col_start;
        k[j].idx = (unsigned)j;
    }
    // The runs' starts, then n.
    MepmlSizes runs = {NULL, 0, 0};
    array_push(&runs, (size_t)0);
    for (size_t j = 1; j < n; j++)
        if (!span_key_le(&k[j - 1], &k[j])) array_push(&runs, j);
    array_push(&runs, n);
    // Merge neighbouring runs until one is left; on a tie the left run's
    // key goes first, which keeps equal spans in order.
    while (runs.len > 2) {
        size_t w = 0;
        for (size_t r = 0; r + 1 < runs.len; r += 2) {
            const size_t lo = runs.items[r], mid = runs.items[r + 1], hi = r + 2 < runs.len ? runs.items[r + 2] : mid;
            size_t x = lo, y = mid, o = lo;
            while (x < mid && y < hi) t[o++] = span_key_le(&k[x], &k[y]) ? k[x++] : k[y++];
            while (x < mid) t[o++] = k[x++];
            while (y < hi) t[o++] = k[y++];
            runs.items[w++] = lo;
        }
        runs.items[w++] = n;
        runs.len = w;
        SpanKey *swap = k;
        k = t;
        t = swap;
    }
    free(runs.items);
    free(t);
    MepmlSpan *sorted = (MepmlSpan *)xmalloc(xmul(n, sizeof *sorted));
    for (size_t j = 0; j < n; j++) sorted[j] = a[k[j].idx];
    memcpy(a, sorted, n * sizeof *a);
    free(sorted);
    free(k);
}

// The element a block is in the highlight's tree (`context` may make the
// blocks of a title page its header's).
static void block_element(const MepmlBlock *b, const MepmlHighlightContext *context, MepmlElement *out) {
    if (context && context->title_page) {
        if (b->kind == MEPML_BLOCK_HEADING) {
            mepml_element_make_attr(out, SV_LIT("meta"), SV_LIT("key"), SV_LIT("title"));
            return;
        }
        if (b->kind == MEPML_BLOCK_PARAGRAPH) {
            mepml_element_make_attr(out, SV_LIT("meta"), SV_LIT("key"),
                                    b->inlines.len == 1 && b->inlines.items[0].kind == MEPML_INLINE_BIG ? SV_LIT("subtitle")
                                                                                                         : SV_LIT("author"));
            return;
        }
    }
    mepml_element_for_block(b, out);
}

static int intern_block(MepmlElementPaths *paths, int parent, const MepmlBlock *b, const MepmlHighlightContext *context) {
    MepmlElement e;
    block_element(b, context, &e);
    const int id = mepml_element_paths_intern(paths, parent, &e);
    mepml_element_free(&e);
    return id;
}

void mepml_highlight(const MepmlDocument *doc, MepmlElementPaths *paths, MepmlInts *block_nodes,
                     const MepmlHighlightContext *context, MepmlSpans *out) {
    MepmlElementPaths local;
    mepml_element_paths_init(&local);
    Emitter em;
    em.doc = doc;
    em.b = NULL;
    em.out = out;
    em.paths = paths ? paths : &local;
    em.container = -1;
    em.node = -1;
    intmap_init(&em.memo, sizeof(int));
    // (Spans before this call's are not this call's to sort.)
    const size_t first_span = out->len;
    MepmlElement d;
    mepml_element_make_attr(&d, SV_LIT("document"), SV_LIT("type"),
                            mepml_is_presentation(doc) ? SV_LIT("presentation") : SV_LIT("document"));
    const int root = mepml_element_paths_intern(em.paths, -1, &d);
    mepml_element_free(&d);
    // The slide and boxes open around the current block, innermost last.
    MepmlInts open = {NULL, 0, 0};
    int slide = -1;
    // (A page of the presentation view is inside its slide throughout.)
    const int outer = context && context->container.name.len ? mepml_element_paths_intern(em.paths, root, &context->container) : root;
    if (block_nodes) {
        block_nodes->len = 0;
        for (size_t i = 0; i < doc->blocks.len; i++) array_push(block_nodes, -1);
    }
    for (size_t bi = 0; bi < doc->blocks.len; bi++) {
        const MepmlBlock *b = &doc->blocks.items[bi];
        if (b->origin.len) continue;
        em.container = open.len ? array_last(&open) : slide >= 0 ? slide : outer;
        switch (b->kind) {
            case MEPML_BLOCK_SLIDE_BEGIN:
                // (A slide left open ends where the next one starts.)
                open.len = 0;
                em.node = slide = intern_block(em.paths, root, b, NULL);
                break;
            case MEPML_BLOCK_SLIDE_END:
                open.len = 0;
                em.node = slide >= 0 ? slide : intern_block(em.paths, root, b, NULL);
                slide = -1;
                break;
            case MEPML_BLOCK_BOX_BEGIN:
            case MEPML_BLOCK_LAYOUT_BEGIN:
                em.node = intern_block(em.paths, em.container, b, NULL);
                if (!b->box_closed) array_push(&open, em.node);
                break;
            case MEPML_BLOCK_BOX_END:
            case MEPML_BLOCK_LAYOUT_END:
                if (open.len) {
                    em.node = array_pop(&open);
                } else {
                    em.node = intern_block(em.paths, em.container, b, NULL);
                }
                break;
            default:
                em.node = intern_block(em.paths, em.container, b, context);
                break;
        }
        if (block_nodes) block_nodes->items[bi] = em.node;
        block_spans(&em, b);
    }
    sort_spans(out->items + first_span, out->len - first_span);
    free(open.items);
    intmap_free(&em.memo);
    mepml_element_paths_free(&local);
}

void mepml_cite_label(const MepmlDocument *doc, StrView key, bool parenthetical, Str *result) {
    const MepmlCitation *cit = mepml_document_citation(doc, key);
    if (!cit) {
        str_append_cstr(result, "[?");
        str_append(result, key);
        str_push(result, ']');
        return;
    }
    const Str *fa = mepml_fields_get(&cit->fields, SV_LIT("author"));
    const StrView author = fa ? str_view(fa) : key;
    // "A and B and C" -> "A et al."; "Last, First" -> "Last".
    typedef ARRAY(StrView) Views;
    Views names = ARRAY_INIT;
    size_t k = 0;
    while (true) {
        const size_t a = sv_find(author, SV_LIT(" and "), k);
        array_push(&names, mepml__trim(substr_sv(author, k, a == SV_NPOS ? SV_NPOS : a - k)));
        if (a == SV_NPOS) break;
        k = a + 5;
    }
    for (size_t i = 0; i < names.len; i++) {
        StrView nm = names.items[i];
        const size_t comma = sv_find_char(nm, ',', 0);
        if (comma != SV_NPOS) {
            nm = mepml__trim(substr_sv(nm, 0, comma));
        } else {
            const size_t sp = sv_rfind_char(nm, ' ');
            if (sp != SV_NPOS) nm = substr_sv(nm, sp + 1, SV_NPOS);
        }
        names.items[i] = nm;
    }
    Str who = STR_INIT;
    str_append(&who, names.items[0]);
    if (names.len == 2) {
        str_append_cstr(&who, " and ");
        str_append(&who, names.items[1]);
    } else if (names.len > 2) {
        str_append_cstr(&who, " et al.");
    }
    const Str *fy = mepml_fields_get(&cit->fields, SV_LIT("year"));
    const StrView year = fy ? str_view(fy) : SV_LIT("n.d.");
    if (parenthetical) {
        str_push(result, '(');
        str_append(result, str_view(&who));
        str_append_cstr(result, ", ");
        str_append(result, year);
        str_push(result, ')');
    } else {
        str_append(result, str_view(&who));
        str_append_cstr(result, " (");
        str_append(result, year);
        str_push(result, ')');
    }
    str_free(&who);
    array_free(&names);
}

typedef struct NamedColor {
    const char *name;
    uint32_t rgb;
} NamedColor;
static const NamedColor kNamed[] = {
    {"red", 0xe06c75},    {"green", 0x98c379},  {"blue", 0x61afef},    {"yellow", 0xe5c07b},
    {"orange", 0xd19a66}, {"purple", 0xc678dd}, {"magenta", 0xc678dd}, {"cyan", 0x56b6c2},
    {"gray", 0x8b929e},   {"grey", 0x8b929e},   {"white", 0xffffff},   {"black", 0x000000},
    {"pink", 0xf5a3c7},   {"brown", 0xa0714f},  {"teal", 0x2aa198},    {"violet", 0xa78bfa},
    {"gold", 0xd4af37},   {"navy", 0x3b5bdb},   {"lime", 0xa3e635},    {"olive", 0x9a9a3a},
};
#define NAMED_COUNT (sizeof kNamed / sizeof kNamed[0])

bool mepml_parse_color(StrView name_in, uint32_t *rgb) {
    Str name = STR_INIT;
    mepml__lower(mepml__trim(name_in), &name);
    bool ok = false;
    if (name.len && name.ptr[0] == '#') {
        char h[7];
        const size_t n = name.len - 1;
        if (n == 3) {
            h[0] = h[1] = name.ptr[1];
            h[2] = h[3] = name.ptr[2];
            h[4] = h[5] = name.ptr[3];
        } else if (n == 6) {
            memcpy(h, name.ptr + 1, 6);
        }
        if (n == 3 || n == 6) {
            h[6] = '\0';
            ok = true;
            for (int i = 0; i < 6; i++)
                if (!isxdigit((unsigned char)h[i])) ok = false;
            if (ok) *rgb = (uint32_t)strtoul(h, NULL, 16);
        }
        str_free(&name);
        return ok;
    }
    for (size_t i = 0; i < NAMED_COUNT; i++) {
        if (sv_eq_cstr(str_view(&name), kNamed[i].name)) {
            *rgb = kNamed[i].rgb;
            ok = true;
            break;
        }
    }
    str_free(&name);
    return ok;
}

static const char *const kNamedColorNames[] = {
    "red",  "green", "blue", "yellow", "orange", "purple", "magenta", "cyan",  "gray", "grey",
    "white", "black", "pink", "brown",  "teal",   "violet", "gold",    "navy", "lime", "olive",
};

const char *const *mepml_color_names(size_t *count) {
    *count = sizeof kNamedColorNames / sizeof kNamedColorNames[0];
    return kNamedColorNames;
}
