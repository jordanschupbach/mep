#include "c_format_annotated_line.h"

#include "base/mem.h"

CFmtAnnotatedLineFields *cfmt_annotated_line_create(const CFmtUnwrappedLine *source) {
    CFmtAnnotatedLineFields *line = xmalloc(sizeof *line);
    *line = (CFmtAnnotatedLineFields){
        .Type = CFMT_LINE_OTHER, .Level = source->level, .PPLevel = source->pp_level,
        .MatchingOpeningBlockLineIndex = SIZE_MAX, .MatchingClosingBlockLineIndex = SIZE_MAX,
        .InPPDirective = source->in_pp_directive, .InPragmaDirective = source->in_pragma_directive,
        .InMacroBody = source->in_macro_body, .MustBeDeclaration = source->must_be_declaration,
        .IsContinuation = source->is_continuation,
    };
    CFmtTokenFields *previous = NULL;
    for (size_t i = 0; i < source->tokens.len; ++i) {
        const CFmtUnwrappedNode *node = &source->tokens.items[i];
        CFmtTokenFields *token = node->token;
        token->Previous = line->Last;
        if (previous) previous->Next = token;
        else line->First = token;
        line->Last = token;
        previous = token;
        array_clear(&token->Children);
        for (size_t child = 0; child < node->children.len; ++child) {
            CFmtAnnotatedLineFields *linked = cfmt_annotated_line_create(&node->children.items[child]);
            array_push(&line->Children, linked);
            array_push(&token->Children, linked);
        }
    }
    if (previous) previous->Next = NULL;
    return line;
}

static void free_line(CFmtAnnotatedLineFields *line) {
    cfmt_layout_lines_free(&line->Children);
    for (CFmtTokenFields *token = line->First; token; token = token->Next) {
        array_clear(&token->Children);
        cfmt_token_role_clear(token);
    }
    free(line);
}

void cfmt_layout_lines_free(CFmtLayoutLines *lines) {
    for (size_t i = 0; i < lines->len; ++i) free_line(lines->items[i]);
    array_free(lines);
}
