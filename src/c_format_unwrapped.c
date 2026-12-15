#include "c_format_unwrapped.h"

static void free_line(CFmtUnwrappedLine *line);

static void free_lines(CFmtUnwrappedLines *lines)
{
    for (size_t i = 0; i < lines->len; ++i) free_line(&lines->items[i]);
    array_free(lines);
}

static void free_line(CFmtUnwrappedLine *line)
{
    for (size_t i = 0; i < line->tokens.len; ++i) free_lines(&line->tokens.items[i].children);
    array_free(&line->tokens);
}

void cfmt_unwrapped_free(CFmtUnwrappedBuilder *builder)
{
    free_line(&builder->root);
    free_lines(&builder->lines);
    free_lines(&builder->directives);
    *builder = (CFmtUnwrappedBuilder){0};
}

void cfmt_unwrapped_reset(CFmtUnwrappedBuilder *builder)
{
    cfmt_unwrapped_free(builder);
    builder->line = &builder->root;
    builder->destination = &builder->lines;
}

bool cfmt_unwrapped_push(CFmtUnwrappedBuilder *builder, void *token)
{
    array_push(&builder->line->tokens, ((CFmtUnwrappedNode){.token = token}));
    bool after_directive = builder->after_directive;
    builder->after_directive = false;
    return after_directive;
}

bool cfmt_unwrapped_flush(CFmtUnwrappedBuilder *builder)
{
    CFmtUnwrappedLine *line = builder->line;
    if (!line->tokens.len) return false;
    array_push(builder->destination, *line);
    line->tokens.items = NULL;
    line->tokens.len = 0;
    line->tokens.cap = 0;
    line->is_continuation = false;
    if (builder->destination == &builder->lines && builder->directives.len) {
        for (size_t i = 0; i < builder->directives.len; ++i)
            array_push(&builder->lines, builder->directives.items[i]);
        array_clear(&builder->directives);
    }
    return true;
}

void cfmt_unwrapped_enter(CFmtUnwrappedBuilder *builder, CFmtUnwrappedScope *scope, bool directive)
{
    CFmtUnwrappedLine *parent = builder->line;
    *scope = (CFmtUnwrappedScope){
        .line = {.level = parent->level, .pp_level = parent->pp_level, .in_pp_directive = parent->in_pp_directive,
                 .in_macro_body = parent->in_macro_body, .unbraced_body_level = parent->unbraced_body_level},
        .parent = parent,
        .previous_destination = builder->destination,
    };
    if (directive) builder->destination = &builder->directives;
    else if (parent->tokens.len) builder->destination = &array_last(&parent->tokens).children;
    builder->line = &scope->line;
}

bool cfmt_unwrapped_leave(CFmtUnwrappedBuilder *builder, CFmtUnwrappedScope *scope)
{
    bool flushed = cfmt_unwrapped_flush(builder);
    free_line(&scope->line);
    builder->line = scope->parent;
    if (builder->destination == &builder->directives) builder->after_directive = true;
    builder->destination = scope->previous_destination;
    return flushed;
}
