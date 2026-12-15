// Ported from JuliaSyntax.jl 0.4.10 parse_stream.jl (MIT "Expat" licence,
// Copyright (c) 2021 Julia Computing and contributors).

#include "julia_parse_buffer.h"

#include <string.h>

enum {
    TRIVIA_FLAG = 1u << 0, DOTOP_FLAG = 1u << 1, SUFFIXED_FLAG = 1u << 2,
    NONNUMERIC_FLAGS = 0xffu,
};

static bool is_whitespace(const JuliaStreamKinds *kinds, JuliaKind kind) {
    return kind == kinds->whitespace || kind == kinds->comment || kind == kinds->newline;
}

void julia_buffer_init(JuliaParseBuffer *buffer, const JuliaStreamKinds *kinds) {
    *buffer = (JuliaParseBuffer){.kinds = kinds, .lookahead_index = 1};
    JuliaSyntaxToken sentinel = {kinds->tombstone, 0, kinds->tombstone, false, 1};
    array_push(&buffer->tokens, sentinel);
}

void julia_buffer_free(JuliaParseBuffer *buffer) {
    array_free(&buffer->tokens);
    array_free(&buffer->lookahead);
    array_free(&buffer->ranges);
    array_free(&buffer->string_indents);
}

static void refill(JuliaParseBuffer *buffer, JuliaReadToken read, void *context) {
    bool had_whitespace = false;
    size_t count = 0;
    for (;;) {
        JuliaRawToken raw;
        read(context, &raw);
        bool whitespace = is_whitespace(buffer->kinds, raw.kind);
        had_whitespace = had_whitespace || whitespace;
        uint16_t flags = (raw.dotop ? DOTOP_FLAG : 0) | (raw.suffix ? SUFFIXED_FLAG : 0);
        JuliaSyntaxToken token = {raw.kind, flags, raw.kind, had_whitespace, (uint32_t)(raw.endbyte + 2)};
        array_push(&buffer->lookahead, token);
        ++count;
        if (raw.kind == buffer->kinds->end_marker) return;
        if (!whitespace) {
            had_whitespace = false;
            if (count > 100) return;
        }
    }
}

size_t julia_buffer_lookahead_index(JuliaParseBuffer *buffer, size_t n, bool skip_newlines,
                                    JuliaReadToken read, void *context) {
    size_t i = buffer->lookahead_index;
    const JuliaStreamKinds *kinds = buffer->kinds;
    for (;;) {
        if (i >= buffer->lookahead.len) {
            size_t consumed = buffer->lookahead_index - 1;
            if ((double)consumed > 0.9 * (double)buffer->lookahead.len) {
                buffer->lookahead.len -= consumed;
                memmove(buffer->lookahead.items, buffer->lookahead.items + consumed,
                        buffer->lookahead.len * sizeof(*buffer->lookahead.items));
                i -= consumed;
                buffer->lookahead_index = 1;
            }
            refill(buffer, read, context);
            continue;
        }
        JuliaKind kind = buffer->lookahead.items[i - 1].kind;
        if (kind != kinds->whitespace && kind != kinds->comment && (kind != kinds->newline || !skip_newlines)) {
            if (n == 1) return i;
            --n;
        }
        ++i;
    }
}

size_t julia_buffer_peek(JuliaParseBuffer *buffer, size_t n, bool skip_newlines, bool skip_whitespace,
                         JuliaReadToken read, void *context) {
    if (++buffer->peek_count > 100000) return 0;
    size_t i = julia_buffer_lookahead_index(buffer, n, skip_newlines, read, context);
    return skip_whitespace ? i : buffer->lookahead_index;
}

static bool token_is_last(const JuliaParseBuffer *buffer, JuliaStreamPosition pos) {
    return pos.range_index == 0 || pos.token_index > buffer->ranges.items[pos.range_index - 1].last_token;
}

JuliaPeekBehind julia_buffer_behind(const JuliaParseBuffer *buffer, JuliaStreamPosition pos) {
    JuliaKind none = buffer->kinds->none;
    if (token_is_last(buffer, pos) && pos.token_index > 0) {
        const JuliaSyntaxToken *token = &buffer->tokens.items[pos.token_index - 1];
        return (JuliaPeekBehind){token->kind, token->flags & NONNUMERIC_FLAGS, token->orig_kind, true};
    }
    if (buffer->ranges.len && pos.range_index > 0) {
        const JuliaTaggedRange *range = &buffer->ranges.items[pos.range_index - 1];
        return (JuliaPeekBehind){range->kind, range->flags, none, false};
    }
    return (JuliaPeekBehind){none, 0, none, true};
}

JuliaStreamPosition julia_buffer_first_child(const JuliaParseBuffer *buffer, JuliaStreamPosition pos) {
    const JuliaTaggedRange *ranges = buffer->ranges.items;
    const JuliaTaggedRange *parent = &ranges[pos.range_index - 1];
    uint32_t child = 0;
    for (uint32_t i = pos.range_index - 1; i > 0; --i) {
        const JuliaTaggedRange *range = &ranges[i - 1];
        if (range->first_token < parent->first_token) break;
        if (!(range->flags & TRIVIA_FLAG) && (!child || range->first_token < ranges[child - 1].first_token))
            child = i;
    }
    uint32_t token = 0;
    for (uint32_t i = parent->first_token; i <= parent->last_token; ++i) {
        if (!(buffer->tokens.items[i - 1].flags & TRIVIA_FLAG)) {
            token = i;
            break;
        }
    }
    if (!child || (token && ranges[child - 1].first_token > token))
        return (JuliaStreamPosition){token, 0};
    return (JuliaStreamPosition){ranges[child - 1].last_token, child};
}

JuliaStreamPosition julia_buffer_last_child(const JuliaParseBuffer *buffer, JuliaStreamPosition pos) {
    const JuliaTaggedRange *ranges = buffer->ranges.items;
    const JuliaTaggedRange *parent = &ranges[pos.range_index - 1];
    uint32_t child = pos.range_index - 1;
    if (child && ranges[child - 1].first_token < parent->first_token) child = 0;
    uint32_t token = 0;
    for (uint32_t i = parent->last_token; i >= parent->first_token && i > 0; --i) {
        if (!(buffer->tokens.items[i - 1].flags & TRIVIA_FLAG)) {
            token = i;
            break;
        }
    }
    if (!child || (token && ranges[child - 1].last_token < token))
        return (JuliaStreamPosition){token, 0};
    return (JuliaStreamPosition){ranges[child - 1].last_token, child};
}

JuliaStreamPosition julia_buffer_behind_pos(const JuliaParseBuffer *buffer, bool skip_trivia, bool skip_parens) {
    uint32_t token = (uint32_t)buffer->tokens.len, range = (uint32_t)buffer->ranges.len;
    if (skip_parens) {
        while (range && buffer->ranges.items[range - 1].kind == buffer->kinds->parens) --range;
    }
    uint32_t last = range ? buffer->ranges.items[range - 1].last_token : 0;
    while (token > last) {
        const JuliaSyntaxToken *t = &buffer->tokens.items[token - 1];
        if (t->kind != buffer->kinds->tombstone && (!skip_trivia || !(t->flags & TRIVIA_FLAG))) break;
        --token;
    }
    return (JuliaStreamPosition){token, range};
}

void julia_buffer_bump(JuliaParseBuffer *buffer, size_t n, uint16_t flags, JuliaKind remap) {
    if (n < buffer->lookahead_index) return;
    for (size_t i = buffer->lookahead_index; i <= n; ++i) {
        JuliaSyntaxToken token = buffer->lookahead.items[i - 1];
        if (token.kind == buffer->kinds->end_marker) break;
        token.orig_kind = token.kind;
        token.flags = (token.flags & NONNUMERIC_FLAGS) | flags;
        if (is_whitespace(buffer->kinds, token.kind)) token.flags |= TRIVIA_FLAG;
        else if (remap != buffer->kinds->none) token.kind = remap;
        array_push(&buffer->tokens, token);
    }
    buffer->lookahead_index = n + 1;
    buffer->peek_count = 0;
}

void julia_buffer_invisible(JuliaParseBuffer *buffer, JuliaKind kind, uint16_t flags) {
    uint32_t next = buffer->tokens.items[buffer->tokens.len - 1].next_byte;
    JuliaSyntaxToken token = {kind, flags, kind, false, next};
    array_push(&buffer->tokens, token);
    buffer->peek_count = 0;
}

void julia_buffer_glue(JuliaParseBuffer *buffer, JuliaKind kind, uint16_t flags) {
    JuliaSyntaxToken token = {kind, flags, kind, false, buffer->lookahead.items[buffer->lookahead_index].next_byte};
    array_push(&buffer->tokens, token);
    buffer->lookahead_index += 2;
    buffer->peek_count = 0;
}

void julia_buffer_split(JuliaParseBuffer *buffer, const JuliaSplitSpec *spec, size_t count) {
    JuliaSyntaxToken original = buffer->lookahead.items[buffer->lookahead_index++ - 1];
    uint32_t byte = buffer->tokens.items[buffer->tokens.len - 1].next_byte;
    for (size_t i = 0; i < count; ++i) {
        byte = i + 1 == count ? original.next_byte : byte + (uint32_t)spec[i].nbyte;
        JuliaSyntaxToken token = {spec[i].kind, spec[i].flags, original.kind, false, byte};
        array_push(&buffer->tokens, token);
    }
    buffer->peek_count = 0;
}

void julia_buffer_reset(JuliaParseBuffer *buffer, JuliaStreamPosition pos, const JuliaKind *kind,
                        const uint16_t *flags) {
    if (token_is_last(buffer, pos)) {
        JuliaSyntaxToken *token = &buffer->tokens.items[pos.token_index - 1];
        if (kind) token->kind = *kind;
        if (flags) token->flags = *flags;
    } else {
        JuliaTaggedRange *range = &buffer->ranges.items[pos.range_index - 1];
        if (kind) range->kind = *kind;
        if (flags) range->flags = *flags;
    }
}

bool julia_buffer_steal(JuliaParseBuffer *buffer, JuliaStreamPosition pos, uint32_t bytes) {
    JuliaSyntaxToken *first = &buffer->tokens.items[pos.token_index - 1];
    JuliaSyntaxToken *second = &buffer->tokens.items[pos.token_index];
    first->next_byte += bytes;
    if (first->next_byte != second->next_byte) return false;
    second->kind = buffer->kinds->tombstone;
    second->flags = 0;
    return true;
}

void julia_buffer_emit(JuliaParseBuffer *buffer, JuliaStreamPosition mark, JuliaKind kind, uint16_t flags) {
    JuliaTaggedRange range = {kind, flags, mark.token_index + 1, (uint32_t)buffer->tokens.len};
    array_push(&buffer->ranges, range);
}

JuliaByteRange julia_buffer_diagnostic_here(const JuliaParseBuffer *buffer, size_t index, bool whitespace) {
    size_t first = index, last = index;
    if (whitespace) {
        first = buffer->lookahead_index;
        if (!is_whitespace(buffer->kinds, buffer->lookahead.items[index - 1].kind) && index > first)
            --last;
    }
    uint32_t start = first == 1 ? buffer->tokens.items[buffer->tokens.len - 1].next_byte :
                     buffer->lookahead.items[first - 2].next_byte;
    return (JuliaByteRange){start, buffer->lookahead.items[last - 1].next_byte - 1};
}

JuliaByteRange julia_buffer_diagnostic_marks(const JuliaParseBuffer *buffer, size_t first, size_t last,
                                             bool trim_whitespace) {
    const JuliaSyntaxToken *tokens = buffer->tokens.items;
    if (trim_whitespace) {
        while (first < last && is_whitespace(buffer->kinds, tokens[last - 1].kind)) --last;
        while (first + 1 < last && is_whitespace(buffer->kinds, tokens[first].kind)) ++first;
    }
    return (JuliaByteRange){tokens[first - 1].next_byte, (int64_t)tokens[last - 1].next_byte - 1};
}
