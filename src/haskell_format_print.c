// The Haskell formatter's printing monad: ormolu's R (Printer/Internal.hs),
// its layout combinators (Printer/Combinators.hs) and comment placement
// (Printer/Comments.hs), over tree-sitter-haskell nodes.
#include "haskell_format_internal.h"

#include <stdlib.h>
#include <string.h>

// --- output -----------------------------------------------------------------

static int text_width(StrView t) { return (int)utf8_count(t); }

static void newline_raw(Hf *h) {
    if (h->req != HF_AFTER_NEWLINE && h->req != HF_REQ_NEWLINE && h->req != HF_VERY_BEGINNING)
        str_push(&h->out, '\n');
    h->col = 0;
    h->line_indent = 0;
    h->line_atom_end_row = -1;
    switch (h->req) {
    case HF_AFTER_NEWLINE:
    case HF_REQ_NEWLINE: h->req = HF_REQ_NEWLINE; break;
    case HF_VERY_BEGINNING: break;
    default: h->req = HF_AFTER_NEWLINE; break;
    }
}

typedef enum SpitType { SPIT_SIMPLE, SPIT_INTERFERING, SPIT_ATOM, SPIT_COMMENT } SpitType;

static void spit(Hf *h, StrView text, SpitType type) {
    if (text.len == 0) return;
    if (type == SPIT_INTERFERING && h->pending.len) hf_newline(h);
    HfReq req = h->req;
    if (req == HF_REQ_NEWLINE) {
        h->req = HF_REQ_NOTHING;
        if (type == SPIT_COMMENT) newline_raw(h);
        else hf_newline(h);
        req = HF_REQ_NOTHING;
    }
    const bool at_start = h->col == 0;
    const int spaces = at_start ? h->indent : (req == HF_REQ_SPACE ? 1 : 0);
    for (int i = 0; i < spaces; ++i) str_push(&h->out, ' ');
    str_append(&h->out, text);
    h->col += spaces + text_width(text);
    if (at_start) h->line_indent = h->indent;
    if (type == SPIT_ATOM && h->enclosing.len) h->line_atom_end_row = array_last(&h->enclosing).end_row;
    h->req = HF_REQ_NOTHING;
    if (type != SPIT_COMMENT && h->pending.len == 0) h->mark = HF_MARK_NONE;
}

void hf_txt(Hf *h, StrView text) { spit(h, text, SPIT_SIMPLE); }
void hf_txt_c(Hf *h, const char *text) { spit(h, sv_from_cstr(text), SPIT_SIMPLE); }
void hf_atom(Hf *h, StrView text) { spit(h, text, SPIT_ATOM); }
void hf_interfering(Hf *h, const char *text) { spit(h, sv_from_cstr(text), SPIT_INTERFERING); }

void hf_space(Hf *h) {
    if (h->req == HF_REQ_NOTHING) h->req = HF_REQ_SPACE;
}

void hf_newline(Hf *h) {
    const int indent = h->line_indent;
    if (h->pending.len == 0) {
        newline_raw(h);
        return;
    }
    if (h->pending.items[0].same_line) hf_space(h);
    else newline_raw(h);
    const int saved = h->indent;
    for (size_t i = 0; i < h->pending.len; ++i) {
        h->indent = indent;
        if (h->pending.items[i].text.len) spit(h, str_view(&h->pending.items[i].text), SPIT_COMMENT);
        newline_raw(h);
    }
    h->indent = saved;
    for (size_t i = 0; i < h->pending.len; ++i) str_free(&h->pending.items[i].text);
    array_clear(&h->pending);
}

void hf_breakpoint(Hf *h) {
    if (h->multiline) hf_newline(h);
    else hf_space(h);
}

void hf_breakpoint_tight(Hf *h) {
    if (h->multiline) hf_newline(h);
}

int hf_inci_begin(Hf *h) {
    const int saved = h->indent;
    h->indent += 2;
    return saved;
}

void hf_sitcc_begin(Hf *h) {
    const int c = h->col + (h->req == HF_REQ_SPACE ? 1 : 0);
    if (c > h->indent) h->indent = c;
}

void hf_fail(Hf *h, TSNode at, const char *why) {
    if (h->failed) return;
    h->failed = true;
    str_set(&h->error, sv_from_cstr(why));
    h->error_line = ts_node_is_null(at) ? 0 : (int)ts_node_start_point(at).row + 1;
}

// --- nodes ------------------------------------------------------------------

StrView hf_text(const Hf *h, TSNode n) {
    const uint32_t s = ts_node_start_byte(n), e = ts_node_end_byte(n);
    return sv_make(h->src.ptr + s, e - s);
}

HfSpan hf_span(TSNode n) {
    const TSPoint s = ts_node_start_point(n), e = ts_node_end_point(n);
    return (HfSpan){(int)s.row, (int)s.column, (int)e.row, (int)e.column, ts_node_start_byte(n), ts_node_end_byte(n)};
}

bool hf_one_line(TSNode n) { return ts_node_start_point(n).row == ts_node_end_point(n).row; }

bool hf_is(TSNode n, const char *type) { return !ts_node_is_null(n) && strcmp(ts_node_type(n), type) == 0; }

bool hf_is_extra(TSNode n) {
    const char *t = ts_node_type(n);
    return ts_node_is_extra(n) || !strcmp(t, "comment") || !strcmp(t, "haddock") || !strcmp(t, "pragma") ||
           !strcmp(t, "cpp");
}

TSNode hf_field(TSNode n, const char *field) {
    return ts_node_child_by_field_name(n, field, (uint32_t)strlen(field));
}

size_t hf_children(TSNode n, TSNode *out, size_t cap) {
    size_t k = 0;
    const uint32_t count = ts_node_named_child_count(n);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_named_child(n, i);
        if (hf_is_extra(c)) continue;
        if (k < cap) out[k] = c;
        ++k;
    }
    return k;
}

bool hf_same_line(TSNode a, TSNode b) { return ts_node_end_point(a).row == ts_node_start_point(b).row; }

// --- comments ---------------------------------------------------------------

static HfComment *next_unused(Hf *h) {
    while (h->next_comment < h->comments.len && h->comments.items[h->next_comment].lines.len == 0) ++h->next_comment;
    return h->next_comment < h->comments.len ? &h->comments.items[h->next_comment] : NULL;
}

static void consume(Hf *h, HfComment *c) {
    (void)h;
    strlist_free(&c->lines); // len 0 marks it used
}

static bool needs_newline_before(const Hf *h, const HfComment *c) {
    if (h->mark == HF_MARK_NONE) return false;
    return c->start_row > h->mark_span.end_row + 1;
}

static void set_comment_mark(Hf *h, const HfComment *c) {
    h->mark = HF_MARK_COMMENT;
    h->mark_span = (HfSpan){c->start_row, c->start_col, c->end_row, 0, c->start, c->end};
}

static void spit_comment_now(Hf *h, HfComment *c) {
    const HfCtx saved = hf_save(h);
    hf_sitcc_begin(h);
    for (size_t i = 0; i < c->lines.len; ++i) {
        if (i) hf_newline(h);
        hf_txt(h, str_view(&c->lines.items[i]));
    }
    hf_restore(h, saved);
    set_comment_mark(h, c);
    consume(h, c);
}

void hf_spit_comment(Hf *h, HfComment *c) { spit_comment_now(h, c); }

static void spit_comment_pending(Hf *h, HfComment *c, bool same_line) {
    for (size_t i = 0; i < c->lines.len; ++i) {
        HfPending p = {same_line, str_from(str_view(&c->lines.items[i]))};
        array_push(&h->pending, p);
    }
    set_comment_mark(h, c);
    consume(h, c);
}

void hf_spit_preceding(Hf *h, uint32_t before, int row) {
    for (;;) {
        HfComment *c = next_unused(h);
        if (!c || c->end > before) return;
        const bool needs_newline = h->line_atom_end_row >= 0 && h->line_atom_end_row != c->start_row;
        if (needs_newline || needs_newline_before(h, c)) hf_newline(h);
        const int end_row = c->end_row;
        spit_comment_now(h, c);
        if (end_row == row) hf_space(h);
        else hf_newline(h);
    }
}

// The start of the first code token at or after a byte (ormolu's span
// stream: the next element of the AST).
static uint32_t next_code_start(const Hf *h, uint32_t from, bool *found) {
    size_t lo = 0, hi = h->leaves.len;
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (h->leaves.items[mid] < from) lo = mid + 1;
        else hi = mid;
    }
    *found = lo < h->leaves.len;
    return *found ? h->leaves.items[lo] : 0;
}

static const HfSpan *enclosing_not(const Hf *h, HfSpan ref) {
    for (size_t i = h->enclosing.len; i-- > 0;) {
        const HfSpan *s = &h->enclosing.items[i];
        if (s->start != ref.start || s->end != ref.end) return s;
    }
    return NULL;
}

static bool comment_follows(const Hf *h, HfSpan ref, const HfComment *c) {
    if (c->start < ref.end) return false;
    bool has_next = false;
    const uint32_t next = next_code_start(h, ref.end, &has_next);
    const bool no_elt_between = !has_next || next >= c->end;
    if (!no_elt_between) return false;
    const HfSpan *e = enclosing_not(h, ref);
    const bool same_line = c->start_row == ref.end_row;
    const bool continuation =
        !c->atoms_before && h->mark == HF_MARK_COMMENT && h->mark_span.end_row + 1 == c->start_row;
    bool last_in_enclosing = false;
    if (e) {
        const bool inside = c->end <= e->end;
        const bool next_outside = !has_next || e->end < next;
        last_in_enclosing = inside && next_outside;
    }
    if (!(same_line || continuation || last_in_enclosing)) return false;
    bool supersedes = true;
    if (e) {
        supersedes = e->start_col > ref.start_col ||
                     abs(e->start_col - c->start_col) >= abs(ref.start_col - c->start_col);
    }
    return continuation || last_in_enclosing || supersedes;
}

void hf_spit_following(Hf *h, TSNode n) {
    const HfSpan ref = hf_span(n);
    for (;;) {
        HfComment *c = next_unused(h);
        if (!c || !comment_follows(h, ref, c)) return;
        if (c->start_row == ref.end_row) {
            if (c->block) {
                hf_space(h);
                spit_comment_now(h, c);
            } else {
                spit_comment_pending(h, c, true);
            }
        } else {
            if (needs_newline_before(h, c)) {
                HfPending p = {false, STR_INIT};
                array_push(&h->pending, p);
            }
            spit_comment_pending(h, c, false);
        }
    }
}

void hf_spit_remaining(Hf *h) {
    hf_newline(h);
    for (;;) {
        HfComment *c = next_unused(h);
        if (!c) return;
        if (needs_newline_before(h, c)) hf_newline(h);
        spit_comment_now(h, c);
        hf_newline(h);
    }
}

void hf_skip_comments_in(Hf *h, TSNode n) {
    const uint32_t s = ts_node_start_byte(n), e = ts_node_end_byte(n);
    for (size_t i = h->next_comment; i < h->comments.len; ++i) {
        HfComment *c = &h->comments.items[i];
        if (c->start >= e) break;
        if (c->start >= s && c->end <= e) consume(h, c);
    }
}

HfLoc hf_enter(Hf *h, TSNode n) {
    HfLoc loc = {hf_save(h), n};
    hf_spit_preceding(h, ts_node_start_byte(n), (int)ts_node_start_point(n).row);
    array_push(&h->enclosing, hf_span(n));
    h->multiline = !hf_one_line(n);
    return loc;
}

void hf_leave(Hf *h, HfLoc loc) {
    hf_restore(h, loc.ctx);
    if (h->enclosing.len) (void)array_pop(&h->enclosing);
    hf_spit_following(h, loc.node);
}

void hf_set_statement_mark(Hf *h, TSNode n) {
    if (h->mark == HF_MARK_COMMENT) return;
    h->mark = HF_MARK_STATEMENT;
    h->mark_span = hf_span(n);
}

// --- verbatim ---------------------------------------------------------------

static int source_col_chars(const Hf *h, uint32_t byte) {
    uint32_t line_start = byte;
    while (line_start > 0 && h->src.ptr[line_start - 1] != '\n') --line_start;
    return (int)utf8_count(sv_make(h->src.ptr + line_start, byte - line_start));
}

void hf_verbatim(Hf *h, TSNode n) {
    StrView text = hf_text(h, n);
    // trailing whitespace inside a node (a layout quirk) is not part of it
    while (text.len && (text.ptr[text.len - 1] == ' ' || text.ptr[text.len - 1] == '\n')) --text.len;
    size_t nl = sv_find_char(text, '\n', 0);
    if (nl == SV_NPOS) {
        hf_atom(h, text);
        hf_skip_comments_in(h, n);
        return;
    }
    const int old_col = source_col_chars(h, ts_node_start_byte(n));
    hf_atom(h, sv_sub(text, 0, nl));
    const int new_col = h->col - text_width(sv_sub(text, 0, nl));
    if (h->pending.len) {
        hf_fail(h, n, "a comment inside a construct printed as written");
        return;
    }
    StrView rest = sv_tail(text, nl + 1);
    for (;;) {
        size_t e = sv_find_char(rest, '\n', 0);
        StrView line = e == SV_NPOS ? rest : sv_sub(rest, 0, e);
        while (line.len && (line.ptr[line.len - 1] == ' ' || line.ptr[line.len - 1] == '\r')) --line.len;
        str_push(&h->out, '\n');
        size_t k = 0;
        while (k < line.len && line.ptr[k] == ' ') ++k;
        if (k == line.len) {
            h->col = 0;
        } else {
            const int shifted = (int)k - old_col + new_col;
            if (shifted < 0) {
                hf_fail(h, n, "a construct printed as written would move left of its block");
                return;
            }
            for (int i = 0; i < shifted; ++i) str_push(&h->out, ' ');
            StrView body = sv_tail(line, k);
            str_append(&h->out, body);
            h->col = shifted + text_width(body);
        }
        if (e == SV_NPOS) break;
        rest = sv_tail(rest, e + 1);
    }
    h->line_atom_end_row = (int)ts_node_end_point(n).row;
    hf_skip_comments_in(h, n);
}
