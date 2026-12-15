#include "csharp_parser_cursor.h"

#include <stddef.h>

int cs_parser_save(CsParserCursor* cursor) {
    if (cursor->checkpoint_count == 0) cursor->checkpoint_start = cs_parser_position(cursor);
    return ++cursor->checkpoint_count;
}

void cs_parser_release(CsParserCursor* cursor) {
    if (--cursor->checkpoint_count == 0) cursor->checkpoint_start = -1;
}

int cs_parser_lookahead(CsParserCursor* cursor, int distance, void (*append)(void*), void* context) {
    while (cursor->offset + distance >= cursor->count) append(context);
    return cursor->offset + distance;
}

void cs_parser_restore(CsParserCursor* cursor, int position, void (*append)(void*), void* context) {
    const int offset = position - cursor->first;
    if (offset >= cursor->count) cs_parser_lookahead(cursor, offset - cursor->offset, append, context);
    cursor->offset = position - cursor->first;
}

enum {
#define CS_ERROR(name, number, severity, message) name = number,
#include "csharp_errors.inc"
#undef CS_ERROR
};

unsigned cs_parser_expected_error(CsSyntaxKind expected, CsSyntaxKind actual) {
    switch (expected) {
        case CS_SYNTAX_KIND_IdentifierToken:
            return cs_fact_is_reserved_keyword(actual) ? ERR_IdentifierExpectedKW : ERR_IdentifierExpected;
        case CS_SYNTAX_KIND_SemicolonToken: return ERR_SemicolonExpected;
        case CS_SYNTAX_KIND_CloseParenToken: return ERR_CloseParenExpected;
        case CS_SYNTAX_KIND_OpenBraceToken: return ERR_LbraceExpected;
        case CS_SYNTAX_KIND_CloseBraceToken: return ERR_RbraceExpected;
        default: return ERR_SyntaxError;
    }
}

bool cs_parser_making_progress(const CsParserCursor* cursor, int* last_position) {
    const int position = cs_parser_position(cursor);
    if (position <= *last_position) return false;
    *last_position = position;
    return true;
}

CsParserSpan cs_parser_missing_span(int missing_leading, int missing_width, int missing_trailing,
                                    bool previous_ends_line, int previous_width, int next_leading, int next_width) {
    if (previous_ends_line) return (CsParserSpan){-missing_leading - previous_width, 0};
    return (CsParserSpan){missing_width + missing_trailing + next_leading, next_width};
}

CsParserSpan cs_parser_skipped_span(const CsParserDiagnosticOps* ops, void* context) {
    int offset = 0;
    const void* node;
    while ((node = ops->next(context)) != NULL) {
        const CsParserDiagnosticNode child = ops->read(node);
        if (!child.token) continue;
        if (!child.skipped) {
            offset += child.full_width;
            continue;
        }

        const void* lists[] = {child.leading, child.trailing};
        for (size_t list = 0; list < sizeof(lists) / sizeof(lists[0]); ++list) {
            const int count = ops->trivia_count(lists[list]);
            for (int index = 0; index < count; ++index) {
                const CsParserDiagnosticNode trivia = ops->read(ops->trivia_at(lists[list], index));
                if (trivia.skipped) return (CsParserSpan){offset, trivia.width};
                offset += trivia.full_width;
            }
        }
        break;
    }
    return (CsParserSpan){0, 0};
}

CsParserSpan cs_parser_last_span(int node_width, int node_trailing, bool has_token, int token_full_width,
                                 int token_leading, int token_width) {
    const int end = node_width + node_trailing;
    if (!has_token) return (CsParserSpan){end, 0};
    return (CsParserSpan){end - token_full_width + token_leading, token_width};
}

static void* replace_first(const CsParserReplaceOps* ops, void* node, void* token, int delta, bool* found) {
    if (!node || *found) return node;
    if (ops->token(node)) {
        *found = true;
        return token;
    }

    void* result = node;
    const int count = ops->count(node);
    for (int i = 0; i < count && !*found; ++i) {
        void* child = ops->slot(node, i);
        if (!child) continue;
        void* replaced = replace_first(ops, child, token, delta, found);
        if (replaced != child) result = ops->replace_slot(result, i, replaced);
    }
    return ops->shift_diagnostics(result, delta);
}

void* cs_parser_replace_first(const CsParserReplaceOps* ops, void* node, void* token, int delta) {
    bool found = false;
    return replace_first(ops, node, token, delta, &found);
}

static void* replace_last(const CsParserReplaceOps* ops, void* node, void* token, int* remaining, bool* found) {
    if (!node || *found) return node;
    if (--*remaining != 0) return node;
    if (ops->token(node)) {
        *found = true;
        return token;
    }

    const int count = ops->count(node);
    for (int i = 0; i < count; ++i) {
        const void* child = ops->slot(node, i);
        if (child) *remaining += ops->list(child) ? ops->count(child) : 1;
    }

    void* result = node;
    for (int i = 0; i < count; ++i) {
        void* child = ops->slot(node, i);
        if (!child) continue;
        void* replaced;
        if (ops->list(child)) {
            replaced = child;
            const int items = ops->count(child);
            for (int j = 0; j < items; ++j) {
                void* item = ops->slot(child, j);
                void* replacement = replace_last(ops, item, token, remaining, found);
                if (replacement != item) replaced = ops->replace_slot(replaced, j, replacement);
            }
        } else {
            replaced = replace_last(ops, child, token, remaining, found);
        }
        if (replaced != child) result = ops->replace_slot(result, i, replaced);
    }
    return result;
}

void* cs_parser_replace_last(const CsParserReplaceOps* ops, void* node, void* token) {
    int remaining = 1;
    bool found = false;
    return replace_last(ops, node, token, &remaining, &found);
}

void* cs_parser_add_skipped(const CsParserSkippedOps* ops, void* context, void* target,
                            int skipped_width, bool trailing) {
    const CsParserSkippedNode original = ops->read(target);
    int offset;
    if (trailing) {
        offset = original.width + original.trailing_width;
        ops->add_trivia(context, original.trailing);
    } else {
        offset = -original.leading_width - skipped_width;
    }

    const void* diagnostic = NULL;
    int diagnostic_offset = 0;
    const void* node;
    while ((node = ops->next(context)) != NULL) {
        const CsParserSkippedNode data = ops->read(node);
        if (data.token) {
            ops->add_trivia(context, data.leading);
            if (data.width > 0) {
                ops->add_token(context, node);
            } else if (data.diagnostic) {
                diagnostic = data.diagnostic;
                diagnostic_offset = offset + data.leading_width + data.diagnostic_offset;
            }
            ops->add_trivia(context, data.trailing);
            offset += data.full_width;
        } else if (!diagnostic && data.diagnostic) {
            diagnostic = data.diagnostic;
            diagnostic_offset = offset + data.leading_width + data.diagnostic_offset;
        }
    }

    return ops->finish(context, target, trailing, diagnostic, diagnostic_offset);
}

void* cs_parser_eat(const CsParserEatOps* ops, void* context, CsSyntaxKind expected,
                    CsParserEatPolicy policy, bool contextual) {
    void* token = ops->current(context);
    const CsSyntaxKind actual = ops->kind(token, contextual);
    if (actual == expected) {
        ops->advance(context);
        return contextual ? ops->keyword(token) : token;
    }
    if (policy == CS_PARSER_EAT_TRY) return NULL;
    if (policy == CS_PARSER_EAT_INCORRECT) {
        void* result = ops->wrong(context, token, expected);
        ops->advance(context);
        return result;
    }

    void* missing = ops->missing(context, expected, actual, policy);
    if (policy != CS_PARSER_EAT_AS_KIND) return missing;
    token = ops->current(context);
    ops->advance(context);
    return ops->skip(context, missing, token);
}

void cs_parser_buffer_token(CsParserCursor* cursor, bool blended, const CsParserBufferOps* ops, void* context) {
    const int index = cursor->count;
    if (blended) ops->blended(context, index, index - 1);
    else ops->plain(context, index);
    ++cursor->count;
}

bool cs_parser_stack_limit(int recursion_depth) {
    return recursion_depth > 4000;
}
