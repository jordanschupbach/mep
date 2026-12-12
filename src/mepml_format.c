// mep's mepml formatter -- see mepml_format.h for what it does and why it
// can't change what a document says.
#include "mepml_format.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/sort.h"

// Lines of text: a StrList.
typedef StrList Lines;

static bool IsBlank(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

static StrView V(const Str *s) { return str_view(s); }

// Characters, not bytes: a UTF-8 continuation byte adds nothing.
static int Cols(StrView s) {
    int n = 0;
    for (size_t i = 0; i < s.len; i++)
        if (((unsigned char)s.ptr[i] & 0xC0) != 0x80) ++n;
    return n;
}

static StrView RTrim(StrView s) {
    size_t e = s.len;
    while (e > 0 && IsBlank(s.ptr[e - 1])) --e;
    return sv_make(s.ptr, e);
}

static StrView Trim(StrView s) {
    size_t b = 0;
    while (b < s.len && IsBlank(s.ptr[b])) ++b;
    return RTrim(sv_make(s.ptr + b, s.len - b));
}

static StrView LeadingSpace(StrView s) {
    size_t i = 0;
    while (i < s.len && (s.ptr[i] == ' ' || s.ptr[i] == '\t')) ++i;
    return sv_make(s.ptr, i);
}

// s[pos, pos + n) clamped to the string, as std::string::substr's count is
// (pos itself is never past the end where this is used).
static StrView Sub(StrView s, size_t pos, size_t n) {
    if (pos > s.len) pos = s.len;
    if (n > s.len - pos) n = s.len - pos;
    return sv_make(s.ptr + pos, n);
}

// std::string::find of `lit` from `from`.
static size_t Find(StrView s, const char *lit, size_t from) {
    const size_t m = strlen(lit);
    if (from > s.len || m > s.len - from) return SV_NPOS;
    for (size_t i = from; i + m <= s.len; i++)
        if (memcmp(s.ptr + i, lit, m) == 0) return i;
    return SV_NPOS;
}
static size_t FindChar(StrView s, char c, size_t from) {
    for (size_t i = from; i < s.len; i++)
        if (s.ptr[i] == c) return i;
    return SV_NPOS;
}

static bool StartsWith(StrView s, const char *lit) {
    const size_t m = strlen(lit);
    return s.len >= m && memcmp(s.ptr, lit, m) == 0;
}

// The same width in blanks (tabs kept, so the columns still line up).
static void Blanked(StrView s, Str *out) {
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        if (c == '\t') str_push(out, '\t');
        else if (((unsigned char)c & 0xC0) != 0x80) str_push(out, ' ');
    }
}

static void SplitLines(StrView text, Lines *out) {
    size_t at = 0;
    while (at <= text.len) {
        const size_t nl = FindChar(text, '\n', at);
        if (nl == SV_NPOS) {
            if (at < text.len) strlist_push(out, sv_make(text.ptr + at, text.len - at));
            break;
        }
        strlist_push(out, sv_make(text.ptr + at, nl - at));
        at = nl + 1;
    }
    for (size_t k = 0; k < out->len; k++) {
        Str *l = &out->items[k];
        if (l->len > 0 && l->ptr[l->len - 1] == '\r') str_truncate(l, l->len - 1);
    }
}

static void Join(const Lines *lines, size_t first, size_t last, Str *s) {
    for (size_t i = first; i <= last; ++i) {
        if (i > first) str_push(s, '\n');
        str_append(s, V(&lines->items[i]));
    }
}

static bool LinesEqual(const Lines *a, size_t a_first, size_t a_count, const Lines *b) {
    if (a_count != b->len) return false;
    for (size_t k = 0; k < a_count; k++)
        if (!sv_eq(V(&a->items[a_first + k]), V(&b->items[k]))) return false;
    return true;
}

static void LinesAppend(Lines *dst, const Lines *src) {
    for (size_t k = 0; k < src->len; k++) strlist_push(dst, V(&src->items[k]));
}

// --- the signature the self-check compares -----------------------------

// Whitespace runs as one space, none at either end. Appended to *out.
static void Norm(StrView s, Str *out) {
    Str o = STR_INIT;
    bool gap = false;
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        if (IsBlank(c)) {
            gap = o.len > 0;
            continue;
        }
        if (gap) str_push(&o, ' ');
        gap = false;
        str_push(&o, c);
    }
    str_append(out, V(&o));
    str_free(&o);
}

static void InlineSigInto(const MepmlInlines *ins, Str *out) {
    // Neighbouring text runs merge first: where a parse splits plain text
    // into runs need not survive a refill, and doesn't matter.
    Str text = STR_INIT;
    for (size_t k = 0; k < ins->len; k++) {
        const MepmlInline *x = &ins->items[k];
        if (x->kind == MEPML_INLINE_TEXT) {
            str_append(&text, V(&x->text));
            continue;
        }
        if (text.len > 0 && IsBlank(text.ptr[text.len - 1])) text.ptr[text.len - 1] = ' ';
        if (text.len > 0) {
            str_append_cstr(out, "T{");
            Norm(V(&text), out);
            str_append_cstr(out, "}");
            str_clear(&text);
        }
        str_appendf(out, "<%d|", (int)x->kind);
        Norm(V(&x->arg), out);
        str_push(out, '|');
        Norm(V(&x->alt), out);
        str_push(out, '|');
        Norm(V(&x->text), out);
        str_appendf(out, "|%d|", x->number);
        InlineSigInto(&x->children, out);
        str_push(out, '>');
    }
    if (text.len > 0) {
        str_append_cstr(out, "T{");
        Norm(V(&text), out);
        str_append_cstr(out, "}");
    }
    str_free(&text);
}

static void InlineSig(const MepmlInlines *ins, Str *out) {
    Str s = STR_INIT;
    InlineSigInto(ins, &s);
    // A space either side of a construct is the same space however the
    // lines fell.
    Norm(V(&s), out);
    str_free(&s);
}

// A comment's words, without its `//` leaders.
static void CommentWords(StrView text, Str *out) {
    Lines ls = STRLIST_INIT;
    SplitLines(text, &ls);
    Str words = STR_INIT;
    for (size_t k = 0; k < ls.len; k++) {
        const StrView l = V(&ls.items[k]);
        const size_t p = Find(l, "//", 0);
        str_push(&words, ' ');
        str_append(&words, p == SV_NPOS ? l : Sub(l, p + 2, SV_NPOS));
    }
    Norm(V(&words), out);
    str_free(&words);
    strlist_free(&ls);
}

static void BlockSig(const MepmlBlock *b, Str *s) {
    str_appendf(s, "B%d|%d|", (int)b->kind, b->level);
    str_append(s, V(&b->keyword));
    str_push(s, '|');
    Norm(V(&b->value), s);
    str_push(s, '|');
    str_append(s, V(&b->lang));
    str_push(s, '|');
    if (b->kind == MEPML_BLOCK_CODE) str_append(s, V(&b->code));
    else Norm(V(&b->code), s);
    str_push(s, '|');
    str_append(s, V(&b->include));
    str_push(s, '|');
    str_append(s, V(&b->result_format));
    str_push(s, '|');
    for (size_t k = 0; k < b->options.len; k++) {
        str_append(s, V(&b->options.items[k].name));
        str_push(s, '=');
        str_append(s, V(&b->options.items[k].value.s));
        str_push(s, ';');
    }
    for (size_t k = 0; k < b->result_lines.len; k++) {
        str_append_cstr(s, "R{");
        str_append(s, V(&b->result_lines.items[k]));
        str_push(s, '}');
    }
    for (size_t k = 0; k < b->result_images.len; k++) {
        str_append_cstr(s, "I{");
        str_append(s, V(&b->result_images.items[k].text));
        str_push(s, '}');
    }
    str_append_cstr(s, "|C{");
    Norm(V(&b->caption), s);
    str_append_cstr(s, "}A{");
    Norm(V(&b->alt), s);
    str_push(s, '}');
    InlineSig(&b->caption_inlines, s);
    str_push(s, '|');
    InlineSig(&b->inlines, s);
    for (size_t r = 0; r < b->rows.len; r++) {
        str_push(s, '[');
        for (size_t c = 0; c < b->rows.items[r].len; c++) {
            const MepmlTableCell *cell = &b->rows.items[r].items[c];
            str_push(s, '{');
            InlineSig(&cell->content, s);
            str_push(s, '|');
            str_append(s, V(&cell->image));
            str_push(s, '}');
        }
        str_push(s, ']');
    }
    for (size_t k = 0; k < b->aligns.len; k++) str_appendf(s, "%d", (int)b->aligns.items[k]);
    str_appendf(s, "|h%d", b->header_rows);
    for (size_t k = 0; k < b->items.len; k++) {
        const MepmlListItem *it = &b->items.items[k];
        str_appendf(s, "{%d%s%dc%d:", it->indent, it->ordered ? "o" : "u", it->number, it->checkbox);
        InlineSig(&it->content, s);
        str_push(s, '}');
    }
    str_appendf(s, "|p%zu%s", b->paragraph_starts.len, b->box_closed ? "c" : "");
    for (size_t k = 0; k < b->field_order.len; k++) {
        const StrView key = V(&b->field_order.items[k]);
        str_append(s, key);
        str_push(s, '=');
        const Str *f = mepml_fields_get(&b->fields, key);
        if (f) Norm(V(f), s);
        str_push(s, ';');
    }
    if (b->kind == MEPML_BLOCK_COMMENT || b->kind == MEPML_BLOCK_CALLOUT) {
        str_append_cstr(s, "|W{");
        CommentWords(V(&b->text), s);
        str_push(s, '}');
    }
}

// --- refilling ------------------------------------------------------------

// A word of prose, or an inline `// comment`, which ends its line.
typedef struct Tok {
    Str text;
    bool comment;
} Tok;
typedef struct Toks {
    Tok *items;
    size_t len;
    size_t cap;
} Toks;

static void ToksFree(Toks *t) {
    for (size_t k = 0; k < t->len; k++) str_free(&t->items[k].text);
    free(t->items);
    t->items = NULL;
    t->len = t->cap = 0;
}
static void ToksPush(Toks *t, StrView text, bool comment) {
    Tok k;
    k.text = str_from(text);
    k.comment = comment;
    array_push(t, k);
}

// Marks the bytes of `s` no line break may fall inside: maths, verbatim,
// links, citations, raw text and command calls whole, and every other
// construct's markup and arguments (`\color(red, `, a closing `)`), so only
// the prose inside can break. False when an inline comment sits inside some
// construct (it would swallow whatever a refill put after it on its line).
static void Mark(char *keep, int n, int a, int z) {
    for (int k = a > 0 ? a : 0; k < (n < z ? n : z); ++k) keep[k] = 1;
}
static bool MarkKeep(const MepmlInlines *ins, int depth, char *keep, int n, MepmlIntPairs *comments) {
    for (size_t q = 0; q < ins->len; q++) {
        const MepmlInline *x = &ins->items[q];
        switch (x->kind) {
            case MEPML_INLINE_COMMENT: {
                if (depth > 0) return false;
                MepmlIntPair p = {x->start, x->end};
                array_push(comments, p);
                break;
            }
            case MEPML_INLINE_VERBATIM:
            case MEPML_INLINE_LINK:
            case MEPML_INLINE_CITE:
            case MEPML_INLINE_CITEP:
            case MEPML_INLINE_MATH:
            case MEPML_INLINE_RAW:
            case MEPML_INLINE_COMMAND: Mark(keep, n, x->start, x->end); break;
            case MEPML_INLINE_TEXT:
                if (x->inner_start > x->start) Mark(keep, n, x->start, x->inner_start + 1);  // an escape
                break;
            default:
                Mark(keep, n, x->start, x->inner_start);
                Mark(keep, n, x->inner_end, x->end);
                if (!MarkKeep(&x->children, depth + 1, keep, n, comments)) return false;
                break;
        }
    }
    return true;
}

// The words of `s` (prose already parsed into `ins`, offsets into `s`),
// appended to *toks; false (nothing to fill) when an inline comment sits
// inside a construct.
static bool Tokens(StrView s, const MepmlInlines *ins, Toks *toks) {
    const size_t n = s.len;
    char *keep = xcalloc(n ? n : 1, 1);
    MepmlIntPairs comments = {NULL, 0, 0};
    if (!MarkKeep(ins, 0, keep, (int)n, &comments)) {
        free(keep);
        free(comments.items);
        return false;
    }
    size_t i = 0, c = 0;
    Str w = STR_INIT;
    while (i < n) {
        if (IsBlank(s.ptr[i]) && !keep[i]) {
            ++i;
            continue;
        }
        if (c < comments.len && (int)i >= comments.items[c].first) {
            const int z = comments.items[c].second > (int)i ? comments.items[c].second : (int)i;
            const size_t e = (size_t)z;
            ToksPush(toks, RTrim(Sub(s, i, e - i)), true);
            i = e;
            ++c;
            continue;
        }
        str_clear(&w);
        while (i < n && !(IsBlank(s.ptr[i]) && !keep[i])) {
            if (c < comments.len && (int)i == comments.items[c].first) break;
            if (IsBlank(s.ptr[i])) {
                // Whitespace inside a construct that can't break: a line
                // break in it (it was written over two lines) is a space.
                size_t j = i;
                bool nl = false;
                for (; j < n && IsBlank(s.ptr[j]) && keep[j]; ++j)
                    if (s.ptr[j] == '\n') nl = true;
                if (nl) {
                    str_push(&w, ' ');
                    i = j;
                    continue;
                }
            }
            str_push(&w, s.ptr[i++]);
        }
        if (w.len > 0) ToksPush(toks, V(&w), false);
    }
    str_free(&w);
    free(keep);
    free(comments.items);
    return true;
}

// Whether a line may start with `w`: it has to still read as a line of
// prose, not open a heading, list, table, comment, block or close a slide.
typedef struct LineStarts {
    StrMap cache;  // word -> bool
} LineStarts;

static bool Prose(StrView line) {
    MepmlDocument d;
    mepml_document_init(&d);
    mepml_parse(&line, 1, false, &d);
    const bool ok = d.blocks.len == 1 && d.blocks.items[0].kind == MEPML_BLOCK_PARAGRAPH;
    mepml_document_free(&d);
    return ok;
}

static bool LineStartsOk(void *ctx, StrView w) {
    LineStarts *ls = ctx;
    const bool *cached = strmap_get(&ls->cache, w);
    if (cached) return *cached;
    bool ok = w.len > 0 && w.ptr[0] != '|' && w.ptr[0] != '/' && w.ptr[0] != ')' && w.ptr[0] != '}';
    if (ok) {
        Str a = str_from(w), b = str_from(w);
        str_append_cstr(&a, " x");
        str_append_cstr(&b, " x)");
        ok = Prose(w) && Prose(V(&a)) && Prose(V(&b));
        str_free(&a);
        str_free(&b);
    }
    *(bool *)strmap_put(&ls->cache, w, NULL) = ok;
    return ok;
}

// What may not start a comment's line: it would turn into a callout, a
// header line or a results marker.
static bool CommentLineStartOk(void *ctx, StrView w) {
    (void)ctx;
    if (w.len == 0 || w.ptr[0] == '?' || StartsWith(w, "result_")) return false;
    StrView kw = w;
    if (kw.len > 0 && kw.ptr[kw.len - 1] == ':') kw.len--;
    size_t n = 0;
    const char *const *keys = mepml_callout_keywords(&n);
    for (size_t k = 0; k < n; k++)
        if (sv_eq(sv_from_cstr(keys[k]), kw)) return false;
    return true;
}

typedef bool (*OkFn)(void *ctx, StrView w);

// lead + the words joined by single spaces.
static void TextOf(StrView lead, const StrList *ws, Str *s) {
    str_set(s, lead);
    for (size_t k = 0; k < ws->len; ++k) {
        if (k) str_push(s, ' ');
        str_append(s, V(&ws->items[k]));
    }
}

typedef struct Filler {
    Lines *out;
    StrList line;
    Str lead;
    StrView rest;
} Filler;

static void Finish(Filler *f, StrView s) {
    strlist_push(f->out, RTrim(s));
    str_set(&f->lead, f->rest);
    strlist_free(&f->line);
}

// Greedy fill: words go on the line until the next would pass `width`. A
// word that may not start a line takes the word before it down with it,
// or, when that can't start one either, stays on the long line. Appended
// to *out.
static void Fill(const Toks *toks, StrView first, StrView rest, int width, OkFn ok, void *ctx, Lines *out) {
    const size_t before = out->len;
    Filler f;
    f.out = out;
    f.line = (StrList)STRLIST_INIT;
    f.lead = str_from(first);
    f.rest = rest;
    Str s = STR_INIT;
    for (size_t q = 0; q < toks->len; q++) {
        const Tok *t = &toks->items[q];
        if (t->comment) {
            TextOf(V(&f.lead), &f.line, &s);
            if (f.line.len > 0) str_push(&s, ' ');
            str_append(&s, V(&t->text));
            Finish(&f, V(&s));
            continue;
        }
        if (f.line.len == 0) {
            strlist_push(&f.line, V(&t->text));
            continue;
        }
        strlist_push(&f.line, V(&t->text));  // `with`
        TextOf(V(&f.lead), &f.line, &s);
        if (Cols(V(&s)) <= width) continue;
        str_free(&f.line.items[--f.line.len]);  // back to `line`
        if (ok(ctx, V(&t->text))) {
            TextOf(V(&f.lead), &f.line, &s);
            Finish(&f, V(&s));
            strlist_push(&f.line, V(&t->text));
        } else if (f.line.len >= 2 && ok(ctx, V(&f.line.items[f.line.len - 1]))) {
            Str carried = f.line.items[--f.line.len];
            TextOf(V(&f.lead), &f.line, &s);
            Finish(&f, V(&s));
            strlist_push(&f.line, V(&carried));
            strlist_push(&f.line, V(&t->text));
            str_free(&carried);
        } else {
            strlist_push(&f.line, V(&t->text));
        }
    }
    if (f.line.len > 0) {
        TextOf(V(&f.lead), &f.line, &s);
        Finish(&f, V(&s));
    }
    if (out->len == before) strlist_push(out, RTrim(first));
    str_free(&s);
    str_free(&f.lead);
    strlist_free(&f.line);
}

typedef struct Formatter {
    const Lines *src;
    int width;
    LineStarts starts;
} Formatter;

static StrView SrcLine(const Formatter *f, int i) { return V(&f->src->items[i]); }

// Prose (one paragraph, or one list item's text) refilled, appended to
// *out; false to leave it as written.
static bool FillProse(Formatter *f, StrView text, StrView first, StrView rest, Lines *out) {
    MepmlInlines ins = {NULL, 0, 0};
    mepml_parse_inlines(text, NULL, &ins);
    Toks toks = {NULL, 0, 0};
    const bool ok = Tokens(text, &ins, &toks);
    mepml_inlines_free(&ins);
    if (ok) Fill(&toks, first, rest, f->width, LineStartsOk, &f->starts, out);
    ToksFree(&toks);
    return ok;
}

static bool Paragraph(Formatter *f, const MepmlBlock *b, Lines *out) {
    const StrView first = LeadingSpace(SrcLine(f, b->line_start));
    return FillProse(f, Trim(V(&b->text)), first, first, out);
}

static bool List(Formatter *f, const MepmlBlock *b, Lines *out) {
    for (size_t k = 0; k < b->items.len; ++k) {
        const MepmlListItem *it = &b->items.items[k];
        const int rel = it->line - b->line_start;
        if (rel < 0 || (size_t)rel >= b->line_offsets.len) return false;
        const int line_off = b->line_offsets.items[rel];
        const StrView marker_line = SrcLine(f, it->line);
        const int col = it->content_start - line_off;
        if (col < 0 || (size_t)col > marker_line.len) return false;
        Str prefix = str_from(sv_make(marker_line.ptr, (size_t)col));
        if (prefix.len > 0 && prefix.ptr[prefix.len - 1] != ' ') str_push(&prefix, ' ');
        // (HEAD's substr would throw for a start past the text; the parser
        // never makes one.)
        const StrView content = it->content_end > it->content_start
                                    ? Sub(V(&b->text), (size_t)it->content_start, (size_t)(it->content_end - it->content_start))
                                    : sv_make("", 0);
        Str blank = STR_INIT;
        Blanked(V(&prefix), &blank);
        const bool ok = FillProse(f, content, V(&prefix), V(&blank), out);
        str_free(&blank);
        str_free(&prefix);
        if (!ok) return false;
    }
    // Lines before the first item (none: a list starts with one) or a
    // count that came out wrong would lose text; leave such a list be.
    if (b->items.len == 0 || b->items.items[0].line != b->line_start) return false;
    return true;
}

static bool Overflows(const Formatter *f, const MepmlBlock *b) {
    for (int i = b->line_start; i <= b->line_end; ++i)
        if (Cols(RTrim(SrcLine(f, i))) > f->width) return true;
    return false;
}

static bool IsDigitC(char c) { return isdigit((unsigned char)c) != 0; }

// A comment run refilled, paragraph by paragraph: an empty `//` line
// separates them, and a line indented past the `// ` or starting like
// a list item keeps its own start (ascii art, code, a list in a
// comment).
static bool Comment(Formatter *f, const MepmlBlock *b, Lines *out) {
    if (!Overflows(f, b)) return false;
    Toks para = {NULL, 0, 0};
    Str lead = STR_INIT, tmp = STR_INIT;
    bool ok = true;
#define FLUSH()                                                                       \
    do {                                                                              \
        if (para.len > 0) {                                                           \
            Fill(&para, V(&lead), V(&lead), f->width, CommentLineStartOk, NULL, out); \
            ToksFree(&para);                                                          \
        }                                                                             \
    } while (0)
    for (int i = b->line_start; i <= b->line_end; ++i) {
        const StrView l = SrcLine(f, i);
        const size_t p = Find(l, "//", 0);
        if (p == SV_NPOS) {
            ok = false;
            break;
        }
        StrView body = Sub(l, p + 2, SV_NPOS);
        if (body.len > 0 && body.ptr[0] == ' ') body = Sub(body, 1, SV_NPOS);
        bool listy = false;
        if (body.len > 0) {
            if (StartsWith(body, "- ") || StartsWith(body, "* ")) {
                listy = true;
            } else if (IsDigitC(body.ptr[0])) {
                size_t q = 0;
                while (q < body.len && body.ptr[q] >= '0' && body.ptr[q] <= '9') ++q;
                listy = q < body.len && (body.ptr[q] == '.' || body.ptr[q] == ')');
            }
        }
        if (Trim(body).len == 0) {
            FLUSH();
            str_set(&tmp, sv_make(l.ptr, p));
            str_append_cstr(&tmp, "//");
            strlist_push(out, RTrim(V(&tmp)));
            continue;
        }
        if (body.ptr[0] == ' ' || body.ptr[0] == '\t') {
            FLUSH();
            strlist_push(out, RTrim(l));
            continue;
        }
        if (listy || para.len == 0) {
            FLUSH();
            str_set(&lead, sv_make(l.ptr, p));
            str_append_cstr(&lead, "// ");
        }
        size_t a = 0;
        while (a < body.len) {
            while (a < body.len && IsBlank(body.ptr[a])) ++a;
            size_t z = a;
            while (z < body.len && !IsBlank(body.ptr[z])) ++z;
            if (z > a) ToksPush(&para, sv_make(body.ptr + a, z - a), false);
            a = z;
        }
    }
    if (ok) FLUSH();
#undef FLUSH
    ToksFree(&para);
    str_free(&lead);
    str_free(&tmp);
    return ok;
}

// `// KEYWORD: text` and the `//` lines after it, refilled as one
// paragraph after the keyword.
static bool Callout(Formatter *f, const MepmlBlock *b, Lines *out) {
    if (!Overflows(f, b)) return false;
    const StrView l0 = SrcLine(f, b->line_start);
    const size_t slashes = Find(l0, "//", 0);
    if (slashes == SV_NPOS) return false;
    const size_t colon = FindChar(l0, ':', slashes + 2);
    if (colon == SV_NPOS) return false;
    Str body = str_from(V(&b->text));  // leaders blanked, as the parser reads it
    for (int i = b->line_start + 1; i <= b->line_end; ++i) {
        const StrView l = SrcLine(f, i);
        const size_t p = Find(l, "//", 0);
        if (p == SV_NPOS) {
            str_free(&body);
            return false;
        }
        const size_t off = (size_t)b->line_offsets.items[i - b->line_start];
        for (size_t q = 0; q < p + 2; ++q)
            if (off + q < body.len) body.ptr[off + q] = ' ';  // (always inside: the parser's offsets)
    }
    const StrView text = Sub(V(&body), colon + 1, SV_NPOS);
    MepmlInlines ins = {NULL, 0, 0};
    mepml_parse_inlines(text, NULL, &ins);
    Toks toks = {NULL, 0, 0};
    bool ok = Tokens(text, &ins, &toks);
    mepml_inlines_free(&ins);
    for (size_t k = 0; ok && k < toks.len; k++)
        if (toks.items[k].comment) ok = false;
    if (ok) {
        Str first = str_from(sv_make(l0.ptr, colon + 1)), rest = str_from(sv_make(l0.ptr, slashes));
        str_push(&first, ' ');
        str_append_cstr(&rest, "// ");
        Fill(&toks, V(&first), V(&rest), f->width, CommentLineStartOk, NULL, out);
        str_free(&first);
        str_free(&rest);
    }
    ToksFree(&toks);
    str_free(&body);
    return ok;
}

static bool AllOf(StrView s, const char *set) {
    for (size_t i = 0; i < s.len; i++)
        if (s.ptr[i] == '\0' || !strchr(set, s.ptr[i])) return false;
    return true;
}

static void PushRepeat(Str *s, char c, int n) {
    for (int k = 0; k < n; k++) str_push(s, c);
}

// Columns padded to line the pipes up. Only a table whose rows all have
// both outer pipes: rows without them keep the way they were written.
static bool Table(Formatter *f, const MepmlBlock *b, Lines *out) {
    const int last = b->rows_end >= b->line_start ? b->rows_end : b->line_end;
    struct {
        StrList *items;
        size_t len, cap;
    } cells = {NULL, 0, 0};
    MepmlBools sep = {NULL, 0, 0};
    bool ok = true;
    for (int i = b->line_start; ok && i <= last; ++i) {
        const StrView l = SrcLine(f, i);
        const StrView t = Trim(l);
        if (t.len < 2 || t.ptr[0] != '|' || t.ptr[t.len - 1] != '|' || t.ptr[t.len - 2] == '\\') {
            ok = false;
            break;
        }
        StrList row = STRLIST_INIT;
        bool is_sep = true;
        MepmlIntPairs tc = {NULL, 0, 0};
        mepml_table_cells(l, &tc);
        for (size_t k = 0; k < tc.len; k++) {
            const StrView v = Trim(Sub(l, (size_t)tc.items[k].first, (size_t)(tc.items[k].second - tc.items[k].first)));
            strlist_push(&row, v);
            if (v.len == 0 || !AllOf(v, "-:=")) is_sep = false;
        }
        free(tc.items);
        if (row.len == 0) {
            strlist_free(&row);
            ok = false;
            break;
        }
        array_push(&cells, row);
        array_push(&sep, is_sep && i > b->line_start);
    }
    if (ok) {
        size_t ncol = 0;
        for (size_t r = 0; r < cells.len; r++)
            if (cells.items[r].len > ncol) ncol = cells.items[r].len;
        int *w = xmalloc((ncol ? ncol : 1) * sizeof *w);
        for (size_t c = 0; c < ncol; c++) w[c] = 3;
        for (size_t r = 0; r < cells.len; ++r)
            if (!sep.items[r])
                for (size_t c = 0; c < cells.items[r].len; ++c) {
                    const int n = Cols(V(&cells.items[r].items[c]));
                    if (n > w[c]) w[c] = n;
                }
        const StrView indent = LeadingSpace(SrcLine(f, b->line_start));
        Str line = STR_INIT;
        for (size_t r = 0; r < cells.len; ++r) {
            str_set(&line, indent);
            str_push(&line, '|');
            for (size_t c = 0; c < cells.items[r].len; ++c) {
                const StrView v = V(&cells.items[r].items[c]);
                const int pad = w[c] - Cols(v);
                str_push(&line, ' ');
                if (sep.items[r]) {
                    const bool left = v.ptr[0] == ':', right = v.len > 1 && v.ptr[v.len - 1] == ':';
                    const char ch = memchr(v.ptr, '=', v.len) ? '=' : '-';
                    const int dashes = w[c] - (left ? 1 : 0) - (right ? 1 : 0);
                    if (left) str_push(&line, ':');
                    PushRepeat(&line, ch, dashes > 1 ? dashes : 1);
                    if (right) str_push(&line, ':');
                } else {
                    const MepmlAlign a = c < b->aligns.len ? b->aligns.items[c] : MEPML_ALIGN_DEFAULT;
                    const int lead = a == MEPML_ALIGN_RIGHT ? pad : a == MEPML_ALIGN_CENTER ? pad / 2 : 0;
                    PushRepeat(&line, ' ', lead);
                    str_append(&line, v);
                    PushRepeat(&line, ' ', pad - lead);
                }
                str_append_cstr(&line, " |");
            }
            strlist_push(out, V(&line));
        }
        str_free(&line);
        free(w);
        for (int i = last + 1; i <= b->line_end; ++i) strlist_push(out, RTrim(SrcLine(f, i)));
    }
    for (size_t r = 0; r < cells.len; r++) strlist_free(&cells.items[r]);
    free(cells.items);
    free(sep.items);
    return ok;
}

// `\abstract(` ... `)`: each paragraph inside refilled.
static bool Abstract(Formatter *f, const MepmlBlock *b, Lines *out) {
    if (!sv_eq(Trim(SrcLine(f, b->line_start)), SV_LIT("\\abstract(")) || !sv_eq(Trim(SrcLine(f, b->line_end)), SV_LIT(")")) ||
        b->line_end - b->line_start < 2)
        return false;
    Lines o = STRLIST_INIT;
    strlist_push(&o, RTrim(SrcLine(f, b->line_start)));
    int i = b->line_start + 1;
    Str joined = STR_INIT;
    while (i < b->line_end) {
        if (Trim(SrcLine(f, i)).len == 0) {
            if (o.len > 0 && o.items[o.len - 1].len > 0 && o.len > 1) strlist_push(&o, SV_LIT(""));
            ++i;
            continue;
        }
        int j = i;
        while (j + 1 < b->line_end && Trim(SrcLine(f, j + 1)).len > 0) ++j;
        const StrView first = LeadingSpace(SrcLine(f, i));
        str_clear(&joined);
        Join(f->src, (size_t)i, (size_t)j, &joined);
        if (!FillProse(f, Trim(V(&joined)), first, first, &o)) {
            str_free(&joined);
            strlist_free(&o);
            return false;
        }
        i = j + 1;
    }
    str_free(&joined);
    if (o.items[o.len - 1].len == 0) str_free(&o.items[--o.len]);
    strlist_push(&o, RTrim(SrcLine(f, b->line_end)));
    LinesAppend(out, &o);
    strlist_free(&o);
    return true;
}

typedef struct Edit {
    int first, last;  // lines of the original, inclusive
    Lines lines;
} Edit;
typedef struct Edits {
    Edit *items;
    size_t len;
    size_t cap;
} Edits;

static void Apply(const Lines *src, const Edits *edits, const bool *use, Lines *out) {
    int at = 0;
    for (size_t k = 0; k < edits->len; ++k) {
        if (!use[k]) continue;
        const Edit *e = &edits->items[k];
        for (; at < e->first; ++at) strlist_push(out, V(&src->items[at]));
        LinesAppend(out, &e->lines);
        at = e->last + 1;
    }
    for (; at < (int)src->len; ++at) strlist_push(out, V(&src->items[at]));
}

void mepml_document_signature(const MepmlDocument *doc, Str *s) {
    str_append_cstr(s, "title=");
    Norm(V(&doc->title), s);
    str_push(s, '\n');
    for (size_t k = 0; k < doc->meta.len; k++) {
        str_append_cstr(s, "meta ");
        str_append(s, V(&doc->meta.items[k].name));
        str_push(s, '=');
        Norm(V(&doc->meta.items[k].value), s);
        str_push(s, '\n');
    }
    for (size_t k = 0; k < doc->options.len; k++) {
        str_append_cstr(s, "opt ");
        str_append(s, V(&doc->options.items[k].name));
        str_push(s, '=');
        str_append(s, V(&doc->options.items[k].value.s));
        str_push(s, '\n');
    }
    for (size_t k = 0; k < doc->commands.len; k++) {
        const MepmlUserCommand *c = &doc->commands.items[k];
        str_append_cstr(s, "cmd ");
        str_append(s, V(&c->name));
        str_push(s, '(');
        for (size_t q = 0; q < c->params.len; q++) {
            str_append(s, V(&c->params.items[q]));
            str_push(s, ',');
        }
        str_append_cstr(s, ")=");
        Norm(V(&c->body), s);
        str_push(s, '\n');
    }
    for (size_t k = 0; k < doc->cite_order.len; k++) {
        str_append_cstr(s, "cite ");
        str_append(s, V(&doc->cite_order.items[k]));
        str_push(s, '\n');
    }
    str_appendf(s, "footnotes=%d\n", doc->footnote_count);
    for (size_t k = 0; k < doc->blocks.len; k++) {
        BlockSig(&doc->blocks.items[k], s);
        str_push(s, '\n');
    }
    for (size_t k = 0; k < doc->diagnostics.len; k++) {
        const MepmlDiagnostic *d = &doc->diagnostics.items[k];
        // Messages can name a line number, which formatting may move.
        str_appendf(s, "diag %d ", (int)d->severity);
        for (size_t q = 0; q < d->message.len; q++)
            if (!isdigit((unsigned char)d->message.ptr[q])) str_push(s, d->message.ptr[q]);
        str_push(s, '\n');
    }
}

void mepml_format_document_result_init(MepmlFormatDocumentResult *r) {
    r->ok = true;
    str_init(&r->text);
    str_init(&r->error);
    r->error_line = 0;
    r->kept = 0;
}

void mepml_format_document_result_free(MepmlFormatDocumentResult *r) {
    str_free(&r->text);
    str_free(&r->error);
}

static void ParseLines(const Lines *lines, MepmlDocument *d) {
    StrView *v = xmalloc((lines->len ? lines->len : 1) * sizeof *v);
    for (size_t k = 0; k < lines->len; k++) v[k] = V(&lines->items[k]);
    mepml_document_init(d);
    mepml_parse(v, lines->len, false, d);
    free(v);
}

static void Signature(const Lines *lines, Str *out) {
    MepmlDocument d;
    ParseLines(lines, &d);
    mepml_document_signature(&d, out);
    mepml_document_free(&d);
}

typedef struct Check {
    const Lines *src;
    const Edits *edits;
    StrView want;
} Check;

static bool Same(const Check *c, const bool *u) {
    Lines applied = STRLIST_INIT;
    Apply(c->src, c->edits, u, &applied);
    Str sig = STR_INIT;
    Signature(&applied, &sig);
    const bool same = sv_eq(V(&sig), c->want);
    str_free(&sig);
    strlist_free(&applied);
    return same;
}

// Adds an edit when `lines` differ from src's [first, last]; takes `lines`.
static void Add(Edits *edits, const Lines *src, int first, int last, Lines *lines) {
    if (!LinesEqual(src, (size_t)first, (size_t)(last - first + 1), lines)) {
        Edit e;
        e.first = first;
        e.last = last;
        e.lines = *lines;
        array_push(edits, e);
    } else {
        strlist_free(lines);
    }
    *lines = (StrList)STRLIST_INIT;
}

static int EditFirstLess(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const int x = ((const Edit *)a)->first, y = ((const Edit *)b)->first;
    return x < y ? -1 : x > y ? 1 : 0;
}

void mepml_format_document(StrView text, const MepmlFormatDocumentOptions *opt, MepmlFormatDocumentResult *res) {
    mepml_format_document_result_init(res);
    const int width_opt = opt ? opt->width : 80;
    Lines src = STRLIST_INIT;
    SplitLines(text, &src);
    const int n = (int)src.len;
    MepmlDocument doc;
    ParseLines(&src, &doc);
    Str want = STR_INIT;
    mepml_document_signature(&doc, &want);

    // Lines formatting leaves exactly as they are: code blocks whole (with
    // their results -- a markdown region's blocks are a program's output),
    // and the blocks whose text is verbatim.
    bool *frozen = xcalloc((size_t)(n > 0 ? n : 1), sizeof *frozen);
    bool *in_block = xcalloc((size_t)(n > 0 ? n : 1), sizeof *in_block);
    for (size_t k = 0; k < doc.blocks.len; k++) {
        const MepmlBlock *b = &doc.blocks.items[k];
        if (b->origin.len > 0) continue;
        for (int i = b->line_start > 0 ? b->line_start : 0; i <= (n - 1 < b->line_end ? n - 1 : b->line_end); ++i) in_block[i] = true;
        int fa = 0, fz = -1;
        switch (b->kind) {
            case MEPML_BLOCK_CODE:
                fa = b->line_start;
                fz = b->line_end > b->result_line_end ? b->line_end : b->result_line_end;
                break;
            case MEPML_BLOCK_DEFINE:
            case MEPML_BLOCK_RAW:
            case MEPML_BLOCK_COMMAND:
            case MEPML_BLOCK_HTML:
            case MEPML_BLOCK_SVG:
            case MEPML_BLOCK_CITATION:
                fa = b->line_start;
                fz = b->line_end;
                break;
            default: break;
        }
        for (int i = fa > 0 ? fa : 0; i <= (n - 1 < fz ? n - 1 : fz); ++i) frozen[i] = true;
    }

    Formatter f;
    f.src = &src;
    f.width = width_opt > 20 ? width_opt : 20;
    strmap_init(&f.starts.cache, sizeof(bool));
    Edits edits = {NULL, 0, 0};
    for (size_t k = 0; k < doc.blocks.len; k++) {
        const MepmlBlock *b = &doc.blocks.items[k];
        if (b->origin.len > 0 || b->line_start < 0 || b->line_end >= n || b->line_end < b->line_start) continue;
        if (frozen[b->line_start]) continue;
        Lines out = STRLIST_INIT;
        bool done = false;
        switch (b->kind) {
            case MEPML_BLOCK_PARAGRAPH: done = Paragraph(&f, b, &out); break;
            case MEPML_BLOCK_LIST: done = List(&f, b, &out); break;
            case MEPML_BLOCK_COMMENT: done = Comment(&f, b, &out); break;
            case MEPML_BLOCK_CALLOUT: done = Callout(&f, b, &out); break;
            case MEPML_BLOCK_TABLE: done = Table(&f, b, &out); break;
            case MEPML_BLOCK_ABSTRACT: done = Abstract(&f, b, &out); break;
            default: break;
        }
        if (!done) {
            strlist_free(&out);
            for (int i = b->line_start; i <= b->line_end; ++i) strlist_push(&out, RTrim(V(&src.items[i])));
        }
        Add(&edits, &src, b->line_start, b->line_end, &out);
    }
    // Blank lines between blocks: one where there were several, none at
    // the top or the bottom of the file.
    for (int i = 0; i < n;) {
        if (in_block[i] || frozen[i] || Trim(V(&src.items[i])).len > 0) {
            ++i;
            continue;
        }
        int j = i;
        while (j + 1 < n && !in_block[j + 1] && !frozen[j + 1] && Trim(V(&src.items[j + 1])).len == 0) ++j;
        Lines out = STRLIST_INIT;
        if (!(i == 0 || j == n - 1)) strlist_push(&out, SV_LIT(""));
        Add(&edits, &src, i, j, &out);
        i = j + 1;
    }
    sort_like_std(edits.items, edits.len, sizeof *edits.items, EditFirstLess, NULL);

    // The self-check. Normally everything passes at once; when it doesn't,
    // each change is tried on its own and the ones that alter the document
    // are dropped -- then the rest together, adding them one at a time
    // should two that pass alone still clash.
    const size_t ne = edits.len;
    bool *use = xmalloc((ne ? ne : 1) * sizeof *use);
    for (size_t k = 0; k < ne; k++) use[k] = true;
    Check c = {&src, &edits, V(&want)};
    if (!Same(&c, use)) {
        bool *one = xcalloc(ne ? ne : 1, sizeof *one);
        for (size_t k = 0; k < ne; ++k) {
            one[k] = true;
            use[k] = Same(&c, one);
            one[k] = false;
        }
        free(one);
        if (!Same(&c, use)) {
            bool *acc = xcalloc(ne ? ne : 1, sizeof *acc);
            for (size_t k = 0; k < ne; ++k) {
                if (!use[k]) continue;
                acc[k] = true;
                if (!Same(&c, acc)) acc[k] = false;
            }
            memcpy(use, acc, (ne ? ne : 1) * sizeof *use);
            free(acc);
        }
        for (size_t k = 0; k < ne; k++)
            if (!use[k]) ++res->kept;
    }
    Lines out = STRLIST_INIT;
    Apply(&src, &edits, use, &out);
    for (size_t k = 0; k < out.len; k++) {
        str_append(&res->text, V(&out.items[k]));
        str_push(&res->text, '\n');
    }
    strlist_free(&out);
    free(use);
    for (size_t k = 0; k < edits.len; k++) strlist_free(&edits.items[k].lines);
    free(edits.items);
    strmap_free(&f.starts.cache);
    free(frozen);
    free(in_block);
    str_free(&want);
    mepml_document_free(&doc);
    strlist_free(&src);
}
