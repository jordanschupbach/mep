// Post-passes for Crystal 1.19 formatter output. Line views borrow the
// output buffer or live in the formatter arena until the final join.
#include "crystal_format_internal.h"

typedef struct {
    CrFormatter *f;
    CrStrings lines, replacement;
    StrView output;
    Str result, source;
    CrystalFormatResult nested;
} Output;

static StrView *line_at(const Output *o, int index) {
    if (index < 0)
        index += (int)o->lines.len;
    if ((size_t)index >= o->lines.len) {
        cf_error(o->f, SV_LIT("Index out of bounds"));
        return NULL;
    }
    return &o->lines.items[index];
}
static const char *read_line(const void *data, int index, size_t *size) {
    StrView *v = line_at(data, index);
    *size = v ? v->len : 0;
    return v ? v->ptr : "";
}
static void trim_line(void *data, int index, size_t count) {
    StrView *v = line_at(data, index);
    if (v)
        *v = sv_sub(*v, count, SV_NPOS);
}
static void pad_line(void *data, int index, int column, int gap) {
    Output *o = data;
    StrView *v = line_at(o, index);
    if (!v || gap <= 0)
        return;
    if (column < 0)
        column += (int)cr_length(*v);
    bool ok;
    size_t byte = crystal_format_byte_of_char(v->ptr, v->len, (size_t)column, &ok);
    if (!ok) {
        cf_error(o->f, SV_LIT("Index out of bounds"));
        return;
    }
    Str s = str_from(sv_sub(*v, 0, byte));
    for (int i = 0; i < gap; i++)
        str_push(&s, ' ');
    str_append(&s, sv_sub(*v, byte, SV_NPOS));
    *v = cr_take(o->f->lexer_.arena, &s);
}
static void doc_range(const void *data, size_t i, int *first, int *last) {
    const Output *o = data;
    CrystalFormatDocRange range = o->f->state.doc_comments_.items[i];
    *first = range.start_line;
    *last = range.end_line;
}
static CrystalFormatView doc_line(const void *data, int index) {
    size_t n;
    const char *text = read_line(data, index, &n);
    return (CrystalFormatView){text, n};
}
static void doc_reset(void *data) {
    Output *o = data;
    str_free(&o->source);
    str_free(&o->nested.text);
    str_free(&o->nested.error);
    o->replacement.len = 0;
}
static void doc_write(void *data, const char *text, size_t n) {
    Output *o = data;
    str_append_n(&o->source, text, n);
}
static bool doc_format(void *data, CrystalFormatView *formatted) {
    Output *o = data;
    o->nested = crystal_format_source(str_view(&o->source), false);
    if (!o->nested.ok)
        return false;
    *formatted = (CrystalFormatView){str_cstr(&o->nested.text), o->nested.text.len};
    return true;
}
static void doc_render(void *data, size_t column, CrystalFormatView line) {
    Output *o = data;
    Str s = {0};
    for (size_t i = 0; i < column; i++)
        str_push(&s, ' ');
    str_append(&s, SV_LIT("# "));
    str_append_n(&s, line.data, line.size);
    arena_push(o->f->lexer_.arena, &o->replacement, cr_take(o->f->lexer_.arena, &s));
}
static void doc_replace(void *data, int first, int last) {
    Output *o = data;
    if (first < 0 || last < first || (size_t)first > o->lines.len) {
        cf_error(o->f, SV_LIT("Index out of bounds"));
        return;
    }
    size_t end = (size_t)last + 1;
    if (end > o->lines.len)
        end = o->lines.len;
    size_t tail = o->lines.len - end;
    size_t count = (size_t)first + o->replacement.len + tail;
    if (count > o->lines.cap) {
        StrView *p = arena_alloc(o->f->lexer_.arena, xmul(count, sizeof(*p)));
        if (first)
            memcpy(p, o->lines.items, (size_t)first * sizeof(*p));
        if (tail)
            memcpy(p + count - tail, o->lines.items + end, tail * sizeof(*p));
        o->lines.items = p;
        o->lines.cap = count;
    } else if (tail)
        memmove(o->lines.items + count - tail, o->lines.items + end, tail * sizeof(StrView));
    if (o->replacement.len)
        memcpy(o->lines.items + first, o->replacement.items, o->replacement.len * sizeof(StrView));
    o->lines.len = count;
}
static bool finish_space(void *data) { return cf_skip_space(((Output *)data)->f, false, true); }
static void finish_line(void *data) { cf_write_line(((Output *)data)->f); }
static void finish_trailing(void *data) { cf_skip_space_or_newline(((Output *)data)->f, true, false, false); }
static void collect_line(void *data, size_t offset, size_t length) {
    Output *o = data;
    arena_push(o->f->lexer_.arena, &o->lines, sv_sub(o->output, offset, length));
}
static void finish_split(void *data) {
    Output *o = data;
    o->output = str_view(&o->f->state.output_);
    o->output.len = crystal_format_rstrip(o->output.ptr, o->output.len);
    crystal_format_lines(o->output.ptr, o->output.len, false, collect_line, o);
}
static void finish_pass(void *data, CrystalFinishPass pass) {
    Output *o = data;
    CrystalFormatState *s = &o->f->state;
    if (o->f->error.len)
        return;
    CrystalFormatColumnArray cols = s->comment_columns_;
    switch (pass) {
    case CRYSTAL_FINISH_HEREDOCS:
        if (!crystal_format_fix_heredocs(s->heredoc_fixes_.items, s->heredoc_fixes_.len, read_line, trim_line, o))
            cf_error(o->f, SV_LIT("Empty enumerable"));
        break;
    case CRYSTAL_FINISH_WHENS:
    case CRYSTAL_FINISH_HASHES:
    case CRYSTAL_FINISH_ASSIGNMENTS: {
        CrystalFormatAlignArray infos = pass == CRYSTAL_FINISH_WHENS    ? s->when_infos_
                                        : pass == CRYSTAL_FINISH_HASHES ? s->hash_infos_
                                                                        : s->assign_infos_;
        crystal_format_align_infos(infos.items, infos.len, cols.items, cols.len, CR_NO_COLUMN, pad_line, o);
        break;
    }
    case CRYSTAL_FINISH_COMMENTS:
        crystal_format_align_comments(o->lines.len, cols.items, cols.len, CR_NO_COLUMN, pad_line, o);
        break;
    case CRYSTAL_FINISH_DOCS: {
        static const CrystalFormatDocsOps ops = {doc_range,  doc_line,   doc_reset,  doc_write,
                                                 doc_format, doc_render, doc_replace};
        CrystalFormatDocStatus status = crystal_format_docs(s->doc_comments_.len, &ops, o);
        if (status == CRYSTAL_DOC_MISSING_MARKER)
            cf_error(o->f, SV_LIT("Nil assertion failed"));
        if (status == CRYSTAL_DOC_EMPTY_LINE)
            cf_error(o->f, SV_LIT("Index out of bounds"));
        doc_reset(o);
        break;
    }
    }
}
static const char *output_line(const void *data, size_t index, size_t *size, bool *preserve) {
    const Output *o = data;
    *preserve = crystal_format_line_preserved(&o->f->state, (int)index);
    return read_line(o, (int)index, size);
}
static void write_text(void *data, const char *text, size_t n) { str_append_n(data, text, n); }
static void finish_join(void *data) {
    Output *o = data;
    crystal_format_write_lines(o->lines.len, output_line, o, write_text, &o->result);
}
static void finish_shebang(void *data) {
    Output *o = data;
    if (o->result.len >= 2)
        str_erase(&o->result, 1, 1);
    else
        cf_error(o->f, SV_LIT("Index out of bounds"));
}
StrView cf_finish(CrFormatter *self) {
    static const CrystalFinishOps ops = {finish_space, finish_line, finish_trailing, finish_split,
                                         finish_pass,  finish_join, finish_shebang};
    Output o = {.f = self};
    if (!crystal_format_finish(&self->state, &ops, &o))
        cf_error(self, SV_LIT("BUG: unclosed parenthesis"));
    return cr_take(self->lexer_.arena, &o.result);
}
