#include "c_ast_frontend.h"

#include "c_ast_number.h"

static void token(void *context, CAstLexToken value) {
    CAstFrontend *out = context;
    array_push(&out->tokens, ((CAstFrontendToken){value, value.directive < 0}));
}

static void comment(void *context, CAstLexSpan span, StrView text, bool block, bool own_line) {
    CAstFrontend *out = context;
    array_push(&out->comments, ((CAstFrontendComment){span, text, block, own_line}));
}

static void error(void *context, CAstLexSpan span, const char *code, StrView message) {
    CAstFrontend *out = context;
    array_push(&out->errors, ((CAstFrontendError){span, code, str_from(message)}));
}

static int directive(void *context, CAstLexSpan span, StrView text) {
    CAstFrontend *out = context;
    const CAstDirective parsed = c_ast_directive_parse(text, span.start.col);
    array_push(&out->directives, ((CAstFrontendDirective){span, parsed, true, false, -1, -1}));
    return (int)(out->directives.len - 1);
}

static void preprocess(CAstFrontend *out, size_t line_count) {
    ARRAY(CAstPpToken) tokens = ARRAY_INIT;
    ARRAY(CAstPpDirective) directives = ARRAY_INIT;
    array_reserve(&tokens, out->tokens.len);
    array_reserve(&directives, out->directives.len);
    for (size_t i = 0; i < out->tokens.len; i++) {
        const CAstFrontendToken *stored = &out->tokens.items[i];
        const CAstLexToken *t = &stored->token;
        array_push(&tokens, ((CAstPpToken){
            t->span.start.line, t->directive, c_ast_bracket_delta(t->kind, t->text), stored->active,
        }));
    }
    for (size_t i = 0; i < out->directives.len; i++) {
        const CAstFrontendDirective *stored = &out->directives.items[i];
        const CAstDirective *d = &stored->parsed;
        array_push(&directives, ((CAstPpDirective){
            d->kind, stored->span.start, d->keyword, d->name, d->text, d->body,
            d->function_like, stored->active, stored->taken, stored->group_start, stored->matching_end,
        }));
    }
    c_ast_select_arms(tokens.items, tokens.len, directives.items, directives.len, error, out);

    array_resize(&out->bracket_depth, line_count + 1);
    c_ast_bracket_depth(tokens.items, tokens.len, out->bracket_depth.items, out->bracket_depth.len);
    for (size_t i = 0; i < directives.len; i++) {
        const CAstPpDirective *d = &directives.items[i];
        CAstFrontendDirective *stored = &out->directives.items[i];
        stored->active = d->active;
        stored->taken = d->taken;
        stored->group_start = d->group_start;
        stored->matching_end = d->matching_end;
        c_ast_check_directive(d, stored->parsed.header, error, out);
    }
    for (size_t i = 0; i < tokens.len; i++) {
        CAstFrontendToken *stored = &out->tokens.items[i];
        stored->active = tokens.items[i].active;
        if (stored->active && stored->token.kind == C_AST_NUMBER) {
            Str reason = c_ast_number_error(stored->token.text);
            if (reason.len) {
                array_push(&out->errors, ((CAstFrontendError){stored->token.span, "invalid-number", reason}));
            }
        }
    }
    array_free(&directives);
    array_free(&tokens);
}

void c_ast_frontend_read(CAstFrontend *out, const StrView *lines, size_t line_count) {
    *out = (CAstFrontend){0};
    out->source = c_ast_source_splice(lines, line_count);
    const CAstLexCallbacks callbacks = {out, token, comment, error, directive};
    c_ast_lex(&out->source, &callbacks);
    preprocess(out, line_count);
}

void c_ast_frontend_free(CAstFrontend *out) {
    for (size_t i = 0; i < out->errors.len; i++) str_free(&out->errors.items[i].message);
    for (size_t i = 0; i < out->directives.len; i++) c_ast_directive_free(&out->directives.items[i].parsed);
    array_free(&out->errors);
    array_free(&out->directives);
    array_free(&out->comments);
    array_free(&out->tokens);
    array_free(&out->bracket_depth);
    c_ast_source_free(&out->source);
}
