#include "csharp_interpolation_grammar.h"

#include "csharp_lexer_cursor.h"
#include "csharp_syntax_constructors.h"
#include "csharp_syntax_metadata.h"

#include <limits.h>

#include <string.h>

#define K(name) CS_SYNTAX_KIND_##name

CsGreenNode* cs_interpolation_parse(void* parser, const CsUsingParserOps* tokens, const CsInterpolationOps* ops,
                                    void* context, CsSyntaxArena* arena, CsGreenNode* opening, CsInterpolationText text) {
    CsGreenNode* expression = tokens->expression(parser);
    CsGreenNode* alignment = NULL;
    if (tokens->peek(parser, 0)->kind == K(CommaToken)) {
        CsGreenNode* comma = tokens->eat(parser, K(CommaToken));
        CsGreenNode* value = ops->consume_unexpected(parser, tokens->expression(parser));
        alignment = cs_factory_make_InterpolationAlignmentClause(comma, value);
    } else {
        expression = ops->consume_unexpected(parser, expression);
    }

    CsGreenNode* leading = tokens->peek(parser, 0)->leading;
    CsGreenNode* format = NULL;
    if (text.has_format) {
        CsGreenNode* colon = cs_green_text_token(arena, K(ColonToken), text.colon, text.colon, leading, NULL);
        format = cs_factory_make_InterpolationFormatClause(colon, ops->format(context, text.format));
        leading = NULL;
    }

    CsGreenNode* closing = text.closing.size
        ? cs_green_text_token(arena, K(CloseBraceToken), text.closing, text.closing, leading, NULL)
        : cs_green_missing_token(arena, K(CloseBraceToken), leading, NULL);
    return cs_factory_make_Interpolation(opening, expression, alignment, format, closing);
}

static CsGreenText interpolation_slice(CsGreenText source, size_t start, size_t end) {
    return (CsGreenText){source.data + start, end - start};
}

CsGreenNode* cs_interpolation_assemble(CsSyntaxArena* arena, CsSyntaxBuilder* contents, const CsGreenNode* original,
                                       CsInterpolationKind kind, CsGreenText source, CsInterpolationRange opening,
                                       CsInterpolationRange closing, size_t holes, const CsInterpolationAssemblyOps* ops,
                                       void* context) {
    const CsSyntaxKind starts[] = {K(InterpolatedStringStartToken), K(InterpolatedVerbatimStringStartToken),
        K(InterpolatedSingleLineRawStringStartToken), K(InterpolatedMultiLineRawStringStartToken)};
    const CsGreenText open = interpolation_slice(source, opening.begin, opening.end);
    CsGreenNode* start = cs_green_text_token(arena, starts[kind], open, open, original->leading, NULL);

    size_t position = opening.end;
    for (size_t i = 0; i < holes; ++i) {
        const CsInterpolationRange range = ops->hole_range(context, i);
        CsGreenText before = interpolation_slice(source, position, range.begin);
        if (!cs_green_builder_add(contents, ops->content(context, before, i == 0, false)) ||
            !cs_green_builder_add(contents, ops->hole(context, i))) return NULL;
        position = range.end;
    }
    CsGreenText after = interpolation_slice(source, position, closing.begin);
    if (!cs_green_builder_add(contents, ops->content(context, after, holes == 0, true))) return NULL;

    CsGreenNode* list;
    if (!cs_green_builder_list(arena, contents, &list)) return NULL;
    const CsSyntaxKind end_kind = kind == CS_INTERPOLATION_RAW || kind == CS_INTERPOLATION_MULTILINE_RAW
        ? K(InterpolatedRawStringEndToken) : K(InterpolatedStringEndToken);
    const CsGreenText close = interpolation_slice(source, closing.begin, closing.end);
    CsGreenNode* end = close.size
        ? cs_green_text_token(arena, end_kind, close, close, NULL, original->trailing)
        : cs_green_missing_token(arena, end_kind, NULL, original->trailing);
    return cs_factory_make_InterpolatedStringExpression(start, list, end);
}

static size_t skip_whitespace(CsGreenText text, size_t position) {
    while (position < text.size && cs_fact_is_whitespace(text.data[position])) ++position;
    return position;
}

CsGreenText cs_interpolation_indentation(CsGreenText closing) {
    if (!closing.size) return closing;
    const size_t start = (size_t)cs_lexer_newline_width(closing.data[0], closing.size > 1 ? closing.data[1] : 0);
    return interpolation_slice(closing, start, skip_whitespace(closing, start));
}

static size_t line_end(CsGreenText text, size_t position) {
    while (position < text.size && !cs_fact_is_new_line(text.data[position])) ++position;
    if (position < text.size) {
        const char16_t next = position + 1 < text.size ? text.data[position + 1] : 0;
        position += (size_t)cs_lexer_newline_width(text.data[position], next);
    }
    return position;
}

static bool starts_with(CsGreenText text, CsGreenText prefix) {
    return text.size >= prefix.size && (!prefix.size || !memcmp(text.data, prefix.data, prefix.size * sizeof(char16_t)));
}

bool cs_interpolation_dedent(CsSyntaxArena* arena, CsGreenText text, CsGreenText indentation, bool first, bool last,
                              CsGreenText* value, CsInterpolationIndentError* error) {
    *value = text;
    *error = (CsInterpolationIndentError){0};
    if (!text.size || !indentation.size) return true;

    if (text.size > SIZE_MAX / sizeof(char16_t)) return false;
    char16_t* result = cs_syntax_arena_alloc(arena, text.size * sizeof(char16_t), _Alignof(char16_t));
    if (!result) return false;
    size_t position = first ? 0 : line_end(text, 0);
    size_t length = position;
    if (position) memcpy(result, text.data, position * sizeof(char16_t));
    while (position < text.size) {
        const size_t start = position;
        const size_t whitespace_end = skip_whitespace(text, start);
        const CsGreenText whitespace = interpolation_slice(text, start, whitespace_end);
        if (!starts_with(whitespace, indentation)) {
            const bool blank = whitespace_end == text.size ? last : cs_fact_is_new_line(text.data[whitespace_end]);
            if (!blank || !starts_with(indentation, whitespace)) {
                error->invalid = true;
                error->offset = start;
                error->width = whitespace.size;
                for (size_t i = 0; i < whitespace.size && i < indentation.size; ++i) {
                    if (whitespace.data[i] == indentation.data[i]) continue;
                    error->different_whitespace = true;
                    error->actual = whitespace.data[i];
                    error->expected = indentation.data[i];
                    break;
                }
                return true;
            }
        }

        const size_t begin = start + (whitespace.size < indentation.size ? whitespace.size : indentation.size);
        position = line_end(text, begin);
        const size_t count = position - begin;
        if (count) memcpy(result + length, text.data + begin, count * sizeof(char16_t));
        length += count;
    }
    *value = (CsGreenText){result, length};
    return true;
}

static const CsGreenNode* interpolation_field(const CsGreenNode* node, unsigned field) {
    const int slot = cs_factory_field_slot(node->kind, field);
    return slot >= 0 && slot < node->slot_count ? node->slots[slot] : NULL;
}

static void move_diagnostics(CsGreenDiagnostic* output, const CsGreenNode* node, int offset) {
    for (int i = 0; i < node->diag_count; ++i) {
        output[i] = node->diags[i];
        output[i].offset += offset;
    }
}

CsGreenNode* cs_interpolation_raw_literal(CsSyntaxArena* arena, const CsGreenNode* original,
                                          const CsGreenNode* parsed, unsigned contents_field, unsigned start_field,
                                          unsigned text_field) {
    const CsGreenNode* text = interpolation_field(parsed, contents_field);
    if (text->type == CS_GREEN_LIST) text = text->slots[0];
    const int whole_count = parsed->diag_count;
    if (text->diag_count > INT_MAX - whole_count) return NULL;
    const int count = whole_count + text->diag_count;

    CsGreenText value;
    CsGreenDiagnostic* diagnostics = NULL;
    if (count) {
        size_t start = 0;
        while (start < original->text.size && original->text.data[start] == u'"') ++start;
        value = interpolation_slice(original->text, start, original->text.size);

        if ((size_t)count > SIZE_MAX / sizeof(*diagnostics)) return NULL;
        diagnostics = cs_syntax_arena_alloc(arena, (size_t)count * sizeof(*diagnostics), _Alignof(CsGreenDiagnostic));
        if (!diagnostics) return NULL;
        const CsGreenNode* open = interpolation_field(parsed, start_field);
        const int width = open->full_width - cs_green_trivia_width(open, false) - cs_green_trivia_width(open, true);
        move_diagnostics(diagnostics, parsed, 0);
        move_diagnostics(diagnostics + whole_count, text, width);
    } else {
        value = interpolation_field(text, text_field)->value_text;
    }

    CsGreenNode* token = cs_green_value_token(arena, original->kind, original->text, value, NULL,
                                              original->leading, original->trailing);
    if (!token) return NULL;
    if (count) token = cs_green_with_diagnostics(arena, token, diagnostics, count, NULL, sizeof(*diagnostics), _Alignof(CsGreenDiagnostic));
    if (!token) return NULL;
    return cs_factory_make_LiteralExpression(cs_fact_get_literal_expression(original->kind), token);
}

CsGreenNode* cs_interpolation_text_token(CsSyntaxArena* arena, CsGreenText text, CsInterpolationKind kind,
                                          void* context, CsGreenNode* (*lex)(void*, CsGreenText)) {
    if (kind == CS_INTERPOLATION_RAW || kind == CS_INTERPOLATION_MULTILINE_RAW)
        return cs_green_value_token(arena, K(InterpolatedStringTextToken), text, text, NULL, NULL, NULL);

    const size_t prefix = kind == CS_INTERPOLATION_VERBATIM ? 2 : 1;
    if (text.size > SIZE_MAX / sizeof(char16_t) - prefix - 1) return NULL;
    const size_t length = prefix + text.size + 1;
    char16_t* quoted = cs_syntax_arena_alloc(arena, length * sizeof(*quoted), _Alignof(char16_t));
    if (!quoted) return NULL;
    if (prefix == 2) quoted[0] = u'@';
    quoted[prefix - 1] = u'"';
    if (text.size) memcpy(quoted + prefix, text.data, text.size * sizeof(*quoted));
    quoted[length - 1] = u'"';

    CsGreenNode* decoded = lex(context, (CsGreenText){quoted, length});
    CsGreenNode* token = cs_green_value_token(arena, K(InterpolatedStringTextToken), text, decoded->value_text,
                                              NULL, NULL, NULL);
    if (!token || !decoded->diag_count) return token;

    const size_t count = (size_t)decoded->diag_count;
    if (count > SIZE_MAX / sizeof(CsGreenDiagnostic)) return NULL;
    CsGreenDiagnostic* diagnostics = cs_syntax_arena_alloc(arena, count * sizeof(*diagnostics), _Alignof(CsGreenDiagnostic));
    if (!diagnostics) return NULL;
    move_diagnostics(diagnostics, decoded, -(int)prefix);
    return cs_green_with_diagnostics(arena, token, diagnostics, decoded->diag_count, NULL, sizeof(*diagnostics), _Alignof(CsGreenDiagnostic));
}

#undef K
