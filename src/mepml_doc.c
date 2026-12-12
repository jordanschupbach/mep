// mepml_doc.h, part one: the types' lifecycles, the text helpers every
// part shares (mepml_doc_internal.h), values and options, the block
// helpers (code-run sources, box kinds, columns) and the inline parser.
// The block parser is mepml_doc_parse.c; imports, includes and commands
// mepml_doc_files.c; highlighting mepml_doc_highlight.c; style sheets in
// exports and generated content mepml_doc_style.c; the HTML export
// mepml_doc_html.c; the presentation view mepml_doc_present.c.

#include "mepml_doc.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/str.h"
#include "mepml_doc_internal.h"

// ---------------------------------------------------------------------------
// Lifecycles.

static void strlist_copy_into(StrList *dst, const StrList *src) {
    strlist_free(dst);
    for (size_t i = 0; i < src->len; i++) strlist_push(dst, str_view(&src->items[i]));
}

static void str_copy_into(Str *dst, const Str *src) { str_set(dst, str_view(src)); }

void mepml_line_texts_free(MepmlLineTexts *l) {
    for (size_t i = 0; i < l->len; i++) str_free(&l->items[i].text);
    array_free(l);
}

void mepml_line_texts_copy(MepmlLineTexts *dst, const MepmlLineTexts *src) {
    mepml_line_texts_free(dst);
    for (size_t i = 0; i < src->len; i++) {
        MepmlLineText t = {src->items[i].line, str_from(str_view(&src->items[i].text))};
        array_push(dst, t);
    }
}

void mepml_value_init(MepmlValue *v) {
    v->kind = MEPML_VALUE_STRING;
    v->i = 0;
    v->d = 0.0;
    str_init(&v->s);
}

void mepml_value_free(MepmlValue *v) {
    str_free(&v->s);
    mepml_value_init(v);
}

void mepml_value_copy(MepmlValue *dst, const MepmlValue *src) {
    dst->kind = src->kind;
    dst->i = src->i;
    dst->d = src->d;
    str_copy_into(&dst->s, &src->s);
}

void mepml_option_init(MepmlOption *o) {
    str_init(&o->name);
    mepml_value_init(&o->value);
    o->line = -1;
}

void mepml_option_free(MepmlOption *o) {
    str_free(&o->name);
    mepml_value_free(&o->value);
    o->line = -1;
}

void mepml_option_copy(MepmlOption *dst, const MepmlOption *src) {
    str_copy_into(&dst->name, &src->name);
    mepml_value_copy(&dst->value, &src->value);
    dst->line = src->line;
}

void mepml_options_free(MepmlOptions *l) {
    for (size_t i = 0; i < l->len; i++) mepml_option_free(&l->items[i]);
    array_free(l);
}

void mepml_options_copy(MepmlOptions *dst, const MepmlOptions *src) {
    mepml_options_free(dst);
    for (size_t i = 0; i < src->len; i++) {
        MepmlOption o;
        mepml_option_init(&o);
        mepml_option_copy(&o, &src->items[i]);
        array_push(dst, o);
    }
}

void mepml_inline_init(MepmlInline *x) { memset(x, 0, sizeof *x); }

void mepml_inline_free(MepmlInline *x) {
    str_free(&x->text);
    str_free(&x->arg);
    str_free(&x->alt);
    mepml_inlines_free(&x->children);
    mepml_inline_init(x);
}

void mepml_inline_copy(MepmlInline *dst, const MepmlInline *src) {
    mepml_inline_free(dst);
    dst->kind = src->kind;
    str_copy_into(&dst->text, &src->text);
    str_copy_into(&dst->arg, &src->arg);
    str_copy_into(&dst->alt, &src->alt);
    dst->number = src->number;
    mepml_inlines_copy(&dst->children, &src->children);
    dst->start = src->start;
    dst->end = src->end;
    dst->inner_start = src->inner_start;
    dst->inner_end = src->inner_end;
}

void mepml_inlines_free(MepmlInlines *l) {
    for (size_t i = 0; i < l->len; i++) mepml_inline_free(&l->items[i]);
    array_free(l);
}

void mepml_inlines_copy(MepmlInlines *dst, const MepmlInlines *src) {
    mepml_inlines_free(dst);
    if (src->len) array_reserve(dst, src->len);
    for (size_t i = 0; i < src->len; i++) {
        MepmlInline x;
        mepml_inline_init(&x);
        mepml_inline_copy(&x, &src->items[i]);
        array_push(dst, x);
    }
}

void mepml_inlines_list_free(MepmlInlinesList *l) {
    for (size_t i = 0; i < l->len; i++) mepml_inlines_free(&l->items[i]);
    array_free(l);
}

void mepml_list_item_init(MepmlListItem *it) {
    memset(it, 0, sizeof *it);
    it->line = -1;
    it->checkbox = -1;
}

void mepml_list_item_free(MepmlListItem *it) {
    mepml_inlines_free(&it->content);
    mepml_list_item_init(it);
}

void mepml_table_cell_free(MepmlTableCell *c) {
    mepml_inlines_free(&c->content);
    str_free(&c->image);
    memset(c, 0, sizeof *c);
}

void mepml_table_row_free(MepmlTableRow *r) {
    for (size_t i = 0; i < r->len; i++) mepml_table_cell_free(&r->items[i]);
    array_free(r);
}

void mepml_block_init(MepmlBlock *b) {
    memset(b, 0, sizeof *b);
    b->kind = MEPML_BLOCK_PARAGRAPH;
    b->line_start = b->line_end = -1;
    b->code_line_start = b->code_line_end = -1;
    b->include_first = b->include_last = -1;
    b->result_line_start = b->result_line_end = -1;
    b->caption_line = b->alt_line = -1;
    b->caption_line_end = b->alt_line_end = -1;
    b->caption_close_col = b->alt_close_col = -1;
    b->header_rows = 0;
    b->separator_line = -1;
    b->rows_end = -1;
}

void mepml_block_free(MepmlBlock *b) {
    str_free(&b->origin);
    str_free(&b->text);
    mepml_inlines_free(&b->inlines);
    str_free(&b->keyword);
    str_free(&b->value);
    mepml_options_free(&b->options);
    str_free(&b->lang);
    str_free(&b->code);
    str_free(&b->include);
    str_free(&b->include_code);
    str_free(&b->include_indent);
    strlist_free(&b->result_lines);
    mepml_line_texts_free(&b->result_images);
    str_free(&b->result_format);
    mepml_attrs_free(&b->fields);
    strlist_free(&b->field_order);
    str_free(&b->caption);
    str_free(&b->alt);
    mepml_inlines_free(&b->caption_inlines);
    for (size_t i = 0; i < b->rows.len; i++) mepml_table_row_free(&b->rows.items[i]);
    array_free(&b->rows);
    array_free(&b->aligns);
    for (size_t i = 0; i < b->items.len; i++) mepml_list_item_free(&b->items.items[i]);
    array_free(&b->items);
    array_free(&b->paragraph_starts);
    array_free(&b->line_offsets);
    mepml_block_init(b);
}

void mepml_block_copy(MepmlBlock *dst, const MepmlBlock *src) {
    mepml_block_free(dst);
    dst->kind = src->kind;
    dst->line_start = src->line_start;
    dst->line_end = src->line_end;
    str_copy_into(&dst->origin, &src->origin);
    str_copy_into(&dst->text, &src->text);
    mepml_inlines_copy(&dst->inlines, &src->inlines);
    dst->level = src->level;
    str_copy_into(&dst->keyword, &src->keyword);
    str_copy_into(&dst->value, &src->value);
    mepml_options_copy(&dst->options, &src->options);
    str_copy_into(&dst->lang, &src->lang);
    str_copy_into(&dst->code, &src->code);
    dst->code_line_start = src->code_line_start;
    dst->code_line_end = src->code_line_end;
    str_copy_into(&dst->include, &src->include);
    dst->include_first = src->include_first;
    dst->include_last = src->include_last;
    str_copy_into(&dst->include_code, &src->include_code);
    str_copy_into(&dst->include_indent, &src->include_indent);
    dst->result_line_start = src->result_line_start;
    dst->result_line_end = src->result_line_end;
    strlist_copy_into(&dst->result_lines, &src->result_lines);
    mepml_line_texts_copy(&dst->result_images, &src->result_images);
    str_copy_into(&dst->result_format, &src->result_format);
    mepml_attrs_copy(&dst->fields, &src->fields);
    strlist_copy_into(&dst->field_order, &src->field_order);
    str_copy_into(&dst->caption, &src->caption);
    str_copy_into(&dst->alt, &src->alt);
    mepml_inlines_copy(&dst->caption_inlines, &src->caption_inlines);
    dst->caption_line = src->caption_line;
    dst->alt_line = src->alt_line;
    dst->caption_line_end = src->caption_line_end;
    dst->alt_line_end = src->alt_line_end;
    dst->caption_close_col = src->caption_close_col;
    dst->alt_close_col = src->alt_close_col;
    for (size_t i = 0; i < src->rows.len; i++) {
        const MepmlTableRow *r = &src->rows.items[i];
        MepmlTableRow row = {NULL, 0, 0};
        for (size_t k = 0; k < r->len; k++) {
            MepmlTableCell c;
            memset(&c, 0, sizeof c);
            mepml_inlines_copy(&c.content, &r->items[k].content);
            c.start = r->items[k].start;
            c.end = r->items[k].end;
            str_copy_into(&c.image, &r->items[k].image);
            array_push(&row, c);
        }
        array_push(&dst->rows, row);
    }
    for (size_t i = 0; i < src->aligns.len; i++) array_push(&dst->aligns, src->aligns.items[i]);
    dst->header_rows = src->header_rows;
    dst->separator_line = src->separator_line;
    dst->rows_end = src->rows_end;
    for (size_t i = 0; i < src->items.len; i++) {
        const MepmlListItem *s = &src->items.items[i];
        MepmlListItem it;
        mepml_list_item_init(&it);
        it.line = s->line;
        it.indent = s->indent;
        it.ordered = s->ordered;
        it.number = s->number;
        it.checkbox = s->checkbox;
        it.content_start = s->content_start;
        it.content_end = s->content_end;
        mepml_inlines_copy(&it.content, &s->content);
        array_push(&dst->items, it);
    }
    for (size_t i = 0; i < src->paragraph_starts.len; i++) array_push(&dst->paragraph_starts, src->paragraph_starts.items[i]);
    dst->box_closed = src->box_closed;
    for (size_t i = 0; i < src->line_offsets.len; i++) array_push(&dst->line_offsets, src->line_offsets.items[i]);
}

void mepml_diagnostics_free(MepmlDiagnostics *l) {
    for (size_t i = 0; i < l->len; i++) str_free(&l->items[i].message);
    array_free(l);
}

void mepml_citation_init(MepmlCitation *c) {
    memset(c, 0, sizeof *c);
    c->line = -1;
}

void mepml_citation_free(MepmlCitation *c) {
    str_free(&c->key);
    mepml_attrs_free(&c->fields);
    strlist_free(&c->field_order);
    mepml_citation_init(c);
}

void mepml_citation_copy(MepmlCitation *dst, const MepmlCitation *src) {
    str_copy_into(&dst->key, &src->key);
    mepml_attrs_copy(&dst->fields, &src->fields);
    strlist_copy_into(&dst->field_order, &src->field_order);
    dst->line = src->line;
}

void mepml_user_command_init(MepmlUserCommand *c) {
    memset(c, 0, sizeof *c);
    c->line = -1;
}

void mepml_user_command_free(MepmlUserCommand *c) {
    str_free(&c->name);
    strlist_free(&c->params);
    str_free(&c->body);
    str_free(&c->origin);
    mepml_user_command_init(c);
}

void mepml_user_command_copy(MepmlUserCommand *dst, const MepmlUserCommand *src) {
    str_copy_into(&dst->name, &src->name);
    strlist_copy_into(&dst->params, &src->params);
    str_copy_into(&dst->body, &src->body);
    dst->line = src->line;
    str_copy_into(&dst->origin, &src->origin);
}

void mepml_commands_free(MepmlCommands *l) {
    for (size_t i = 0; i < l->len; i++) mepml_user_command_free(&l->items[i]);
    array_free(l);
}

void mepml_commands_copy(MepmlCommands *dst, const MepmlCommands *src) {
    mepml_commands_free(dst);
    for (size_t i = 0; i < src->len; i++) {
        MepmlUserCommand c;
        mepml_user_command_init(&c);
        mepml_user_command_copy(&c, &src->items[i]);
        array_push(dst, c);
    }
}

// The index of the first element whose key (a Str at `key_offset` in each
// `size`-byte element) is not less than `key`; *found when it is equal.
static size_t sorted_find(const void *items, size_t len, size_t size, size_t key_offset, StrView key, bool *found) {
    size_t lo = 0, hi = len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const Str *k = (const Str *)(const void *)((const char *)items + mid * size + key_offset);
        if (sv_cmp(str_view(k), key) < 0) lo = mid + 1;
        else hi = mid;
    }
    *found = false;
    if (lo < len) {
        const Str *k = (const Str *)(const void *)((const char *)items + lo * size + key_offset);
        *found = sv_cmp(str_view(k), key) == 0;
    }
    return lo;
}

const MepmlUserCommand *mepml_commands_get(const MepmlCommands *l, StrView name) {
    bool found = false;
    const size_t i = sorted_find(l->items, l->len, sizeof(MepmlUserCommand), offsetof(MepmlUserCommand, name), name, &found);
    return found ? &l->items[i] : NULL;
}

MepmlUserCommand *mepml_commands_put(MepmlCommands *l, StrView name) {
    bool found = false;
    const size_t i = sorted_find(l->items, l->len, sizeof(MepmlUserCommand), offsetof(MepmlUserCommand, name), name, &found);
    if (found) return &l->items[i];
    MepmlUserCommand c;
    mepml_user_command_init(&c);
    str_set(&c.name, name);
    array_insert(l, i, c);
    return &l->items[i];
}

void mepml_document_init(MepmlDocument *d) { memset(d, 0, sizeof *d); }

static void style_refs_free(MepmlDocument *d) {
    for (size_t i = 0; i < d->styles.len; i++) {
        str_free(&d->styles.items[i].path);
        str_free(&d->styles.items[i].base);
    }
    array_free(&d->styles);
}

static void sheets_free(MepmlDocument *d) {
    for (size_t i = 0; i < d->sheets.len; i++) mepml_sheet_release(d->sheets.items[i]);
    array_free(&d->sheets);
}

void mepml_document_free(MepmlDocument *d) {
    str_free(&d->title);
    mepml_attrs_free(&d->meta);
    mepml_options_free(&d->options);
    for (size_t i = 0; i < d->blocks.len; i++) mepml_block_free(&d->blocks.items[i]);
    array_free(&d->blocks);
    for (size_t i = 0; i < d->citations.len; i++) mepml_citation_free(&d->citations.items[i]);
    array_free(&d->citations);
    strlist_free(&d->cite_order);
    mepml_commands_free(&d->commands);
    style_refs_free(d);
    sheets_free(d);
    strlist_free(&d->export_tags);
    mepml_diagnostics_free(&d->diagnostics);
    mepml_document_init(d);
}

void mepml_document_copy(MepmlDocument *dst, const MepmlDocument *src) {
    mepml_document_free(dst);
    str_copy_into(&dst->title, &src->title);
    mepml_attrs_copy(&dst->meta, &src->meta);
    mepml_options_copy(&dst->options, &src->options);
    for (size_t i = 0; i < src->blocks.len; i++) {
        MepmlBlock b;
        mepml_block_init(&b);
        mepml_block_copy(&b, &src->blocks.items[i]);
        array_push(&dst->blocks, b);
    }
    for (size_t i = 0; i < src->citations.len; i++) {
        MepmlCitation c;
        mepml_citation_init(&c);
        mepml_citation_copy(&c, &src->citations.items[i]);
        array_push(&dst->citations, c);
    }
    strlist_copy_into(&dst->cite_order, &src->cite_order);
    mepml_commands_copy(&dst->commands, &src->commands);
    for (size_t i = 0; i < src->styles.len; i++) {
        MepmlStyleRef r = {str_from(str_view(&src->styles.items[i].path)), str_from(str_view(&src->styles.items[i].base)),
                           src->styles.items[i].line};
        array_push(&dst->styles, r);
    }
    for (size_t i = 0; i < src->sheets.len; i++) {
        const MepmlSheet *s = src->sheets.items[i] ? mepml_sheet_retain(src->sheets.items[i]) : NULL;
        array_push(&dst->sheets, s);
    }
    strlist_copy_into(&dst->export_tags, &src->export_tags);
    dst->footnote_count = src->footnote_count;
    for (size_t i = 0; i < src->diagnostics.len; i++) {
        MepmlDiagnostic x = src->diagnostics.items[i];
        x.message = str_from(str_view(&src->diagnostics.items[i].message));
        array_push(&dst->diagnostics, x);
    }
}

const MepmlCitation *mepml_document_citation(const MepmlDocument *d, StrView key) {
    bool found = false;
    const size_t i =
        sorted_find(d->citations.items, d->citations.len, sizeof(MepmlCitation), offsetof(MepmlCitation, key), key, &found);
    return found ? &d->citations.items[i] : NULL;
}

MepmlCitation *mepml_document_citation_put(MepmlDocument *d, StrView key) {
    bool found = false;
    const size_t i =
        sorted_find(d->citations.items, d->citations.len, sizeof(MepmlCitation), offsetof(MepmlCitation, key), key, &found);
    if (found) return &d->citations.items[i];
    MepmlCitation c;
    mepml_citation_init(&c);
    array_insert(&d->citations, i, c);
    return &d->citations.items[i];
}

void mepml_slides_free(MepmlSlides *l) {
    for (size_t i = 0; i < l->len; i++) str_free(&l->items[i].title);
    array_free(l);
}

void mepml_include_spec_free(MepmlIncludeSpec *s) {
    str_free(&s->path);
    str_free(&s->lines);
    str_free(&s->region);
    s->dedent = false;
}

void mepml_line_edits_free(MepmlLineEdits *l) {
    for (size_t i = 0; i < l->len; i++) strlist_free(&l->items[i].lines);
    array_free(l);
}

void mepml_synced_free(MepmlSynced *l) {
    for (size_t i = 0; i < l->len; i++) {
        str_free(&l->items[i].key);
        strlist_free(&l->items[i].lines);
    }
    array_free(l);
}

void mepml_span_init(MepmlSpan *s) {
    memset(s, 0, sizeof *s);
    s->path = -1;
    s->source_path = -1;
}

void mepml_span_free(MepmlSpan *s) {
    str_free(&s->replace);
    str_free(&s->color);
    str_free(&s->font);
    str_free(&s->callout);
    str_free(&s->target);
    mepml_span_init(s);
}

void mepml_spans_free(MepmlSpans *l) {
    for (size_t i = 0; i < l->len; i++) mepml_span_free(&l->items[i]);
    array_free(l);
}

void mepml_rendered_line_init(MepmlRenderedLine *l) {
    memset(l, 0, sizeof *l);
    l->target_line = -1;
}

void mepml_rendered_line_free(MepmlRenderedLine *l) {
    str_free(&l->text);
    for (size_t i = 0; i < l->spans.len; i++) str_free(&l->spans.items[i].hl);
    array_free(&l->spans);
    mepml_rendered_line_init(l);
}

void mepml_rendered_lines_free(MepmlRenderedLines *l) {
    for (size_t i = 0; i < l->len; i++) mepml_rendered_line_free(&l->items[i]);
    array_free(l);
}

void mepml_bib_entry_parts_free(MepmlBibEntryParts *p) {
    str_free(&p->lead);
    str_free(&p->title);
    str_free(&p->rest);
}

MepmlHtmlOptions mepml_html_options_default(void) {
    MepmlHtmlOptions o;
    o.standalone = true;
    o.base_dir = sv_make("", 0);
    o.out_dir = sv_make("", 0);
    o.source_lines = false;
    return o;
}

void mepml_slide_htmls_free(MepmlSlideHtmls *l) {
    for (size_t i = 0; i < l->len; i++) {
        str_free(&l->items[i].title);
        str_free(&l->items[i].body);
    }
    array_free(l);
}

void mepml_box_look_free(MepmlBoxLook *l) {
    str_free(&l->label);
    str_free(&l->color);
    str_free(&l->tint);
    str_free(&l->end);
}

void mepml_style_change_init(MepmlStyleChange *c) {
    str_init(&c->color);
    c->bold = -1;
    c->italic = -1;
}

void mepml_shown_init(MepmlShown *s) {
    s->first = s->last = -1;
    s->source_fence = -1;
    s->code = false;
    s->live = false;
    s->live_fence = -1;
}

void mepml_presentation_page_init(MepmlPresentationPage *p) {
    memset(p, 0, sizeof *p);
    p->number = 0;
    p->source_line = -1;
    p->source_end = -1;
}

void mepml_presentation_page_free(MepmlPresentationPage *p) {
    str_free(&p->title);
    strlist_free(&p->lines);
    array_free(&p->code_blocks);
    array_free(&p->blocks);
    array_free(&p->outputs);
    mepml_line_texts_free(&p->alts);
    mepml_presentation_page_init(p);
}

void mepml_presentation_pages_free(MepmlPresentationPages *l) {
    for (size_t i = 0; i < l->len; i++) mepml_presentation_page_free(&l->items[i]);
    array_free(l);
}

// ---------------------------------------------------------------------------
// The shared text helpers (mepml_doc_internal.h).

bool mepml__is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
bool mepml__is_digit(char c) { return c >= '0' && c <= '9'; }
bool mepml__is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool mepml__is_upper(char c) { return c >= 'A' && c <= 'Z'; }

int mepml__len(StrView s) { return (int)s.len; }
char mepml__at(StrView s, int i) { return (i >= 0 && i < mepml__len(s)) ? s.ptr[i] : '\0'; }
StrView mepml__sub(StrView s, int b, int e) {
    if (b < 0) b = 0;
    if (e > mepml__len(s)) e = mepml__len(s);
    if (e <= b) return sv_make("", 0);
    return sv_make(s.ptr + b, (size_t)(e - b));
}
bool mepml__starts_at(StrView s, int i, const char *lit) {
    for (int k = 0; lit[k]; ++k)
        if (mepml__at(s, i + k) != lit[k]) return false;
    return true;
}

StrView mepml__trim(StrView s) {
    size_t b = 0, e = s.len;
    while (b < e && mepml__is_space(s.ptr[b])) ++b;
    while (e > b && mepml__is_space(s.ptr[e - 1])) --e;
    return sv_make(s.ptr ? s.ptr + b : "", e - b);
}
int mepml__indent(StrView s) {
    int i = 0;
    while (i < mepml__len(s) && (s.ptr[i] == ' ' || s.ptr[i] == '\t')) ++i;
    return i;
}
void mepml__lower(StrView s, Str *out) {
    for (size_t i = 0; i < s.len; i++) str_push(out, (char)tolower((unsigned char)s.ptr[i]));
}
bool mepml__lower_eq(StrView s, const char *lower) {
    const size_t n = strlen(lower);
    if (s.len != n) return false;
    for (size_t i = 0; i < n; i++)
        if ((char)tolower((unsigned char)s.ptr[i]) != lower[i]) return false;
    return true;
}

// A code block's `name=` option as written ("" when it has none).
StrView mepml__option_text(const MepmlBlock *b, const char *name) {
    StrView v = sv_make("", 0);
    for (size_t i = 0; i < b->options.len; i++)
        if (mepml__lower_eq(str_view(&b->options.items[i].name), name)) v = str_view(&b->options.items[i].value.s);
    return v;
}
// ```{html, results=web}: the block is a web page, shown live (in the
// editor, a browser window in its results; in an HTML export, an iframe).
bool mepml__is_web_page(const MepmlBlock *b) {
    const StrView r = mepml__trim(mepml__option_text(b, "results"));
    return b->kind == MEPML_BLOCK_CODE && (mepml__lower_eq(r, "web") || mepml__lower_eq(r, "app")) &&
           mepml__lower_eq(mepml__trim(str_view(&b->lang)), "html");
}
// atoi over a NUL-terminated copy (std::string::c_str()'s: it stops at an
// embedded NUL).
static int atoi_view(StrView v) {
    Str t = str_from(v);
    const int n = atoi(str_cstr(&t));
    str_free(&t);
    return n;
}
// Its height in an export: height= pixels, else rows= text rows (20).
int mepml__web_page_height(const MepmlBlock *b) {
    const int px = atoi_view(mepml__option_text(b, "height"));
    if (px > 0) return px;
    const int rows = atoi_view(mepml__option_text(b, "rows"));
    return (rows > 0 ? rows : 20) * 24;
}

// Reads a `{...}` or `(...)` group starting at s[i] == '{' or '(',
// balancing nested braces (or parentheses) and honouring backslash escapes.
// Returns the index just past the closing brace (content is [i+1, ret-1)),
// or -1 if unbalanced before `limit`.
int mepml__read_group(StrView s, int i, int limit, bool brace_values) {
    const char open = mepml__at(s, i);
    if (open != '{' && open != '(') return -1;
    const char close = open == '{' ? '}' : ')';
    int depth = 0;
    for (int j = i; j < limit; ++j) {
        const char c = mepml__at(s, j);
        if (c == '\\') {
            ++j;
            continue;
        }
        if (brace_values && open == '(' && c == '{') {
            const int end = mepml__read_group(s, j, limit, false);
            if (end < 0) return -1;
            j = end - 1;
            continue;
        }
        if (c == open) ++depth;
        if (c == close && --depth == 0) return j + 1;
    }
    return -1;
}

// The top-level commas of the `(...)` group over [b, e) (its content, less
// the parentheses), at most `max` of them: `\fs(12, text, more)` splits
// once, so the text after the first comma may hold commas of its own.
void mepml__arg_commas(StrView s, int b, int e, size_t max, MepmlInts *out) {
    size_t found = 0;
    int depth = 0;
    for (int j = b; j < e && found < max; ++j) {
        const char c = mepml__at(s, j);
        if (c == '\\') {
            ++j;
            continue;
        }
        if (c == '(') ++depth;
        if (c == ')') --depth;
        if (c == ',' && depth == 0) {
            array_push(out, j);
            ++found;
        }
    }
}

// Unescapes a `"quoted"` string's body.
void mepml__unquote(StrView raw, Str *out) {
    const StrView t = mepml__trim(raw);
    if (t.len >= 2 && ((t.ptr[0] == '"' && t.ptr[t.len - 1] == '"') || (t.ptr[0] == '\'' && t.ptr[t.len - 1] == '\''))) {
        for (size_t k = 1; k + 1 < t.len; ++k) {
            if (t.ptr[k] == '\\' && k + 2 < t.len) {
                ++k;
                str_push(out, t.ptr[k] == 'n' ? '\n' : t.ptr[k] == 't' ? '\t' : t.ptr[k]);
            } else {
                str_push(out, t.ptr[k]);
            }
        }
        return;
    }
    str_append(out, t);
}

// ---------------------------------------------------------------------------
// Value

void mepml_value_parse(StrView raw, MepmlValue *v) {
    const StrView t = mepml__trim(raw);
    const bool quoted = t.len >= 2 && (t.ptr[0] == '"' || t.ptr[0] == '\'') && t.ptr[t.len - 1] == t.ptr[0];
    str_clear(&v->s);
    mepml__unquote(t, &v->s);
    if (quoted || t.len == 0) return;
    // (strtoll/strtod read the text as c_str() did: to its first NUL.)
    Str tc = str_from(t);
    const char *b = str_cstr(&tc);
    char *end = NULL;
    errno = 0;
    const long long iv = strtoll(b, &end, 10);
    if (errno == 0 && end && *end == '\0' && end != b) {
        v->kind = MEPML_VALUE_INT;
        v->i = iv;
        v->d = (double)iv;
        str_free(&tc);
        return;
    }
    errno = 0;
    const double dv = strtod(b, &end);
    if (errno == 0 && end && *end == '\0' && end != b && !sv_eq_cstr(t, "inf") && !sv_eq_cstr(t, "nan")) {
        v->kind = MEPML_VALUE_DOUBLE;
        v->d = dv;
    }
    str_free(&tc);
}

// Splits `a=1, b="x, y", c` on top-level commas (quotes respected).
void mepml__split_options(StrView s, StrList *out) {
    Str cur = STR_INIT;
    char quote = 0;
    for (size_t k = 0; k < s.len; ++k) {
        const char c = s.ptr[k];
        if (quote) {
            str_push(&cur, c);
            if (c == '\\' && k + 1 < s.len) str_push(&cur, s.ptr[++k]);
            else if (c == quote) quote = 0;
            continue;
        }
        if (c == '"' || c == '\'') {
            quote = c;
            str_push(&cur, c);
        } else if (c == ',') {
            strlist_push(out, mepml__trim(str_view(&cur)));
            str_clear(&cur);
        } else {
            str_push(&cur, c);
        }
    }
    if (mepml__trim(str_view(&cur)).len) strlist_push(out, mepml__trim(str_view(&cur)));
    str_free(&cur);
}

bool mepml__parse_assignment(StrView s, MepmlOption *opt) {
    const size_t eq = sv_find_char(s, '=', 0);
    if (eq == SV_NPOS) return false;
    str_set(&opt->name, mepml__trim(sv_sub(s, 0, eq)));
    if (opt->name.len == 0) return false;
    MepmlValue v;
    mepml_value_init(&v);
    mepml_value_parse(sv_tail(s, eq + 1), &v);
    mepml_value_free(&opt->value);
    opt->value = v;
    return true;
}

// ---------------------------------------------------------------------------
// Block helpers

MepmlPos mepml_block_offset_to_pos(const MepmlBlock *b, int offset) {
    MepmlPos p = {0, 0};
    if (b->line_offsets.len == 0) return p;
    // (std::upper_bound: the first offset greater than `offset`.)
    size_t lo = 0, hi = b->line_offsets.len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (offset < b->line_offsets.items[mid]) hi = mid;
        else lo = mid + 1;
    }
    int idx = (int)lo - 1;
    if (idx < 0) idx = 0;
    p.line = b->line_start + idx;
    p.col = offset - b->line_offsets.items[idx];
    return p;
}

const MepmlOption *mepml_find_code_option(const MepmlBlock *block, StrView name) {
    for (size_t i = block->options.len; i-- > 0;)
        if (sv_eq(str_view(&block->options.items[i].name), name)) return &block->options.items[i];
    return NULL;
}

bool mepml_valid_code_id(StrView id) {
    if (id.len == 0 || id.len > 128) return false;
    for (size_t i = 0; i < id.len; i++) {
        const char c = id.ptr[i];
        if (!(mepml__is_alpha(c) || mepml__is_digit(c) || c == '_' || c == '-')) return false;
    }
    return true;
}

typedef struct RunVisit {
    const MepmlBlock *block;
    bool done;  // Done, else Active
} RunVisit;

typedef struct RunCtx {
    const MepmlBlock *target;
    StrMap named;  // id -> const MepmlBlock * (NULL for a duplicate)
    StrView language;  // the target's language, lowercased
    ARRAY(RunVisit) visits;
    MepmlCodeRunSource *run;
} RunCtx;

static void run_append(RunCtx *ctx, StrView value) {
    str_appendf(&ctx->run->key, "%zu", value.len);
    str_push(&ctx->run->key, ':');
    str_append(&ctx->run->key, value);
}

static bool run_visit(RunCtx *ctx, const MepmlBlock *block) {
    const MepmlOption *id = mepml_find_code_option(block, SV_LIT("id"));
    const StrView name = id ? str_view(&id->value.s) : SV_LIT("target");
    for (size_t i = 0; i < ctx->visits.len; i++) {
        if (ctx->visits.items[i].block != block) continue;
        if (ctx->visits.items[i].done) return true;
        str_clear(&ctx->run->error);
        str_append_cstr(&ctx->run->error, "cycle in use= at code block ");
        str_append(&ctx->run->error, name);
        return false;
    }
    RunVisit v = {block, false};
    array_push(&ctx->visits, v);
    Str lang = STR_INIT;
    mepml__lower(str_view(&block->lang), &lang);
    const bool same = sv_eq(str_view(&lang), ctx->language);
    str_free(&lang);
    if (!same) {
        str_clear(&ctx->run->error);
        str_append_cstr(&ctx->run->error, "language mismatch in use= for code block ");
        str_append(&ctx->run->error, name);
        return false;
    }
    if (mepml_find_code_option(block, SV_LIT("include")) && block->include.len == 0 && block->code.len == 0) {
        str_clear(&ctx->run->error);
        str_append_cstr(&ctx->run->error, "cannot resolve include= for code block ");
        str_append(&ctx->run->error, name);
        return false;
    }
    const MepmlOption *use = mepml_find_code_option(block, SV_LIT("use"));
    if (use) {
        const StrView u = str_view(&use->value.s);
        size_t start = 0;
        do {
            const size_t end = sv_find_char(u, ',', start);
            const StrView dependency = mepml__trim(sv_sub(u, start, end == SV_NPOS ? SV_NPOS : end - start));
            const MepmlBlock *const *found = strmap_get(&ctx->named, dependency);
            if (!mepml_valid_code_id(dependency) || !found) {
                str_clear(&ctx->run->error);
                str_append_cstr(&ctx->run->error, "unknown code block in use=: ");
                str_append(&ctx->run->error, dependency);
                return false;
            }
            if (!*found) {
                str_clear(&ctx->run->error);
                str_append_cstr(&ctx->run->error, "duplicate code block id: ");
                str_append(&ctx->run->error, dependency);
                return false;
            }
            if (!run_visit(ctx, *found)) return false;
            if (end == SV_NPOS) break;
            start = end + 1;
        } while (true);
    }
    if (block != ctx->target) {
        str_append(&ctx->run->code, str_view(&block->code));
        str_push(&ctx->run->code, '\n');
    }
    run_append(ctx, id ? str_view(&id->value.s) : SV_LIT(""));
    run_append(ctx, str_view(&block->code));
    for (size_t i = 0; i < ctx->visits.len; i++)
        if (ctx->visits.items[i].block == block) ctx->visits.items[i].done = true;
    return true;
}

void mepml_resolve_code_run_source(const MepmlDocument *doc, const MepmlBlock *target, MepmlCodeRunSource *run) {
    RunCtx ctx;
    ctx.target = target;
    ctx.run = run;
    ctx.visits.items = NULL;
    ctx.visits.len = ctx.visits.cap = 0;
    strmap_init(&ctx.named, sizeof(const MepmlBlock *));
    for (size_t i = 0; i < doc->blocks.len; i++) {
        const MepmlBlock *block = &doc->blocks.items[i];
        if (block->kind != MEPML_BLOCK_CODE || block->origin.len) continue;
        const MepmlOption *id = mepml_find_code_option(block, SV_LIT("id"));
        if (id) {
            bool added = false;
            const MepmlBlock **slot = strmap_put(&ctx.named, str_view(&id->value.s), &added);
            *slot = added ? block : NULL;
        }
    }
    Str language = STR_INIT;
    const MepmlOption *tid = mepml_find_code_option(target, SV_LIT("id"));
    if (tid) {
        const StrView idv = str_view(&tid->value.s);
        if (!mepml_valid_code_id(idv)) {
            str_append_cstr(&run->error, "invalid code block id: ");
            str_append(&run->error, idv);
        } else {
            // HEAD's named.at() threw for a target whose id is in no block
            // of the document's own (an imported block's); that is taken
            // as not a duplicate here.
            const MepmlBlock *const *slot = strmap_get(&ctx.named, idv);
            if (slot && *slot == NULL) {
                str_append_cstr(&run->error, "duplicate code block id: ");
                str_append(&run->error, idv);
            }
        }
        if (run->error.len) goto done;
    }

    // Store the exact inputs to avoid hash collisions or platform-specific
    // hashes. Length prefixes distinguish arbitrary code and option values.
    str_append_cstr(&run->key, "mepml-run-v1\n");
    run_append(&ctx, str_view(&target->lang));
    {
        Str n = STR_INIT;
        str_appendf(&n, "%zu", target->options.len);
        run_append(&ctx, str_view(&n));
        str_free(&n);
    }
    for (size_t i = 0; i < target->options.len; i++) {
        const MepmlOption *o = &target->options.items[i];
        run_append(&ctx, str_view(&o->name));
        Str k = STR_INIT;
        str_appendf(&k, "%d", (int)o->value.kind);
        run_append(&ctx, str_view(&k));
        str_free(&k);
        run_append(&ctx, str_view(&o->value.s));
    }
    mepml__lower(str_view(&target->lang), &language);
    ctx.language = str_view(&language);
    if (run_visit(&ctx, target)) str_append(&run->code, str_view(&target->code));
done:
    str_free(&language);
    array_free(&ctx.visits);
    strmap_free(&ctx.named);
}

const MepmlOption *mepml_document_find_option(const MepmlDocument *d, StrView name) {
    for (size_t i = 0; i < d->options.len; i++)
        if (sv_eq(str_view(&d->options.items[i].name), name)) return &d->options.items[i];
    return NULL;
}

int mepml_document_block_at_line(const MepmlDocument *d, int line) {
    for (size_t k = 0; k < d->blocks.len; ++k) {
        const MepmlBlock *b = &d->blocks.items[k];
        if (b->origin.len == 0 && line >= b->line_start && line <= b->line_end) return (int)k;
    }
    return -1;
}

static const char *const kCalloutKeywords[] = {"NOTE", "WARNING", "ERROR",   "INFO",     "TIP",     "HINT",   "IMPORTANT",
                                               "CAUTION", "TODO", "FIXME", "DANGER", "SUCCESS", "QUESTION", "EXAMPLE"};

const char *const *mepml_callout_keywords(size_t *count) {
    *count = sizeof kCalloutKeywords / sizeof kCalloutKeywords[0];
    return kCalloutKeywords;
}

// Definitions blue and facts orange, as decks set them; the theorem
// family shares one purple; examples green; remarks teal; proofs grey;
// notes slate blue, tips green, warnings amber, and the one thing not to
// miss red.
static const MepmlBoxKind kBoxKinds[] = {
    {"definition", "Definition", "#2c7fb8", "#eef5fb"},
    {"theorem", "Theorem", "#6a51a3", "#f4f1fa"},
    {"lemma", "Lemma", "#6a51a3", "#f4f1fa"},
    {"proposition", "Proposition", "#6a51a3", "#f4f1fa"},
    {"corollary", "Corollary", "#6a51a3", "#f4f1fa"},
    {"fact", "Fact", "#d95f0e", "#fdf2e9"},
    {"example", "Example", "#2e8b57", "#edf7f1"},
    {"remark", "Remark", "#1b7f86", "#ecf6f6"},
    {"proof", "Proof", "#5f6b7a", "#ffffff"},
    // What a callout comment (`// NOTE: ...`) was once used for: said
    // to the reader, so a block of the document rather than a comment.
    {"note", "Note", "#3b6ea5", "#eef3f9"},
    {"tip", "Tip", "#2f7d32", "#eef6ee"},
    {"warning", "Warning", "#b7791f", "#fdf6e7"},
    {"important", "Important", "#c62828", "#fdeeee"},
};

const MepmlBoxKind *mepml_box_kinds(size_t *count) {
    *count = sizeof kBoxKinds / sizeof kBoxKinds[0];
    return kBoxKinds;
}

const MepmlBoxKind *mepml_find_box_kind(StrView name) {
    for (size_t i = 0; i < sizeof kBoxKinds / sizeof kBoxKinds[0]; i++)
        if (sv_eq_cstr(name, kBoxKinds[i].name)) return &kBoxKinds[i];
    return NULL;
}

bool mepml_is_box_kind_name(StrView name) {
    if (name.len == 0 || !isalpha((unsigned char)name.ptr[0])) return false;
    for (size_t i = 0; i < name.len; i++)
        if (!isalnum((unsigned char)name.ptr[i]) && name.ptr[i] != '-') return false;
    return true;
}

void mepml_box_label(StrView kind, Str *out) {
    const MepmlBoxKind *k = mepml_find_box_kind(kind);
    if (k) {
        str_append_cstr(out, k->label);
        return;
    }
    for (size_t i = 0; i < kind.len; i++) {
        char c = kind.ptr[i];
        if (i == 0) c = (char)toupper((unsigned char)c);
        if (c == '-') c = ' ';
        str_push(out, c);
    }
}

int mepml_column_percent(const MepmlBlock *b) {
    const StrView v = str_view(&b->value);
    if (v.len < 2 || v.ptr[v.len - 1] != '%') return 0;
    int n = 0;
    for (size_t i = 0; i + 1 < v.len; ++i) {
        if (!isdigit((unsigned char)v.ptr[i]) || n > 100) return 0;
        n = n * 10 + (v.ptr[i] - '0');
    }
    return n >= 1 && n <= 100 ? n : 0;
}

void mepml_column_cols(const int *percents, size_t count, int total_cols, int gap, MepmlInts *out) {
    const int n = (int)count;
    if (n == 0) return;
    double named = 0;
    int unnamed = 0;
    for (size_t i = 0; i < count; i++) {
        const int p = percents[i];
        named += p > 0 ? p : 0;
        unnamed += p > 0 ? 0 : 1;
    }
    double share = 0.0;
    if (unnamed > 0) {
        const double x = (100.0 - named) / unnamed;
        share = 5.0 < x ? x : 5.0;  // (std::max(5.0, x))
    }
    double total = 0;
    for (size_t i = 0; i < count; i++) total += percents[i] > 0 ? percents[i] : share;
    int usable = total_cols - gap * (n - 1);
    if (usable < n) usable = n;
    for (size_t i = 0; i < count; i++) {
        const int p = percents[i];
        int w = (int)(usable * (p > 0 ? p : share) / total);
        if (w < 1) w = 1;
        array_push(out, w);
    }
}

void mepml_box_opener_text(StrView kind, Str *out) {
    if (mepml_find_box_kind(kind)) {
        str_push(out, '\\');
        str_append(out, kind);
        str_push(out, '(');
    } else {
        str_append_cstr(out, "\\boxed(");
        str_append(out, kind);
        str_append_cstr(out, ", ");
    }
}

void mepml_box_heading_doc(const MepmlDocument *doc, const MepmlBlock *b, Str *out) {
    MepmlBoxLook look = {STR_INIT, STR_INIT, STR_INIT, STR_INIT};
    mepml_export_box_look(doc, str_view(&b->keyword), &look);
    Str title = STR_INIT;
    mepml_inline_plain_text(&b->caption_inlines, &title);
    str_append(out, str_view(&look.label));
    if (title.len) {
        str_append_cstr(out, ": ");
        str_append(out, str_view(&title));
    }
    str_free(&title);
    mepml_box_look_free(&look);
}

void mepml_box_heading(const MepmlBlock *b, Str *out) {
    Str title = STR_INIT;
    mepml_inline_plain_text(&b->caption_inlines, &title);
    mepml_box_label(str_view(&b->keyword), out);
    if (title.len) {
        str_append_cstr(out, ": ");
        str_append(out, str_view(&title));
    }
    str_free(&title);
}

// ---------------------------------------------------------------------------
// Inline parser

typedef struct Marker {
    const char *open;
    const char *close;
    MepmlInlineKind kind;
    bool intraword;  // may open/close inside a word (super/subscript)
} Marker;

static const Marker kMarkers[] = {
    {",,", ",,", MEPML_INLINE_SUBSCRIPT, true},  {"*", "*", MEPML_INLINE_BOLD, false},
    {"~", "~", MEPML_INLINE_ITALIC, false},      {"_", "_", MEPML_INLINE_UNDERLINE, false},
    {"^", "^", MEPML_INLINE_SUPERSCRIPT, true},  {"<", ">", MEPML_INLINE_SMALL, false},
    {">", "<", MEPML_INLINE_BIG, false},         {"|", "|", MEPML_INLINE_MONO, false},
    {"=", "=", MEPML_INLINE_HIGHLIGHT, false},   {"-", "-", MEPML_INLINE_STRIKE, false},
    {"+", "+", MEPML_INLINE_INSERT, false},      {"!", "!", MEPML_INLINE_DELETE, false},
};

static bool in_set(char c, const char *set) {
    for (const char *p = set; *p; ++p)
        if (*p == c) return true;
    return false;
}

static bool is_marker_char(char c) { return c != '\0' && in_set(c, "*~_^<>|=-+!,"); }
static bool pre_ok(char c) {
    return c == '\0' || mepml__is_space(c) || c == '(' || c == '[' || c == '{' || c == '"' || c == '\'' || c == '/' ||
           is_marker_char(c);
}
static bool post_ok(char c) { return c == '\0' || mepml__is_space(c) || in_set(c, ".,;:!?)]}\"'/") || is_marker_char(c); }

static bool looks_like_url(StrView s) {
    if (s.len == 0 || sv_find_char(s, ' ', 0) != SV_NPOS || sv_find_char(s, '\n', 0) != SV_NPOS) return false;
    return sv_find(s, SV_LIT("://"), 0) != SV_NPOS || sv_starts_with(s, SV_LIT("mailto:")) ||
           sv_starts_with(s, SV_LIT("file:")) || sv_starts_with(s, SV_LIT("./")) || sv_starts_with(s, SV_LIT("../")) ||
           sv_starts_with(s, SV_LIT("#"));
}

typedef struct InlineCtx {
    StrView s;
    int *footnotes;
} InlineCtx;

static void parse_range(InlineCtx *ctx, int b, int e, MepmlInlines *out);

// std::string::find(c, from) as an int: -1 for npos.
static int find_char_from(StrView s, char c, int from) {
    if (from < 0) from = 0;
    const size_t k = sv_find_char(s, c, (size_t)from);
    return k == SV_NPOS ? -1 : (int)k;
}

// Finds the closing marker for an opener whose content starts at `from`.
static int find_closer(StrView s, int from, int e, const Marker *m) {
    const int cl = (int)strlen(m->close);
    for (int j = from; j + cl <= e; ++j) {
        const char c = mepml__at(s, j);
        if (c == '\\') {
            // A command's `(...)` arguments are inside it, like a `{...}` group.
            int k = j + 1;
            while (k < e && mepml__is_alpha(mepml__at(s, k))) ++k;
            const int g = k > j + 1 ? mepml__read_group(s, k, e, false) : -1;
            j = g > 0 && mepml__at(s, k) == '(' ? g - 1 : j + 1;
            continue;
        }
        if (c == '`') {
            const int k = find_char_from(s, '`', j + 1);
            if (k > 0 && k < e) j = k;
            continue;
        }
        if (c == '{') {
            const int k = mepml__read_group(s, j, e, false);
            if (k > 0) j = k - 1;
            continue;
        }
        if (!mepml__starts_at(s, j, m->close) || j == from) continue;
        if (mepml__is_space(mepml__at(s, j - 1))) continue;
        if (!m->intraword && !(j + cl >= e ? true : post_ok(mepml__at(s, j + cl)))) continue;
        // `**`/`--` style doubled markers never close a single-char run.
        if (cl == 1 && mepml__at(s, j + 1) == m->close[0] && !m->intraword) continue;
        return j;
    }
    return -1;
}

// std::string::find(lit, from) as a size_t (SV_NPOS for none).
static size_t find_lit(StrView s, const char *lit, int from) {
    if (from < 0) from = 0;
    if ((size_t)from > s.len) return SV_NPOS;
    return sv_find(s, sv_from_cstr(lit), (size_t)from);
}

static void set_sub(Str *dst, StrView s, int b, int e) { str_set(dst, mepml__sub(s, b, e)); }

static bool try_math(InlineCtx *ctx, int i, int e, MepmlInline *node) {
    const StrView s = ctx->s;
    int open = 0, close_at = -1, close_len = 0;
    bool display = false;
    if (mepml__starts_at(s, i, "\\(")) {
        open = 2;
        const size_t k = find_lit(s, "\\)", i + 2);
        if (k == SV_NPOS || (int)k + 2 > e) return false;
        close_at = (int)k;
        close_len = 2;
    } else if (mepml__starts_at(s, i, "$$")) {
        open = 2;
        const size_t k = find_lit(s, "$$", i + 2);
        if (k == SV_NPOS || (int)k + 2 > e) return false;
        close_at = (int)k;
        close_len = 2;
        display = true;
    } else if (mepml__at(s, i) == '$') {
        // Pandoc's rule: no space just inside either dollar, and a closing
        // dollar followed by a digit is a price, not math.
        if (mepml__is_space(mepml__at(s, i + 1)) || mepml__at(s, i + 1) == '\0') return false;
        open = 1;
        for (int j = i + 1; j < e; ++j) {
            const char c = mepml__at(s, j);
            if (c == '\\') {
                ++j;
                continue;
            }
            if (c == '$') {
                if (mepml__is_space(mepml__at(s, j - 1)) || mepml__is_digit(mepml__at(s, j + 1))) return false;
                close_at = j;
                close_len = 1;
                break;
            }
        }
        if (close_at < 0) return false;
    } else {
        return false;
    }
    if (close_at <= i + open) return false;
    node->kind = MEPML_INLINE_MATH;
    node->start = i;
    node->inner_start = i + open;
    node->inner_end = close_at;
    node->end = close_at + close_len;
    set_sub(&node->text, s, node->inner_start, node->inner_end);
    if (display) str_set(&node->arg, SV_LIT("display"));
    if (mepml__starts_at(s, node->end, "\\alttext(") || mepml__starts_at(s, node->end, "@alttext{")) {
        const int g = mepml__read_group(s, node->end + 8, e, false);
        if (g > 0) {
            set_sub(&node->alt, s, node->end + 9, g - 1);
            node->end = g;
        }
    }
    return true;
}

// Names mepml itself gives a meaning after `\`: the inline commands, the
// directives and the command machinery. Any other `\name(` is a call of a
// user command (\define), or of \when / \otherwise.
static const char *const kBuiltinCommandNames[] = {
    "f",        "fs",       "color",    "fn",           "cite",              "citep",  "alttext",
    "caption",  "image",    "video",    "import",       "citation",          "toc",    "bibliography",
    "printbibliography",    "abstract", "slide",        "define",            "raw",    "boxed",
    "class",    "columns",  "column",   "tabs",         "tab"};

bool mepml__is_builtin_command_name(StrView name) {
    for (size_t i = 0; i < sizeof kBuiltinCommandNames / sizeof kBuiltinCommandNames[0]; i++)
        if (sv_eq_cstr(name, kBuiltinCommandNames[i])) return true;
    return mepml_find_box_kind(name) != NULL;
}
bool mepml__is_user_command_name(StrView name) { return name.len != 0 && !mepml__is_builtin_command_name(name); }

// `\raw(formats, text)`: the text goes into the matching exports as it is.
static bool try_raw(InlineCtx *ctx, int i, int j, int e, MepmlInline *node) {
    const StrView s = ctx->s;
    if (mepml__at(s, j) != '(') return false;
    const int g = mepml__read_group(s, j, e, false);
    if (g < 0) return false;
    MepmlInts commas = {NULL, 0, 0};
    mepml__arg_commas(s, j + 1, g - 1, 1, &commas);
    if (commas.len == 0) {
        array_free(&commas);
        return false;
    }
    const int c0 = commas.items[0];
    array_free(&commas);
    node->kind = MEPML_INLINE_RAW;
    node->start = i;
    str_set(&node->arg, mepml__trim(mepml__sub(s, j + 1, c0)));
    int from = c0 + 1;
    while (from < g - 1 && (mepml__at(s, from) == ' ' || mepml__at(s, from) == '\t')) ++from;
    node->inner_start = from;
    node->inner_end = g - 1;
    node->end = g;
    set_sub(&node->text, s, from, g - 1);
    return true;
}

// `\name(args)` calling a user command: the arguments read as prose, so
// the editor styles what they hold.
static bool try_user_command(InlineCtx *ctx, int i, int j, int e, StrView name, MepmlInline *node) {
    const StrView s = ctx->s;
    if (mepml__at(s, j) != '(') return false;
    const int g = mepml__read_group(s, j, e, false);
    if (g < 0) return false;
    node->kind = MEPML_INLINE_COMMAND;
    node->start = i;
    str_set(&node->arg, name);
    node->inner_start = j + 1;
    node->inner_end = g - 1;
    node->end = g;
    set_sub(&node->text, s, j + 1, g - 1);
    parse_range(ctx, node->inner_start, node->inner_end, &node->children);
    return true;
}

static bool try_command(InlineCtx *ctx, int i, int e, MepmlInline *node) {
    const StrView s = ctx->s;
    int j = i + 1;
    while (j < e && mepml__is_alpha(mepml__at(s, j))) ++j;
    const StrView name = mepml__sub(s, i + 1, j);
    if (name.len == 0) return false;
    int ngroups = 0;
    MepmlInlineKind kind;
    if (sv_eq_cstr(name, "f")) kind = MEPML_INLINE_FONT, ngroups = 2;
    else if (sv_eq_cstr(name, "fs")) kind = MEPML_INLINE_FONT_SIZE, ngroups = 2;
    else if (sv_eq_cstr(name, "color")) kind = MEPML_INLINE_COLOR, ngroups = 2;
    else if (sv_eq_cstr(name, "class")) kind = MEPML_INLINE_CLASS, ngroups = 2;
    else if (sv_eq_cstr(name, "fn")) kind = MEPML_INLINE_FOOTNOTE, ngroups = 1;
    else if (sv_eq_cstr(name, "cite")) kind = MEPML_INLINE_CITE, ngroups = 1;
    else if (sv_eq_cstr(name, "citep")) kind = MEPML_INLINE_CITEP, ngroups = 1;
    else if (sv_eq_cstr(name, "raw")) return try_raw(ctx, i, j, e, node);
    else if (mepml__is_user_command_name(name)) return try_user_command(ctx, i, j, e, name, node);
    else return false;
    const int g1 = mepml__read_group(s, j, e, false);
    if (g1 < 0) return false;
    node->kind = kind;
    node->start = i;
    if (mepml__at(s, j) == '(') {
        // `\name(arg, text)`: the arguments before the text end at the
        // first top-level commas; the text is the rest.
        int from = j + 1;
        if (ngroups == 2) {
            MepmlInts commas = {NULL, 0, 0};
            mepml__arg_commas(s, j + 1, g1 - 1, 1, &commas);
            if (commas.len == 0) {
                array_free(&commas);
                return false;
            }
            const int c0 = commas.items[0];
            array_free(&commas);
            str_set(&node->arg, mepml__trim(mepml__sub(s, j + 1, c0)));
            from = c0 + 1;
            while (from < g1 - 1 && mepml__is_space(mepml__at(s, from))) ++from;
        }
        node->inner_start = from;
        node->inner_end = g1 - 1;
        node->end = g1;
    } else if (ngroups == 1) {
        node->inner_start = j + 1;
        node->inner_end = g1 - 1;
        node->end = g1;
    } else {
        int k = g1;
        while (k < e && mepml__is_space(mepml__at(s, k))) ++k;
        const int g2 = mepml__read_group(s, k, e, false);
        if (g2 < 0) return false;
        str_set(&node->arg, mepml__trim(mepml__sub(s, j + 1, g1 - 1)));
        node->inner_start = k + 1;
        node->inner_end = g2 - 1;
        node->end = g2;
    }
    if (kind == MEPML_INLINE_CITE || kind == MEPML_INLINE_CITEP) {
        str_set(&node->text, mepml__trim(mepml__sub(s, node->inner_start, node->inner_end)));
    } else {
        if (kind == MEPML_INLINE_FOOTNOTE && ctx->footnotes) node->number = ++*ctx->footnotes;
        parse_range(ctx, node->inner_start, node->inner_end, &node->children);
    }
    return true;
}

static bool try_link(InlineCtx *ctx, int i, int e, MepmlInline *node) {
    const StrView s = ctx->s;
    int depth = 0, close = -1, bar = -1;
    for (int j = i; j < e; ++j) {
        const char c = mepml__at(s, j);
        if (c == '\\') {
            ++j;
            continue;
        }
        if (c == '\n') return false;
        if (c == '[') ++depth;
        if (c == ']' && --depth == 0) {
            close = j;
            break;
        }
        if (c == '|' && depth == 1) bar = j;  // last top-level bar: urls rarely contain one
    }
    if (close < 0) return false;
    node->kind = MEPML_INLINE_LINK;
    node->start = i;
    node->end = close + 1;
    if (bar > 0) {
        str_set(&node->arg, mepml__trim(mepml__sub(s, bar + 1, close)));
        if (node->arg.len == 0) return false;
        node->inner_start = i + 1;
        node->inner_end = bar;
        parse_range(ctx, node->inner_start, node->inner_end, &node->children);
    } else {
        const StrView url = mepml__sub(s, i + 1, close);
        if (!looks_like_url(url)) return false;
        str_set(&node->arg, url);
        node->inner_start = i + 1;
        node->inner_end = close;
        MepmlInline t;
        mepml_inline_init(&t);
        t.kind = MEPML_INLINE_TEXT;
        str_set(&t.text, url);
        t.start = t.inner_start = i + 1;
        t.end = t.inner_end = close;
        array_push(&node->children, t);
    }
    return true;
}

static bool try_emphasis(InlineCtx *ctx, int i, int e, MepmlInline *node) {
    const StrView s = ctx->s;
    for (size_t mi = 0; mi < sizeof kMarkers / sizeof kMarkers[0]; mi++) {
        const Marker *m = &kMarkers[mi];
        if (!mepml__starts_at(s, i, m->open)) continue;
        const int ol = (int)strlen(m->open);
        const char next = mepml__at(s, i + ol);
        if (i + ol >= e || mepml__is_space(next)) continue;
        if (ol == 1 && next == m->open[0] && !m->intraword) continue;  // `**`, `==`, `--`
        if (!m->intraword && !pre_ok(mepml__at(s, i - 1))) continue;
        const int j = find_closer(s, i + ol, e, m);
        if (j < 0) continue;
        const int cl = (int)strlen(m->close);
        node->kind = m->kind;
        node->start = i;
        node->inner_start = i + ol;
        node->inner_end = j;
        node->end = j + cl;
        parse_range(ctx, node->inner_start, node->inner_end, &node->children);
        return true;
    }
    return false;
}

static void flush_text(StrView s, int text_start, int upto, MepmlInlines *out) {
    if (upto > text_start) {
        MepmlInline t;
        mepml_inline_init(&t);
        t.kind = MEPML_INLINE_TEXT;
        set_sub(&t.text, s, text_start, upto);
        t.start = t.inner_start = text_start;
        t.end = t.inner_end = upto;
        array_push(out, t);
    }
}

static void parse_range(InlineCtx *ctx, int b, int e, MepmlInlines *out) {
    const StrView s = ctx->s;
    int text_start = b;
    int i = b;
    while (i < e) {
        const char c = mepml__at(s, i);
        MepmlInline node;
        mepml_inline_init(&node);
        bool ok = false;
        if (c == '\\') {
            if (mepml__at(s, i + 1) == '(') ok = try_math(ctx, i, e, &node);
            else if (mepml__is_alpha(mepml__at(s, i + 1))) ok = try_command(ctx, i, e, &node);
            // An escape, or a `\(` that opens no maths: a literal parenthesis.
            if (!ok && !mepml__is_alpha(mepml__at(s, i + 1)) && i + 1 < e && !mepml__is_space(mepml__at(s, i + 1))) {
                // Escape: `\*` is a literal star. The backslash is markup.
                mepml_inline_free(&node);
                flush_text(s, text_start, i, out);
                MepmlInline t;
                mepml_inline_init(&t);
                t.kind = MEPML_INLINE_TEXT;
                set_sub(&t.text, s, i + 1, i + 2);
                t.start = i;
                t.inner_start = i + 1;
                t.end = t.inner_end = i + 2;
                array_push(out, t);
                i += 2;
                text_start = i;
                continue;
            }
        } else if (c == '`') {
            const size_t k = (size_t)i + 1 <= s.len ? sv_find_char(s, '`', (size_t)i + 1) : SV_NPOS;
            if (k != SV_NPOS && (int)k < e && (int)k > i + 1) {
                node.kind = MEPML_INLINE_VERBATIM;
                node.start = i;
                node.inner_start = i + 1;
                node.inner_end = (int)k;
                node.end = (int)k + 1;
                set_sub(&node.text, s, node.inner_start, node.inner_end);
                ok = true;
            }
        } else if (c == '$') {
            ok = try_math(ctx, i, e, &node);
        } else if (c == '[') {
            ok = try_link(ctx, i, e, &node);
        } else if (c == '/' && mepml__at(s, i + 1) == '/' && (i == 0 || mepml__is_space(mepml__at(s, i - 1))) &&
                   (mepml__is_space(mepml__at(s, i + 2)) || mepml__at(s, i + 2) == '\0' || i + 2 >= e)) {
            int k = i;
            while (k < e && mepml__at(s, k) != '\n') ++k;
            node.kind = MEPML_INLINE_COMMENT;
            node.start = i;
            node.inner_start = i + 2;
            node.inner_end = node.end = k;
            str_set(&node.text, mepml__trim(mepml__sub(s, i + 2, k)));
            ok = true;
        } else if (is_marker_char(c)) {
            ok = try_emphasis(ctx, i, e, &node);
        }
        if (ok) {
            flush_text(s, text_start, i, out);
            i = node.end;
            array_push(out, node);
            text_start = i;
        } else {
            // (Most characters try nothing: only free what an attempt left.)
            if (node.text.cap || node.arg.cap || node.alt.cap || node.children.items) mepml_inline_free(&node);
            ++i;
        }
    }
    flush_text(s, text_start, e, out);
}

void mepml__parse_range(StrView s, int b, int e, int *footnotes, MepmlInlines *out) {
    InlineCtx ctx = {s, footnotes};
    parse_range(&ctx, b, e, out);
}

void mepml_parse_inlines(StrView text, int *footnote_counter, MepmlInlines *out) {
    InlineCtx ctx = {text, footnote_counter};
    parse_range(&ctx, 0, mepml__len(text), out);
}
