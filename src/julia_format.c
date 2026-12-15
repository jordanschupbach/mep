// Julia formatter, a port of Runic.jl 1.5.0 (MIT, Copyright (c) 2024
// Fredrik Ekre and contributors). The driver runs the rules from runestone.jl
// over a mutable copy of the parser's green tree.
#include "julia_format.h"

#include "julia_parse.h"

#include <string.h>

#include "base/mem.h"

typedef struct JuliaFormatChildren JuliaFormatChildren;

typedef struct JuliaFormatNode {
    JuliaKind kind;
    uint16_t flags;
    uint32_t span;
    JuliaFormatChildren *kids;
    uint32_t tags;
} JuliaFormatNode;

// Node copies share child vectors. The tree keeps every vector alive until formatting ends.
typedef struct JuliaFormatTree {
    JuliaFormatChildren *allocations;
} JuliaFormatTree;

struct JuliaFormatChildren {
    JuliaFormatNode *items;
    size_t len;
    size_t cap;
    JuliaFormatTree *tree;
    JuliaFormatChildren *next;
};


typedef struct JuliaFormatBuffer {
    Str text;
    size_t position;
} JuliaFormatBuffer;



typedef enum JuliaFormatDirectiveKind {
    JULIA_FORMAT_DIRECTIVE_NONE,
    JULIA_FORMAT_DIRECTIVE_RUNIC,
    JULIA_FORMAT_DIRECTIVE_FORMAT,
} JuliaFormatDirectiveKind;

typedef struct JuliaFormatDirective {
    JuliaFormatDirectiveKind kind;
    bool bang;
    bool on;
} JuliaFormatDirective;


typedef struct JuliaFormatLineage {
    JuliaKind *items;
    size_t len;
    size_t cap;
} JuliaFormatLineage;

enum {
    JULIA_FORMAT_TAG_INDENT = 1u << 0,
    JULIA_FORMAT_TAG_DEDENT = 1u << 1,
    JULIA_FORMAT_TAG_PRE_DEDENT = 1u << 2,
    JULIA_FORMAT_TAG_TRAILING_COMMA = 1u << 4,
    JULIA_FORMAT_TAG_TRAILING_COMMA_OPT = 1u << 5,
};

#define JULIA_FORMAT_TAG_LINE_CONT UINT32_C(0x80000000)

struct JuliaFormatContext;

typedef enum JuliaFormatStep {
    JULIA_FORMAT_STEP_KEEP,
    JULIA_FORMAT_STEP_REPLACE,
    JULIA_FORMAT_STEP_ERROR,
} JuliaFormatStep;

typedef JuliaFormatStep (*JuliaFormatRewrite)(struct JuliaFormatContext *ctx, JuliaFormatNode node,
                                             JuliaFormatNode *replacement, Str *error);

typedef struct JuliaFormatContext {
    JuliaFormatBuffer io;
    JuliaFormatTree tree;
    JuliaFormatLineage lineage_kinds;
    JuliaKind next_sibling;
    int indent_level;
    size_t unsafe_macro_depth;
    bool format_on;
} JuliaFormatContext;

static JuliaFormatChildren *julia_format_children_new(JuliaFormatTree *tree) {
    JuliaFormatChildren *children = xmalloc(sizeof(*children));
    *children = (JuliaFormatChildren){.tree = tree, .next = tree->allocations};
    tree->allocations = children;
    return children;
}

static JuliaFormatChildren *julia_format_children_slice(const JuliaFormatChildren *children, size_t count) {
    JuliaFormatChildren *copy = julia_format_children_new(children->tree);
    if (count) {
        array_reserve(copy, count);
        memcpy(copy->items, children->items, count * sizeof(*copy->items));
        copy->len = count;
    }
    return copy;
}

static void julia_format_tree_free(JuliaFormatTree *tree) {
    while (tree->allocations) {
        JuliaFormatChildren *children = tree->allocations;
        tree->allocations = children->next;
        free(children->items);
        free(children);
    }
}

static JuliaFormatNode node_from_green(JuliaFormatTree *tree, const JuliaGreenTree *green, uint32_t index) {
    const JuliaGreenNode *node = &green->items[index];
    JuliaFormatNode result = {.kind = node->kind, .flags = node->flags, .span = node->span};
    if (!node->leaf) {
        result.kids = julia_format_children_new(tree);
        size_t count = julia_green_children(green->items, index, NULL);
        if (count) array_reserve(result.kids, count);
        for (uint32_t child = index + 1; child < node->end; child = green->items[child].end) {
            JuliaFormatNode entry = node_from_green(tree, green, child);
            array_push(result.kids, entry);
        }
    }
    return result;
}

static JuliaFormatNode julia_format_tree_from_green(JuliaFormatTree *tree, const JuliaGreenTree *green) {
    return node_from_green(tree, green, 0);
}

static void julia_format_buffer_seek(JuliaFormatBuffer *buffer, size_t position) {
    buffer->position = position < buffer->text.len ? position : buffer->text.len;
}

static StrView julia_format_buffer_read(const JuliaFormatBuffer *buffer, size_t count) {
    return sv_sub(str_view(&buffer->text), buffer->position, count);
}

static void julia_format_buffer_replace(JuliaFormatBuffer *buffer, size_t count, StrView replacement) {
    Str *text = &buffer->text;
    size_t available = text->len - buffer->position;
    if (count > available) count = available;
    if (!count && !replacement.len) return;

    size_t new_length = text->len - count + replacement.len;
    str_reserve(text, new_length);
    char *edit = text->ptr + buffer->position;
    if (count != replacement.len)
        memmove(edit + replacement.len, edit + count, available - count + 1);
    if (replacement.len) memcpy(edit, replacement.ptr, replacement.len);
    text->len = new_length;
}

static StrView trim_comment(StrView comment) {
    while (comment.len && (comment.ptr[comment.len - 1] == ' ' || comment.ptr[comment.len - 1] == '\t'))
        --comment.len;
    return comment;
}

// Byte width of a character in PCRE's horizontal whitespace class.
static size_t horizontal_space(StrView input, size_t position) {
    if (position >= input.len) return 0;
    const unsigned char *bytes = (const unsigned char *)input.ptr + position;
    if (bytes[0] == ' ' || bytes[0] == '\t') return 1;

    size_t remaining = input.len - position;
    if (bytes[0] == 0xc2 && remaining >= 2 && (bytes[1] & 0x3f) == 0x20) return 2;
    if ((bytes[0] & 0xf0) != 0xe0 || remaining < 3) return 0;

    unsigned codepoint = ((bytes[0] & 0x0fu) << 12) | ((bytes[1] & 0x3fu) << 6) | (bytes[2] & 0x3fu);
    if (codepoint == 0x1680 || codepoint == 0x180e || (codepoint >= 0x2000 && codepoint <= 0x200a) ||
        codepoint == 0x202f || codepoint == 0x205f || codepoint == 0x3000)
        return 3;
    return 0;
}

static size_t after_horizontal_space(StrView input, size_t position) {
    size_t width;
    while ((width = horizontal_space(input, position))) position += width;
    return position;
}

static size_t utf8_width(unsigned char byte) {
    if ((byte & 0xe0) == 0xc0) return 2;
    if ((byte & 0xf0) == 0xe0) return 3;
    if ((byte & 0xf8) == 0xf0) return 4;
    return 1;
}

static Str normalize_newlines(StrView input) {
    Str output = STR_INIT;
    for (size_t position = 0; position < input.len;) {
        size_t newline = after_horizontal_space(input, position);
        if (newline < input.len && (input.ptr[newline] == '\n' || input.ptr[newline] == '\r')) {
            str_push(&output, '\n');
            bool crlf = input.ptr[newline] == '\r' && newline + 1 < input.len && input.ptr[newline + 1] == '\n';
            position = newline + (crlf ? 2 : 1);
        } else {
            StrView character = sv_sub(input, position, utf8_width((unsigned char)input.ptr[position]));
            str_append(&output, character);
            position += character.len;
        }
    }
    return output;
}

static void strip_newline_indentation(Str *text) {
    StrView input = str_view(text);
    size_t written = 0;
    for (size_t position = 0; position < input.len;) {
        char byte = input.ptr[position++];
        text->ptr[written++] = byte;
        if (byte == '\n') position = after_horizontal_space(input, position);
    }
    str_truncate(text, written);
}

static bool julia_format_trim_whitespace(JuliaFormatBuffer *buffer, uint32_t span, bool comment,
                                  bool strip_after_newlines, uint32_t *new_span) {
    StrView input = julia_format_buffer_read(buffer, span);
    if (comment) {
        *new_span = (uint32_t)trim_comment(input).len;
        if (*new_span == span) return false;
        julia_format_buffer_seek(buffer, buffer->position + *new_span);
        julia_format_buffer_replace(buffer, span - *new_span, SV_LIT(""));
        julia_format_buffer_seek(buffer, buffer->position - *new_span);
        return true;
    }

    Str output = normalize_newlines(input);
    if (strip_after_newlines) strip_newline_indentation(&output);
    bool changed = !sv_eq(input, str_view(&output));
    if (changed) {
        julia_format_buffer_replace(buffer, span, str_view(&output));
        *new_span = (uint32_t)output.len;
    }
    str_free(&output);
    return changed;
}

static uint32_t julia_format_expand_tabs(JuliaFormatBuffer *buffer, uint32_t span) {
    StrView input = julia_format_buffer_read(buffer, span);
    if (sv_find_char(input, '\t', 0) == SV_NPOS) return span;

    Str output = STR_INIT;
    for (size_t i = 0; i < input.len; ++i) {
        if (input.ptr[i] == '\t') str_append(&output, SV_LIT("    "));
        else str_push(&output, input.ptr[i]);
    }
    julia_format_buffer_replace(buffer, span, str_view(&output));
    uint32_t new_span = (uint32_t)output.len;
    str_free(&output);
    return new_span;
}

static uint32_t julia_format_hex(JuliaFormatBuffer *buffer, uint32_t span) {
    static const uint32_t widths[] = {4, 6, 10, 18, 34};
    for (size_t i = 0; i < sizeof(widths) / sizeof(widths[0]); ++i) {
        uint32_t width = widths[i];
        if (span == width) break;
        if (span > width) continue;

        StrView input = julia_format_buffer_read(buffer, span);
        if (input.len != span) return 0;
        char padded[34];
        size_t zeros = width - span;
        memcpy(padded, input.ptr, 2);
        memset(padded + 2, '0', zeros);
        memcpy(padded + 2 + zeros, input.ptr + 2, span - 2);
        julia_format_buffer_replace(buffer, span, sv_make(padded, width));
        return width;
    }
    return span;
}

static char take_sign(StrView *input) {
    if (input->len && (input->ptr[0] == '+' || input->ptr[0] == '-')) {
        char sign = input->ptr[0];
        *input = sv_tail(*input, 1);
        return sign;
    }
    if (sv_starts_with(*input, SV_LIT("\xe2\x88\x92"))) {
        *input = sv_tail(*input, 3);
        return '-';
    }
    return 0;
}

static StrView take_digits(StrView *input) {
    size_t length = 0;
    while (length < input->len && input->ptr[length] >= '0' && input->ptr[length] <= '9') ++length;
    StrView digits = sv_sub(*input, 0, length);
    *input = sv_tail(*input, length);
    return digits;
}

static StrView trim_leading_zeros(StrView digits) {
    size_t start = 0;
    while (start + 1 < digits.len && digits.ptr[start] == '0') ++start;
    return sv_tail(digits, start);
}

typedef enum JuliaFormatLiteralEdit {
    JULIA_FORMAT_LITERAL_KEEP,
    JULIA_FORMAT_LITERAL_REPLACE,
    JULIA_FORMAT_LITERAL_INVALID,
} JuliaFormatLiteralEdit;

static JuliaFormatLiteralEdit julia_format_float(JuliaFormatBuffer *buffer, uint32_t span, uint32_t *new_span) {
    StrView input = julia_format_buffer_read(buffer, span);
    if (input.len != span) return JULIA_FORMAT_LITERAL_INVALID;
    if (sv_find_char(input, '_', 0) != SV_NPOS || sv_find(input, SV_LIT("0x"), 0) != SV_NPOS)
        return JULIA_FORMAT_LITERAL_KEEP;

    StrView rest = input;
    char sign = take_sign(&rest);
    StrView integer = take_digits(&rest);
    bool has_dot = sv_starts_with(rest, SV_LIT("."));
    if (has_dot) rest = sv_tail(rest, 1);
    StrView fraction = take_digits(&rest);

    char marker = 0;
    char exponent_sign = 0;
    StrView exponent = SV_LIT("");
    if (rest.len && (rest.ptr[0] == 'e' || rest.ptr[0] == 'E' || rest.ptr[0] == 'f')) {
        marker = rest.ptr[0];
        rest = sv_tail(rest, 1);
        exponent_sign = take_sign(&rest);
        exponent = take_digits(&rest);
        if (!exponent.len) return JULIA_FORMAT_LITERAL_INVALID;
    }
    if (rest.len) return JULIA_FORMAT_LITERAL_INVALID;

    StrView digits = trim_leading_zeros(integer);
    StrView power = trim_leading_zeros(exponent);
    size_t fraction_length = fraction.len;
    while (fraction_length > 1 && fraction.ptr[fraction_length - 1] == '0') --fraction_length;
    size_t canonical_length = (sign != 0) + integer.len + 1 + fraction.len
        + (marker != 0) + (exponent_sign != 0) + exponent.len;
    if (has_dot && digits.len && fraction.len && digits.len == integer.len &&
        fraction_length == fraction.len && power.len == exponent.len &&
        marker != 'E' && input.len == canonical_length)
        return JULIA_FORMAT_LITERAL_KEEP;

    Str output = STR_INIT;
    if (sign) str_push(&output, sign);
    str_append(&output, digits.len ? digits : SV_LIT("0"));
    str_push(&output, '.');
    str_append(&output, fraction_length ? sv_sub(fraction, 0, fraction_length) : SV_LIT("0"));
    if (marker) {
        str_push(&output, marker == 'E' ? 'e' : marker);
        if (exponent_sign) str_push(&output, exponent_sign);
        str_append(&output, power);
    }
    julia_format_buffer_replace(buffer, span, str_view(&output));
    *new_span = (uint32_t)output.len;
    str_free(&output);
    return JULIA_FORMAT_LITERAL_REPLACE;
}

enum {
#define JULIA_LEX_KIND(symbol, spelling, value) symbol = value,
#include "julia_lexer_kinds.inc"
#undef JULIA_LEX_KIND
};

// Match the first occurrence of Runic's #(!)? (runic|format): (on|off).
static JuliaFormatDirective julia_format_directive(StrView comment) {
    for (size_t pos = 0; pos < comment.len; ++pos) {
        if (comment.ptr[pos] != '#') continue;
        StrView rest = sv_tail(comment, pos + 1);
        bool bang = sv_starts_with(rest, SV_LIT("!"));
        if (bang) rest = sv_tail(rest, 1);

        JuliaFormatDirectiveKind kind;
        size_t prefix_len;
        if (sv_starts_with(rest, SV_LIT(" runic: "))) {
            kind = JULIA_FORMAT_DIRECTIVE_RUNIC;
            prefix_len = sizeof(" runic: ") - 1;
        } else if (sv_starts_with(rest, SV_LIT(" format: "))) {
            kind = JULIA_FORMAT_DIRECTIVE_FORMAT;
            prefix_len = sizeof(" format: ") - 1;
        } else {
            continue;
        }

        rest = sv_tail(rest, prefix_len);
        if (sv_starts_with(rest, SV_LIT("on"))) return (JuliaFormatDirective){kind, bang, true};
        if (sv_starts_with(rest, SV_LIT("off"))) return (JuliaFormatDirective){kind, bang, false};
    }
    return (JuliaFormatDirective){0};
}

// Normalize Runic’s tree before dispatching its formatting passes.
static bool whitespace_kind(JuliaKind kind) {
    return kind == JL_Whitespace || kind == JL_NewlineWs || kind == JL_Comment;
}

static void refresh_span(JuliaFormatNode *node) {
    node->span = 0;
    for (size_t i = 0; i < node->kids->len; ++i) node->span += node->kids->items[i].span;
}

static size_t find_child(const JuliaFormatChildren *kids, size_t start, JuliaKind kind) {
    while (start < kids->len && kids->items[start].kind != kind) ++start;
    return start;
}

static bool catchlike(JuliaKind kind) {
    return kind == JL_catch || kind == JL_finally || kind == JL_else;
}

static bool has_body_block(JuliaKind kind) {
    switch (kind) {
    case JL_function: case JL_if: case JL_elseif: case JL_for: case JL_while: case JL_try:
    case JL_do: case JL_macro: case JL_module: case JL_baremodule: case JL_let: case JL_struct:
        return true;
    default:
        return false;
    }
}

#define NORMALIZE_CHECK(condition) do { \
    if (!(condition)) { \
        str_appendf(error, "assertion failed: %s (julia_format.c line %d)", #condition, __LINE__); \
        return false; \
    } \
} while (0)

static bool append_block_trivia(JuliaFormatNode *block, JuliaFormatNode trivia, Str *error) {
    JuliaFormatChildren *body = block->kids;
    NORMALIZE_CHECK(body && body->len);
    JuliaKind last = array_last(body).kind;
    NORMALIZE_CHECK(last != JL_Whitespace && last != JL_NewlineWs);
    array_push(body, trivia);
    refresh_span(block);
    return true;
}

static bool append_else_trivia(JuliaFormatNode *node, JuliaFormatNode trivia, Str *error) {
    JuliaFormatChildren *kids = node->kids;
    NORMALIZE_CHECK(node->kind == JL_elseif && kids);
    size_t next = 0;
    while ((next = find_child(kids, next, JL_elseif)) < kids->len && !kids->items[next].kids) ++next;
    if (next < kids->len) {
        NORMALIZE_CHECK(next + 1 == kids->len);
        if (!append_else_trivia(&kids->items[next], trivia, error)) return false;
    } else {
        size_t first_block = find_child(kids, 0, JL_block);
        size_t else_leaf = find_child(kids, first_block + 1, JL_else);
        size_t else_block = find_child(kids, else_leaf + 1, JL_block);
        NORMALIZE_CHECK(else_block < kids->len && else_block + 1 == kids->len);
        if (!append_block_trivia(&kids->items[else_block], trivia, error)) return false;
    }
    refresh_span(node);
    return true;
}

enum { FORMAT_PARENS_FLAG = 1u << 5, FORMAT_TRIPLE_STRING_FLAG = 1u << 5 };

static bool check_block_delimiters(JuliaFormatNode block, Str *error) {
    JuliaFormatChildren *kids = block.kids;
    NORMALIZE_CHECK(kids);
    if (kids->len && (kids->items[0].kind == JL_begin || kids->items[0].kind == JL_quote)) {
        NORMALIZE_CHECK(array_last(kids).kind == JL_end);
    } else if (block.flags & FORMAT_PARENS_FLAG) {
        NORMALIZE_CHECK(kids->len && kids->items[0].kind == JL_LPAREN && array_last(kids).kind == JL_RPAREN);
    }
    return true;
}

static bool julia_format_normalize_tree(JuliaFormatNode node, Str *error) {
    JuliaFormatChildren *kids = node.kids;
    if (!kids) return true;

    if (node.kind == JL_let) {
        size_t vars = find_child(kids, 0, JL_block);
        size_t body = find_child(kids, vars + 1, JL_block);
        NORMALIZE_CHECK(body < kids->len);
        while (body != vars + 1) {
            JuliaFormatNode trivia = kids->items[body - 1];
            --body;
            array_remove(kids, body);
            JuliaFormatNode *block = &kids->items[body];
            NORMALIZE_CHECK(block->kids);
            array_insert(block->kids, 0, trivia);
            refresh_span(block);
        }
    }

    if (has_body_block(node.kind)) {
        for (size_t body = find_child(kids, 0, JL_block); body + 1 < kids->len;
             body = find_child(kids, body + 1, JL_block)) {
            if (kids->items[body + 1].kind != JL_Whitespace) continue;
            JuliaFormatNode trivia = kids->items[body + 1];
            array_remove(kids, body + 1);
            if (!append_block_trivia(&kids->items[body], trivia, error)) return false;
        }
    }

    if (node.kind == JL_if) {
        size_t branch = find_child(kids, 0, JL_elseif);
        if (branch < kids->len) {
            size_t end = find_child(kids, branch + 1, JL_end);
            NORMALIZE_CHECK(end < kids->len);
            if (branch + 2 == end && kids->items[branch + 1].kind == JL_Whitespace) {
                JuliaFormatNode trivia = kids->items[branch + 1];
                array_remove(kids, branch + 1);
                if (!append_else_trivia(&kids->items[branch], trivia, error)) return false;
            }
        }
    }

    if (node.kind == JL_try) {
        for (size_t i = 0; i < kids->len; ++i) {
            JuliaFormatNode clause = kids->items[i];
            if (!catchlike(clause.kind)) continue;
            NORMALIZE_CHECK(i + 1 < kids->len);
            if (kids->items[i + 1].kind != JL_Whitespace) continue;
            JuliaFormatNode trivia = kids->items[i + 1];
            array_remove(kids, i + 1);
            NORMALIZE_CHECK(clause.kids);
            size_t body = find_child(clause.kids, 0, JL_block);
            NORMALIZE_CHECK(body < clause.kids->len && body + 1 == clause.kids->len);
            if (!append_block_trivia(&clause.kids->items[body], trivia, error)) return false;
            refresh_span(&kids->items[i]);
        }
    }

    if (node.kind == JL_do) {
        size_t tuple = find_child(kids, 0, JL_tuple);
        size_t body = find_child(kids, tuple + 1, JL_block);
        NORMALIZE_CHECK(body < kids->len && tuple + 1 == body);
        JuliaFormatChildren *arguments = kids->items[tuple].kids;
        NORMALIZE_CHECK(arguments);
        if (arguments->len && array_last(arguments).kind == JL_NewlineWs) {
            JuliaFormatChildren *block = kids->items[body].kids;
            NORMALIZE_CHECK(block && (!block->len || block->items[0].kind != JL_Whitespace));
            JuliaFormatNode newline = array_pop(arguments);
            array_insert(block, 0, newline);
            refresh_span(&kids->items[tuple]);
            refresh_span(&kids->items[body]);
        }
    }

    for (size_t i = 0; i < kids->len; ++i) {
        JuliaFormatNode child = kids->items[i];
        if (!julia_format_normalize_tree(child, error)) return false;
        if (child.kind == JL_block) {
            if (!check_block_delimiters(child, error)) return false;
            continue;
        }
        JuliaFormatChildren *grandchildren = child.kids;
        if (!grandchildren) continue;

        while (grandchildren->len && whitespace_kind(grandchildren->items[0].kind)) {
            JuliaFormatNode trivia = grandchildren->items[0];
            array_remove(grandchildren, 0);
            refresh_span(&kids->items[i]);
            array_insert(kids, i, trivia);
            ++i;
        }
        while (grandchildren->len && whitespace_kind(array_last(grandchildren).kind)) {
            NORMALIZE_CHECK(child.kind == JL_row || child.kind == JL_nrow || child.kind == JL_parameters);
            JuliaFormatNode trivia = array_pop(grandchildren);
            refresh_span(&kids->items[i]);
            array_insert(kids, i + 1, trivia);
        }
    }
    return true;
}

#undef NORMALIZE_CHECK

static JuliaKind first_macro_name(JuliaFormatNode node) {
    if (!node.kids) {
        switch (node.kind) {
        case JL_MacroName: case JL_StringMacroName: case JL_CmdMacroName: case JL_CORE_CMD:
            return node.kind;
        default:
            return UINT16_MAX;
        }
    }
    for (size_t i = 0; i < node.kids->len; ++i) {
        JuliaKind kind = first_macro_name(node.kids->items[i]);
        if (kind != UINT16_MAX) return kind;
    }
    return UINT16_MAX;
}

static bool macro_allows_return(StrView name) {
    static const char *const safe[] = {
        "@inline", "Base.@inline", "@noinline", "Base.@noinline",
        "@propagate_inbounds", "Base.@propagate_inbounds", "@generated",
        "Base.@generated", "@eval", "Base.@eval", "@assume_effects",
        "Base.@assume_effects", "@doc", "Base.@doc", "Core.@doc",
    };
    for (size_t i = 0; i < sizeof(safe) / sizeof(safe[0]); ++i)
        if (sv_eq_cstr(name, safe[i])) return true;
    return false;
}

// Only the return-insertion rule consults macro ancestry. Store whether
// each recursive frame added an unsafe macro, without copying its name.
static bool classify_macro(const JuliaFormatContext *ctx, JuliaFormatNode node, bool *unsafe, Str *error) {
    JuliaKind name_kind = first_macro_name(node);
    if (name_kind == UINT16_MAX) {
        str_set(error, SV_LIT("TypeError: macro name ::Node"));
        return false;
    }
    *unsafe = true;
    const JuliaFormatChildren *kids = node.kids;
    JuliaFormatNode first = kids->items[0];
    if (first.kind == JL_AT && kids->len >= 2 && kids->items[1].kind == JL_MacroName) {
        size_t span = (size_t)first.span + kids->items[1].span;
        *unsafe = !macro_allows_return(julia_format_buffer_read(&ctx->io, span));
    } else if (first.kind == JL_DOT || first.kind == JL_CmdMacroName || first.kind == JL_StringMacroName) {
        StrView name = julia_format_buffer_read(&ctx->io, first.span);
        if (name.len != first.span) {
            str_set(error, SV_LIT("assertion failed: macro name span exceeds formatter buffer"));
            return false;
        }
        if (name_kind != JL_CmdMacroName && name_kind != JL_StringMacroName)
            *unsafe = !macro_allows_return(name);
    } else if (first.kind == JL_CORE_CMD && first.span) {
        str_set(error, SV_LIT("assertion failed: implicit command macro has a nonzero span"));
        return false;
    }
    return true;
}

static void accept_node(JuliaFormatContext *ctx, JuliaFormatNode node) {
    julia_format_buffer_seek(&ctx->io, ctx->io.position + node.span);
}

static bool valid_directive(const JuliaFormatChildren *kids, size_t i, bool toplevel) {
    bool starts_line = i ? kids->items[i - 1].kind == JL_NewlineWs : toplevel;
    bool ends_line = i + 1 < kids->len ? kids->items[i + 1].kind == JL_NewlineWs : toplevel;
    return starts_line && ends_line;
}

// Return a one-based index for the matching on directive, zero for no change.
static int64_t check_directive(const JuliaFormatContext *ctx, const JuliaFormatChildren *kids, size_t i) {
    JuliaFormatNode child = kids->items[i];
    if (child.kind != JL_Comment) return 0;
    bool toplevel = ctx->lineage_kinds.len == 1 && ctx->lineage_kinds.items[0] == JL_toplevel;
    if (!valid_directive(kids, i, toplevel)) return 0;

    JuliaFormatBuffer cursor = ctx->io;
    StrView bytes = julia_format_buffer_read(&cursor, child.span);
    JuliaFormatDirective off = julia_format_directive(bytes);
    if (off.kind == JULIA_FORMAT_DIRECTIVE_NONE || off.on) return 0;

    julia_format_buffer_seek(&cursor, cursor.position + child.span);
    for (size_t j = i + 1; j < kids->len; ++j) {
        child = kids->items[j];
        if (child.kind == JL_Comment && valid_directive(kids, j, toplevel)) {
            bytes = julia_format_buffer_read(&cursor, child.span);
            JuliaFormatDirective on = julia_format_directive(bytes);
            if (off.kind == on.kind && off.bang == on.bang && on.on) return (int64_t)j + 1;
        }
        julia_format_buffer_seek(&cursor, cursor.position + child.span);
    }
    return toplevel ? INT64_MAX : 0;
}

static JuliaFormatStep refuse_step(Str *error, const char *reason) {
    str_set(error, sv_from_cstr(reason));
    return JULIA_FORMAT_STEP_ERROR;
}

static JuliaFormatStep replace_leaf_span(JuliaFormatNode node, uint32_t span, JuliaFormatNode *replacement) {
    node.span = span;
    node.kids = NULL;
    *replacement = node;
    return JULIA_FORMAT_STEP_REPLACE;
}

static JuliaFormatStep replace_tabs_with_four_spaces(JuliaFormatContext *ctx, JuliaFormatNode node,
                                                     JuliaFormatNode *replacement, Str *error) {
    if (node.kind != JL_Whitespace && node.kind != JL_NewlineWs) return JULIA_FORMAT_STEP_KEEP;
    if (node.kids || julia_format_buffer_read(&ctx->io, node.span).len != node.span)
        return refuse_step(error, "assertion failed: invalid whitespace leaf span");
    uint32_t span = julia_format_expand_tabs(&ctx->io, node.span);
    if (span == node.span) return JULIA_FORMAT_STEP_KEEP;
    return replace_leaf_span(node, span, replacement);
}

static JuliaFormatStep trim_trailing_whitespace(JuliaFormatContext *ctx, JuliaFormatNode node,
                                               JuliaFormatNode *replacement, Str *error) {
    if (node.kind != JL_NewlineWs && node.kind != JL_Comment) return JULIA_FORMAT_STEP_KEEP;
    if (node.kids || julia_format_buffer_read(&ctx->io, node.span).len != node.span)
        return refuse_step(error, "assertion failed: invalid whitespace or comment leaf span");
    uint32_t span;
    if (!julia_format_trim_whitespace(&ctx->io, node.span, node.kind == JL_Comment,
                                      ctx->next_sibling == JL_NewlineWs, &span))
        return JULIA_FORMAT_STEP_KEEP;
    if (span == node.span) return refuse_step(error, "assertion failed: whitespace trim must change the leaf span");
    return replace_leaf_span(node, span, replacement);
}

static JuliaFormatStep format_hex_literals(JuliaFormatContext *ctx, JuliaFormatNode node,
                                          JuliaFormatNode *replacement, Str *error) {
    if (node.kind != JL_HexInt) return JULIA_FORMAT_STEP_KEEP;
    if (node.flags || node.kids || node.span <= 2) return refuse_step(error, "assertion failed: invalid hex leaf");
    uint32_t span = julia_format_hex(&ctx->io, node.span);
    if (!span) return refuse_step(error, "assertion failed: invalid hex leaf span");
    if (span == node.span) return JULIA_FORMAT_STEP_KEEP;
    node.tags = 0;
    return replace_leaf_span(node, span, replacement);
}

static JuliaFormatStep format_float_literals(JuliaFormatContext *ctx, JuliaFormatNode node,
                                            JuliaFormatNode *replacement, Str *error) {
    if (node.kind != JL_Float && node.kind != JL_Float32) return JULIA_FORMAT_STEP_KEEP;
    if (node.flags || node.kids) return refuse_step(error, "assertion failed: invalid float leaf");
    uint32_t span;
    JuliaFormatLiteralEdit edit = julia_format_float(&ctx->io, node.span, &span);
    if (edit == JULIA_FORMAT_LITERAL_KEEP) return JULIA_FORMAT_STEP_KEEP;
    if (edit == JULIA_FORMAT_LITERAL_INVALID) return refuse_step(error, "TypeError: float literal ::RegexMatch");
    node.tags = 0;
    return replace_leaf_span(node, span, replacement);
}

static bool blank_bytes(StrView bytes) {
    for (size_t i = 0; i < bytes.len; ++i)
        if (bytes.ptr[i] != ' ' && bytes.ptr[i] != '\t') return false;
    return true;
}

static void replace_with_padding(JuliaFormatBuffer *buffer, uint32_t old_span, StrView prefix, uint32_t span) {
    Str text = str_from(prefix);
    str_reserve(&text, span);
    memset(text.ptr + text.len, ' ', span - text.len);
    text.len = span;
    text.ptr[span] = '\0';
    julia_format_buffer_replace(buffer, old_span, str_view(&text));
    str_free(&text);
}

static bool string_line_is_blank(const JuliaFormatBuffer *buffer, const JuliaFormatChildren *kids,
                                 size_t i, size_t close, JuliaKind item_kind) {
    JuliaFormatNode item = kids->items[i];
    StrView bytes = julia_format_buffer_read(buffer, item.span);
    if (item.kind == item_kind) return sv_eq(bytes, SV_LIT("\n"));
    if (item.kind != JL_Whitespace || i + 1 >= close) return false;

    JuliaFormatNode next = kids->items[i + 1];
    if (next.kind != item_kind || next.span != 1) return false;
    bytes = julia_format_buffer_read(buffer, (size_t)item.span + 1);
    return bytes.len == (size_t)item.span + 1 && bytes.ptr[item.span] == '\n';
}

static JuliaFormatStep indent_multiline_strings(JuliaFormatContext *ctx, JuliaFormatNode node,
                                                JuliaFormatNode *replacement, Str *error) {
    if ((node.kind != JL_string && node.kind != JL_cmdstring) || !(node.flags & (1u << 5)))
        return JULIA_FORMAT_STEP_KEEP;

    JuliaFormatChildren *kids = node.kids;
    if (!kids) return refuse_step(error, "assertion failed: multiline string has no children");
    bool string = node.kind == JL_string;
    JuliaKind delimiter = string ? JL_TRIPLE_QUOTE : JL_TRIPLE_BACKTICK;
    JuliaKind item_kind = string ? JL_String : JL_CmdString;
    int64_t level = (int64_t)ctx->indent_level + ((node.tags & JULIA_FORMAT_TAG_LINE_CONT) != 0);
    if (level > (UINT32_MAX - 2) / 4) return refuse_step(error, "ArgumentError: indentation is too wide");
    uint32_t indent = level > 0 ? (uint32_t)(4 * level) : 0;
    if (!indent && find_child(kids, 0, JL_Whitespace) == kids->len) return JULIA_FORMAT_STEP_KEEP;

    size_t open = find_child(kids, 0, delimiter);
    if (open == kids->len || array_last(kids).kind != delimiter)
        return refuse_step(error, "assertion failed: invalid multiline string delimiters");
    size_t close = kids->len - 1;
    size_t start = ctx->io.position;
    accept_node(ctx, kids->items[open]);

    JuliaFormatChildren *updated = NULL;
    bool expect_indent = false;
    for (size_t i = open + 1; i < close;) {
        JuliaFormatNode child = kids->items[i];
        bool after_newline = expect_indent;
        expect_indent = false;
        if (after_newline && string_line_is_blank(&ctx->io, kids, i, close, item_kind))
            continue;

        bool whitespace = child.kind == JL_Whitespace;
        if (after_newline || whitespace) {
            size_t old_span = child.span;
            StrView bytes = julia_format_buffer_read(&ctx->io, old_span);
            if (bytes.len != old_span) return refuse_step(error, "assertion failed: invalid multiline string leaf span");

            uint32_t span;
            StrView prefix = SV_LIT("");
            if (after_newline) {
                span = indent;
                if (!whitespace) old_span = 0;
                else if (old_span == span) {
                    for (size_t j = 0; j < bytes.len; ++j)
                        if (bytes.ptr[j] != ' ')
                            return refuse_step(error, "assertion failed: invalid multiline string indentation");
                }
            } else {
                bool continuation = sv_starts_with(bytes, SV_LIT("\\\n"));
                size_t prefix_len = continuation ? 2 : 0;
                if (!blank_bytes(sv_tail(bytes, prefix_len)))
                    return refuse_step(error, "assertion failed: invalid multiline string whitespace");
                span = continuation ? indent + 2 : 0;
                size_t retained = bytes.len < span ? bytes.len : span;
                prefix = sv_sub(bytes, 0, retained);
            }

            if (old_span != span || !span || (after_newline && !whitespace)) {
                replace_with_padding(&ctx->io, (uint32_t)old_span, prefix, span);
                if (!updated) updated = julia_format_children_slice(kids, i);
                // A zero-width whitespace leaf is kept only for inserted indentation.
                if (span || after_newline) {
                    JuliaFormatNode edited = {.kind = JL_Whitespace, .flags = 1, .span = span};
                    if (after_newline && whitespace) {
                        edited.flags = child.flags;
                        edited.tags = child.tags;
                    }
                    array_push(updated, edited);
                    accept_node(ctx, edited);
                }
                if (whitespace) ++i;
                continue;
            }
        } else if (indent && child.kind == item_kind && child.span) {
            StrView bytes = julia_format_buffer_read(&ctx->io, child.span);
            if (bytes.len != child.span) return refuse_step(error, "assertion failed: invalid multiline string item span");
            expect_indent = bytes.ptr[bytes.len - 1] == '\n';
        }

        accept_node(ctx, child);
        if (updated) array_push(updated, child);
        ++i;
    }

    if (expect_indent) {
        JuliaFormatNode padding = {.kind = JL_Whitespace, .flags = 1, .span = indent};
        replace_with_padding(&ctx->io, 0, SV_LIT(""), indent);
        if (!updated) updated = julia_format_children_slice(kids, close);
        array_push(updated, padding);
        accept_node(ctx, padding);
    }
    accept_node(ctx, kids->items[close]);
    julia_format_buffer_seek(&ctx->io, start);
    if (!updated) return JULIA_FORMAT_STEP_KEEP;

    array_push(updated, kids->items[close]);
    node.kids = updated;
    refresh_span(&node);
    *replacement = node;
    return JULIA_FORMAT_STEP_REPLACE;
}

static JuliaFormatStep four_space_indent(JuliaFormatContext *ctx, JuliaFormatNode node,
                                         JuliaFormatNode *replacement, Str *error) {
    if (node.kind != JL_NewlineWs || ctx->next_sibling == JL_NewlineWs) return JULIA_FORMAT_STEP_KEEP;
    StrView bytes = julia_format_buffer_read(&ctx->io, node.span);
    if (bytes.len != node.span || !bytes.len || bytes.ptr[0] != '\n' || sv_find_char(bytes, '\r', 0) != SV_NPOS)
        return refuse_step(error, "assertion failed: invalid indentation leaf");

    int64_t level = ctx->indent_level;
    if (node.tags & JULIA_FORMAT_TAG_PRE_DEDENT) --level;
    if (node.tags & JULIA_FORMAT_TAG_LINE_CONT) ++level;
    if (level < 0) return refuse_step(error, "ArgumentError: negative resize");
    if (level > (UINT32_MAX - 1) / 4) return refuse_step(error, "ArgumentError: indentation is too wide");
    uint32_t span = (uint32_t)(1 + 4 * level);
    if (span == node.span) return JULIA_FORMAT_STEP_KEEP;

    replace_with_padding(&ctx->io, node.span, SV_LIT("\n"), span);
    return replace_leaf_span(node, span, replacement);
}

static const JuliaFormatNode *first_format_leaf(const JuliaFormatNode *node) {
    if (!node->kids) return node;
    for (size_t i = 0; i < node->kids->len; ++i) {
        const JuliaFormatNode *leaf = first_format_leaf(&node->kids->items[i]);
        if (leaf) return leaf;
    }
    return NULL;
}

static const JuliaFormatNode *last_format_leaf(const JuliaFormatNode *node) {
    while (node->kids) {
        if (!node->kids->len) return NULL;
        node = &array_last(node->kids);
    }
    return node;
}

static const JuliaFormatNode *reverse_format_leaf(const JuliaFormatNode *node, unsigned *remaining) {
    if (!node->kids) return --*remaining == 0 ? node : NULL;
    for (size_t i = node->kids->len; i > 0; --i) {
        const JuliaFormatNode *leaf = reverse_format_leaf(&node->kids->items[i - 1], remaining);
        if (leaf) return leaf;
    }
    return NULL;
}

// Copy each modified child vector along the edge of the tree.
static bool remove_edge_leaf(JuliaFormatNode *node, bool first) {
    if (!node->kids || !node->kids->len) return false;
    JuliaFormatChildren *original = node->kids;
    size_t index = first ? 0 : original->len - 1;
    JuliaFormatNode child = original->items[index];
    if (child.kids) {
        if (!remove_edge_leaf(&child, first)) return false;
    } else if (original->len == 1) {
        return false;
    }

    node->kids = julia_format_children_slice(original, original->len);
    if (child.kids) node->kids->items[index] = child;
    else array_remove(node->kids, index);
    refresh_span(node);
    return true;
}

static JuliaFormatStep no_leading_and_single_trailing_newline(JuliaFormatContext *ctx, JuliaFormatNode node,
                                                             JuliaFormatNode *replacement, Str *error) {
    if (ctx->lineage_kinds.len) return JULIA_FORMAT_STEP_KEEP;
    if (node.kind != JL_toplevel || !node.kids || ctx->io.position)
        return refuse_step(error, "assertion failed: invalid formatter root");

    bool changed = false;
    while (node.kids->len > 1) {
        const JuliaFormatNode *leaf = first_format_leaf(&node);
        if (!leaf || (leaf->kind != JL_NewlineWs && leaf->kind != JL_Whitespace)) break;
        uint32_t span = leaf->span;
        if (!remove_edge_leaf(&node, true))
            return refuse_step(error, "assertion failed: cannot remove the initial whitespace leaf");
        julia_format_buffer_replace(&ctx->io, span, SV_LIT(""));
        changed = true;
    }

    accept_node(ctx, node);
    const JuliaFormatNode *last = last_format_leaf(&node);
    if (!last || last->kind != JL_NewlineWs) {
        node.kids = julia_format_children_slice(node.kids, node.kids->len);
        JuliaFormatNode newline = {.kind = JL_NewlineWs, .flags = 1, .span = 1};
        array_push(node.kids, newline);
        refresh_span(&node);
        julia_format_buffer_replace(&ctx->io, 0, SV_LIT("\n"));
        changed = true;
    } else {
        for (;;) {
            unsigned remaining = 2;
            const JuliaFormatNode *previous = reverse_format_leaf(&node, &remaining);
            if (!previous || previous->kind != JL_NewlineWs) break;

            uint32_t span = last->span;
            if (!remove_edge_leaf(&node, false))
                return refuse_step(error, "assertion failed: cannot remove the trailing newline leaf");
            last = last_format_leaf(&node);
            if (!last || last->kind != previous->kind || last->flags != previous->flags ||
                last->span != previous->span || last->tags != previous->tags)
                return refuse_step(error, "assertion failed: unexpected trailing newline leaf");
            // The driver truncates bytes beyond the final tree span.
            julia_format_buffer_seek(&ctx->io, ctx->io.position - span);
            changed = true;
        }
    }
    if (!changed) {
        julia_format_buffer_seek(&ctx->io, 0);
        return JULIA_FORMAT_STEP_KEEP;
    }
    *replacement = node;
    return JULIA_FORMAT_STEP_REPLACE;
}

static JuliaFormatStep max_three_consecutive_newlines(JuliaFormatContext *ctx, JuliaFormatNode node,
                                                    JuliaFormatNode *replacement, Str *error) {
    (void)error;
    JuliaFormatChildren *kids = node.kids;
    if (!kids) return JULIA_FORMAT_STEP_KEEP;

    unsigned run = 0;
    for (size_t i = 0; i < kids->len; ++i) {
        run = kids->items[i].kind == JL_NewlineWs ? run + 1 : 0;
        if (run != 4) continue;

        size_t remove = i - 3;
        for (size_t j = 0; j < remove; ++j) accept_node(ctx, kids->items[j]);
        julia_format_buffer_replace(&ctx->io, kids->items[remove].span, SV_LIT(""));
        for (size_t j = remove + 1; j < kids->len; ++j) accept_node(ctx, kids->items[j]);
        node.kids = julia_format_children_slice(kids, kids->len);
        array_remove(node.kids, remove);
        refresh_span(&node);
        *replacement = node;
        return JULIA_FORMAT_STEP_REPLACE;
    }
    return JULIA_FORMAT_STEP_KEEP;
}

static bool child_kind_at(const JuliaFormatChildren *kids, size_t index, JuliaKind kind) {
    return index < kids->len && kids->items[index].kind == kind;
}

static void seek_child(JuliaFormatContext *ctx, const JuliaFormatChildren *kids, size_t index, size_t start) {
    julia_format_buffer_seek(&ctx->io, start);
    for (size_t i = 0; i < index; ++i) accept_node(ctx, kids->items[i]);
}

static JuliaFormatStep remove_block_semicolons(JuliaFormatContext *ctx, JuliaFormatNode node,
                                               JuliaFormatNode *replacement, Str *error) {
    if (!node.kids) return refuse_step(error, "assertion failed: semicolon block has no children");
    size_t start = ctx->io.position;
    JuliaFormatChildren *kids = node.kids;
    for (size_t i = find_child(kids, 0, JL_SEMICOLON); i < kids->len;) {
        size_t next = i + 1;
        bool before = i && child_kind_at(kids, i - 1, JL_Whitespace);
        bool after = child_kind_at(kids, i + 1, JL_Whitespace);
        size_t comment = i + (after ? 2 : 1);
        if (child_kind_at(kids, i + 1, JL_NewlineWs)) {
            size_t first = before ? i - 1 : i;
            uint32_t span = kids->items[i].span;
            if (before) span += kids->items[first].span;
            if (kids == node.kids) kids = julia_format_children_slice(kids, kids->len);
            array_remove_n(kids, first, before ? 2u : 1u);
            seek_child(ctx, kids, first, start);
            julia_format_buffer_replace(&ctx->io, span, SV_LIT(""));
            next = first;
        } else if (child_kind_at(kids, comment, JL_Comment) && child_kind_at(kids, comment + 1, JL_NewlineWs)) {
            if (kids->items[i].span != 1) return refuse_step(error, "assertion failed: invalid semicolon span");
            uint32_t span = kids->items[i].span;
            if (before) span += kids->items[i - 1].span;
            if (after) span += kids->items[i + 1].span;
            seek_child(ctx, kids, i, start);
            julia_format_buffer_replace(&ctx->io, 1, SV_LIT(" "));
            if (kids == node.kids) kids = julia_format_children_slice(kids, kids->len);
            kids->items[i] = (JuliaFormatNode){.kind = JL_Whitespace, .flags = 1, .span = span};
            if (after) array_remove(kids, i + 1);
            if (before) array_remove(kids, i - 1);
        }
        i = find_child(kids, next, JL_SEMICOLON);
    }
    julia_format_buffer_seek(&ctx->io, start);
    if (kids == node.kids) return JULIA_FORMAT_STEP_KEEP;
    node.kids = kids;
    refresh_span(&node);
    *replacement = node;
    return JULIA_FORMAT_STEP_REPLACE;
}

static bool semicolon_container(JuliaKind kind) {
    switch (kind) {
    case JL_if: case JL_elseif: case JL_quote: case JL_function: case JL_for: case JL_let:
    case JL_while: case JL_macro: case JL_try: case JL_catch: case JL_finally: case JL_else:
    case JL_do: case JL_struct:
        return true;
    default:
        return false;
    }
}

static JuliaFormatStep remove_trailing_semicolon(JuliaFormatContext *ctx, JuliaFormatNode node,
                                                JuliaFormatNode *replacement, Str *error) {
    if (!node.kids) return JULIA_FORMAT_STEP_KEEP;
    if (node.kind == JL_block && child_kind_at(node.kids, 0, JL_begin))
        return remove_block_semicolons(ctx, node, replacement, error);
    if (!semicolon_container(node.kind) || (node.kind == JL_quote && (node.flags & FORMAT_PARENS_FLAG)))
        return JULIA_FORMAT_STEP_KEEP;

    size_t start = ctx->io.position;
    JuliaFormatChildren *kids = node.kids;
    bool skip_variables = node.kind == JL_let;
    for (size_t i = 0; i < kids->len; ++i) {
        JuliaFormatNode block = kids->items[i];
        if (block.kind != JL_block || (block.flags & FORMAT_PARENS_FLAG)) continue;
        if (skip_variables) {
            skip_variables = false;
            continue;
        }
        seek_child(ctx, kids, i, start);
        JuliaFormatNode edited;
        JuliaFormatStep step = remove_block_semicolons(ctx, block, &edited, error);
        if (step == JULIA_FORMAT_STEP_ERROR) return step;
        if (step == JULIA_FORMAT_STEP_REPLACE) {
            if (kids == node.kids) kids = julia_format_children_slice(kids, kids->len);
            kids->items[i] = edited;
        }
    }
    julia_format_buffer_seek(&ctx->io, start);
    if (kids == node.kids) return JULIA_FORMAT_STEP_KEEP;
    node.kids = kids;
    refresh_span(&node);
    *replacement = node;
    return JULIA_FORMAT_STEP_REPLACE;
}

static bool insert_before_initial_comment(JuliaFormatNode *node, JuliaFormatNode whitespace) {
    if (!node->kids || !node->kids->len) return false;
    JuliaFormatChildren *kids = julia_format_children_slice(node->kids, node->kids->len);
    if (kids->items[0].kind == JL_Comment) array_insert(kids, 0, whitespace);
    else if (!insert_before_initial_comment(&kids->items[0], whitespace)) return false;
    node->kids = kids;
    refresh_span(node);
    return true;
}

static bool is_newline_or_space(JuliaKind kind) {
    return kind == JL_NewlineWs || kind == JL_Whitespace;
}

static JuliaFormatStep spaces_around_comments(JuliaFormatContext *ctx, JuliaFormatNode node,
                                             JuliaFormatNode *replacement, Str *error) {
    if (!node.kids) return JULIA_FORMAT_STEP_KEEP;
    size_t start = ctx->io.position;
    JuliaFormatChildren *kids = node.kids;
    JuliaFormatChildren *updated = NULL;
    bool previous_ends_with_space = true;
    const JuliaFormatNode whitespace = {.kind = JL_Whitespace, .flags = 1, .span = 1};
    for (size_t i = 0; i < kids->len; ++i) {
        JuliaFormatNode child = kids->items[i];
        if (!previous_ends_with_space) {
            const JuliaFormatNode *first = first_format_leaf(&child);
            if (child.kind == JL_Comment || (first && first->kind == JL_Comment)) {
                if (!updated) updated = julia_format_children_slice(kids, i);
                julia_format_buffer_replace(&ctx->io, 0, SV_LIT(" "));
                if (child.kind == JL_Comment) {
                    array_push(updated, whitespace);
                    accept_node(ctx, whitespace);
                } else if (!insert_before_initial_comment(&child, whitespace) ||
                           child.span != kids->items[i].span + 1) {
                    return refuse_step(error, "assertion failed: cannot insert whitespace before comment");
                }
            }
        }

        if (updated) array_push(updated, child);
        accept_node(ctx, child);
        previous_ends_with_space = is_newline_or_space(child.kind) || child.kind == JL_LPAREN ||
            child.kind == JL_LBRACE || child.kind == JL_LBRACKET;
        if (!previous_ends_with_space) {
            const JuliaFormatNode *last = last_format_leaf(&child);
            previous_ends_with_space = last && is_newline_or_space(last->kind);
        }
    }
    julia_format_buffer_seek(&ctx->io, start);
    if (!updated) return JULIA_FORMAT_STEP_KEEP;
    node.kids = updated;
    refresh_span(&node);
    *replacement = node;
    return JULIA_FORMAT_STEP_REPLACE;
}

static bool assignment_kind(JuliaKind kind) {
    return kind >= JL_BEGIN_ASSIGNMENTS && kind <= JL_END_ASSIGNMENTS;
}

static bool operator_kind(JuliaKind kind) {
    return kind >= JL_BEGIN_OPS && kind <= JL_END_OPS;
}

static size_t julia_format_nargs(JuliaFormatNode node) {
    if (!node.kids) return 0;
    size_t count = 0;
    for (size_t i = 0; i < node.kids->len; ++i)
        if (!whitespace_kind(node.kids->items[i].kind)) ++count;
    return count;
}

static bool comparison_node(JuliaFormatNode node) {
    if (!node.kids) return node.kind >= JL_BEGIN_COMPARISON && node.kind <= JL_END_COMPARISON;
    return node.kind == JL_DOT && julia_format_nargs(node) == 2 && comparison_node(node.kids->items[1]);
}

static bool operator_spacing_token(JuliaFormatNode node) {
    return (!node.kids && operator_kind(node.kind)) || comparison_node(node);
}

static bool assignment_spacing_token(JuliaFormatNode node) {
    return assignment_kind(node.kind) || node.kind == JL_in || node.kind == JL_MEMBER_OF;
}

static bool arrow_spacing_token(JuliaFormatNode node) {
    return node.kind == JL_FUNCTION_ARROW;
}

static bool ternary_spacing_token(JuliaFormatNode node) {
    return !node.kids && (node.kind == JL_QUESTION || node.kind == JL_COLON);
}

static JuliaFormatStep spaces_around_tokens(JuliaFormatContext *ctx, JuliaFormatNode node,
                                            bool (*is_token)(JuliaFormatNode), unsigned token_width,
                                            JuliaFormatNode *replacement, Str *error) {
    JuliaFormatChildren *kids = node.kids;
    if (!kids) return refuse_step(error, "assertion failed: operator spacing requires children");
    JuliaFormatChildren *updated = NULL;
    size_t start = ctx->io.position;
    bool want_space = false;
    bool want_operator = false;
    unsigned token_count = 0;
    const JuliaFormatNode space = {.kind = JL_Whitespace, .flags = 1, .span = 1};

    for (size_t i = 0; i < kids->len; ++i) {
        JuliaFormatNode child = kids->items[i];
        if (child.kind == JL_NewlineWs || child.kind == JL_Whitespace) {
            if (child.kind == JL_Whitespace && i) {
                if (!want_space) return refuse_step(error, "assertion failed: unexpected operator whitespace");
                bool before_comment = child_kind_at(kids, i + 1, JL_Comment) &&
                    child_kind_at(kids, i + 2, JL_NewlineWs);
                if (child.span != 1 && !before_comment) {
                    if (!updated) updated = julia_format_children_slice(kids, i);
                    julia_format_buffer_replace(&ctx->io, child.span, SV_LIT(" "));
                    child = space;
                }
            }
            want_space = false;
        } else if (want_space) {
            if (!updated) updated = julia_format_children_slice(kids, i);
            julia_format_buffer_replace(&ctx->io, 0, SV_LIT(" "));
            array_push(updated, space);
            accept_node(ctx, space);
        }

        if (updated) array_push(updated, child);
        accept_node(ctx, child);
        if (is_newline_or_space(child.kind)) continue;

        const JuliaFormatNode *last = last_format_leaf(&child);
        if (!last) return refuse_step(error, "TypeError: nothing::Node");
        want_space = last->kind != JL_Whitespace;
        if (child.kind == JL_Comment) continue;
        if (want_operator) {
            if (!is_token(child)) return refuse_step(error, "assertion failed: expected operator token");
            if (++token_count == token_width) {
                want_operator = false;
                token_count = 0;
            } else {
                want_space = false;
            }
        } else {
            want_operator = true;
        }
    }

    julia_format_buffer_seek(&ctx->io, start);
    if (!updated) return JULIA_FORMAT_STEP_KEEP;
    node.kids = updated;
    refresh_span(&node);
    *replacement = node;
    return JULIA_FORMAT_STEP_REPLACE;
}

static bool infix_call(JuliaFormatNode node) {
    return (node.kind == JL_call || node.kind == JL_dotcall) && (node.flags & (3u << 3)) == (1u << 3);
}

static bool infix_operator(JuliaFormatNode node, JuliaKind *kind) {
    const JuliaFormatChildren *kids = node.kids;
    if (!kids) return false;
    size_t first = 0;
    while (first < kids->len && whitespace_kind(kids->items[first].kind)) ++first;
    size_t op = first + 1;
    while (op < kids->len && !operator_kind(kids->items[op].kind)) ++op;
    if (op >= kids->len) return false;
    *kind = kids->items[op].kind;
    return true;
}

static JuliaFormatStep spaces_around_operators(JuliaFormatContext *ctx, JuliaFormatNode node,
                                              JuliaFormatNode *replacement, Str *error) {
    if (infix_call(node)) {
        JuliaKind kind;
        if (!infix_operator(node, &kind)) return refuse_step(error, "TypeError: nothing::Int");
        if (kind == JL_COLON || kind == JL_CARET) return JULIA_FORMAT_STEP_KEEP;
    } else if (node.kind == JL_LT_COLON || node.kind == JL_GT_COLON) {
        if (julia_format_nargs(node) != 3) return JULIA_FORMAT_STEP_KEEP;
    } else if (node.kind != JL_comparison || (node.flags & 1u)) {
        return JULIA_FORMAT_STEP_KEEP;
    }
    unsigned width = node.kind == JL_dotcall ? 2 : 1;
    return spaces_around_tokens(ctx, node, operator_spacing_token, width, replacement, error);
}

static JuliaFormatStep spaces_around_assignments(JuliaFormatContext *ctx, JuliaFormatNode node,
                                                JuliaFormatNode *replacement, Str *error) {
    if (!node.kids || !assignment_kind(node.kind)) return JULIA_FORMAT_STEP_KEEP;
    return spaces_around_tokens(ctx, node, assignment_spacing_token, 1, replacement, error);
}

static JuliaFormatStep spaces_around_anonymous_function(JuliaFormatContext *ctx, JuliaFormatNode node,
                                                       JuliaFormatNode *replacement, Str *error) {
    if (!node.kids || node.kind != JL_FUNCTION_ARROW) return JULIA_FORMAT_STEP_KEEP;
    return spaces_around_tokens(ctx, node, arrow_spacing_token, 1, replacement, error);
}

static JuliaFormatStep spaces_around_ternary(JuliaFormatContext *ctx, JuliaFormatNode node,
                                           JuliaFormatNode *replacement, Str *error) {
    if (!node.kids || node.kind != JL_QUESTION) return JULIA_FORMAT_STEP_KEEP;
    return spaces_around_tokens(ctx, node, ternary_spacing_token, 1, replacement, error);
}

static JuliaFormatStep space_after_let(JuliaFormatContext *ctx, JuliaFormatNode node,
                                     JuliaFormatNode *replacement, Str *error) {
    JuliaFormatChildren *kids = node.kids;
    if (!child_kind_at(kids, 0, JL_let) || !child_kind_at(kids, 1, JL_block) || !kids->items[1].kids)
        return refuse_step(error, "assertion failed: invalid let bindings");
    JuliaFormatNode vars = kids->items[1];
    JuliaFormatChildren *bindings = vars.kids;
    if (!bindings->len) {
        if (vars.span) return refuse_step(error, "assertion failed: invalid empty let bindings");
        return JULIA_FORMAT_STEP_KEEP;
    }
    JuliaFormatNode first = bindings->items[0];
    if (first.kind != JL_Whitespace) return refuse_step(error, "assertion failed: expected space after let");
    if (first.span == 1) return JULIA_FORMAT_STEP_KEEP;

    size_t start = ctx->io.position;
    accept_node(ctx, kids->items[0]);
    julia_format_buffer_replace(&ctx->io, first.span, SV_LIT(" "));
    julia_format_buffer_seek(&ctx->io, start);

    vars.kids = julia_format_children_slice(bindings, bindings->len);
    vars.kids->items[0] = (JuliaFormatNode){.kind = JL_Whitespace, .flags = 1, .span = 1};
    refresh_span(&vars);
    node.kids = julia_format_children_slice(kids, kids->len);
    node.kids->items[1] = vars;
    refresh_span(&node);
    *replacement = node;
    return JULIA_FORMAT_STEP_REPLACE;
}

static bool spaced_keyword(JuliaKind kind) {
    switch (kind) {
    case JL_where: case JL_do: case JL_mutable: case JL_struct: case JL_abstract: case JL_primitive:
    case JL_type: case JL_function: case JL_if: case JL_elseif: case JL_catch: case JL_while:
    case JL_return: case JL_local: case JL_global: case JL_const: case JL_module: case JL_baremodule:
        return true;
    default:
        return false;
    }
}

static bool keyword_allows_insert(JuliaKind kind) {
    switch (kind) {
    case JL_where: case JL_if: case JL_elseif: case JL_while: case JL_do: case JL_function:
    case JL_return: case JL_local: case JL_global: case JL_module: case JL_baremodule:
        return true;
    default:
        return false;
    }
}

static bool postfix_keyword(JuliaKind kind) {
    return kind == JL_where || kind == JL_do;
}

static JuliaFormatStep spaces_around_keywords(JuliaFormatContext *ctx, JuliaFormatNode node,
                                            JuliaFormatNode *replacement, Str *error) {
    if (!node.kids) return JULIA_FORMAT_STEP_KEEP;
    if (node.kind == JL_let) return space_after_let(ctx, node, replacement, error);
    if (!spaced_keyword(node.kind)) return JULIA_FORMAT_STEP_KEEP;

    JuliaFormatChildren *kids = node.kids;
    JuliaFormatChildren *updated = NULL;
    size_t start = ctx->io.position;
    const JuliaFormatNode space = {.kind = JL_Whitespace, .flags = 1, .span = 1};
    enum { SEEK_POSTFIX, SEEK_KEYWORD, SEEK_SPACE, COPY_REST } state =
        postfix_keyword(node.kind) ? SEEK_POSTFIX : SEEK_KEYWORD;
    bool resume_keyword_search = false;
    bool space_after_keyword = true;

    for (size_t i = 0; i < kids->len; ++i) {
        JuliaFormatNode child = kids->items[i];
        if (state == SEEK_POSTFIX) {
            if (i + 1 == kids->len) return refuse_step(error, "BoundsError: kids[i]");
            if (postfix_keyword(kids->items[i + 1].kind)) {
                state = SEEK_SPACE;
                resume_keyword_search = true;
                space_after_keyword = false;
            }
        }
        if (state == SEEK_KEYWORD && spaced_keyword(child.kind)) {
            state = SEEK_SPACE;
            if (child.kind == JL_mutable || child.kind == JL_abstract || child.kind == JL_primitive)
                resume_keyword_search = true;
            if (node.kind == JL_do) {
                size_t tuple = find_child(kids, i + 1, JL_tuple);
                if (tuple == kids->len || !kids->items[tuple].kids)
                    return refuse_step(error, "assertion failed: missing do arguments");
                const JuliaFormatChildren *args = kids->items[tuple].kids;
                bool has_args = false;
                for (size_t j = 0; j < args->len; ++j) {
                    JuliaKind kind = args->items[j].kind;
                    if (!whitespace_kind(kind) && kind != JL_SEMICOLON) {
                        has_args = true;
                        break;
                    }
                }
                if (!has_args) state = COPY_REST;
            } else if (node.kind == JL_catch) {
                if (i + 1 == kids->len) return refuse_step(error, "BoundsError: kids[i]");
                if (kids->items[i + 1].kind == JL_false && !kids->items[i + 1].span) state = COPY_REST;
            }
        } else if (state == SEEK_SPACE) {
            if (child.kind == JL_NewlineWs) {
                if (node.kind != JL_where && node.kind != JL_local && node.kind != JL_global && node.kind != JL_const)
                    return refuse_step(error, "assertion failed: unexpected line break after keyword");
            } else if (child.kind == JL_Whitespace) {
                if (child.span != 1) {
                    if (!updated) updated = julia_format_children_slice(kids, i);
                    julia_format_buffer_replace(&ctx->io, child.span, SV_LIT(" "));
                    child = space;
                }
            } else {
                const JuliaFormatNode *first = first_format_leaf(&child);
                if (!first || first->kind == JL_Whitespace || !keyword_allows_insert(node.kind))
                    return refuse_step(error, "assertion failed: unexpected missing keyword space");
                if (!updated) updated = julia_format_children_slice(kids, i);
                if (!space_after_keyword) {
                    array_push(updated, child);
                    accept_node(ctx, child);
                    julia_format_buffer_replace(&ctx->io, 0, SV_LIT(" "));
                    child = space;
                } else {
                    julia_format_buffer_replace(&ctx->io, 0, SV_LIT(" "));
                    array_push(updated, space);
                    accept_node(ctx, space);
                }
            }
            state = resume_keyword_search ? SEEK_KEYWORD : COPY_REST;
            resume_keyword_search = false;
            space_after_keyword = true;
        }
        if (updated) array_push(updated, child);
        accept_node(ctx, child);
    }

    julia_format_buffer_seek(&ctx->io, start);
    if (!updated) return JULIA_FORMAT_STEP_KEEP;
    node.kids = updated;
    refresh_span(&node);
    *replacement = node;
    return JULIA_FORMAT_STEP_REPLACE;
}

static JuliaFormatStep braces_around_where_rhs(JuliaFormatContext *ctx, JuliaFormatNode node,
                                              JuliaFormatNode *replacement, Str *error) {
    if (node.kind != JL_where || !node.kids) return JULIA_FORMAT_STEP_KEEP;
    JuliaFormatChildren *kids = node.kids;
    size_t keyword = 0;
    while ((keyword = find_child(kids, keyword, JL_where)) < kids->len && kids->items[keyword].kids) ++keyword;
    size_t rhs = keyword + 1;
    while (rhs < kids->len && whitespace_kind(kids->items[rhs].kind)) ++rhs;
    if (rhs >= kids->len || rhs + 1 != kids->len)
        return refuse_step(error, "assertion failed: missing or misplaced where right-hand side");
    JuliaFormatNode operand = kids->items[rhs];
    if (operand.kind == JL_braces) return JULIA_FORMAT_STEP_KEEP;

    JuliaFormatNode open = {.kind = JL_LBRACE, .span = 1};
    JuliaFormatNode close = {.kind = JL_RBRACE, .span = 1};
    JuliaFormatNode wrapped = {.kind = JL_braces, .kids = julia_format_children_new(&ctx->tree)};
    array_push(wrapped.kids, open);
    array_push(wrapped.kids, operand);
    array_push(wrapped.kids, close);
    refresh_span(&wrapped);

    size_t start = ctx->io.position;
    seek_child(ctx, kids, rhs, start);
    julia_format_buffer_replace(&ctx->io, 0, SV_LIT("{"));
    accept_node(ctx, open);
    accept_node(ctx, operand);
    julia_format_buffer_replace(&ctx->io, 0, SV_LIT("}"));
    julia_format_buffer_seek(&ctx->io, start);

    node.kids = julia_format_children_slice(kids, kids->len);
    node.kids->items[rhs] = wrapped;
    refresh_span(&node);
    *replacement = node;
    return JULIA_FORMAT_STEP_REPLACE;
}

static size_t next_nontrivia(const JuliaFormatChildren *kids, size_t i) {
    while (i < kids->len && whitespace_kind(kids->items[i].kind)) ++i;
    return i;
}

static JuliaFormatStep rewrite_iterator(JuliaFormatContext *ctx, JuliaFormatNode node,
                                        JuliaFormatNode *replacement, Str *error) {
    JuliaFormatChildren *kids = node.kids;
    if (!kids) return refuse_step(error, "assertion failed: iterator has no children");
    size_t start = ctx->io.position;
    if (node.kind == JL_EQ) {
        if (julia_format_nargs(node) != 3) return refuse_step(error, "assertion failed: invalid iterator argument count");
        size_t token = next_nontrivia(kids, next_nontrivia(kids, 0) + 1);
        JuliaFormatNode op = kids->items[token];
        if (op.kids || !(op.flags & 1u) || (op.kind != JL_in && op.kind != JL_EQ && op.kind != JL_MEMBER_OF))
            return refuse_step(error, "assertion failed: invalid iterator operator");
        if (op.kind == JL_in) return JULIA_FORMAT_STEP_KEEP;

        seek_child(ctx, kids, token, start);
        julia_format_buffer_replace(&ctx->io, op.span, SV_LIT("in"));
        julia_format_buffer_seek(&ctx->io, start);
        node.kids = julia_format_children_slice(kids, kids->len);
        node.kids->items[token] = (JuliaFormatNode){.kind = JL_in, .flags = 1, .span = 2};
    } else if (node.kind == JL_filter) {
        if (!kids->len || (kids->items[0].kind != JL_EQ && kids->items[0].kind != JL_cartesian_iterator))
            return refuse_step(error, "assertion failed: invalid filtered iterator");
        JuliaFormatNode iterator;
        JuliaFormatStep step = rewrite_iterator(ctx, kids->items[0], &iterator, error);
        if (step != JULIA_FORMAT_STEP_REPLACE) return step;
        node.kids = julia_format_children_slice(kids, kids->len);
        node.kids->items[0] = iterator;
    } else if (node.kind == JL_cartesian_iterator) {
        for (size_t i = 0; i < kids->len; ++i) {
            JuliaFormatNode child = kids->items[i];
            if (child.kind == JL_EQ) {
                JuliaFormatNode edited;
                JuliaFormatStep step = rewrite_iterator(ctx, child, &edited, error);
                if (step == JULIA_FORMAT_STEP_ERROR) return step;
                if (step == JULIA_FORMAT_STEP_REPLACE) {
                    if (node.kids == kids) node.kids = julia_format_children_slice(kids, kids->len);
                    node.kids->items[i] = edited;
                    child = edited;
                }
            }
            accept_node(ctx, child);
        }
        julia_format_buffer_seek(&ctx->io, start);
        if (node.kids == kids) return JULIA_FORMAT_STEP_KEEP;
    } else {
        return refuse_step(error, "assertion failed: unexpected iterator kind");
    }
    refresh_span(&node);
    *replacement = node;
    return JULIA_FORMAT_STEP_REPLACE;
}

static bool iterator_kind(JuliaKind kind) {
    return kind == JL_EQ || kind == JL_filter || kind == JL_cartesian_iterator;
}

static size_t find_for_keyword(const JuliaFormatChildren *kids, size_t i) {
    while ((i = find_child(kids, i, JL_for)) < kids->len && kids->items[i].kids) ++i;
    return i;
}

static JuliaFormatStep for_loop_use_in(JuliaFormatContext *ctx, JuliaFormatNode node,
                                      JuliaFormatNode *replacement, Str *error) {
    if (node.kind != JL_generator && (node.kind != JL_for || julia_format_nargs(node) != 4))
        return JULIA_FORMAT_STEP_KEEP;
    JuliaFormatChildren *kids = node.kids;
    if (!kids) return refuse_step(error, "assertion failed: generator has no children");
    size_t keyword = find_for_keyword(kids, 0);
    if (keyword == kids->len) return refuse_step(error, "TypeError: nothing::Int");
    size_t start = ctx->io.position;

    for (size_t next = 0; keyword < kids->len;) {
        JuliaFormatNode for_token = kids->items[keyword];
        if (for_token.span != 3 || !(for_token.flags & 1u))
            return refuse_step(error, "assertion failed: invalid for keyword");
        size_t spec = keyword + 1;
        while (spec < kids->len && !iterator_kind(kids->items[spec].kind)) ++spec;
        if (spec == kids->len) return refuse_step(error, "TypeError: nothing::Int");
        for (; next < spec; ++next) accept_node(ctx, kids->items[next]);

        JuliaFormatNode child = kids->items[spec];
        JuliaFormatNode edited;
        JuliaFormatStep step = rewrite_iterator(ctx, child, &edited, error);
        if (step == JULIA_FORMAT_STEP_ERROR) return step;
        if (step == JULIA_FORMAT_STEP_REPLACE) {
            if (node.kids == kids) node.kids = julia_format_children_slice(kids, kids->len);
            node.kids->items[spec] = edited;
            child = edited;
        }
        accept_node(ctx, child);
        next = spec + 1;
        keyword = find_for_keyword(kids, next);
        if (keyword < kids->len && node.kind != JL_generator)
            return refuse_step(error, "assertion failed: multiple iterator clauses outside a generator");
    }

    julia_format_buffer_seek(&ctx->io, start);
    if (node.kids == kids) return JULIA_FORMAT_STEP_KEEP;
    refresh_span(&node);
    *replacement = node;
    return JULIA_FORMAT_STEP_REPLACE;
}

static JuliaFormatStep parens_around_op_calls_in_colon(JuliaFormatContext *ctx, JuliaFormatNode node,
                                                     JuliaFormatNode *replacement, Str *error) {
    if (!infix_call(node)) return JULIA_FORMAT_STEP_KEEP;
    JuliaKind op;
    if (!infix_operator(node, &op)) return refuse_step(error, "TypeError: nothing::Int");
    if (op != JL_COLON) return JULIA_FORMAT_STEP_KEEP;
    size_t start = ctx->io.position;
    JuliaFormatChildren *kids = node.kids;
    const JuliaFormatNode open = {.kind = JL_LPAREN, .span = 1};
    const JuliaFormatNode close = {.kind = JL_RPAREN, .span = 1};

    for (size_t i = 0; i < kids->len; ++i) {
        JuliaFormatNode child = kids->items[i];
        if (!infix_call(child)) {
            accept_node(ctx, child);
            continue;
        }
        JuliaFormatChildren *operands = child.kids;
        if (!operands || !operands->len || whitespace_kind(operands->items[0].kind) ||
            whitespace_kind(array_last(operands).kind))
            return refuse_step(error, "assertion failed: unexpected trivia around range operand");

        if (node.kids == kids) node.kids = julia_format_children_slice(kids, kids->len);
        child.kids = julia_format_children_slice(operands, operands->len);
        refresh_span(&child);
        JuliaFormatNode wrapped = {.kind = JL_parens, .kids = julia_format_children_new(&ctx->tree)};
        array_push(wrapped.kids, open);
        array_push(wrapped.kids, child);
        array_push(wrapped.kids, close);
        refresh_span(&wrapped);
        node.kids->items[i] = wrapped;

        julia_format_buffer_replace(&ctx->io, 0, SV_LIT("("));
        accept_node(ctx, open);
        accept_node(ctx, child);
        julia_format_buffer_replace(&ctx->io, 0, SV_LIT(")"));
        accept_node(ctx, close);
    }

    julia_format_buffer_seek(&ctx->io, start);
    if (node.kids == kids) return JULIA_FORMAT_STEP_KEEP;
    refresh_span(&node);
    *replacement = node;
    return JULIA_FORMAT_STEP_REPLACE;
}

static bool compact_operator(JuliaFormatNode node) {
    if (node.kids) return false;
    return node.kind == JL_COLON || node.kind == JL_CARET || node.kind == JL_DOUBLE_COLON ||
        node.kind == JL_LT_COLON || node.kind == JL_GT_COLON;
}

static JuliaFormatStep no_spaces_around_colon_etc(JuliaFormatContext *ctx, JuliaFormatNode node,
                                                JuliaFormatNode *replacement, Str *error) {
    bool type_operator = node.kind == JL_DOUBLE_COLON || node.kind == JL_LT_COLON || node.kind == JL_GT_COLON;
    if (infix_call(node)) {
        JuliaKind op;
        if (!infix_operator(node, &op)) return refuse_step(error, "TypeError: nothing::Int");
        if (op != JL_COLON && op != JL_CARET) return JULIA_FORMAT_STEP_KEEP;
        if (node.kind != JL_call) return refuse_step(error, "assertion failed: unexpected compact infix call kind");
    } else if (!type_operator || !node.kids ||
               (node.kind != JL_DOUBLE_COLON && julia_format_nargs(node) != 2)) {
        return JULIA_FORMAT_STEP_KEEP;
    }
    if (!node.kids) return refuse_step(error, "assertion failed: compact operator has no children");

    JuliaFormatChildren *kids = node.kids;
    bool found = false;
    for (size_t i = 0; i < kids->len; ++i) {
        JuliaFormatNode child = kids->items[i];
        if (child.kind == JL_NewlineWs || child.kind == JL_Comment) return JULIA_FORMAT_STEP_KEEP;
        found |= compact_operator(child);
    }
    if (!found) return refuse_step(error, "TypeError: nothing::Int");
    size_t first = next_nontrivia(kids, 0);
    bool want_operator = type_operator && compact_operator(kids->items[first]);
    JuliaFormatChildren *updated = NULL;
    size_t start = ctx->io.position;

    for (size_t i = 0; i < kids->len; ++i) {
        JuliaFormatNode child = kids->items[i];
        if (child.kind == JL_Whitespace) {
            if (i == 0 || i + 1 == kids->len)
                return refuse_step(error, "assertion failed: unexpected boundary whitespace around compact operator");
            if (!updated) updated = julia_format_children_slice(kids, i);
            julia_format_buffer_replace(&ctx->io, child.span, SV_LIT(""));
            continue;
        }
        if (want_operator && !compact_operator(child))
            return refuse_step(error, "assertion failed: expected compact operator token");
        want_operator = !want_operator;
        if (updated) array_push(updated, child);
        accept_node(ctx, child);
    }

    julia_format_buffer_seek(&ctx->io, start);
    if (!updated) return JULIA_FORMAT_STEP_KEEP;
    node.kids = updated;
    uint32_t original_span = node.span;
    refresh_span(&node);
    if (node.span >= original_span) return refuse_step(error, "assertion failed: compact operator span did not shrink");
    *replacement = node;
    return JULIA_FORMAT_STEP_REPLACE;
}

static int julia_format_global_local_list(JuliaFormatNode node) {
    if (!node.kids || (node.kind != JL_global && node.kind != JL_local)) return 0;
    const JuliaFormatChildren *kids = node.kids;
    bool comma = false;
    for (size_t i = 0; i < kids->len; ++i) {
        JuliaKind kind = kids->items[i].kind;
        if (assignment_kind(kind)) return 0;
        if (kind == JL_COMMA) comma = true;
    }
    if (comma) return 1;
    size_t keyword = 0;
    while (keyword < kids->len && kids->items[keyword].kind != JL_global && kids->items[keyword].kind != JL_local)
        ++keyword;
    size_t name = next_nontrivia(kids, keyword + 1);
    if (name >= kids->len) return -1;
    return kids->items[name].kind == JL_Identifier || kids->items[name].kind == JL_var;
}

static bool julia_format_in_quote_or_macro(const JuliaFormatContext *ctx) {
    for (size_t i = 0; i < ctx->lineage_kinds.len; ++i) {
        JuliaKind kind = ctx->lineage_kinds.items[i];
        if (kind == JL_quote || kind == JL_macrocall) return true;
    }
    return false;
}

static bool declaration_name(JuliaKind kind) {
    return kind == JL_Identifier || kind == JL_AT || kind == JL_MacroName || kind == JL_DOLLAR ||
        kind == JL_var || operator_kind(kind);
}

static JuliaFormatStep spaces_in_export_public(JuliaFormatContext *ctx, JuliaFormatNode node,
                                              JuliaFormatNode *replacement, Str *error) {
    if (!node.kids) return JULIA_FORMAT_STEP_KEEP;
    if (node.kind != JL_export && node.kind != JL_public) {
        int list = julia_format_global_local_list(node);
        if (list < 0) return refuse_step(error, "TypeError: nothing::Int");
        if (!list) return JULIA_FORMAT_STEP_KEEP;
    }

    JuliaFormatChildren *kids = node.kids;
    if (!kids->len || kids->items[0].kids) return refuse_step(error, "assertion failed: invalid declaration keyword");
    JuliaKind keyword = kids->items[0].kind;
    if (keyword != JL_export && keyword != JL_public && keyword != JL_global && keyword != JL_local)
        return refuse_step(error, "assertion failed: invalid declaration keyword");

    size_t start = ctx->io.position;
    accept_node(ctx, kids->items[0]);
    JuliaFormatChildren *updated = NULL;
    const JuliaFormatNode space = {.kind = JL_Whitespace, .flags = 1, .span = 1};
    enum { EXPECT_SPACE, EXPECT_NAME, EXPECT_COMMA } state = EXPECT_SPACE;

    for (size_t i = 1; i < kids->len;) {
        JuliaFormatNode child = kids->items[i];
        if (state == EXPECT_SPACE) {
            state = EXPECT_NAME;
            if (child.kind == JL_Comment) {
                state = EXPECT_SPACE;
            } else if (child.kind == JL_Whitespace) {
                if (child.span != 1) {
                    if (!updated) updated = julia_format_children_slice(kids, i);
                    julia_format_buffer_replace(&ctx->io, child.span, SV_LIT(" "));
                    child = space;
                }
            } else if (child.kind != JL_NewlineWs) {
                if (!updated) updated = julia_format_children_slice(kids, i);
                julia_format_buffer_replace(&ctx->io, 0, SV_LIT(" "));
                array_push(updated, space);
                accept_node(ctx, space);
                continue;
            }
        } else if (state == EXPECT_NAME) {
            state = EXPECT_COMMA;
            if (declaration_name(child.kind)) {
                if (child.kind == JL_AT) state = EXPECT_NAME;
                if (child.kind == JL_DOLLAR && !julia_format_in_quote_or_macro(ctx))
                    return refuse_step(error, "assertion failed: declaration interpolation outside a quote or macro");
            } else if (child.kind == JL_parens) {
                const JuliaFormatNode *first = first_format_leaf(&child);
                if (!first || first->kind == JL_Whitespace)
                    return refuse_step(error, "assertion failed: invalid parenthesized declaration name");
            } else if (child.kind == JL_Comment) {
                state = EXPECT_SPACE;
            } else if (child.kind == JL_NewlineWs) {
                state = EXPECT_NAME;
            } else {
                return refuse_step(error, "assertion failed: unexpected declaration name");
            }
        } else if (child.kind == JL_COMMA) {
            state = EXPECT_SPACE;
        } else if (child.kind == JL_Whitespace) {
            if (!updated) updated = julia_format_children_slice(kids, i);
            julia_format_buffer_replace(&ctx->io, child.span, SV_LIT(""));
            ++i;
            continue;
        } else {
            return refuse_step(error, "assertion failed: expected declaration comma");
        }
        if (updated) array_push(updated, child);
        accept_node(ctx, child);
        ++i;
    }

    julia_format_buffer_seek(&ctx->io, start);
    if (!updated) return JULIA_FORMAT_STEP_KEEP;
    node.kids = updated;
    refresh_span(&node);
    *replacement = node;
    return JULIA_FORMAT_STEP_REPLACE;
}

static JuliaFormatStep spaces_in_let(JuliaFormatContext *ctx, JuliaFormatNode node,
                                    JuliaFormatNode *replacement, Str *error) {
    if (node.kind != JL_let || !node.kids) return JULIA_FORMAT_STEP_KEEP;
    JuliaFormatChildren *outer = node.kids;
    if (!child_kind_at(outer, 0, JL_let) || outer->items[0].kids ||
        !child_kind_at(outer, 1, JL_block) || !outer->items[1].kids)
        return refuse_step(error, "assertion failed: invalid let bindings");
    JuliaFormatNode bindings = outer->items[1];
    JuliaFormatChildren *kids = bindings.kids;
    if (!kids->len) {
        if (bindings.span) return refuse_step(error, "assertion failed: invalid empty let bindings");
        return JULIA_FORMAT_STEP_KEEP;
    }
    if (!child_kind_at(kids, 0, JL_Whitespace))
        return refuse_step(error, "assertion failed: expected whitespace before let bindings");
    size_t first = next_nontrivia(kids, 1);
    if (first >= kids->len) return refuse_step(error, "TypeError: nothing::Int");

    size_t start = ctx->io.position;
    accept_node(ctx, outer->items[0]);
    for (size_t i = 0; i <= first; ++i) accept_node(ctx, kids->items[i]);
    JuliaFormatChildren *updated = NULL;
    const JuliaFormatNode space = {.kind = JL_Whitespace, .flags = 1, .span = 1};
    enum { EXPECT_COMMA, EXPECT_SPACE, EXPECT_BINDING } state = EXPECT_COMMA;
    for (size_t i = first + 1; i < kids->len;) {
        JuliaFormatNode child = kids->items[i];
        bool space_before_comment = child.kind == JL_Whitespace && child_kind_at(kids, i + 1, JL_Comment);
        if (state == EXPECT_COMMA) {
            if (child.kind == JL_COMMA) {
                state = EXPECT_SPACE;
            } else if (child.kind == JL_Whitespace && !space_before_comment) {
                if (!updated) updated = julia_format_children_slice(kids, i);
                julia_format_buffer_replace(&ctx->io, child.span, SV_LIT(""));
                ++i;
                continue;
            } else if (child.kind != JL_Comment && !space_before_comment) {
                return refuse_step(error, "assertion failed: expected let binding separator");
            }
        } else if (state == EXPECT_SPACE) {
            state = EXPECT_BINDING;
            if (child.kind == JL_Comment) {
                state = EXPECT_SPACE;
            } else if (child.kind == JL_Whitespace) {
                if (child.span != 1 && !space_before_comment) {
                    if (!updated) updated = julia_format_children_slice(kids, i);
                    julia_format_buffer_replace(&ctx->io, child.span, SV_LIT(" "));
                    child = space;
                }
            } else if (child.kind != JL_NewlineWs) {
                if (!updated) updated = julia_format_children_slice(kids, i);
                julia_format_buffer_replace(&ctx->io, 0, SV_LIT(" "));
                array_push(updated, space);
                accept_node(ctx, space);
                continue;
            }
        } else if (child.kind == JL_Comment) {
            state = EXPECT_SPACE;
        } else if (child.kind != JL_NewlineWs) {
            if (whitespace_kind(child.kind)) return refuse_step(error, "assertion failed: expected let binding");
            state = EXPECT_COMMA;
        }
        if (updated) array_push(updated, child);
        accept_node(ctx, child);
        ++i;
    }

    julia_format_buffer_seek(&ctx->io, start);
    if (!updated) return JULIA_FORMAT_STEP_KEEP;
    bindings.kids = updated;
    refresh_span(&bindings);
    node.kids = julia_format_children_slice(outer, outer->len);
    node.kids->items[1] = bindings;
    refresh_span(&node);
    *replacement = node;
    return JULIA_FORMAT_STEP_REPLACE;
}

static JuliaFormatStep format_import_alias(JuliaFormatContext *ctx, JuliaFormatNode node,
                                           JuliaFormatNode *replacement, Str *error) {
    JuliaFormatChildren *kids = node.kids;
    if (!kids || !child_kind_at(kids, 0, JL_importpath) || !child_kind_at(kids, 1, JL_Whitespace) ||
        !child_kind_at(kids, 2, JL_as) || !child_kind_at(kids, 3, JL_Whitespace) || kids->len < 5)
        return refuse_step(error, "assertion failed: invalid import alias");
    const JuliaFormatNode *path_start = first_format_leaf(&kids->items[0]);
    JuliaFormatNode alias = kids->items[4];
    if (!path_start || whitespace_kind(path_start->kind) ||
        (alias.kind != JL_Identifier && alias.kind != JL_DOLLAR && alias.kind != JL_AT))
        return refuse_step(error, "assertion failed: invalid import alias name");
    if (alias.kids) {
        const JuliaFormatNode *first = first_format_leaf(&alias);
        if (!first || first->kind == JL_Whitespace)
            return refuse_step(error, "assertion failed: invalid trivia within import alias");
    }
    if (alias.kind == JL_DOLLAR && !julia_format_in_quote_or_macro(ctx))
        return refuse_step(error, "assertion failed: alias interpolation outside a quote or macro");
    if (alias.kind == JL_AT && !child_kind_at(kids, 5, JL_MacroName))
        return refuse_step(error, "assertion failed: missing import alias macro name");

    size_t start = ctx->io.position;
    JuliaFormatChildren *updated = NULL;
    const JuliaFormatNode space = {.kind = JL_Whitespace, .flags = 1, .span = 1};
    size_t count = alias.kind == JL_AT ? 6 : 5;
    for (size_t i = 0; i < count; ++i) {
        JuliaFormatNode child = kids->items[i];
        if ((i == 1 || i == 3) && child.span != 1) {
            if (!updated) updated = julia_format_children_slice(kids, i);
            julia_format_buffer_replace(&ctx->io, child.span, SV_LIT(" "));
            child = space;
        }
        if (updated) array_push(updated, child);
        accept_node(ctx, child);
    }

    julia_format_buffer_seek(&ctx->io, start);
    if (!updated) return JULIA_FORMAT_STEP_KEEP;
    node.kids = updated;
    refresh_span(&node);
    *replacement = node;
    return JULIA_FORMAT_STEP_REPLACE;
}

static JuliaFormatStep spaces_in_import_using(JuliaFormatContext *ctx, JuliaFormatNode node,
                                              JuliaFormatNode *replacement, Str *error) {
    if (!node.kids || (node.kind != JL_import && node.kind != JL_using)) return JULIA_FORMAT_STEP_KEEP;
    JuliaFormatChildren *kids = node.kids;
    bool colon_list = child_kind_at(kids, 0, JL_COLON);
    JuliaFormatNode list = node;
    if (colon_list) {
        list = kids->items[0];
        if (kids->len != 1 || !list.kids) return refuse_step(error, "assertion failed: invalid import colon list");
        kids = list.kids;
    }
    if (!child_kind_at(kids, 0, JL_import) && !child_kind_at(kids, 0, JL_using))
        return refuse_step(error, "assertion failed: invalid import keyword");
    size_t start = ctx->io.position;
    accept_node(ctx, kids->items[0]);

    JuliaFormatChildren *updated = NULL;
    const JuliaFormatNode space = {.kind = JL_Whitespace, .flags = 1, .span = 1};
    enum { EXPECT_SPACE, EXPECT_ITEM, EXPECT_SEPARATOR } state = EXPECT_SPACE;
    for (size_t i = 1; i < kids->len;) {
        JuliaFormatNode child = kids->items[i];
        if (state == EXPECT_ITEM) {
            state = EXPECT_SEPARATOR;
            if (child.kind == JL_importpath) {
                const JuliaFormatNode *first = first_format_leaf(&child);
                if (!first || whitespace_kind(first->kind))
                    return refuse_step(error, "assertion failed: unexpected trivia before import path");
            } else if (child.kind == JL_as) {
                JuliaFormatNode alias;
                JuliaFormatStep step = format_import_alias(ctx, child, &alias, error);
                if (step == JULIA_FORMAT_STEP_ERROR) return step;
                if (step == JULIA_FORMAT_STEP_REPLACE) {
                    if (!updated) updated = julia_format_children_slice(kids, i);
                    child = alias;
                }
            } else if (child.kind == JL_Comment) {
                state = EXPECT_SPACE;
            } else if (child.kind == JL_NewlineWs) {
                state = EXPECT_ITEM;
            } else {
                return refuse_step(error, "assertion failed: expected import item");
            }
        } else if (state == EXPECT_SEPARATOR) {
            if (child.kind == JL_Whitespace) {
                if (!updated) updated = julia_format_children_slice(kids, i);
                julia_format_buffer_replace(&ctx->io, child.span, SV_LIT(""));
                ++i;
                continue;
            }
            if (child.kind != JL_COLON && child.kind != JL_COMMA)
                return refuse_step(error, "assertion failed: expected import separator");
            state = EXPECT_SPACE;
        } else {
            state = EXPECT_ITEM;
            if (child.kind == JL_Comment) {
                state = EXPECT_SPACE;
            } else if (child.kind == JL_Whitespace) {
                if (child.span != 1) {
                    if (!updated) updated = julia_format_children_slice(kids, i);
                    julia_format_buffer_replace(&ctx->io, child.span, SV_LIT(" "));
                    child = space;
                }
            } else if (child.kind != JL_NewlineWs) {
                if (child.kind != JL_importpath && child.kind != JL_Identifier && child.kind != JL_as)
                    return refuse_step(error, "assertion failed: expected space before import item");
                if (!updated) updated = julia_format_children_slice(kids, i);
                julia_format_buffer_replace(&ctx->io, 0, SV_LIT(" "));
                array_push(updated, space);
                accept_node(ctx, space);
                continue;
            }
        }
        if (updated) array_push(updated, child);
        accept_node(ctx, child);
        ++i;
    }

    julia_format_buffer_seek(&ctx->io, start);
    if (!updated) return JULIA_FORMAT_STEP_KEEP;
    list.kids = updated;
    refresh_span(&list);
    if (colon_list) {
        node.kids = julia_format_children_new(&ctx->tree);
        array_push(node.kids, list);
        refresh_span(&node);
    } else {
        node = list;
    }
    *replacement = node;
    return JULIA_FORMAT_STEP_REPLACE;
}

static bool begin_block(JuliaFormatNode node) {
    return node.kind == JL_block && node.kids && child_kind_at(node.kids, 0, JL_begin);
}

static bool string_macro(JuliaFormatNode node) {
    if (node.kind != JL_macrocall || !node.kids || node.kids->len < 2) return false;
    JuliaKind name = node.kids->items[0].kind;
    JuliaKind body = node.kids->items[1].kind;
    return (name == JL_StringMacroName || name == JL_CmdMacroName || name == JL_CORE_CMD) &&
        (body == JL_string || body == JL_cmdstring);
}

// Returns -1 if a branch has an unexpected tree shape.
static int contains_return(JuliaFormatNode node) {
    JuliaFormatChildren *kids = node.kids;
    if (!kids) return -1;
    switch (node.kind) {
    case JL_let: case JL_catch: case JL_else: case JL_finally: {
        size_t body = find_child(kids, 0, JL_block);
        if (node.kind == JL_let) body = find_child(kids, body + 1, JL_block);
        return body < kids->len ? contains_return(kids->items[body]) : -1;
    }
    case JL_block:
        return find_child(kids, 0, JL_return) < kids->len;
    case JL_macrocall:
        if (find_child(kids, 0, JL_return) < kids->len) return 1;
        break;
    case JL_try: case JL_if: case JL_elseif:
        break;
    default:
        return -1;
    }

    for (size_t i = 0; i < kids->len; ++i) {
        JuliaFormatNode child = kids->items[i];
        if (!child.kids) continue;
        JuliaKind kind = child.kind;
        bool branch = node.kind == JL_macrocall
            ? kind == JL_let || kind == JL_try || kind == JL_if || kind == JL_block || kind == JL_macrocall
            : catchlike(kind) || kind == JL_elseif || kind == JL_block;
        if (branch) {
            int result = contains_return(child);
            if (result) return result;
        }
    }
    return 0;
}

static bool simple_return_kind(JuliaKind kind) {
    switch (kind) {
    case JL_call: case JL_dotcall: case JL_tuple: case JL_vect: case JL_ref: case JL_hcat: case JL_typed_hcat:
    case JL_vcat: case JL_typed_vcat: case JL_QUESTION: case JL_AMPER_AMPER: case JL_BAR_BAR:
    case JL_DOUBLE_COLON: case JL_juxtapose: case JL_LT_COLON: case JL_GT_COLON: case JL_comparison:
    case JL_string: case JL_DOT: case JL_FUNCTION_ARROW: case JL_comprehension: case JL_do:
    case JL_macro: case JL_typed_comprehension: case JL_where: case JL_parens: case JL_curly:
    case JL_function: case JL_quote: case JL_global: case JL_local:
        return true;
    default:
        return assignment_kind(kind);
    }
}

static JuliaFormatNode make_return(JuliaFormatContext *ctx, const JuliaFormatNode *value) {
    JuliaFormatNode result = {.kind = JL_return, .kids = julia_format_children_new(&ctx->tree)};
    array_push(result.kids, ((JuliaFormatNode){.kind = JL_return, .span = 6}));
    if (value) {
        array_push(result.kids, ((JuliaFormatNode){.kind = JL_Whitespace, .flags = 1, .span = 1}));
        array_push(result.kids, *value);
    }
    refresh_span(&result);
    return result;
}

static JuliaFormatStep explicit_return_block(JuliaFormatContext *ctx, JuliaFormatNode node,
                                             JuliaFormatNode *replacement, Str *error) {
    if (node.kind != JL_block) return refuse_step(error, "assertion failed: expected function body block");
    int has_return = contains_return(node);
    if (has_return < 0) return refuse_step(error, "assertion failed: invalid return scope");
    if (has_return) return JULIA_FORMAT_STEP_KEEP;

    JuliaFormatChildren *kids = node.kids;
    size_t index = kids->len;
    while (index && whitespace_kind(kids->items[index - 1].kind)) --index;
    if (!index) return JULIA_FORMAT_STEP_KEEP;
    --index;

    JuliaFormatNode value = kids->items[index];
    JuliaKind kind = value.kind;
    bool simple = !value.kids || simple_return_kind(kind) || string_macro(value);
    if (!simple && (kind == JL_let || kind == JL_if || kind == JL_try || kind == JL_macrocall || begin_block(value))) {
        has_return = contains_return(value);
        if (has_return < 0) return refuse_step(error, "assertion failed: invalid return expression scope");
        simple = has_return == 0;
    }
    size_t start = ctx->io.position;

    if (simple) {
        seek_child(ctx, kids, index, start);
        if (kind == JL_call) {
            if (!value.kids || !value.kids->len || whitespace_kind(value.kids->items[0].kind))
                return refuse_step(error, "assertion failed: invalid return call name");
            uint32_t name_span = value.kids->items[0].span;
            StrView name = julia_format_buffer_read(&ctx->io, name_span);
            if (name.len != name_span) return refuse_step(error, "assertion failed: return call name exceeds buffer");
            if (sv_find(name, SV_LIT("throw"), 0) != SV_NPOS || sv_find(name, SV_LIT("error"), 0) != SV_NPOS)
                return JULIA_FORMAT_STEP_KEEP;
        }

        node.kids = julia_format_children_slice(kids, kids->len);
        if (!index || kids->items[index - 1].kind != JL_NewlineWs) {
            const JuliaFormatNode *first = first_format_leaf(&value);
            if (!first || is_newline_or_space(first->kind))
                return refuse_step(error, "assertion failed: unexpected whitespace before return expression");
            uint32_t old_span = 0;
            if (index) {
                JuliaFormatNode prev = kids->items[index - 1];
                if (prev.kids) {
                    const JuliaFormatNode *last = last_format_leaf(&prev);
                    if (!last || is_newline_or_space(last->kind))
                        return refuse_step(error, "assertion failed: unexpected whitespace after previous expression");
                }
                if (prev.kind == JL_Whitespace) {
                    old_span = prev.span;
                    --index;
                    array_remove(node.kids, index);
                    julia_format_buffer_seek(&ctx->io, ctx->io.position - old_span);
                }
            }
            int64_t level = ctx->indent_level;
            if (level < 0) return refuse_step(error, "ArgumentError: negative repeat");
            if (level > (UINT32_MAX - 1) / 4) return refuse_step(error, "ArgumentError: indentation is too wide");
            JuliaFormatNode newline = {.kind = JL_NewlineWs, .flags = 1, .span = (uint32_t)(1 + 4 * level)};
            array_insert(node.kids, index, newline);
            ++index;
            replace_with_padding(&ctx->io, old_span, SV_LIT("\n"), newline.span);
            accept_node(ctx, newline);
        }
        if (value.kids) {
            const JuliaFormatNode *first = first_format_leaf(&value);
            if (!first || is_newline_or_space(first->kind))
                return refuse_step(error, "assertion failed: unexpected whitespace inside return expression");
        }
        julia_format_buffer_replace(&ctx->io, 0, SV_LIT("return "));
        node.kids->items[index] = make_return(ctx, &value);
    } else if (kind == JL_for || kind == JL_while) {
        const JuliaFormatNode *last = last_format_leaf(&value);
        if (array_last(kids).kind != JL_NewlineWs || !last || last->kind != JL_end)
            return refuse_step(error, "assertion failed: expected loop end before return");
        size_t insertion = kids->len - 1;
        seek_child(ctx, kids, insertion, start);

        int64_t level = ctx->indent_level;
        if (level < 0) return refuse_step(error, "ArgumentError: negative repeat");
        if (level > (UINT32_MAX - 1) / 4) return refuse_step(error, "ArgumentError: indentation is too wide");
        JuliaFormatNode newline = {.kind = JL_NewlineWs, .flags = 1, .span = (uint32_t)(1 + 4 * level)};
        node.kids = julia_format_children_slice(kids, kids->len);
        array_insert(node.kids, insertion, newline);
        replace_with_padding(&ctx->io, 0, SV_LIT("\n"), newline.span);
        accept_node(ctx, newline);
        julia_format_buffer_replace(&ctx->io, 0, SV_LIT("return"));
        JuliaFormatNode ret = make_return(ctx, NULL);
        array_insert(node.kids, insertion + 1, ret);
    } else {
        return JULIA_FORMAT_STEP_KEEP;
    }

    refresh_span(&node);
    *replacement = node;
    return JULIA_FORMAT_STEP_REPLACE;
}

static JuliaFormatStep explicit_return(JuliaFormatContext *ctx, JuliaFormatNode node,
                                      JuliaFormatNode *replacement, Str *error) {
    if (!node.kids || (node.kind != JL_function && node.kind != JL_macro) || ctx->unsafe_macro_depth)
        return JULIA_FORMAT_STEP_KEEP;
    JuliaFormatChildren *kids = node.kids;
    size_t body = kids->len;
    while (body && kids->items[body - 1].kind != JL_block) --body;
    if (!body) return JULIA_FORMAT_STEP_KEEP;
    --body;
    size_t start = ctx->io.position;
    seek_child(ctx, kids, body, start);
    JuliaFormatNode edited;
    JuliaFormatStep step = explicit_return_block(ctx, kids->items[body], &edited, error);
    julia_format_buffer_seek(&ctx->io, start);
    if (step != JULIA_FORMAT_STEP_REPLACE) return step;
    node.kids = julia_format_children_slice(kids, kids->len);
    node.kids->items[body] = edited;
    refresh_span(&node);
    *replacement = node;
    return JULIA_FORMAT_STEP_REPLACE;
}

static bool has_newline_leaf(JuliaFormatNode node) {
    if (!node.kids) return node.kind == JL_NewlineWs;
    for (size_t i = 0; i < node.kids->len; ++i)
        if (has_newline_leaf(node.kids->items[i])) return true;
    return false;
}

static int multiline_string(JuliaFormatBuffer cursor, JuliaFormatNode node) {
    if (!node.kids) return 0;
    JuliaFormatChildren *kids = node.kids;
    bool triple = (node.kind == JL_string || node.kind == JL_cmdstring) && (node.flags & FORMAT_TRIPLE_STRING_FLAG);
    bool string = node.kind == JL_string;
    size_t start = cursor.position;
    for (size_t i = 0; i < kids->len; ++i) {
        JuliaFormatNode child = kids->items[i];
        if (triple) {
            if (i == 0 || i + 1 == kids->len) {
                JuliaKind delimiter = string ? JL_TRIPLE_QUOTE : JL_TRIPLE_BACKTICK;
                StrView spelling = string ? SV_LIT("\"\"\"") : SV_LIT("```");
                if (child.kind != delimiter || !sv_eq(julia_format_buffer_read(&cursor, child.span), spelling))
                    return -1;
            }
            if (child.kind == (string ? JL_String : JL_CmdString)) {
                StrView bytes = julia_format_buffer_read(&cursor, child.span);
                if (bytes.len != child.span) return -1;
                if (bytes.len && bytes.ptr[bytes.len - 1] == '\n') return 1;
            }
        } else {
            int result = multiline_string(cursor, child);
            if (result) return result;
        }
        julia_format_buffer_seek(&cursor, cursor.position + child.span);
    }
    if (triple && cursor.position != start + node.span) return -1;
    return 0;
}

static int julia_format_multiline_between(const JuliaFormatBuffer *buffer, const JuliaFormatChildren *kids,
                                   size_t first, size_t end) {
    for (size_t i = first; i < end; ++i)
        if (has_newline_leaf(kids->items[i])) return 1;

    JuliaFormatBuffer cursor = *buffer;
    for (size_t i = 0; i < first; ++i)
        julia_format_buffer_seek(&cursor, cursor.position + kids->items[i].span);
    for (size_t i = first; i < end; ++i) {
        JuliaFormatNode child = kids->items[i];
        int result = multiline_string(cursor, child);
        if (result) return result;
        julia_format_buffer_seek(&cursor, cursor.position + child.span);
    }
    return 0;
}

static bool list_separator(JuliaKind kind) {
    return whitespace_kind(kind) || kind == JL_COMMA || kind == JL_SEMICOLON;
}

static bool list_calls(JuliaKind kind) {
    return kind == JL_call || kind == JL_dotcall || kind == JL_macrocall;
}

static bool parameters_parent(JuliaKind kind) {
    return list_calls(kind) || kind == JL_tuple || kind == JL_curly || kind == JL_vect || kind == JL_ref ||
        kind == JL_braces;
}

static bool contains_unparenthesized_macro(JuliaFormatNode node) {
    if (node.kind == JL_macrocall && !(node.flags & FORMAT_PARENS_FLAG) && !string_macro(node)) return true;
    if (!node.kids) return false;
    for (size_t i = 0; i < node.kids->len; ++i)
        if (contains_unparenthesized_macro(node.kids->items[i])) return true;
    return false;
}

static bool list_item_bounds(JuliaFormatNode node, size_t *first, size_t *end, bool *implicit) {
    JuliaFormatChildren *kids = node.kids;
    JuliaKind open = JL_LPAREN;
    JuliaKind close = JL_RPAREN;
    if (node.kind == JL_curly || node.kind == JL_braces || node.kind == JL_bracescat) {
        open = JL_LBRACE;
        close = JL_RBRACE;
    } else if (node.kind == JL_vect || node.kind == JL_ref) {
        open = JL_LBRACKET;
        close = JL_RBRACKET;
    } else if (node.kind == JL_parameters) {
        size_t semi = find_child(kids, 0, JL_SEMICOLON);
        if (semi == kids->len) return false;
        *first = semi + 1;
        *end = kids->len;
        return true;
    }
    size_t opener = find_child(kids, 0, open);
    if (opener < kids->len) {
        *first = opener + 1;
        *end = find_child(kids, *first, close);
        return *end < kids->len;
    }

    if (node.kind != JL_tuple) return false;
    *implicit = true;
    *first = next_nontrivia(kids, 0);
    *end = kids->len;
    while (*end > *first && whitespace_kind(kids->items[*end - 1].kind)) --*end;
    if (*end - *first <= 1) {
        *end = *first;
        return true;
    }
    return find_child(kids, *first, JL_RPAREN) == kids->len;
}

typedef enum ListState { LIST_ITEM, LIST_COMMA, LIST_SPACE, LIST_CLOSE } ListState;

static ListState after_list_item(JuliaFormatChildren *kids, size_t i, size_t last, bool require_comma) {
    if (i < last || (require_comma && kids->items[last].kind != JL_parameters)) return LIST_COMMA;
    return LIST_CLOSE;
}

static JuliaFormatStep spaces_in_listlike(JuliaFormatContext *ctx, JuliaFormatNode node,
                                          JuliaFormatNode *replacement, Str *error) {
    JuliaKind kind = node.kind;
    if (!(kind == JL_tuple || kind == JL_parameters || kind == JL_curly || kind == JL_braces ||
          kind == JL_bracescat || kind == JL_vect || kind == JL_ref || kind == JL_parens ||
          ((kind == JL_call || kind == JL_dotcall) && !node.flags) ||
          ((kind == JL_macrocall || kind == JL_block) && (node.flags & FORMAT_PARENS_FLAG))))
        return JULIA_FORMAT_STEP_KEEP;
    JuliaKind parent = ctx->lineage_kinds.len ? array_last(&ctx->lineage_kinds) : UINT16_MAX;
    if (!node.kids || (kind == JL_parameters && !parameters_parent(parent)))
        return refuse_step(error, "assertion failed: invalid list node or parent");
    JuliaFormatChildren *kids = node.kids;
    size_t first, end;
    bool implicit = false;
    if (!list_item_bounds(node, &first, &end, &implicit))
        return refuse_step(error, "assertion failed: invalid list delimiters");
    if (first == end && kind != JL_parameters) return JULIA_FORMAT_STEP_KEEP;

    size_t count = 0, first_item = end, last = end;
    for (size_t i = first; i < end; ++i) {
        if (list_separator(kids->items[i].kind)) continue;
        if (!count) first_item = i;
        ++count;
        last = i;
    }

    int multiline = julia_format_multiline_between(&ctx->io, kids, first, end);
    if (multiline < 0) return refuse_step(error, "assertion failed: invalid multiline string within list");
    bool named_tuple = kind == JL_tuple && count == 1 && kids->items[first_item].kind == JL_parameters;
    bool allow_comma = multiline != 0;
    bool require_comma = false;
    bool allow_semi = false;
    if (list_calls(kind) || (count && kids->items[last].kind == JL_generator)) {
        // Call and generator syntax can keep an existing multiline trailing comma.
    } else if (implicit) {
        allow_comma = parent == JL_EQ;
        require_comma = count == 1 && allow_comma;
    } else if (kind == JL_tuple && count == 1 && parent != JL_function && !named_tuple) {
        require_comma = true;
    } else if (kind == JL_bracescat || kind == JL_parens) {
        // These forms never need a trailing comma.
    } else if (kind == JL_block) {
        allow_semi = count < 2;
    } else if (kind == JL_parameters) {
        require_comma = (node.tags & JULIA_FORMAT_TAG_TRAILING_COMMA) != 0;
        allow_comma = (node.tags & JULIA_FORMAT_TAG_TRAILING_COMMA_OPT) != 0;
    } else if (!count || !contains_unparenthesized_macro(kids->items[last])) {
        require_comma = multiline != 0;
        if (!require_comma && count)
            require_comma = find_child(kids, last + 1, JL_NewlineWs) < end;
    }

    ListState state = count ? (kind == JL_parameters ? LIST_SPACE : LIST_ITEM) : LIST_CLOSE;
    size_t start = ctx->io.position;
    seek_child(ctx, kids, first, start);
    JuliaFormatChildren *updated = NULL;
    const JuliaFormatNode space = {.kind = JL_Whitespace, .flags = 1, .span = 1};
    const JuliaFormatNode comma = {.kind = JL_COMMA, .flags = 1, .span = 1};

    for (size_t i = first; i < end; ++i) {
        JuliaFormatNode child = kids->items[i];
        bool before_comment = child_kind_at(kids, i + 1, JL_Comment);
        bool remove = false;
        if (child.kind == JL_parameters && (state == LIST_ITEM || state == LIST_COMMA)) {
            if (state == LIST_COMMA && !parameters_parent(kind))
                return refuse_step(error, "assertion failed: unexpected keyword parameters in list");
            uint32_t tags = child.tags;
            if (state == LIST_COMMA || i == last) {
                if (require_comma) child.tags |= JULIA_FORMAT_TAG_TRAILING_COMMA;
                if (allow_comma) child.tags |= JULIA_FORMAT_TAG_TRAILING_COMMA_OPT;
            }
            if (!child.kids) return refuse_step(error, "assertion failed: parameters have no children");
            bool empty = true;
            for (size_t j = 0; j < child.kids->len; ++j)
                if (!list_separator(child.kids->items[j].kind)) empty = false;
            remove = !require_comma && empty && (state == LIST_COMMA || !named_tuple);
            if (remove && (child.kids->len != 1 || !child_kind_at(child.kids, 0, JL_SEMICOLON)))
                return refuse_step(error, "assertion failed: invalid empty parameters");
            if (child.tags != tags && !updated) updated = julia_format_children_slice(kids, i);
            state = state == LIST_COMMA ? (i == last ? LIST_CLOSE : LIST_ITEM)
                                       : after_list_item(kids, i, last, require_comma);
        } else if (state == LIST_ITEM) {
            if (child.kind == JL_Whitespace) {
                remove = !before_comment;
            } else if (child.kind == JL_Comment) {
                state = LIST_SPACE;
            } else if (child.kind != JL_NewlineWs) {
                const JuliaFormatNode *leaf = first_format_leaf(&child);
                if (!leaf || whitespace_kind(leaf->kind) || i > last)
                    return refuse_step(error, "assertion failed: invalid list item");
                state = after_list_item(kids, i, last, require_comma);
            }
        } else if (state == LIST_COMMA) {
            if (child.kind == JL_COMMA || child.kind == JL_SEMICOLON) {
                if (i >= last && !require_comma) return refuse_step(error, "assertion failed: unexpected list separator");
                state = i < last ? LIST_SPACE : LIST_CLOSE;
            } else if (child.kind == JL_Whitespace && !before_comment) {
                remove = true;
            } else if (whitespace_kind(child.kind)) {
                size_t next = next_nontrivia(kids, i + 1);
                if (i > last && (next >= end || kids->items[next].kind != JL_COMMA)) {
                    if (!require_comma) return refuse_step(error, "assertion failed: unexpected trailing list trivia");
                    if (!updated) updated = julia_format_children_slice(kids, i);
                    julia_format_buffer_replace(&ctx->io, 0, SV_LIT(","));
                    array_push(updated, comma);
                    accept_node(ctx, comma);
                    state = LIST_CLOSE;
                }
            } else {
                return refuse_step(error, "assertion failed: expected list separator");
            }
        } else if (state == LIST_SPACE) {
            if (child.kind == JL_Whitespace || child.kind == JL_NewlineWs) {
                state = LIST_ITEM;
                if (child.kind == JL_Whitespace && child.span != 1 && !before_comment) {
                    if (!updated) updated = julia_format_children_slice(kids, i);
                    julia_format_buffer_replace(&ctx->io, child.span, SV_LIT(" "));
                    child = space;
                }
            } else {
                if (child.kind == JL_COMMA || child.kind == JL_SEMICOLON || i > last)
                    return refuse_step(error, "assertion failed: expected spaced list item");
                if (!updated) updated = julia_format_children_slice(kids, i);
                julia_format_buffer_replace(&ctx->io, 0, SV_LIT(" "));
                array_push(updated, space);
                accept_node(ctx, space);
                state = after_list_item(kids, i, last, require_comma);
            }
        } else if ((child.kind == JL_COMMA && !allow_comma) || (child.kind == JL_SEMICOLON && !allow_semi) ||
                   (child.kind == JL_Whitespace && !before_comment)) {
            remove = true;
        } else if ((kind == JL_block && child.kind == JL_SEMICOLON && allow_semi) ||
                   (child.kind == JL_COMMA && allow_comma)) {
            allow_semi = count == 0;
            allow_comma = false;
        } else if (!whitespace_kind(child.kind)) {
            return refuse_step(error, "assertion failed: unexpected item after list end");
        }

        if (remove) {
            if (!updated) updated = julia_format_children_slice(kids, i);
            julia_format_buffer_replace(&ctx->io, child.span, SV_LIT(""));
        } else {
            if (updated) array_push(updated, child);
            accept_node(ctx, child);
        }
    }
    if (state != LIST_CLOSE) {
        if (state != LIST_COMMA || !require_comma || last >= end || kids->items[last].kind == JL_parameters)
            return refuse_step(error, "assertion failed: unfinished list");
        if (!updated) updated = julia_format_children_slice(kids, end);
        julia_format_buffer_replace(&ctx->io, 0, SV_LIT(","));
        array_push(updated, comma);
    }
    julia_format_buffer_seek(&ctx->io, start);
    if (!updated) return JULIA_FORMAT_STEP_KEEP;
    for (size_t i = end; i < kids->len; ++i) array_push(updated, kids->items[i]);
    node.kids = updated;
    refresh_span(&node);
    *replacement = node;
    return JULIA_FORMAT_STEP_REPLACE;
}

static bool add_indent_tag(JuliaFormatNode *node, uint32_t tag) {
    if (node->tags & tag) return false;
    node->tags |= tag;
    return true;
}

static bool triple_string(JuliaFormatNode node) {
    return (node.kind == JL_string || node.kind == JL_cmdstring) && (node.flags & FORMAT_TRIPLE_STRING_FLAG);
}

static bool triple_macro(JuliaFormatNode node) {
    return string_macro(node) && triple_string(node.kids->items[1]);
}

static bool triple_expression(JuliaFormatNode node) {
    return triple_string(node) || triple_macro(node) ||
        (node.kind == JL_juxtapose && node.kids && node.kids->len && triple_macro(node.kids->items[0]));
}

static bool tag_triple_expression(JuliaFormatNode *node) {
    if (triple_string(*node)) return add_indent_tag(node, JULIA_FORMAT_TAG_LINE_CONT);
    size_t index = triple_macro(*node) ? 1 : 0;
    JuliaFormatChildren *kids = node->kids;
    JuliaFormatNode child = kids->items[index];
    if (!tag_triple_expression(&child)) return false;
    node->kids = julia_format_children_slice(kids, kids->len);
    node->kids->items[index] = child;
    return true;
}

// Update boundary leaves in shared child vectors. Only a leaf passed by
// value reports a replacement to its caller.
static bool tag_boundary_newlines(JuliaFormatNode *node, bool leading, bool trailing) {
    if (!node->kids)
        return node->kind == JL_NewlineWs && add_indent_tag(node, JULIA_FORMAT_TAG_LINE_CONT);
    JuliaFormatChildren *kids = node->kids;
    if (kids->len == 1) return false;
    if (leading) {
        for (size_t i = 0; i < kids->len; ++i) {
            JuliaFormatNode *child = &kids->items[i];
            if (child->kind == JL_Whitespace || child->kind == JL_Comment) continue;
            tag_boundary_newlines(child, leading, trailing);
            if (child->kind != JL_NewlineWs) break;
        }
    }
    if (trailing) {
        for (size_t i = kids->len; i > 0; --i) {
            JuliaFormatNode *child = &kids->items[i - 1];
            if (child->kind == JL_Whitespace || child->kind == JL_Comment) continue;
            tag_boundary_newlines(child, leading, trailing);
            if (child->kind != JL_NewlineWs) break;
        }
    }
    return false;
}

static bool tag_newlines_between(JuliaFormatNode node, size_t first, size_t last, bool indent_closing) {
    bool changed = false;
    JuliaFormatChildren *kids = node.kids;
    for (size_t i = first; i <= last; ++i) {
        JuliaFormatNode *child = &kids->items[i];
        bool before_closing = !indent_closing && i + 1 == last;
        if (before_closing && child->kind == JL_NewlineWs) continue;
        if (child->kind == JL_NewlineWs) {
            changed |= add_indent_tag(child, JULIA_FORMAT_TAG_LINE_CONT);
        } else if (triple_expression(*child) && (i != first || (node.tags & JULIA_FORMAT_TAG_LINE_CONT))) {
            changed |= tag_triple_expression(child);
        }
        changed |= tag_boundary_newlines(child, i != first, !before_closing);
    }
    return changed;
}

static bool tag_all_newlines(JuliaFormatNode *node, bool last, bool first) {
    if (!node->kids)
        return !last && !first && node->kind == JL_NewlineWs && add_indent_tag(node, JULIA_FORMAT_TAG_LINE_CONT);
    if (triple_expression(*node)) return !first && tag_triple_expression(node);
    bool changed = false;
    for (size_t i = 0; i < node->kids->len; ++i)
        changed |= tag_all_newlines(&node->kids->items[i], i + 1 == node->kids->len, first && i == 0);
    return changed;
}

static JuliaFormatStep mark_newline_tags(JuliaFormatNode node, bool changed, JuliaFormatNode *replacement) {
    if (!changed) return JULIA_FORMAT_STEP_KEEP;
    *replacement = node;
    return JULIA_FORMAT_STEP_REPLACE;
}

static JuliaFormatStep indent_assignment(JuliaFormatNode node, JuliaFormatNode *replacement, Str *error) {
    JuliaFormatChildren *kids = node.kids;
    size_t lhs = next_nontrivia(kids, 0);
    size_t eq = next_nontrivia(kids, lhs + 1);
    size_t rhs = next_nontrivia(kids, eq + 1);
    if (rhs >= kids->len || rhs + 1 != kids->len || kids->items[eq].kind != node.kind)
        return refuse_step(error, "assertion failed: invalid assignment shape");
    if (rhs == eq + 1) return JULIA_FORMAT_STEP_KEEP;
    JuliaFormatNode value = kids->items[rhs];
    if (value.kind == JL_if || value.kind == JL_try || value.kind == JL_function || value.kind == JL_let ||
        triple_expression(value)) return JULIA_FORMAT_STEP_KEEP;

    for (size_t i = eq + 1; i <= rhs; ++i) {
        JuliaFormatNode child = kids->items[i];
        if ((i == rhs || child.kind == JL_NewlineWs) && add_indent_tag(&child, JULIA_FORMAT_TAG_LINE_CONT)) {
            if (node.kids == kids) node.kids = julia_format_children_slice(kids, kids->len);
            node.kids->items[i] = child;
        }
    }
    return mark_newline_tags(node, node.kids != kids, replacement);
}

static JuliaFormatStep indent_local_global(JuliaFormatNode node, JuliaFormatNode *replacement, Str *error) {
    JuliaFormatChildren *kids = node.kids;
    size_t keyword = 0;
    while (keyword < kids->len) {
        JuliaFormatNode child = kids->items[keyword];
        if (!child.kids && (child.kind == JL_local || child.kind == JL_global)) break;
        ++keyword;
    }
    size_t name = next_nontrivia(kids, keyword + 1);
    if (name >= kids->len) return refuse_step(error, "TypeError: nothing::Int");
    const JuliaFormatNode *first = first_format_leaf(&kids->items[name]);
    if (!first || first->kind == JL_NewlineWs) return refuse_step(error, "assertion failed: invalid declaration");
    bool changed = false;
    for (size_t i = keyword + 1; i < name; ++i)
        if (kids->items[i].kind == JL_NewlineWs)
            changed |= add_indent_tag(&kids->items[i], JULIA_FORMAT_TAG_LINE_CONT);
    return mark_newline_tags(node, changed, replacement);
}

static bool block_prefix(const JuliaFormatChildren *kids, size_t start, size_t end,
                         const JuliaKind *pattern, size_t length) {
    if (length > end - start) return false;
    for (size_t i = 0; i < length; ++i)
        if (kids->items[start + i].kind != pattern[i]) return false;
    return true;
}

#define BLOCK_PREFIX(...) \
    block_prefix(kids, first, end, (const JuliaKind[]){__VA_ARGS__}, \
                 sizeof((const JuliaKind[]){__VA_ARGS__}) / sizeof(JuliaKind))

static JuliaFormatStep julia_format_indent_block(JuliaFormatContext *ctx, JuliaFormatNode node,
                                         bool allow_empty, bool do_indent,
                                         JuliaFormatNode *replacement, Str *error) {
    if (node.kind != JL_block || !node.kids || (node.flags & FORMAT_PARENS_FLAG))
        return refuse_step(error, "assertion failed: expected an unparenthesized indentation block");
    JuliaFormatChildren *kids = node.kids;
    size_t start = ctx->io.position;
    bool enclosed = kids->len > 2 && (kids->items[0].kind == JL_begin || kids->items[0].kind == JL_quote) &&
        array_last(kids).kind == JL_end;
    size_t first = enclosed ? 1 : 0;
    size_t end = kids->len - first;
    if (enclosed) accept_node(ctx, kids->items[0]);
    size_t body_start = ctx->io.position;
    if (allow_empty) {
        bool empty = true;
        for (size_t i = first; i < end && empty; ++i) {
            JuliaKind kind = kids->items[i].kind;
            if (!whitespace_kind(kind) || kind == JL_NewlineWs) empty = false;
        }
        if (empty) return JULIA_FORMAT_STEP_KEEP;
    }

    if (end == first || kids->items[end - 1].kind != JL_NewlineWs) {
        kids = julia_format_children_slice(kids, kids->len);
        for (size_t i = first; i < end; ++i) accept_node(ctx, kids->items[i]);
        if (end > first && kids->items[end - 1].kind == JL_Whitespace) {
            uint32_t span = kids->items[end - 1].span;
            julia_format_buffer_seek(&ctx->io, ctx->io.position - span);
            julia_format_buffer_replace(&ctx->io, span, SV_LIT(""));
            --end;
            array_remove(kids, end);
        }
        julia_format_buffer_replace(&ctx->io, 0, SV_LIT("\n"));
        JuliaFormatNode newline = {.kind = JL_NewlineWs, .flags = 1, .span = 1};
        if (do_indent) newline.tags = JULIA_FORMAT_TAG_PRE_DEDENT;
        array_insert(kids, end, newline);
        ++end;
        julia_format_buffer_seek(&ctx->io, body_start);
    } else if (do_indent && !(kids->items[end - 1].tags & JULIA_FORMAT_TAG_PRE_DEDENT)) {
        kids = julia_format_children_slice(kids, kids->len);
        kids->items[end - 1].tags |= JULIA_FORMAT_TAG_PRE_DEDENT;
    }

    const JuliaKind ws = JL_Whitespace, semi = JL_SEMICOLON, comment = JL_Comment, nl = JL_NewlineWs;
    bool starts_on_line = BLOCK_PREFIX(nl) || BLOCK_PREFIX(semi, nl) || BLOCK_PREFIX(ws, semi, nl) ||
        BLOCK_PREFIX(comment, nl) || BLOCK_PREFIX(ws, comment, nl) || BLOCK_PREFIX(semi, comment, nl) ||
        BLOCK_PREFIX(semi, ws, comment, nl) || BLOCK_PREFIX(ws, semi, comment, nl) ||
        BLOCK_PREFIX(ws, semi, ws, comment, nl);
    if (!starts_on_line) {
        size_t index = first;
        if (BLOCK_PREFIX(ws, semi, ws, comment)) index += 4;
        else if (BLOCK_PREFIX(semi, ws, comment) || BLOCK_PREFIX(ws, semi, comment)) index += 3;
        else if (BLOCK_PREFIX(ws, semi) || BLOCK_PREFIX(ws, comment) || BLOCK_PREFIX(semi, comment)) index += 2;
        else if (BLOCK_PREFIX(semi) || BLOCK_PREFIX(comment)) ++index;

        if (index >= end) return refuse_step(error, "BoundsError: kids[i]");
        if (kids == node.kids) kids = julia_format_children_slice(kids, kids->len);
        uint32_t whitespace = 0;
        if (kids->items[index].kind == JL_Whitespace) {
            whitespace = kids->items[index].span;
            array_remove(kids, index);
        }
        int64_t level = (int64_t)ctx->indent_level + 1;
        if (level < 0) return refuse_step(error, "ArgumentError: negative repeat");
        if (level > (UINT32_MAX - 1) / 4) return refuse_step(error, "ArgumentError: indentation is too wide");
        JuliaFormatNode newline = {.kind = JL_NewlineWs, .flags = 1, .span = (uint32_t)(1 + 4 * level)};
        for (size_t i = first; i < index; ++i) accept_node(ctx, kids->items[i]);
        replace_with_padding(&ctx->io, whitespace, SV_LIT("\n"), newline.span);
        array_insert(kids, index, newline);
    }

    julia_format_buffer_seek(&ctx->io, start);
    if (kids == node.kids) return JULIA_FORMAT_STEP_KEEP;
    node.kids = kids;
    refresh_span(&node);
    *replacement = node;
    return JULIA_FORMAT_STEP_REPLACE;
}

#undef BLOCK_PREFIX

static JuliaFormatStep indent_begin_quote(JuliaFormatContext *ctx, JuliaFormatNode node, JuliaKind opener,
                                          JuliaFormatNode *replacement, Str *error) {
    size_t start = ctx->io.position;
    JuliaFormatNode body;
    JuliaFormatStep step = julia_format_indent_block(ctx, node, true, true, &body, error);
    if (step == JULIA_FORMAT_STEP_ERROR) return step;
    if (step == JULIA_FORMAT_STEP_REPLACE) node = body;
    JuliaFormatChildren *kids = node.kids;
    if (kids->len < 2 || kids->items[0].kind != opener || kids->items[0].kids ||
        array_last(kids).kind != JL_end || array_last(kids).kids)
        return refuse_step(error, "assertion failed: invalid begin or quote delimiters");

    bool changed = add_indent_tag(&kids->items[0], JULIA_FORMAT_TAG_INDENT);
    JuliaFormatNode *before_end = &kids->items[kids->len - 2];
    if (before_end->kind == JL_NewlineWs)
        changed |= add_indent_tag(before_end, JULIA_FORMAT_TAG_PRE_DEDENT);
    changed |= add_indent_tag(&array_last(kids), JULIA_FORMAT_TAG_DEDENT);
    julia_format_buffer_seek(&ctx->io, start);
    return mark_newline_tags(node, changed, replacement);
}

static JuliaFormatStep indent_quote(JuliaFormatContext *ctx, JuliaFormatNode node,
                                    JuliaFormatNode *replacement, Str *error) {
    if (node.flags & FORMAT_PARENS_FLAG) return JULIA_FORMAT_STEP_KEEP;
    size_t block = find_child(node.kids, 0, JL_block);
    if (block == node.kids->len) return JULIA_FORMAT_STEP_KEEP;
    if (block) return refuse_step(error, "assertion failed: misplaced quote block");
    JuliaFormatStep step = indent_begin_quote(ctx, node.kids->items[0], JL_quote, &node.kids->items[0], error);
    if (step != JULIA_FORMAT_STEP_REPLACE) return step;
    refresh_span(&node);
    *replacement = node;
    return step;
}

static size_t last_child(const JuliaFormatChildren *kids, JuliaKind kind) {
    for (size_t i = kids->len; i > 0; --i)
        if (kids->items[i - 1].kind == kind) return i - 1;
    return kids->len;
}

typedef JuliaFormatStep (*IndentRule)(JuliaFormatContext *, JuliaFormatNode, bool, JuliaFormatNode *, Str *);

static JuliaFormatStep indent_body(JuliaFormatContext *ctx, JuliaFormatNode node, bool indent,
                                   JuliaFormatNode *replacement, Str *error) {
    return julia_format_indent_block(ctx, node, true, indent, replacement, error);
}

static bool indent_child(JuliaFormatContext *ctx, JuliaFormatChildren *kids, size_t index,
                         IndentRule rule, bool indent, bool *changed, Str *error) {
    if (index >= kids->len) {
        str_set(error, SV_LIT("TypeError: nothing::Int"));
        return false;
    }
    size_t start = ctx->io.position;
    seek_child(ctx, kids, index, start);
    JuliaFormatNode edited;
    JuliaFormatStep step = rule(ctx, kids->items[index], indent, &edited, error);
    julia_format_buffer_seek(&ctx->io, start);
    if (step == JULIA_FORMAT_STEP_REPLACE) {
        kids->items[index] = edited;
        *changed = true;
    }
    return step != JULIA_FORMAT_STEP_ERROR;
}

static JuliaFormatStep finish_construct(JuliaFormatNode node, bool changed, JuliaFormatNode *replacement) {
    if (changed) refresh_span(&node);
    return mark_newline_tags(node, changed, replacement);
}

static JuliaFormatStep indent_function(JuliaFormatContext *ctx, JuliaFormatNode node,
                                       JuliaFormatNode *replacement, Str *error) {
    JuliaFormatChildren *kids = node.kids;
    size_t sig = next_nontrivia(kids, 1);
    if (sig >= kids->len || kids->items[0].kids ||
        (kids->items[0].kind != JL_function && kids->items[0].kind != JL_macro))
        return refuse_step(error, "assertion failed: invalid function or macro signature");
    bool changed = add_indent_tag(&kids->items[0], JULIA_FORMAT_TAG_INDENT);
    JuliaKind kind = kids->items[sig].kind;
    size_t end_start = sig + 1;
    if (kind == JL_call || kind == JL_where || kind == JL_DOUBLE_COLON || kind == JL_tuple || kind == JL_parens) {
        if (!kids->items[sig].kids) return refuse_step(error, "assertion failed: signature has no children");
        if (!indent_child(ctx, kids, sig + 1, indent_body, true, &changed, error)) return JULIA_FORMAT_STEP_ERROR;
        ++end_start;
    }
    size_t end = find_child(kids, end_start, JL_end);
    if (end >= kids->len || kids->items[end].kids) return refuse_step(error, "assertion failed: missing function end");
    changed |= add_indent_tag(&kids->items[end], JULIA_FORMAT_TAG_DEDENT);
    return finish_construct(node, changed, replacement);
}

static JuliaFormatStep indent_let_construct(JuliaFormatContext *ctx, JuliaFormatNode node,
                                            JuliaFormatNode *replacement, Str *error) {
    JuliaFormatChildren *kids = node.kids;
    if (!child_kind_at(kids, 0, JL_let) || kids->items[0].kids || !child_kind_at(kids, 1, JL_block) ||
        !kids->items[1].kids) return refuse_step(error, "assertion failed: invalid let indentation block");
    bool changed = add_indent_tag(&kids->items[0], JULIA_FORMAT_TAG_INDENT);
    JuliaFormatNode bindings = kids->items[1];
    JuliaFormatChildren *vars = bindings.kids;
    if (!vars->len) {
        if (bindings.span) return refuse_step(error, "assertion failed: nonzero span for empty let bindings");
    } else {
        if (!child_kind_at(vars, 0, JL_Whitespace))
            return refuse_step(error, "assertion failed: expected whitespace before let bindings");
        size_t first = next_nontrivia(vars, 1);
        if (first < vars->len) {
            JuliaKind kind = vars->items[first].kind;
            if (kind != JL_Identifier && kind != JL_EQ && kind != JL_DOLLAR && kind != JL_macrocall)
                return refuse_step(error, "assertion failed: invalid first let binding");
            for (size_t i = first + 1; i < vars->len; ++i)
                if (vars->items[i].kind == JL_NewlineWs)
                    changed |= add_indent_tag(&vars->items[i], JULIA_FORMAT_TAG_LINE_CONT);
        }
    }
    size_t body = find_child(kids, 2, JL_block);
    if (!indent_child(ctx, kids, body, indent_body, true, &changed, error)) return JULIA_FORMAT_STEP_ERROR;
    size_t end = find_child(kids, body + 1, JL_end);
    if (end >= kids->len || kids->items[end].kids) return refuse_step(error, "assertion failed: missing let end");
    changed |= add_indent_tag(&kids->items[end], JULIA_FORMAT_TAG_DEDENT);
    return finish_construct(node, changed, replacement);
}

static bool clause_tags(JuliaFormatNode *node) {
    bool changed = add_indent_tag(node, JULIA_FORMAT_TAG_INDENT);
    changed |= add_indent_tag(node, JULIA_FORMAT_TAG_DEDENT);
    return changed;
}

static JuliaFormatStep indent_catch_clause(JuliaFormatContext *ctx, JuliaFormatNode node, bool indent,
                                          JuliaFormatNode *replacement, Str *error) {
    JuliaFormatChildren *kids = node.kids;
    if (!catchlike(node.kind) || !kids || !kids->len || kids->items[0].kids || !catchlike(kids->items[0].kind))
        return refuse_step(error, "assertion failed: invalid catch, else, or finally clause");
    bool changed = clause_tags(&kids->items[0]);
    size_t body = find_child(kids, 1, JL_block);
    if (!indent_child(ctx, kids, body, indent_body, indent, &changed, error)) return JULIA_FORMAT_STEP_ERROR;
    return finish_construct(node, changed, replacement);
}

static JuliaFormatStep indent_try_construct(JuliaFormatContext *ctx, JuliaFormatNode node,
                                            JuliaFormatNode *replacement, Str *error) {
    JuliaFormatChildren *kids = node.kids;
    if (!child_kind_at(kids, 0, JL_try) || kids->items[0].kids)
        return refuse_step(error, "assertion failed: invalid try keyword");
    bool changed = add_indent_tag(&kids->items[0], JULIA_FORMAT_TAG_INDENT);
    size_t body = next_nontrivia(kids, 1);
    if (!indent_child(ctx, kids, body, indent_body, true, &changed, error)) return JULIA_FORMAT_STEP_ERROR;
    size_t clause = body + 1;
    while (clause < kids->len && kids->items[clause].kind != JL_catch && kids->items[clause].kind != JL_finally)
        ++clause;
    if (!indent_child(ctx, kids, clause, indent_catch_clause, true, &changed, error)) return JULIA_FORMAT_STEP_ERROR;
    size_t else_clause = find_child(kids, clause + 1, JL_else);
    if (else_clause < kids->len) {
        if (!indent_child(ctx, kids, else_clause, indent_catch_clause, true, &changed, error))
            return JULIA_FORMAT_STEP_ERROR;
    } else {
        else_clause = clause;
    }
    JuliaKind other = kids->items[clause].kind == JL_catch ? JL_finally : JL_catch;
    size_t final_clause = find_child(kids, else_clause + 1, other);
    if (final_clause < kids->len) {
        if (!indent_child(ctx, kids, final_clause, indent_catch_clause, true, &changed, error))
            return JULIA_FORMAT_STEP_ERROR;
    } else {
        final_clause = else_clause;
    }
    size_t end = find_child(kids, final_clause + 1, JL_end);
    if (end >= kids->len || kids->items[end].kids) return refuse_step(error, "assertion failed: missing try end");
    changed |= add_indent_tag(&kids->items[end], JULIA_FORMAT_TAG_DEDENT);
    return finish_construct(node, changed, replacement);
}

static JuliaFormatStep indent_if_construct(JuliaFormatContext *ctx, JuliaFormatNode node, bool indent,
                                           JuliaFormatNode *replacement, Str *error) {
    JuliaFormatChildren *kids = node.kids;
    if (!kids || !kids->len || kids->items[0].kids ||
        (kids->items[0].kind != JL_if && kids->items[0].kind != JL_elseif))
        return refuse_step(error, "assertion failed: invalid if or elseif keyword");
    bool changed = add_indent_tag(&kids->items[0], JULIA_FORMAT_TAG_INDENT);
    if (node.kind == JL_elseif) changed |= add_indent_tag(&kids->items[0], JULIA_FORMAT_TAG_DEDENT);
    size_t condition = next_nontrivia(kids, 1);
    size_t body = next_nontrivia(kids, condition + 1);
    if (body != condition + 1) return refuse_step(error, "assertion failed: misplaced if branch");
    if (!indent_child(ctx, kids, body, indent_body, indent, &changed, error)) return JULIA_FORMAT_STEP_ERROR;
    size_t branch = find_child(kids, body + 1, JL_elseif);
    if (branch < kids->len) {
        if (!indent_child(ctx, kids, branch, indent_if_construct, indent, &changed, error))
            return JULIA_FORMAT_STEP_ERROR;
    } else {
        branch = body;
    }
    size_t otherwise = find_child(kids, branch + 1, JL_else);
    if (otherwise < kids->len) {
        if (kids->items[otherwise].kids) return refuse_step(error, "assertion failed: invalid else keyword");
        changed |= clause_tags(&kids->items[otherwise]);
        size_t else_body = next_nontrivia(kids, otherwise + 1);
        if (!indent_child(ctx, kids, else_body, indent_body, indent, &changed, error))
            return JULIA_FORMAT_STEP_ERROR;
    } else {
        otherwise = branch;
    }
    size_t end = find_child(kids, otherwise + 1, JL_end);
    bool has_end = end < kids->len;
    if (has_end == (node.kind == JL_elseif) || (has_end && kids->items[end].kids))
        return refuse_step(error, "assertion failed: invalid if end");
    if (has_end) changed |= add_indent_tag(&kids->items[end], JULIA_FORMAT_TAG_DEDENT);
    return finish_construct(node, changed, replacement);
}

static JuliaFormatStep indent_loop_struct_do(JuliaFormatContext *ctx, JuliaFormatNode node,
                                              JuliaFormatNode *replacement, Str *error) {
    JuliaFormatChildren *kids = node.kids;
    size_t keyword, body, end;
    if (node.kind == JL_do) {
        keyword = find_child(kids, 0, JL_do);
        body = find_child(kids, keyword + 1, JL_block);
        end = find_child(kids, body + 1, JL_end);
    } else if (node.kind == JL_struct) {
        keyword = next_nontrivia(kids, 0);
        if (!child_kind_at(kids, keyword, JL_struct) && !child_kind_at(kids, keyword, JL_mutable))
            return refuse_step(error, "assertion failed: invalid struct keyword");
        body = find_child(kids, keyword + 1, JL_block);
        end = last_child(kids, JL_end);
    } else {
        keyword = 0;
        while (keyword < kids->len && kids->items[keyword].kind != JL_for && kids->items[keyword].kind != JL_while)
            ++keyword;
        body = last_child(kids, JL_block);
        end = last_child(kids, JL_end);
    }
    if (keyword >= kids->len || end >= kids->len) return refuse_step(error, "TypeError: nothing::Int");
    bool changed = add_indent_tag(&kids->items[keyword], JULIA_FORMAT_TAG_INDENT);
    if (!indent_child(ctx, kids, body, indent_body, true, &changed, error)) return JULIA_FORMAT_STEP_ERROR;
    changed |= add_indent_tag(&kids->items[end], JULIA_FORMAT_TAG_DEDENT);
    return finish_construct(node, changed, replacement);
}

static JuliaFormatStep indent_module(JuliaFormatContext *ctx, JuliaFormatNode node, bool indent,
                                     JuliaFormatNode *replacement, Str *error) {
    JuliaFormatChildren *kids = node.kids;
    if (!kids || !kids->len) return refuse_step(error, "assertion failed: invalid module node");
    if (node.kind == JL_doc) {
        size_t module = find_child(kids, 0, JL_module);
        if (module >= kids->len) return refuse_step(error, "TypeError: nothing::Int");
        node.kids = julia_format_children_slice(kids, kids->len);
        bool changed = false;
        if (!indent_child(ctx, node.kids, module, indent_module, indent, &changed, error))
            return JULIA_FORMAT_STEP_ERROR;
        return finish_construct(node, changed, replacement);
    }
    if (node.kind != JL_module || kids->items[0].kids ||
        (kids->items[0].kind != JL_module && kids->items[0].kind != JL_baremodule))
        return refuse_step(error, "assertion failed: invalid module keyword");
    bool changed = indent && add_indent_tag(&kids->items[0], JULIA_FORMAT_TAG_INDENT);
    size_t name = next_nontrivia(kids, 1);
    size_t body = find_child(kids, name + 1, JL_block);
    if (body != name + 1) return refuse_step(error, "assertion failed: misplaced module body");
    if (!indent_child(ctx, kids, body, indent_body, indent, &changed, error)) return JULIA_FORMAT_STEP_ERROR;
    size_t end = find_child(kids, body + 1, JL_end);
    if (end >= kids->len || kids->items[end].kids) return refuse_step(error, "assertion failed: missing module end");
    if (indent) changed |= add_indent_tag(&kids->items[end], JULIA_FORMAT_TAG_DEDENT);
    return finish_construct(node, changed, replacement);
}

static JuliaFormatStep indent_toplevel(JuliaFormatContext *ctx, JuliaFormatNode node,
                                       JuliaFormatNode *replacement, Str *error) {
    JuliaFormatChildren *kids = node.kids;
    size_t module = 0;
    for (; module < kids->len; ++module) {
        JuliaFormatNode child = kids->items[module];
        if (child.kind == JL_module) break;
        if (child.kind == JL_doc) {
            if (!child.kids) return refuse_step(error, "assertion failed: doc node has no children");
            if (find_child(child.kids, 0, JL_module) < child.kids->len) break;
        }
    }
    if (module == kids->len) return JULIA_FORMAT_STEP_KEEP;
    bool indent = julia_format_nargs(node) > 1;
    bool changed = false;
    for (; module < kids->len; module = find_child(kids, module + 1, JL_module))
        if (!indent_child(ctx, kids, module, indent_module, indent, &changed, error))
            return JULIA_FORMAT_STEP_ERROR;
    return finish_construct(node, changed, replacement);
}

static JuliaFormatNode indentation_newline(uint32_t span, uint32_t tags) {
    return (JuliaFormatNode){.kind = JL_NewlineWs, .flags = 1, .span = span, .tags = tags};
}

static void copy_prefix_if_needed(JuliaFormatChildren **updated, const JuliaFormatChildren *kids, size_t count) {
    if (!*updated) *updated = julia_format_children_slice(kids, count);
}

static void accept_list_child(JuliaFormatContext *ctx, JuliaFormatChildren *updated, JuliaFormatNode child) {
    if (updated) array_push(updated, child);
    accept_node(ctx, child);
}

static JuliaFormatStep indent_listlike(JuliaFormatContext *ctx, JuliaFormatNode node, size_t open, size_t close,
                                       JuliaFormatNode *replacement, Str *error) {
    JuliaFormatChildren *kids = node.kids;
    if (open == close) return JULIA_FORMAT_STEP_KEEP;
    int multiline = julia_format_multiline_between(&ctx->io, kids, open + 1, close);
    if (multiline < 0) return refuse_step(error, "assertion failed: invalid multiline string within list");
    if (!multiline) return JULIA_FORMAT_STEP_KEEP;
    size_t start = ctx->io.position;
    JuliaFormatChildren *updated = NULL;

    seek_child(ctx, kids, open, start);
    JuliaFormatNode child = kids->items[open];
    if (child.kids || child.kind == JL_NewlineWs) return refuse_step(error, "assertion failed: invalid opening delimiter");
    if (add_indent_tag(&child, JULIA_FORMAT_TAG_INDENT)) updated = julia_format_children_slice(kids, open);
    accept_list_child(ctx, updated, child);

    size_t next = open + 1;
    child = kids->items[next];
    if (child.kind == JL_NewlineWs) {
        accept_list_child(ctx, updated, child);
        ++next;
    } else if ((child.kind == JL_Comment && child_kind_at(kids, next + 1, JL_NewlineWs)) ||
               (child.kind == JL_Whitespace && child_kind_at(kids, next + 1, JL_Comment) &&
                child_kind_at(kids, next + 2, JL_NewlineWs))) {
        size_t stop = next + (child.kind == JL_Comment ? 2 : 3);
        for (; next < stop; ++next) accept_list_child(ctx, updated, kids->items[next]);
    } else {
        if (child.kind == JL_Whitespace) {
            child = indentation_newline(child.span + 1, 0);
            julia_format_buffer_replace(&ctx->io, 0, SV_LIT("\n"));
            copy_prefix_if_needed(&updated, kids, open);
        } else if (child.kind == JL_parameters) {
            JuliaFormatChildren *params = child.kids;
            if (!params) return refuse_step(error, "assertion failed: parameters have no children");
            size_t semi = find_child(params, 0, JL_SEMICOLON);
            if (semi >= params->len || semi + 1 >= params->len)
                return refuse_step(error, "assertion failed: parameters have no value after semicolon");
            JuliaFormatNode after_semi = params->items[semi + 1];
            if (after_semi.kind != JL_NewlineWs) {
                size_t param_start = ctx->io.position;
                seek_child(ctx, params, semi + 1, param_start);
                julia_format_buffer_replace(&ctx->io, 0, SV_LIT("\n"));
                julia_format_buffer_seek(&ctx->io, param_start);
                child.kids = julia_format_children_slice(params, params->len);
                if (after_semi.kind == JL_Whitespace) {
                    child.kids->items[semi + 1] = indentation_newline(after_semi.span + 1, 0);
                } else {
                    JuliaFormatNode newline = indentation_newline(1, 0);
                    array_insert(child.kids, semi + 1, newline);
                }
                refresh_span(&child);
                copy_prefix_if_needed(&updated, kids, open);
            }
        } else {
            const JuliaFormatNode *first = first_format_leaf(&child);
            if (!first || first->kind == JL_Whitespace)
                return refuse_step(error, "assertion failed: unexpected whitespace at start of list");
            julia_format_buffer_replace(&ctx->io, 0, SV_LIT("\n"));
            copy_prefix_if_needed(&updated, kids, open);
            accept_list_child(ctx, updated, indentation_newline(1, 0));
        }
        accept_list_child(ctx, updated, child);
        ++next;
    }

    for (size_t i = next; i + 1 < close; ++i) accept_list_child(ctx, updated, kids->items[i]);
    if (next == close) {
        if (updated) child = array_pop(updated);
        else child = kids->items[close - 1];
        julia_format_buffer_seek(&ctx->io, ctx->io.position - child.span);
    } else {
        child = kids->items[close - 1];
    }
    if (child.kind == JL_NewlineWs) {
        if (add_indent_tag(&child, JULIA_FORMAT_TAG_PRE_DEDENT))
            copy_prefix_if_needed(&updated, kids, close - 1);
        accept_list_child(ctx, updated, child);
    } else {
        const JuliaFormatNode *last = last_format_leaf(&child);
        if (!last || last->kind == JL_NewlineWs)
            return refuse_step(error, "assertion failed: unexpected newline before closing delimiter");
        if (child.kind == JL_Whitespace) {
            child = indentation_newline(child.span + 1, JULIA_FORMAT_TAG_PRE_DEDENT);
            julia_format_buffer_replace(&ctx->io, 0, SV_LIT("\n"));
            copy_prefix_if_needed(&updated, kids, open);
            accept_list_child(ctx, updated, child);
        } else {
            if (last->kind == JL_Whitespace)
                return refuse_step(error, "assertion failed: unexpected whitespace before closing delimiter");
            copy_prefix_if_needed(&updated, kids, open);
            accept_list_child(ctx, updated, child);
            julia_format_buffer_replace(&ctx->io, 0, SV_LIT("\n"));
            accept_list_child(ctx, updated, indentation_newline(1, JULIA_FORMAT_TAG_PRE_DEDENT));
        }
    }

    child = kids->items[close];
    if (child.kids || close + 1 != kids->len)
        return refuse_step(error, "assertion failed: invalid closing delimiter");
    if (add_indent_tag(&child, JULIA_FORMAT_TAG_DEDENT)) copy_prefix_if_needed(&updated, kids, close);
    accept_list_child(ctx, updated, child);
    julia_format_buffer_seek(&ctx->io, start);
    if (!updated) return JULIA_FORMAT_STEP_KEEP;
    node.kids = updated;
    return finish_construct(node, true, replacement);
}

static JuliaFormatStep indent_delimited(JuliaFormatContext *ctx, JuliaFormatNode node, bool *handled,
                                        JuliaFormatNode *replacement, Str *error) {
    JuliaKind kind = node.kind;
    JuliaKind opener, closer;
    if (((kind == JL_call || kind == JL_dotcall) && !node.flags) ||
        ((kind == JL_macrocall || kind == JL_block) && (node.flags & FORMAT_PARENS_FLAG)) ||
        kind == JL_parens || (kind == JL_tuple && find_child(node.kids, 0, JL_LPAREN) < node.kids->len)) {
        opener = JL_LPAREN;
        closer = JL_RPAREN;
    } else if (kind == JL_curly || kind == JL_braces || kind == JL_bracescat) {
        opener = JL_LBRACE;
        closer = JL_RBRACE;
    } else if (kind == JL_vect || kind == JL_vcat || kind == JL_typed_vcat || kind == JL_ncat ||
               kind == JL_ref || kind == JL_comprehension || kind == JL_typed_comprehension) {
        opener = JL_LBRACKET;
        closer = JL_RBRACKET;
    } else {
        *handled = false;
        return JULIA_FORMAT_STEP_KEEP;
    }
    *handled = true;
    JuliaFormatChildren *kids = node.kids;
    size_t open = find_child(kids, 0, opener);
    size_t close = find_child(kids, open + 1, closer);
    if (close >= kids->len) return refuse_step(error, "TypeError: nothing::Int");
    if (kind == JL_tuple && (open || close + 1 != kids->len))
        return refuse_step(error, "assertion failed: misplaced tuple delimiters");
    return indent_listlike(ctx, node, open, close, replacement, error);
}

static JuliaFormatStep indent_continuations(JuliaFormatContext *ctx, JuliaFormatNode node,
                                           JuliaFormatNode *replacement, Str *error) {
    if (!node.kids) return JULIA_FORMAT_STEP_KEEP;
    JuliaKind kind = node.kind;
    switch (kind) {
    case JL_function: case JL_macro: return indent_function(ctx, node, replacement, error);
    case JL_let: return indent_let_construct(ctx, node, replacement, error);
    case JL_if: return indent_if_construct(ctx, node, true, replacement, error);
    case JL_try: return indent_try_construct(ctx, node, replacement, error);
    case JL_for: case JL_while: case JL_struct: case JL_do:
        return indent_loop_struct_do(ctx, node, replacement, error);
    case JL_toplevel: return indent_toplevel(ctx, node, replacement, error);
    case JL_module: {
        bool nested = false;
        for (size_t i = 0; i < ctx->lineage_kinds.len; ++i)
            if (ctx->lineage_kinds.items[i] == JL_module) nested = true;
        return indent_module(ctx, node, nested, replacement, error);
    }
    default: break;
    }
    if (begin_block(node)) return indent_begin_quote(ctx, node, JL_begin, replacement, error);
    if (kind == JL_quote) return indent_quote(ctx, node, replacement, error);
    bool handled;
    JuliaFormatStep step = indent_delimited(ctx, node, &handled, replacement, error);
    if (handled) return step;
    if (infix_call(node) || kind == JL_BAR_BAR || kind == JL_AMPER_AMPER) {
        JuliaFormatChildren *kids = node.kids;
        size_t first = next_nontrivia(kids, 0);
        if (first == kids->len) return refuse_step(error, "TypeError: nothing::Int");
        size_t last = kids->len - 1;
        while (whitespace_kind(kids->items[last].kind)) --last;
        bool changed = tag_newlines_between(node, first, last, true);
        return mark_newline_tags(node, changed, replacement);
    }

    bool declaration = kind == JL_local || kind == JL_global;
    int list = declaration ? julia_format_global_local_list(node) : 0;
    if (list < 0) return refuse_step(error, "TypeError: nothing::Int");
    bool implicit_tuple = kind == JL_tuple && find_child(node.kids, 0, JL_LPAREN) == node.kids->len;
    if (list || implicit_tuple || kind == JL_import || kind == JL_using || kind == JL_export || kind == JL_public ||
        kind == JL_QUESTION || kind == JL_cartesian_iterator || kind == JL_generator || kind == JL_comparison) {
        bool changed = tag_all_newlines(&node, false, true);
        return mark_newline_tags(node, changed, replacement);
    }
    if (declaration) return indent_local_global(node, replacement, error);

    if (assignment_kind(kind)) {
        if (!ctx->lineage_kinds.len) return refuse_step(error, "BoundsError: lineage_kinds[end]");
        JuliaKind parent = array_last(&ctx->lineage_kinds);
        if (parent != JL_for && parent != JL_generator && parent != JL_cartesian_iterator && parent != JL_filter)
            return indent_assignment(node, replacement, error);
        return JULIA_FORMAT_STEP_KEEP;
    }
    return JULIA_FORMAT_STEP_KEEP;
}

static JuliaFormatStep format_node(JuliaFormatContext *ctx, const JuliaFormatRewrite *passes,
                                   JuliaFormatNode node, JuliaFormatNode *replacement, Str *error);

static JuliaFormatStep format_children(JuliaFormatContext *ctx, const JuliaFormatRewrite *passes,
                                       JuliaFormatNode node, JuliaFormatNode *replacement, Str *error) {
    JuliaKind next_sibling = ctx->next_sibling;
    ctx->next_sibling = UINT16_MAX;
    array_push(&ctx->lineage_kinds, node.kind);
    bool unsafe = false;
    if (node.kind == JL_macrocall && !classify_macro(ctx, node, &unsafe, error))
        return JULIA_FORMAT_STEP_ERROR;
    ctx->unsafe_macro_depth += unsafe;

    JuliaFormatChildren *kids = node.kids;
    JuliaFormatChildren *updated = kids;
    int64_t format_on_index = INT64_MIN;
    for (size_t i = 0; i < kids->len; ++i) {
        JuliaFormatNode child = kids->items[i];
        ctx->next_sibling = i + 1 < kids->len ? kids->items[i + 1].kind : UINT16_MAX;
        int64_t index = (int64_t)i + 1;
        if (ctx->format_on && index > format_on_index) {
            int64_t toggle = check_directive(ctx, kids, i);
            if (toggle) {
                ctx->format_on = false;
                format_on_index = toggle;
            }
        } else if (!ctx->format_on && format_on_index != INT64_MIN && index > format_on_index - 2) {
            ctx->format_on = true;
        }

        for (int iteration = 0;; ++iteration) {
            size_t position = ctx->io.position;
            JuliaFormatNode edited;
            JuliaFormatStep step = format_node(ctx, passes, child, &edited, error);
            if (step == JULIA_FORMAT_STEP_ERROR) return step;
            if (step == JULIA_FORMAT_STEP_KEEP) {
                if (ctx->io.position != position + child.span)
                    return refuse_step(error, "assertion failed: formatter child span differs from consumed bytes");
                break;
            }
            if (updated == kids) updated = julia_format_children_slice(kids, i);
            julia_format_buffer_seek(&ctx->io, position);
            child = edited;
            if (iteration == 999) return refuse_step(error, "infinite loop?");
        }
        if (updated != kids) array_push(updated, child);
    }

    ctx->next_sibling = next_sibling;
    --ctx->lineage_kinds.len;
    ctx->unsafe_macro_depth -= unsafe;
    if (updated == kids) return JULIA_FORMAT_STEP_KEEP;
    node.kids = updated;
    refresh_span(&node);
    *replacement = node;
    return JULIA_FORMAT_STEP_REPLACE;
}

static JuliaFormatStep format_node(JuliaFormatContext *ctx, const JuliaFormatRewrite *passes,
                                   JuliaFormatNode node, JuliaFormatNode *replacement, Str *error) {
    if (!ctx->format_on) {
        accept_node(ctx, node);
        return JULIA_FORMAT_STEP_KEEP;
    }
    if (node.tags & JULIA_FORMAT_TAG_INDENT) ++ctx->indent_level;
    if (node.tags & JULIA_FORMAT_TAG_DEDENT) --ctx->indent_level;

    for (const JuliaFormatRewrite *pass = passes; *pass; ++pass) {
        JuliaFormatStep step = (*pass)(ctx, node, replacement, error);
        if (step != JULIA_FORMAT_STEP_KEEP) return step;
    }
    if (node.kids) return format_children(ctx, passes, node, replacement, error);
    accept_node(ctx, node);
    return JULIA_FORMAT_STEP_KEEP;
}

static bool format_drive(JuliaFormatContext *ctx, StrView source,
                        const JuliaGreenTree *tree, Str *output, Str *error) {
    const JuliaFormatRewrite passes[] = {
        replace_tabs_with_four_spaces,
        no_leading_and_single_trailing_newline,
        max_three_consecutive_newlines,
        indent_continuations,
        remove_trailing_semicolon,
        trim_trailing_whitespace,
        format_hex_literals,
        format_float_literals,
        spaces_around_operators,
        spaces_around_assignments,
        spaces_around_anonymous_function,
        spaces_around_ternary,
        spaces_around_keywords,
        spaces_in_import_using,
        spaces_in_export_public,
        spaces_in_let,
        spaces_around_comments,
        no_spaces_around_colon_etc,
        parens_around_op_calls_in_colon,
        for_loop_use_in,
        explicit_return,
        braces_around_where_rhs,
        indent_multiline_strings,
        four_space_indent,
        spaces_in_listlike,
        NULL,
    };
    JuliaFormatNode root = julia_format_tree_from_green(&ctx->tree, tree);
    if (!julia_format_normalize_tree(root, error)) return false;
    str_set(&ctx->io.text, sv_sub(source, 0, root.span));
    ctx->format_on = true;
    ctx->next_sibling = UINT16_MAX;

    for (int iteration = 0;; ++iteration) {
        JuliaFormatNode edited;
        JuliaFormatStep step = format_node(ctx, passes, root, &edited, error);
        if (step == JULIA_FORMAT_STEP_ERROR) return false;
        if (step == JULIA_FORMAT_STEP_KEEP) break;
        if (iteration == 100) {
            str_set(error, SV_LIT("root node modified more than 100 times?"));
            return false;
        }
        julia_format_buffer_seek(&ctx->io, 0);
        root = edited;
    }

    if (ctx->io.position != root.span) {
        str_set(error, SV_LIT("assertion failed: formatter root span differs from consumed bytes"));
        return false;
    }
    str_truncate(&ctx->io.text, root.span);
    Str previous = *output;
    *output = ctx->io.text;
    ctx->io.text = previous;
    return true;
}

static bool julia_format_run_passes(StrView source, const JuliaGreenTree *tree, Str *output, Str *error) {
    JuliaFormatContext ctx = {0};
    bool ok = format_drive(&ctx, source, tree, output, error);
    julia_format_tree_free(&ctx.tree);
    str_free(&ctx.io.text);
    array_free(&ctx.lineage_kinds);
    return ok;
}

typedef struct FormatToken {
    JuliaKind kind;
    StrView text;
} FormatToken;

static bool next_token(const JuliaGreenTree *tree, StrView source, size_t *index, FormatToken *out) {
    while (*index < tree->len) {
        const JuliaGreenNode *node = &tree->items[(*index)++];
        if (!node->leaf) continue;
        JuliaKind kind = node->kind;
        StrView text = sv_sub(source, node->offset, node->span);
        switch (kind) {
        case JL_Whitespace: case JL_NewlineWs: case JL_COMMA: case JL_SEMICOLON:
        case JL_LPAREN: case JL_RPAREN: case JL_LBRACE: case JL_RBRACE: case JL_return:
            continue;
        case JL_Comment:
            text = trim_comment(text);
            break;
        case JL_in: case JL_MEMBER_OF: case JL_EQ:
            kind = JL_EQ;
            text.len = 0;
            break;
        case JL_Float: case JL_Float32: case JL_HexInt:
            text.len = 0;
            break;
        default:
            break;
        }
        *out = (FormatToken){kind, text};
        return true;
    }
    return false;
}

static bool same_tokens(const JuliaGreenTree *a, StrView before, const JuliaGreenTree *b, StrView after) {
    size_t i = 0, j = 0;
    FormatToken left, right;
    while (next_token(a, before, &i, &left)) {
        if (!next_token(b, after, &j, &right) || left.kind != right.kind || !sv_eq(left.text, right.text))
            return false;
    }
    return !next_token(b, after, &j, &right);
}

static const JuliaDiagnostic *runic_error(const JuliaDiagnostics *diagnostics) {
    for (size_t i = 0; i < diagnostics->len; ++i) {
        const JuliaDiagnostic *diag = &diagnostics->items[i];
        // The Julia 1.12 parser reports this additional diagnostic over the same tree.
        if (diag->level == JULIA_DIAG_ERROR && !sv_starts_with(str_view(&diag->message), SV_LIT("Ambiguous signature")))
            return diag;
    }
    return NULL;
}

static int line_of(StrView source, int64_t byte) {
    int line = 1;
    for (size_t i = 0; i < source.len && byte > 1; ++i, --byte)
        if (source.ptr[i] == '\n') ++line;
    return line;
}

void julia_format(StrView source, const JuliaFormatOptions *options, JuliaFormatResult *result) {
    (void)options;  // Runic has no width or indentation options.
    *result = (JuliaFormatResult){0};
    JuliaParseResult input;
    julia_parse(source, &input);
    const JuliaDiagnostic *error = runic_error(&input.diagnostics);
    if (error) {
        str_append_cstr(&result->error, "parse error: ");
        str_append(&result->error, str_view(&error->message));
        result->error_line = line_of(source, error->first_byte);
    } else if (julia_format_run_passes(source, &input.tree, &result->text, &result->error)) {
        JuliaParseResult formatted;
        StrView after = str_view(&result->text);
        julia_parse(after, &formatted);
        if (runic_error(&formatted.diagnostics))
            str_set(&result->error, SV_LIT("re-parsing the formatted output failed"));
        else if (!same_tokens(&input.tree, source, &formatted.tree, after))
            str_set(&result->error, SV_LIT("self-check: the formatted tokens differ from the input's"));
        else
            result->ok = true;
        julia_parse_result_free(&formatted);
    }
    if (!result->ok) str_set(&result->text, source);
    julia_parse_result_free(&input);
}

void julia_format_free(JuliaFormatResult *result) {
    str_free(&result->text);
    str_free(&result->error);
    result->ok = false;
    result->error_line = 0;
}
