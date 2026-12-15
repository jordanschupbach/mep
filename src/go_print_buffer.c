// Go printer whitespace and output state. Copyright 2009 The Go Authors.
// BSD-style license; the full notice is in go_parse.c.

#include "go_print_buffer.h"

#include <string.h>

#include "go_printer_internal.h"
#include "go_tabwriter.h"

void go_print_buffer_init(GoPrintBuffer *buffer, int base_indent) {
    *buffer = (GoPrintBuffer){.pos = {0, 1, 1}, .out = {0, 1, 1}, .base_indent = base_indent};
}

void go_print_buffer_free(GoPrintBuffer *buffer) {
    str_free(&buffer->text);
    array_free(&buffer->go_build);
    array_free(&buffer->plus_build);
}

static void append_repeat(Str *out, char ch, int count) {
    if (count <= 0) return;
    size_t end = out->len + (size_t)count;
    str_reserve(out, end);
    memset(out->ptr + out->len, ch, (size_t)count);
    out->len = end;
    out->ptr[end] = '\0';
}

static void write_indent(GoPrintBuffer *buffer) {
    int count = buffer->base_indent + buffer->indent;
    append_repeat(&buffer->text, '\t', count);
    buffer->pos.offset += count;
    buffer->pos.column += count;
    buffer->out.column += count;
}

void go_print_write_byte(GoPrintBuffer *buffer, char ch, int count) {
    if (buffer->end_alignment) {
        switch (ch) {
            case '\t': case '\v':
                ch = ' ';
                break;
            case '\n': case '\f':
                ch = '\f';
                buffer->end_alignment = false;
                break;
            default:
                break;
        }
    }
    if (buffer->out.column == 1) write_indent(buffer);
    append_repeat(&buffer->text, ch, count);
    buffer->pos.offset += count;
    if (ch == '\n' || ch == '\f') {
        buffer->pos.line += count;
        buffer->out.line += count;
        buffer->pos.column = 1;
        buffer->out.column = 1;
    } else {
        buffer->pos.column += count;
        buffer->out.column += count;
    }
}

void go_print_write_string(GoPrintBuffer *buffer, GoPrintPosition pos, StrView text, bool literal) {
    if (buffer->out.column == 1) write_indent(buffer);
    if (pos.line > 0) buffer->pos = pos;
    if (literal) str_push(&buffer->text, GO_TAB_ESCAPE);
    str_append(&buffer->text, text);
    int lines = 0;
    size_t last_break = 0;
    for (size_t i = 0; i < text.len; ++i) {
        if (text.ptr[i] == '\n' || text.ptr[i] == '\f') {
            ++lines;
            last_break = i;
        }
    }
    buffer->pos.offset += (int)text.len;
    if (lines) {
        buffer->end_alignment = true;
        buffer->pos.line += lines;
        buffer->out.line += lines;
        buffer->pos.column = (int)(text.len - last_break);
        buffer->out.column = buffer->pos.column;
    } else {
        buffer->pos.column += (int)text.len;
        buffer->out.column += (int)text.len;
    }
    if (literal) str_push(&buffer->text, GO_TAB_ESCAPE);
    buffer->last = buffer->pos;
}

static void write_space(GoPrintBuffer *buffer, size_t count) {
    unsigned char *pending = buffer->pending;
    for (size_t i = 0; i < count; ++i) {
        unsigned char ch = pending[i];
        switch (ch) {
            case GO_PRINT_WS_IGNORE:
                break;
            case GO_PRINT_WS_INDENT:
                ++buffer->indent;
                break;
            case GO_PRINT_WS_UNINDENT:
                if (buffer->indent > 0) --buffer->indent;
                break;
            case GO_PRINT_WS_NEWLINE: case GO_PRINT_WS_FORMFEED:
                if (i + 1 < count && pending[i + 1] == GO_PRINT_WS_UNINDENT) {
                    if (buffer->indent > 0) --buffer->indent;
                    pending[i + 1] = GO_PRINT_WS_FORMFEED;
                    break;
                }
                go_print_write_byte(buffer, (char)ch, 1);
                break;
            default:
                go_print_write_byte(buffer, (char)ch, 1);
                break;
        }
    }
    buffer->pending_count -= count;
    memmove(pending, pending + count, buffer->pending_count);
}

void go_print_flush_space(GoPrintBuffer *buffer) {
    write_space(buffer, buffer->pending_count);
}

void go_print_queue_space(GoPrintBuffer *buffer, unsigned char space) {
    if (space == GO_PRINT_WS_IGNORE) return;
    if (buffer->pending_count == GO_PRINT_WS_CAPACITY) go_print_flush_space(buffer);
    buffer->pending[buffer->pending_count++] = space;
}

void go_print_separate_tokens(GoPrintBuffer *buffer) {
    buffer->pending[0] = GO_PRINT_WS_BLANK;
    buffer->pending_count = 1;
}

bool go_print_has_linebreak(const GoPrintBuffer *buffer) {
    for (size_t i = 0; i < buffer->pending_count; ++i) {
        if (buffer->pending[i] == GO_PRINT_WS_NEWLINE || buffer->pending[i] == GO_PRINT_WS_FORMFEED) return true;
    }
    return false;
}

void go_print_comment_prefix(GoPrintBuffer *buffer, GoPrintPosition pos, GoPrintPosition next,
                             bool has_previous, bool previous_is_line, GoToken next_token) {
    if (!buffer->text.len) return;
    unsigned char *pending = buffer->pending;
    size_t count = 0;
    if (pos.line == buffer->last.line && !previous_is_line) {
        bool has_separator = false;
        if (!has_previous) {
            for (size_t i = 0; i < buffer->pending_count; ++i) {
                unsigned char ch = pending[i];
                if (ch == GO_PRINT_WS_BLANK) {
                    pending[i] = GO_PRINT_WS_IGNORE;
                } else if (ch == GO_PRINT_WS_VTAB) {
                    has_separator = true;
                } else if (ch != GO_PRINT_WS_INDENT) {
                    count = i;
                    break;
                }
            }
            write_space(buffer, count);
        }
        if (!has_separator) go_print_write_byte(buffer, pos.line == next.line ? ' ' : '\t', 1);
        return;
    }
    bool dropped_linebreak = false;
    for (size_t i = 0; i < buffer->pending_count; ++i) {
        unsigned char ch = pending[i];
        if (ch == GO_PRINT_WS_BLANK || ch == GO_PRINT_WS_VTAB) {
            pending[i] = GO_PRINT_WS_IGNORE;
            continue;
        }
        if (ch == GO_PRINT_WS_INDENT) continue;
        if (ch == GO_PRINT_WS_UNINDENT) {
            if (i + 1 < buffer->pending_count && pending[i + 1] == GO_PRINT_WS_UNINDENT) continue;
            if (next_token != GO_TOK_RBRACE && pos.column == next.column) continue;
        } else if (ch == GO_PRINT_WS_NEWLINE || ch == GO_PRINT_WS_FORMFEED) {
            pending[i] = GO_PRINT_WS_IGNORE;
            dropped_linebreak = !has_previous;
        }
        count = i;
        break;
    }
    write_space(buffer, count);
    int lines = 0;
    if (pos.line > 0 && buffer->last.line > 0 && pos.line > buffer->last.line) lines = pos.line - buffer->last.line;
    if (!buffer->indent && dropped_linebreak) ++lines;
    if (!lines && previous_is_line) lines = 1;
    if (lines > 0) {
        go_print_write_byte(buffer, '\f', lines > GO_PRINT_MAX_NEWLINES ? GO_PRINT_MAX_NEWLINES : lines);
    }
}

GoPrintBreaks go_print_comment_suffix(GoPrintBuffer *buffer, bool needs_linebreak) {
    GoPrintBreaks result = {0};
    for (size_t i = 0; i < buffer->pending_count; ++i) {
        unsigned char *ch = &buffer->pending[i];
        if (*ch == GO_PRINT_WS_BLANK || *ch == GO_PRINT_WS_VTAB) {
            *ch = GO_PRINT_WS_IGNORE;
        } else if (*ch == GO_PRINT_WS_NEWLINE || *ch == GO_PRINT_WS_FORMFEED) {
            if (needs_linebreak) {
                needs_linebreak = false;
                result.wrote_newline = true;
            } else {
                if (*ch == GO_PRINT_WS_FORMFEED) result.dropped_formfeed = true;
                *ch = GO_PRINT_WS_IGNORE;
            }
        }
    }
    go_print_flush_space(buffer);
    if (needs_linebreak) {
        go_print_write_byte(buffer, '\n', 1);
        result.wrote_newline = true;
    }
    return result;
}

void go_print_record_build_line(GoPrintBuffer *buffer, StrView text) {
    if (go_is_build_line(text)) array_push(&buffer->go_build, (int)buffer->text.len);
    else if (go_is_plus_build_line(text)) array_push(&buffer->plus_build, (int)buffer->text.len);
}

void go_print_buffer_finish(const GoPrintBuffer *buffer, unsigned mode, int tab_width, Str *out) {
    go_print_finish(str_view(&buffer->text), mode, tab_width, buffer->go_build.items, buffer->go_build.len,
                    buffer->plus_build.items, buffer->plus_build.len, out);
}
