// mepml_doc.h: the presentation view's pages (mepml_presentation_pages)
// and the prose filling it is built on (mepml_fill_prose,
// mepml_prose_columns).

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/sort.h"
#include "base/str.h"
#include "mepml_doc.h"
#include "mepml_doc_internal.h"

// ---------------------------------------------------------------------------
// The presentation view's pages.

typedef ARRAY(const MepmlInline *) InlinePtrs;

// Every citation in `ins` (recursively), as the source range it covers.
static void collect_cites(const MepmlInlines *ins, InlinePtrs *out) {
    for (size_t i = 0; i < ins->len; i++) {
        const MepmlInline *x = &ins->items[i];
        if (x->kind == MEPML_INLINE_CITE || x->kind == MEPML_INLINE_CITEP) array_push(out, x);
        else collect_cites(&x->children, out);
    }
}

static bool name_in(StrView name, const char *const *set, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (sv_eq(name, sv_from_cstr(set[i]))) return true;
    return false;
}

static int imax(int a, int b) { return a > b ? a : b; }
static int imin(int a, int b) { return a < b ? a : b; }

// About how many columns TeX source takes typeset, erring wide (a line
// that ends early reads better than one broken mid-word): a command is one
// symbol (or nothing, for the ones that only style or space), a binary
// operator or relation takes the room either side of it too, braces and
// sub/superscript marks take none, and the fragment is set a little apart
// from the text round it.
static int math_columns(StrView tex) {
    static const char *const kSilent[] = {
        "hat", "bar", "tilde", "vec", "dot", "ddot", "overline", "underline", "widehat", "widetilde", "mathrm",
        "mathbf", "mathit", "mathsf", "mathtt", "mathcal", "mathbb", "boldsymbol", "text", "textrm", "textbf",
        "textit", "operatorname", "left", "right", "big", "Big", "bigg", "Bigg", ",", ";", "!", "displaystyle",
        "limits", "nolimits", "frac", "dfrac", "tfrac", "sqrt", "overset", "underset", "underbrace", "overbrace"};
    static const char *const kRelations[] = {"le", "leq", "ge", "geq", "ne", "neq", "approx", "sim", "equiv",
                                             "pm", "mp", "times", "cdot", "in", "notin", "subset", "to",
                                             "mid", "propto", "sim", "simeq", "cong"};
    double w = 0;
    for (size_t i = 0; i < tex.len;) {
        const char c = tex.ptr[i];
        if (c == '\\') {
            size_t j = i + 1;
            while (j < tex.len && mepml__is_alpha(tex.ptr[j])) ++j;
            if (j == i + 1 && j < tex.len) ++j;  // \, \{ ...
            const StrView name = sv_make(tex.ptr + i + 1, j - i - 1);
            if (sv_eq(name, SV_LIT("quad"))) w += 2;
            else if (sv_eq(name, SV_LIT("qquad"))) w += 4;
            else if (name_in(name, kRelations, sizeof kRelations / sizeof *kRelations)) w += 3;
            else if (!name_in(name, kSilent, sizeof kSilent / sizeof *kSilent)) w += 1;
            i = j;
            continue;
        }
        if (c == '=' || c == '+' || c == '-' || c == '<' || c == '>') w += 3;
        else if (c != '{' && c != '}' && c != '^' && c != '_' && c != ' ' && c != '$' &&
                 ((unsigned char)c & 0xC0) != 0x80)
            w += 1;
        ++i;
    }
    return (int)ceil(w * 1.2) + 2;
}

// Whether any of `ins` is maths whose source spans lines of b->text.
static bool multi_line_math(const MepmlBlock *b, const MepmlInlines *ins) {
    for (size_t i = 0; i < ins->len; i++) {
        const MepmlInline *x = &ins->items[i];
        if (x->kind == MEPML_INLINE_MATH) {
            const size_t found = sv_find_char(str_view(&b->text), '\n', (size_t)imax(0, x->start));
            if (found != SV_NPOS && found < (size_t)imax(0, x->end)) return true;
        }
        if (multi_line_math(b, &x->children)) return true;
    }
    return false;
}

typedef struct Widths {
    int *width;
    bool *keep;
    int size;
} Widths;

static void zero_widths(Widths *w, int from, int to) {
    for (int k = imax(from, 0); k < imin(to, w->size); ++k) w->width[k] = 0;
}

static void walk_widths(Widths *w, const MepmlInlines *ins);

// An inline's markup concealed, its content as it is.
static void walk_inner(Widths *w, const MepmlInline *x, int a, int z) {
    if (x->kind != MEPML_INLINE_TEXT) {
        zero_widths(w, a, x->inner_start);
        zero_widths(w, x->inner_end, z);
    } else if (x->inner_start > a) {
        zero_widths(w, a, x->inner_start);  // an escape's backslash
    }
    walk_widths(w, &x->children);
}

static void walk_widths(Widths *w, const MepmlInlines *ins) {
    for (size_t i = 0; i < ins->len; i++) {
        const MepmlInline *x = &ins->items[i];
        const int a = imax(0, x->start), z = imin(w->size, x->end);
        if (z <= a) continue;
        int whole = -1;
        switch (x->kind) {
            case MEPML_INLINE_MATH: whole = math_columns(str_view(&x->text)); break;
            case MEPML_INLINE_FOOTNOTE: {
                char buf[16];
                whole = snprintf(buf, sizeof buf, "%d", imax(1, x->number));
                break;
            }
            case MEPML_INLINE_COMMENT: zero_widths(w, a, z); break;
            case MEPML_INLINE_VERBATIM:
            case MEPML_INLINE_LINK:
            case MEPML_INLINE_CITE:
            case MEPML_INLINE_CITEP:
                for (int k = a; k < z; ++k) w->keep[k] = true;
                walk_inner(w, x, a, z);  // (and on as any other)
                break;
            default: walk_inner(w, x, a, z); break;
        }
        if (whole >= 0) {
            zero_widths(w, a, z);
            w->width[a] = whole;
            for (int k = a; k < z; ++k) w->keep[k] = true;
        }
    }
}

// Each byte's width in `s` as the editor draws it concealed, and which
// bytes a line may not break inside of. Free with widths_free.
static void concealed_widths(StrView s, Widths *w) {
    w->size = (int)s.len;
    w->width = (int *)xcalloc(s.len ? s.len : 1, sizeof(int));
    w->keep = (bool *)xcalloc(s.len ? s.len : 1, sizeof(bool));
    for (size_t i = 0; i < s.len; ++i)
        if (((unsigned char)s.ptr[i] & 0xC0) != 0x80) w->width[i] = 1;
    MepmlInlines ins = {NULL, 0, 0};
    mepml_parse_inlines(s, NULL, &ins);
    walk_widths(w, &ins);
    mepml_inlines_free(&ins);
}

static void widths_free(Widths *w) {
    free(w->width);
    free(w->keep);
}

// Text set as plain prose (a header value, a citation label): as it is
// when it reads as plain text, else with every markup character escaped
// (an escape's backslash is concealed, but leaves a gap where it was).
// Appended to *out.
static void plain_prose(StrView s, Str *out) {
    bool plain = true;
    MepmlInlines ins = {NULL, 0, 0};
    mepml_parse_inlines(s, NULL, &ins);
    for (size_t i = 0; i < ins.len; i++)
        plain = plain && ins.items[i].kind == MEPML_INLINE_TEXT && ins.items[i].inner_start == ins.items[i].start;
    mepml_inlines_free(&ins);
    if (plain && (s.len == 0 || (s.ptr[0] != '>' && s.ptr[0] != '-' && s.ptr[0] != '/'))) {
        str_append(out, s);
        return;
    }
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        // (strchr finds the terminator for a NUL byte: that is escaped too.)
        if (strchr("*~_^,<>|=-+!`[\\$/", c) != NULL) str_push(out, '\\');
        str_push(out, c);
    }
}

int mepml_prose_columns(StrView line) {
    Widths w;
    concealed_widths(line, &w);
    int cols = 0;
    for (int k = 0; k < w.size; k++) cols += w.width[k];
    widths_free(&w);
    return cols;
}

void mepml_fill_prose(StrView text, int cols, StrView first, StrView rest, StrList *out) {
    Widths w;
    concealed_widths(text, &w);
    const size_t base = out->len;
    const int n = (int)text.len;
    int at = 0;
    while (at < n && text.ptr[at] == ' ') ++at;
    while (at < n) {
        const StrView lead = out->len == base ? first : rest;
        const int room = imax(8, cols - (int)lead.len);
        // The last blank this line can end at, else the first after it (a
        // word longer than the line runs over).
        int used = 0, fits = -1, k = at;
        for (; k < n; ++k) {
            if (text.ptr[k] == ' ' && !w.keep[k] && k > at) {
                if (used > room) break;
                fits = k;
            }
            used += w.width[k];
        }
        const int cut = k >= n && used <= room ? n : fits >= 0 ? fits : k;
        int end = cut;
        while (end > at && text.ptr[end - 1] == ' ') --end;
        Str line = str_from(lead);
        str_append(&line, sv_make(text.ptr + at, (size_t)(end - at)));
        array_push(out, line);
        at = cut;
        while (at < n && text.ptr[at] == ' ') ++at;
    }
    if (out->len == base) strlist_push(out, first);
    widths_free(&w);
}

// A reader that expands the commands in what it reads (for the tags the
// view has).
typedef struct ExpandedRead {
    const MepmlReader *read;
    const MepmlCommands *commands;
} ExpandedRead;

static const StrView kTags[] = {{"present", 7}, {"slides", 6}};

static StrView *views_of(const StrList *l) {
    StrView *v = (StrView *)xmalloc((l->len ? l->len : 1) * sizeof(StrView));
    for (size_t i = 0; i < l->len; i++) v[i] = str_view(&l->items[i]);
    return v;
}

static bool expanded_read_fn(void *ctx, StrView path, StrList *lines) {
    const ExpandedRead *e = (const ExpandedRead *)ctx;
    if (!e->read || !e->read->fn || !e->read->fn(e->read->ctx, path, lines)) return false;
    StrView *v = views_of(lines);
    StrList expanded = STRLIST_INIT;
    mepml_expand_commands(v, lines->len, e->commands, kTags, 2, NULL, &expanded);
    free(v);
    strlist_free(lines);
    *lines = expanded;
    return true;
}

// An edit of a line of text: [a, z) becomes `with`.
typedef struct TextEdit {
    int a, z;
    Str with;
} TextEdit;
typedef ARRAY(TextEdit) TextEdits;

static void text_edits_free(TextEdits *l) {
    for (size_t i = 0; i < l->len; i++) str_free(&l->items[i].with);
    array_free(l);
}

// (Later starts first.)
static int cmp_edit_start_desc(const void *x, const void *y, void *ctx) {
    (void)ctx;
    const int a = ((const TextEdit *)x)->a, b = ((const TextEdit *)y)->a;
    return a > b ? -1 : a < b ? 1 : 0;
}

// A code block's emitted line j that opens its fence, and the fence it is
// in the document as written (std::map<size_t, int>: one per j, sorted).
typedef struct FenceAt {
    size_t j;
    int fence;
} FenceAt;
typedef ARRAY(FenceAt) FenceAts;

// Everything the page keeps about one line of the slide (k in [from, to]),
// the C++'s maps keyed by line, folded into one entry per key.
typedef struct LineInfo {
    int key;
    StrList insert;  // replacement lines, before the line
    FenceAts fences;
    bool has_block;
    MepmlShown block;
    bool has_live;
    size_t live;
    bool has_output;
    size_t out_first, out_second;
    TextEdits cites;  // (col range), label
    bool has_alt;
    Str alt;
    bool layout, box_open, box_close;
} LineInfo;
typedef ARRAY(LineInfo) LineInfos;

static void line_infos_free(LineInfos *l) {
    for (size_t i = 0; i < l->len; i++) {
        LineInfo *e = &l->items[i];
        strlist_free(&e->insert);
        array_free(&e->fences);
        text_edits_free(&e->cites);
        str_free(&e->alt);
    }
    array_free(l);
}

static LineInfo *line_find(const LineInfos *l, int key) {
    size_t lo = 0, hi = l->len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (l->items[mid].key < key) lo = mid + 1;
        else hi = mid;
    }
    return lo < l->len && l->items[lo].key == key ? &l->items[lo] : NULL;
}

static LineInfo *line_get(LineInfos *l, int key) {
    size_t lo = 0, hi = l->len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (l->items[mid].key < key) lo = mid + 1;
        else hi = mid;
    }
    if (lo < l->len && l->items[lo].key == key) return &l->items[lo];
    LineInfo e;
    memset(&e, 0, sizeof e);
    e.key = key;
    mepml_shown_init(&e.block);
    array_insert(l, lo, e);
    return &l->items[lo];
}

static void fence_set(FenceAts *f, size_t j, int fence) {
    size_t lo = 0;
    while (lo < f->len && f->items[lo].j < j) lo++;
    if (lo < f->len && f->items[lo].j == j) {
        f->items[lo].fence = fence;
        return;
    }
    const FenceAt e = {j, fence};
    array_insert(f, lo, e);
}

static const FenceAt *fence_find(const FenceAts *f, size_t j) {
    for (size_t i = 0; i < f->len; i++)
        if (f->items[i].j == j) return &f->items[i];
    return NULL;
}

// What one slide is being turned into a page with.
typedef struct PageCtx {
    const MepmlDocument *doc;
    int from, to;
    bool *drop;
    LineInfos lines;
} PageCtx;

static void drop_lines(PageCtx *c, int a, int b) {
    for (int k = imax(a, c->from); k <= imin(b, c->to); ++k) c->drop[k - c->from] = true;
}

static void note_cites(PageCtx *c, const MepmlBlock *b, const MepmlInlines *ins) {
    InlinePtrs found = ARRAY_INIT;
    collect_cites(ins, &found);
    for (size_t i = 0; i < found.len; i++) {
        const MepmlInline *x = found.items[i];
        const MepmlPos a = mepml_block_offset_to_pos(b, x->start), z = mepml_block_offset_to_pos(b, x->end);
        if (a.line != z.line) continue;
        TextEdit e = {a.col, z.col, STR_INIT};
        mepml_cite_label(c->doc, str_view(&x->text), x->kind == MEPML_INLINE_CITEP, &e.with);
        LineInfo *info = line_get(&c->lines, a.line);
        array_push(&info->cites, e);
    }
    array_free(&found);
}

static void collect_comments(const MepmlInlines *xs, TextEdits *edits) {
    for (size_t i = 0; i < xs->len; i++) {
        const MepmlInline *x = &xs->items[i];
        if (x->kind == MEPML_INLINE_COMMENT) {
            const TextEdit e = {x->start, x->end, STR_INIT};
            array_push(edits, e);
        } else {
            collect_comments(&x->children, edits);
        }
    }
}

// [from, to) of b->text as one line: its citations rendered, its
// comments gone and its line breaks (and indentation) single blanks.
// Appended to *one.
static void prose(PageCtx *c, const MepmlBlock *b, int from_off, int to_off, const MepmlInlines *ins, Str *one) {
    TextEdits edits = ARRAY_INIT;
    InlinePtrs found = ARRAY_INIT;
    collect_cites(ins, &found);
    for (size_t i = 0; i < found.len; i++) {
        const MepmlInline *x = found.items[i];
        Str label = STR_INIT;
        mepml_cite_label(c->doc, str_view(&x->text), x->kind == MEPML_INLINE_CITEP, &label);
        TextEdit e = {x->start, x->end, STR_INIT};
        plain_prose(str_view(&label), &e.with);
        str_free(&label);
        array_push(&edits, e);
    }
    array_free(&found);
    collect_comments(ins, &edits);
    sort_like_std(edits.items, edits.len, sizeof *edits.items, cmp_edit_start_desc, NULL);
    Str t = str_from(mepml__sub(str_view(&b->text), from_off, to_off));
    for (size_t i = 0; i < edits.len; i++) {
        const int a = edits.items[i].a - from_off, z = edits.items[i].z - from_off;
        if (a < 0 || z > (int)t.len || a > z) continue;
        str_erase(&t, (size_t)a, (size_t)(z - a));
        str_insert(&t, (size_t)a, str_view(&edits.items[i].with));
    }
    text_edits_free(&edits);
    bool blank = false;
    const size_t start = one->len;
    for (size_t i = 0; i < t.len; i++) {
        const char ch = t.ptr[i];
        if (ch == '\n' || ch == '\r' || ch == '\t' || ch == ' ') {
            blank = true;
            continue;
        }
        if (blank && one->len != start) str_push(one, ' ');
        blank = false;
        str_push(one, ch);
    }
    str_free(&t);
}

// Appends the lines `text` fills (mepml_fill_prose) to *out.
static void push_filled(StrView text, int cols, StrView first, StrView rest, StrList *out) {
    StrList filled = STRLIST_INIT;
    mepml_fill_prose(text, cols, first, rest, &filled);
    for (size_t i = 0; i < filled.len; i++) array_push(out, filled.items[i]);
    free(filled.items);
}

static void push_str(StrList *l, Str *s) { array_push(l, *s), *s = (Str)STR_INIT; }

// The page's lines as they are emitted: (a column marker's row is drawn
// empty: no blank line beside it. So is a fence of a block's output,
// which has no card.)
typedef struct Emit {
    StrList out;
    bool after_marker;
} Emit;

static bool blank_line(StrView s) { return mepml__trim(s).len == 0; }

static void emit(Emit *e, StrView line, bool marker) {
    const bool blank = blank_line(line);
    if (blank && (e->out.len == 0 || e->after_marker || blank_line(str_view(&array_last(&e->out))))) return;
    if (marker && e->out.len > 0 && blank_line(str_view(&array_last(&e->out)))) str_free(&e->out.items[--e->out.len]);
    strlist_push(&e->out, line);
    e->after_marker = marker;
}

static void pop_blank_tail(StrList *out) {
    while (out->len > 0 && blank_line(str_view(&array_last(out)))) str_free(&out->items[--out->len]);
}

typedef ARRAY(int) IntList;
typedef struct ColSpan {
    size_t first, second;
} ColSpan;
typedef ARRAY(ColSpan) ColSpans;

static void code_block(PageCtx *c, const MepmlBlock *b, const StrList *ex, const IntList *source_fences,
                       size_t *code_seen) {
    const MepmlDocument *doc = c->doc;
    const int source_fence = *code_seen < source_fences->len ? source_fences->items[*code_seen] : -1;
    ++*code_seen;
    bool code = true, results = true;
    mepml_code_exports(doc, b, &code, &results, SV_LIT("results"));
    bool as_code = true, as_results = true;
    mepml_code_exports(doc, b, &as_code, &as_results, SV_LIT("code"));
    const bool unspecified = code != as_code || results != as_results;
    const bool has_results = b->result_line_start >= 0;
    // Nothing to show of a block never run: its code, then.
    if (unspecified && !has_results) code = true;
    drop_lines(c, b->line_start, b->line_end);
    if (sv_eq(str_view(&b->result_format), SV_LIT("markdown")) && b->result_line_end > b->line_end)
        drop_lines(c, b->result_line_end, b->result_line_end);  // the closing marker
    LineInfo *info = line_get(&c->lines, b->line_start);
    StrList *out = &info->insert;
    const bool html = sv_eq(str_view(&b->result_format), SV_LIT("html"));
    Str res_kind = STR_INIT;
    for (size_t i = 0; i < b->options.len; i++) {
        const MepmlOption *o = &b->options.items[i];
        const StrView nm = str_view(&o->name);
        if (mepml__lower_eq(nm, "results") || (mepml__lower_eq(nm, "output") && res_kind.len == 0)) {
            str_clear(&res_kind);
            mepml__lower(mepml__trim(str_view(&o->value.s)), &res_kind);
        }
    }
    Str lang_l = STR_INIT;
    mepml__lower(str_view(&b->lang), &lang_l);
    const StrView rk = str_view(&res_kind), ll = str_view(&lang_l);
    MepmlShown shown;
    mepml_shown_init(&shown);
    shown.source_fence = source_fence;
    shown.code = code;
    // (A program in a terminal too: an exec block, or
    // results=terminal / results=exec.)
    shown.live = sv_eq(rk, SV_LIT("web")) || sv_eq(rk, SV_LIT("app")) || sv_eq(rk, SV_LIT("exec-gui")) ||
                 sv_eq(ll, SV_LIT("exec-gui")) || sv_eq(ll, SV_LIT("gui")) || sv_eq(ll, SV_LIT("exec")) ||
                 sv_eq(ll, SV_LIT("executable")) || sv_eq(rk, SV_LIT("terminal")) || sv_eq(rk, SV_LIT("exec"));
    str_free(&res_kind);
    str_free(&lang_l);
    const bool html_result = html && results && has_results;
    if (code || html_result) {
        // An html result is drawn as part of its block, so
        // it keeps a fence (bare when the code is hidden).
        if (code && source_fence >= 0) fence_set(&info->fences, out->len, source_fence);
        if (html_result) {
            if (!info->has_output) info->has_output = true, info->out_second = 0;
            info->out_first = code ? (size_t)-1 : out->len;
        }
        Str fence = str_from(SV_LIT("```"));
        if (html_result) {
            str_push(&fence, '{');
            str_append(&fence, str_view(&b->lang));
            str_append(&fence, SV_LIT(", results=html}"));
        } else {
            str_append(&fence, str_view(&b->lang));
        }
        push_str(out, &fence);
        if (code)
            for (int k = b->code_line_start; k <= b->code_line_end; ++k) strlist_push(out, str_view(&ex->items[k]));
        strlist_push(out, SV_LIT("```"));
        if (html_result) {
            for (int k = b->result_line_start; k <= b->result_line_end; ++k) strlist_push(out, str_view(&ex->items[k]));
            info->out_second = out->len - 1;
        }
    }
    if (results && has_results && !html && !sv_eq(str_view(&b->result_format), SV_LIT("markdown"))) {
        StrList text = STRLIST_INIT;
        for (size_t i = 0; i < b->result_lines.len; i++) {
            Str img = STR_INIT;
            const bool is_img = mepml_result_image_path(str_view(&b->result_lines.items[i]), &img, NULL);
            str_free(&img);
            if (is_img) continue;
            strlist_push(&text, str_view(&b->result_lines.items[i]));
        }
        pop_blank_tail(&text);
        if (text.len > 0) {
            if (out->len > 0) strlist_push(out, SV_LIT(""));
            // A program running in a window: the window is
            // drawn under this fence (Editor::MepmlScan).
            if (sv_eq(str_view(&b->result_format), SV_LIT("gui"))) info->has_live = true, info->live = out->len;
            if (!info->has_output) info->has_output = true, info->out_second = 0;
            info->out_first = out->len;
            strlist_push(out, SV_LIT("```"));
            for (size_t i = 0; i < text.len; i++) {
                // A line of just ``` would end the fence early.
                if (sv_eq(mepml__trim(str_view(&text.items[i])), SV_LIT("```"))) str_insert(&text.items[i], 0, SV_LIT(" "));
                strlist_push(out, str_view(&text.items[i]));
            }
            info->out_second = out->len;
            strlist_push(out, SV_LIT("```"));
        }
        strlist_free(&text);
        if (b->result_images.len > 0 && out->len > 0) strlist_push(out, SV_LIT(""));
        for (size_t i = 0; i < b->result_images.len; i++) {
            Str l = str_from(SV_LIT("\\image("));
            str_append(&l, str_view(&b->result_images.items[i].text));
            str_push(&l, ')');
            push_str(out, &l);
        }
    }
    // A live block with nothing to show yet (never run):
    // a line saying how to start it, so the slide has it.
    if (shown.live && out->len == 0) {
        info->has_output = true;
        info->out_first = 0;
        info->out_second = 2;
        strlist_push(out, SV_LIT("```"));
        strlist_push(out, SV_LIT("(not running -- C-c C-c starts it)"));
        strlist_push(out, SV_LIT("```"));
    }
    if (out->len > 0) {
        info->has_block = true;
        info->block = shown;
    }
    // Its caption follows whatever is left of it.
    if (out->len > 0 && b->caption_line >= 0)
        for (int k = b->caption_line; k <= b->caption_line_end; ++k) strlist_push(out, str_view(&ex->items[k]));
}

static void make_page(const MepmlDocument *doc, const MepmlDocument *as_written, const MepmlSlides *written,
                      const MepmlSlides *slides, size_t si, const StrList *ex, const MepmlBools *export_hidden,
                      int wrap_cols, MepmlPresentationPage *page) {
    const MepmlSlide *sl = &slides->items[si];
    page->number = sl->number;
    str_set(&page->title, str_view(&sl->title));
    if (si < written->len) {
        page->source_line = written->items[si].line_start;
        page->source_end = written->items[si].line_end;
    }
    // What becomes of each line of the slide: kept (with its citations
    // rendered), dropped, or replaced by lines of its own.
    PageCtx c;
    c.doc = doc;
    c.from = sl->line_start + 1;
    c.to = sl->closed ? sl->line_end - 1 : sl->line_end;
    const int count = imax(0, c.to - c.from + 1);
    c.drop = (bool *)xcalloc((size_t)count + 1, sizeof(bool));
    c.lines = (LineInfos)ARRAY_INIT;
    IntList source_fences = ARRAY_INIT;
    if (si < written->len)
        for (size_t i = written->items[si].first_block; i < written->items[si].last_block; ++i) {
            const MepmlBlock *w = &as_written->blocks.items[i];
            if (w->kind == MEPML_BLOCK_CODE && w->origin.len == 0) array_push(&source_fences, w->code_line_start - 1);
        }
    size_t code_seen = 0;
    // What is in a column is filled to the column's width (a row of
    // columns inside a column is not set side by side: its content has
    // the width of the column around it).
    const size_t nblocks = doc->blocks.len;
    int *column_wrap = (int *)xcalloc(nblocks + 1, sizeof(int));  // block -> the columns it is filled to
    bool *has_wrap = (bool *)xcalloc(nblocks + 1, sizeof(bool));
    if (wrap_cols > 0) {
        for (size_t i = sl->first_block; i < sl->last_block; ++i) {
            const MepmlBlock *row = &doc->blocks.items[i];
            if (row->origin.len != 0 || row->kind != MEPML_BLOCK_LAYOUT_BEGIN || !sv_eq(str_view(&row->keyword), SV_LIT("columns")))
                continue;
            // Its columns: the \column( blocks one level in, up to its `)`.
            IntList percents = ARRAY_INIT;
            ColSpans spans = ARRAY_INIT;  // each column's blocks [first, last)
            size_t end = i + 1;
            for (int depth = 1; end < sl->last_block && depth > 0; ++end) {
                const MepmlBlock *cb = &doc->blocks.items[end];
                if (cb->kind == MEPML_BLOCK_BOX_BEGIN && !cb->box_closed) ++depth;
                if (cb->kind == MEPML_BLOCK_LAYOUT_BEGIN) {
                    if (depth == 1 && sv_eq(str_view(&cb->keyword), SV_LIT("column"))) {
                        array_push(&percents, mepml_column_percent(cb));
                        const ColSpan s = {end + 1, end + 1};
                        array_push(&spans, s);
                    }
                    ++depth;
                }
                if (cb->kind == MEPML_BLOCK_BOX_END || cb->kind == MEPML_BLOCK_LAYOUT_END) --depth;
                if (spans.len > 0 && depth >= 1) array_last(&spans).second = end + 1;
            }
            MepmlInts widths = {NULL, 0, 0};
            mepml_column_cols(percents.items, percents.len, wrap_cols, 2, &widths);
            for (size_t k = 0; k < spans.len; ++k)
                for (size_t j = spans.items[k].first; j < spans.items[k].second; ++j) {
                    column_wrap[j] = widths.items[k];
                    has_wrap[j] = true;
                }
            free(widths.items);
            array_free(&percents);
            array_free(&spans);
            i = end - 1;
        }
    }
    for (size_t i = sl->first_block; i < sl->last_block; ++i) {
        const MepmlBlock *b = &doc->blocks.items[i];
        if (b->origin.len != 0 || b->kind == MEPML_BLOCK_SLIDE_BEGIN || b->kind == MEPML_BLOCK_SLIDE_END) continue;
        if (export_hidden->items[i]) {
            drop_lines(&c, b->line_start, b->line_end);
            continue;
        }
        const int wrap = has_wrap[i] ? column_wrap[i] : wrap_cols;
        // Alt text is for a reader who cannot see the slide: it is in
        // the exports' tags, not on the page an audience looks at.
        // (What it says is kept beside the page, MepmlPresentationPage::alts.)
        if (b->alt_line >= 0) {
            drop_lines(&c, b->alt_line, b->alt_line_end);
            LineInfo *e = line_get(&c.lines, b->alt_line);
            e->has_alt = true;
            str_set(&e->alt, str_view(&b->alt));
        }
        switch (b->kind) {
            case MEPML_BLOCK_COMMENT:
            case MEPML_BLOCK_CALLOUT:
            case MEPML_BLOCK_META:
            case MEPML_BLOCK_DEFINE:
            case MEPML_BLOCK_RAW:
            case MEPML_BLOCK_CITATION: drop_lines(&c, b->line_start, b->line_end); break;
            // (The editor sets the columns side by side from their
            // markers, which stay.)
            case MEPML_BLOCK_LAYOUT_BEGIN:
            case MEPML_BLOCK_LAYOUT_END: line_get(&c.lines, b->line_start)->layout = true; break;
            case MEPML_BLOCK_BOX_BEGIN:
                // (Text after the title's comma runs on as a paragraph,
                // and is followed like one.)
                if (!b->box_closed && b->inlines.len == 0) line_get(&c.lines, b->line_end)->box_open = true;
                break;
            case MEPML_BLOCK_BOX_END: line_get(&c.lines, b->line_start)->box_close = true; break;
            case MEPML_BLOCK_TABLE_OF_CONTENTS: {
                drop_lines(&c, b->line_start, b->line_end);
                StrList *out = &line_get(&c.lines, b->line_start)->insert;
                for (size_t t = 0; t < slides->len; t++)
                    if (slides->items[t].title.len != 0) {
                        Str l = str_from(SV_LIT("- "));
                        plain_prose(str_view(&slides->items[t].title), &l);
                        push_str(out, &l);
                    }
                break;
            }
            case MEPML_BLOCK_BIBLIOGRAPHY: {
                drop_lines(&c, b->line_start, b->line_end);
                StrList *out = &line_get(&c.lines, b->line_start)->insert;
                int k = 0;
                for (size_t ki = 0; ki < doc->cite_order.len; ki++) {
                    // (The C++ took doc.citations.at(key): every key in
                    // cite_order has a citation, so it never threw.)
                    const MepmlCitation *cit = mepml_document_citation(doc, str_view(&doc->cite_order.items[ki]));
                    if (!cit) continue;
                    MepmlBibEntryParts e = {STR_INIT, STR_INIT, STR_INIT};
                    mepml_bib_entry(cit, &e);
                    Str entry = str_printf("%d. ", ++k);
                    plain_prose(str_view(&e.lead), &entry);
                    if (e.title.len != 0) {
                        str_push(&entry, '~');
                        plain_prose(str_view(&e.title), &entry);
                        str_push(&entry, '~');
                    }
                    plain_prose(str_view(&e.rest), &entry);
                    push_str(out, &entry);
                    mepml_bib_entry_parts_free(&e);
                }
                break;
            }
            case MEPML_BLOCK_CODE: code_block(&c, b, ex, &source_fences, &code_seen); break;
            case MEPML_BLOCK_PARAGRAPH:
                // Maths written over several lines is drawn over them
                // (a matrix, say): such a paragraph keeps its lines.
                if (wrap_cols > 0 && !multi_line_math(b, &b->inlines)) {
                    drop_lines(&c, b->line_start, b->line_end);
                    StrList *out = &line_get(&c.lines, b->line_start)->insert;
                    Str one = STR_INIT;
                    prose(&c, b, 0, (int)b->text.len, &b->inlines, &one);
                    push_filled(str_view(&one), wrap, SV_LIT(""), SV_LIT(""), out);
                    str_free(&one);
                } else {
                    note_cites(&c, b, &b->inlines);
                }
                break;
            case MEPML_BLOCK_LIST:
                if (wrap_cols > 0) {
                    drop_lines(&c, b->line_start, b->line_end);
                    for (size_t ii = 0; ii < b->items.len; ii++) {
                        const MepmlListItem *it = &b->items.items[ii];
                        const int line_at = b->line_offsets.items[it->line - b->line_start];
                        const StrView marker = mepml__sub(str_view(&b->text), line_at, it->content_start);
                        Str pad = STR_INIT;
                        for (size_t s = 0; s < marker.len; s++) str_push(&pad, ' ');
                        Str one = STR_INIT;
                        prose(&c, b, it->content_start, it->content_end, &it->content, &one);
                        // (Looked up again: prose may have added lines.)
                        StrList *out = &line_get(&c.lines, b->line_start)->insert;
                        push_filled(str_view(&one), wrap, marker, str_view(&pad), out);
                        str_free(&one);
                        str_free(&pad);
                    }
                } else {
                    for (size_t ii = 0; ii < b->items.len; ii++) note_cites(&c, b, &b->items.items[ii].content);
                }
                break;
            case MEPML_BLOCK_TABLE:
                for (size_t r = 0; r < b->rows.len; r++)
                    for (size_t k = 0; k < b->rows.items[r].len; k++) note_cites(&c, b, &b->rows.items[r].items[k].content);
                note_cites(&c, b, &b->caption_inlines);
                break;
            default:
                note_cites(&c, b, &b->inlines);
                note_cites(&c, b, &b->caption_inlines);
                break;
        }
    }
    // Result markers of a Markdown result whose block isn't on this
    // page's lines, and any stray comment line between blocks.
    for (int k = c.from; k <= c.to; ++k) {
        const StrView t = mepml__trim(str_view(&ex->items[k]));
        if (sv_starts_with(t, SV_LIT("// result_end"))) c.drop[k - c.from] = true;
    }

    Emit e = {STRLIST_INIT, false};
    for (int k = c.from; k <= c.to; ++k) {
        LineInfo *info = line_find(&c.lines, k);
        if (info && info->insert.len > 0) {
            // A replacement is a block of its own: blank lines around it.
            emit(&e, SV_LIT(""), false);
            MepmlShown sh;
            if (info->has_block) sh = info->block;
            else mepml_shown_init(&sh);
            sh.first = -1;
            for (size_t j = 0; j < info->insert.len; ++j) {
                const bool opens = info->has_output && info->out_first == j;
                const bool closes = info->has_output && info->out_second == j;
                emit(&e, str_view(&info->insert.items[j]), opens || closes);
                // (Where it landed: an output's fence takes the
                // place of a blank line before it.)
                const int at = (int)e.out.len - 1;
                if (sh.first < 0) sh.first = at;
                const FenceAt *f = fence_find(&info->fences, j);
                if (f) {
                    const MepmlIntPair p = {at, f->fence};
                    array_push(&page->code_blocks, p);
                }
                if (info->has_live && info->live == j) sh.live_fence = at;
                if (opens) array_push(&page->outputs, at);
            }
            sh.last = (int)e.out.len - 1;
            if (info->has_block) array_push(&page->blocks, sh);
            emit(&e, SV_LIT(""), false);
        }
        // An alt text describes what was just put on the page.
        if (info && info->has_alt) {
            int last = (int)e.out.len - 1;
            while (last >= 0 && blank_line(str_view(&e.out.items[last]))) --last;
            if (last >= 0) {
                MepmlLineText a;
                a.line = last;
                a.text = str_from(str_view(&info->alt));
                array_push(&page->alts, a);
            }
        }
        if (c.drop[k - c.from]) continue;
        Str line = str_from(str_view(&ex->items[k]));
        if (info && info->layout) {
            pop_blank_tail(&e.out);
            push_str(&e.out, &line);
            e.after_marker = true;
            continue;
        }
        if (info && info->cites.len > 0) {
            TextEdits *rs = &info->cites;
            sort_like_std(rs->items, rs->len, sizeof *rs->items, cmp_edit_start_desc, NULL);
            for (size_t r = 0; r < rs->len; r++) {
                const int a = rs->items[r].a, z = rs->items[r].z;
                if (a < 0 || z > (int)line.len) continue;
                // (std::string::replace: a count past the end stops there.)
                size_t cnt = (size_t)z - (size_t)a;
                if ((size_t)a > line.len) continue;  // (out_of_range in the C++; a <= z here always)
                if (cnt > line.len - (size_t)a) cnt = line.len - (size_t)a;
                Str with = STR_INIT;
                plain_prose(str_view(&rs->items[r].with), &with);
                str_erase(&line, (size_t)a, cnt);
                str_insert(&line, (size_t)a, str_view(&with));
                str_free(&with);
            }
        }
        emit(&e, str_view(&line), info && info->box_close);
        str_free(&line);
        if (info && info->box_open) e.after_marker = true;
    }
    pop_blank_tail(&e.out);
    page->lines = e.out;
    free(column_wrap);
    free(has_wrap);
    array_free(&source_fences);
    line_infos_free(&c.lines);
    free(c.drop);
}

void mepml_presentation_pages(StrView file, const StrView *lines, size_t n, const MepmlReader *read, int wrap_cols,
                              MepmlPresentationPages *out) {
    // Where each slide is in the buffer as written; the pages come from the
    // document with its commands expanded, whose lines differ.
    MepmlDocument as_written;
    mepml_document_init(&as_written);
    mepml_parse(lines, n, false, &as_written);
    MepmlSlides written = {NULL, 0, 0};
    mepml_slides(&as_written, (int)n, &written);
    MepmlCommands commands = {NULL, 0, 0};
    {
        MepmlDocument with_imports;
        mepml_document_init(&with_imports);
        mepml_parse_with_imports(file, lines, n, read, &with_imports);
        mepml_commands_copy(&commands, &with_imports.commands);
        mepml_document_free(&with_imports);
    }
    const ExpandedRead er = {read, &commands};
    const MepmlReader expanded_read = {expanded_read_fn, (void *)&er};
    StrList ex = STRLIST_INIT;
    mepml_expand_commands(lines, n, &commands, kTags, 2, NULL, &ex);
    StrView *exv = views_of(&ex);
    MepmlDocument doc;
    mepml_document_init(&doc);
    mepml_parse_with_imports(file, exv, ex.len, &expanded_read, &doc);
    free(exv);
    const int nlines = (int)ex.len;
    MepmlSlides slides = {NULL, 0, 0};
    mepml_slides(&doc, nlines, &slides);
    MepmlBools export_hidden = {NULL, 0, 0};
    mepml_export_hidden(&doc, &export_hidden);

    Str subtitle = STR_INIT, author = STR_INIT, date = STR_INIT;
    mepml_meta_value(&doc, SV_LIT("subtitle"), &subtitle);
    mepml_meta_value(&doc, SV_LIT("author"), &author);
    mepml_meta_value(&doc, SV_LIT("date"), &date);
    if (mepml_is_presentation(&doc) && (doc.title.len != 0 || subtitle.len != 0 || author.len != 0)) {
        MepmlPresentationPage p;
        mepml_presentation_page_init(&p);
        str_set(&p.title, str_view(&doc.title));
        if (doc.title.len != 0) {
            Str l = str_from(SV_LIT("> "));
            plain_prose(str_view(&doc.title), &l);
            push_str(&p.lines, &l);
        }
        if (subtitle.len != 0) {
            if (p.lines.len != 0) strlist_push(&p.lines, SV_LIT(""));
            Str l = str_from(SV_LIT(">"));
            plain_prose(str_view(&subtitle), &l);
            str_push(&l, '<');
            push_str(&p.lines, &l);
        }
        if (author.len != 0 || date.len != 0) {
            if (p.lines.len != 0) strlist_push(&p.lines, SV_LIT(""));
            if (author.len != 0) {
                Str l = STR_INIT;
                plain_prose(str_view(&author), &l);
                if (date.len != 0) str_append(&l, SV_LIT("  "));
                push_str(&p.lines, &l);
            }
            if (date.len != 0) {
                Str l = str_from(SV_LIT("~"));
                plain_prose(str_view(&date), &l);
                str_push(&l, '~');
                push_str(&p.lines, &l);
            }
        }
        array_push(out, p);
    }
    str_free(&subtitle);
    str_free(&author);
    str_free(&date);

    for (size_t si = 0; si < slides.len; ++si) {
        MepmlPresentationPage page;
        mepml_presentation_page_init(&page);
        make_page(&doc, &as_written, &written, &slides, si, &ex, &export_hidden, wrap_cols, &page);
        array_push(out, page);
    }

    free(export_hidden.items);
    mepml_slides_free(&slides);
    mepml_document_free(&doc);
    strlist_free(&ex);
    mepml_commands_free(&commands);
    mepml_slides_free(&written);
    mepml_document_free(&as_written);
}
