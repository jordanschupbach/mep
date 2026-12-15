#include "c_lsp_cursor.h"

#include <limits.h>

CLspCursorWord c_lsp_cursor_word(StrView line, int col, bool include_following) {
    if (col < 0) return (CLspCursorWord){0};
    int end = (size_t)col > line.len ? (int)line.len : col;
    int start = end;
    while (start > 0 && c_ast_ident_char((unsigned char)line.ptr[start - 1])) --start;
    if (include_following) {
        while (end < INT_MAX && (size_t)end < line.len && c_ast_ident_char((unsigned char)line.ptr[end])) ++end;
    }
    return (CLspCursorWord){start, end};
}

CLspCursorRegions c_lsp_cursor_regions(const CAstFrontend *frontend) {
    CLspCursorRegions regions = {0};
    for (size_t i = 0; i < frontend->comments.len; ++i)
        array_push(&regions, ((CLspCursorRegion){frontend->comments.items[i].span, true}));
    for (size_t i = 0; i < frontend->tokens.len; ++i) {
        const CAstLexToken *token = &frontend->tokens.items[i].token;
        if (token->kind == C_AST_STRING || token->kind == C_AST_CHAR)
            array_push(&regions, ((CLspCursorRegion){token->span, false}));
    }
    return regions;
}

bool c_lsp_cursor_in_region(const CLspCursorRegions *regions, CPos position) {
    for (size_t i = 0; i < regions->len; ++i) {
        const CLspCursorRegion *region = &regions->items[i];
        if (!c_ast_position_less(region->span.start, position)) continue;
        if (region->includes_end ? !c_ast_position_less(region->span.end, position)
                                 : c_ast_position_less(position, region->span.end)) return true;
    }
    return false;
}

void c_lsp_cursor_regions_free(CLspCursorRegions *regions) {
    array_free(regions);
}

typedef enum StepKind { STEP_NAME, STEP_MEMBER, STEP_INDEX, STEP_CALL } StepKind;
typedef struct Step {
    StepKind kind;
    StrView name;
} Step;

static int skip_space(StrView text, int at) {
    while (at >= 0 && (text.ptr[at] == ' ' || text.ptr[at] == '\t')) --at;
    return at;
}

static int member_operator_length(StrView text, int at) {
    if (at >= 1 && text.ptr[at] == '>' && text.ptr[at - 1] == '-') return 2;
    if (at >= 0 && text.ptr[at] == '.' && (at == 0 || text.ptr[at - 1] != '.')) return 1;
    return 0;
}

bool c_lsp_cursor_after_member(StrView text, int word_start) {
    return word_start > 0 && (size_t)word_start <= text.len &&
           member_operator_length(text, skip_space(text, word_start - 1)) != 0;
}

static int read_steps(StrView text, int at, Step *steps, int capacity) {
    int count = 0;
    while (count < capacity && (at = skip_space(text, at)) >= 0) {
        char c = text.ptr[at];
        if (c == ']' || c == ')') {
            char open = c == ']' ? '[' : '(';
            int depth = 0;
            for (; at >= 0; --at) {
                char current = text.ptr[at];
                if (current == c) ++depth;
                if (current == open && --depth == 0) break;
            }
            --at;
            steps[count++] = (Step){.kind = c == ']' ? STEP_INDEX : STEP_CALL};
            continue;
        }
        if (!c_ast_ident_char((unsigned char)c)) break;
        int end = at + 1;
        while (at >= 0 && c_ast_ident_char((unsigned char)text.ptr[at])) --at;
        StrView name = sv_sub(text, (size_t)(at + 1), (size_t)(end - (at + 1)));
        at = skip_space(text, at);
        int width = member_operator_length(text, at);
        steps[count++] = (Step){width ? STEP_MEMBER : STEP_NAME, name};
        if (!width) break;
        at -= width;
    }
    return count;
}

const CNode *c_lsp_member_record(const CLspTypes *types, const CLspScopes *scopes, const CLspBindings *bindings,
                                StrView text, int word_start, CType *resolved_type) {
    if (word_start <= 0 || (size_t)word_start > text.len) return NULL;
    int at = skip_space(text, word_start - 1);
    int width = member_operator_length(text, at);
    if (!width) return NULL;
    Step steps[32];
    int count = read_steps(text, at - width, steps, 32);
    if (!count || steps[count - 1].kind != STEP_NAME) return NULL;
    size_t index = c_lsp_scope_lookup(scopes, steps[--count].name);
    if (index == SIZE_MAX || !bindings->items[index].type) return NULL;

    // The source nodes own the strings. Only the shallow type flags change as the chain is walked.
    CType type = *bindings->items[index].type;
    while (count) {
        Step step = steps[--count];
        switch (step.kind) {
            case STEP_MEMBER: {
                const CNode *field = c_lsp_find_field(c_lsp_find_record(types, &type), step.name);
                if (!field) return NULL;
                type = field->type;
                break;
            }
            case STEP_INDEX:
                if (type.fields.array_dims > 0) --type.fields.array_dims;
                else if (type.fields.pointers > 0) --type.fields.pointers;
                break;
            case STEP_CALL:
                type.fields.is_function = false;
                break;
            case STEP_NAME:
                return NULL;
        }
    }
    const CNode *record = c_lsp_find_record(types, &type);
    if (record && resolved_type) c_lsp_resolve_typedef(types, &type, resolved_type);
    return record;
}
