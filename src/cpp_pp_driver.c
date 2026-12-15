#include "cpp_pp_driver.h"

typedef struct Driver {
    CppPpDriver *out;
    const CppPpExpandToken *raw;
    size_t line_count;
    bool collect_errors;
    CppPpGroups groups;
    CppPpExpansion expansion;
    CppPpExpandTokens kept;
    ARRAY(CppPpMacroEvent) events;
} Driver;

static void deactivate(Driver *driver, const CppPpGroup *group, size_t until) {
    if (group->active || group->group_line < -1) return;
    if (until > driver->line_count) until = driver->line_count;
    for (size_t i = (size_t)((int64_t)group->group_line + 1); i < until; i++) driver->out->line_active[i] = false;
}

static Str *diagnostic(Driver *driver, const CppPpDirective *d, const char *code) {
    array_push(&driver->out->errors, ((CppLexError){.start = d->start, .end = d->end, .code = code}));
    return &driver->out->errors.items[driver->out->errors.len - 1].message;
}

static void named_diagnostic(Driver *driver, const CppPpDirective *d, const char *code,
                             const char *prefix, const char *suffix) {
    if (!driver->collect_errors) return;
    Str *message = diagnostic(driver, d, code);
    str_append_cstr(message, prefix);
    str_append(message, d->name);
    str_append_cstr(message, suffix);
}

static bool condition(Driver *driver, const CppPpDirective *d, bool evaluate, bool *certain) {
    if (d->kind == CPP_PP_IF || d->kind == CPP_PP_ELIF) {
        return cpp_pp_directive_condition(&driver->expansion, driver->raw + d->body_start, d->next - d->body_start,
                                          cpp_pp_macro_defined, evaluate, certain);
    }
    if (d->kind == CPP_PP_ELSE) return evaluate;
    const bool defined = cpp_pp_macro_defined(&driver->out->macros, d->name);
    if (!defined) *certain = false;
    return evaluate && (d->kind == CPP_PP_IFDEF || d->kind == CPP_PP_ELIFDEF ? defined : !defined);
}

static int define_macro(Driver *driver, const CppPpDirective *d) {
    return cpp_pp_macro_define(&driver->out->macros, (CppPpMacro){
        .view = {.name = d->name, .params = d->params.items, .param_count = d->params.len,
                 .body = driver->raw + d->body_start, .body_count = d->next - d->body_start,
                 .function_like = d->function_like, .variadic = d->variadic},
        .pos = d->start, .line = d->start.line,
    });
}

static void apply_event(void *context, size_t index) {
    Driver *driver = context;
    const CppPpDirective *d = &driver->out->directives.items[index];
    if (d->kind == CPP_PP_UNDEF) cpp_pp_macro_undef(&driver->out->macros, d->name);
    else define_macro(driver, d);
}

static void emit_tokens(void *context, const CppPpExpandToken *tokens, size_t count) {
    Driver *driver = context;
    for (size_t i = 0; i < count; i++) {
        CppPpExpandToken token = tokens[i];
        if (token.from_macro) {
            token.lex.text.ptr = token.lex.text.len
                ? arena_strndup(&driver->out->spellings, token.lex.text.ptr, token.lex.text.len) : NULL;
        }
        array_push(&driver->out->tokens, token);
    }
}

static void source_diagnostic(Driver *driver, const CppPpDirective *d) {
    if (!driver->collect_errors || !d->active || !d->certain) return;
    const bool error = d->kind == CPP_PP_ERROR;
    Str *message = diagnostic(driver, d, error ? "pp-error" : "pp-warning");
    for (size_t i = d->body_start; i < d->next; i++) {
        const CppLexToken *token = &driver->raw[i].lex;
        if (message->len && token->space_before) str_append_cstr(message, " ");
        str_append(message, token->text);
    }
    if (error && message->len > 2 && str_cstr(message)[0] == '"' && str_cstr(message)[message->len - 1] == '"') {
        str_erase(message, message->len - 1, 1);
        str_erase(message, 0, 1);
    }
    if (!message->len) str_append_cstr(message, error ? "#error" : "#warning");
}

static void process_directive(Driver *driver, CppPpDirective *d) {
    CppPpGroups *groups = &driver->groups;
    const size_t index = driver->out->directives.len;
    d->depth = (int)groups->len;
    d->active = cpp_pp_groups_active(groups);
    d->certain = cpp_pp_groups_certain(groups);
    switch (d->kind) {
        case CPP_PP_IF:
        case CPP_PP_IFDEF:
        case CPP_PP_IFNDEF: {
            bool certain = true;
            const bool value = condition(driver, d, true, &certain);
            const CppPpGroup *group = cpp_pp_group_open(groups, index, d->start.line, value, certain);
            d->active = group->active;
            d->certain = group->certain;
            break;
        }
        case CPP_PP_ELIF:
        case CPP_PP_ELIFDEF:
        case CPP_PP_ELIFNDEF:
        case CPP_PP_ELSE:
        case CPP_PP_ENDIF: {
            if (!groups->len) {
                named_diagnostic(driver, d, "pp-stray-conditional", "#", " without a matching #if");
                break;
            }
            CppPpGroup *group = &groups->items[groups->len - 1];
            deactivate(driver, group, (size_t)d->start.line);
            if (d->kind == CPP_PP_ENDIF) {
                driver->out->directives.items[group->if_index].end_directive_line = d->start.line;
                groups->len--;
            } else {
                bool certain = group->certain;
                const bool value = condition(driver, d, !group->taken, &certain);
                cpp_pp_group_advance(group, d->start.line, value, certain);
                d->active = group->active;
                d->certain = group->certain;
            }
            break;
        }
        case CPP_PP_DEFINE:
        case CPP_PP_UNDEF: {
            if (!d->active || !d->name.len) break;
            if (d->kind == CPP_PP_DEFINE) {
                const int old_line = define_macro(driver, d);
                if (driver->collect_errors && old_line >= 0) {
                    Str *message = diagnostic(driver, d, "pp-macro-redefined");
                    str_append_cstr(message, "Macro '");
                    str_append(message, d->name);
                    str_appendf(message, "' is redefined with a different body (first defined on line %d)", old_line + 1);
                }
            } else {
                cpp_pp_macro_undef(&driver->out->macros, d->name);
            }
            array_push(&driver->events, ((CppPpMacroEvent){driver->kept.len, index}));
            break;
        }
        case CPP_PP_ERROR:
        case CPP_PP_WARNING:
            source_diagnostic(driver, d);
            break;
        case CPP_PP_UNKNOWN:
            if (d->active) named_diagnostic(driver, d, "pp-unknown-directive", "Unknown preprocessor directive '#", "'");
            break;
        default:
            break;
    }
}

static void run(CppPpDriver *out, const CppPpExpandToken *raw, size_t count, size_t line_count,
                const StrView *defines, size_t define_count, bool collect_errors) {
    *out = (CppPpDriver){0};
    arena_init(&out->spellings);
    cpp_pp_macros_init(&out->macros);
    cpp_pp_macros_reset(&out->macros, defines, define_count);
    out->line_active = xmalloc(xmul(line_count, sizeof *out->line_active));
    for (size_t i = 0; i < line_count; i++) out->line_active[i] = true;
    Driver driver = {.out = out, .raw = raw, .line_count = line_count, .collect_errors = collect_errors,
                     .expansion = cpp_pp_expansion_init(cpp_pp_macro_lookup, &out->macros)};
    for (size_t i = 0; i < count && raw[i].lex.kind != CPP_LEX_END;) {
        const CppLexToken *token = &raw[i].lex;
        if (token->directive_line >= 0 && token->bol && sv_eq_cstr(token->text, "#")) {
            CppPpDirective directive;
            cpp_pp_read_directive(&directive, raw, count, i);
            process_directive(&driver, &directive);
            array_push(&out->directives, directive);
            i = directive.next;
        } else {
            if (cpp_pp_groups_active(&driver.groups)) array_push(&driver.kept, raw[i]);
            i++;
        }
    }
    for (size_t i = 0; i < driver.groups.len; i++) {
        const CppPpGroup *group = &driver.groups.items[i];
        named_diagnostic(&driver, &out->directives.items[group->if_index], "pp-unterminated-conditional",
                         "#", " is never closed by an #endif");
        deactivate(&driver, group, line_count);
    }

    cpp_pp_macros_reset(&out->macros, defines, define_count);
    cpp_pp_replay(&driver.expansion, &driver.kept, driver.events.items, driver.events.len, &driver,
                  apply_event, emit_tokens);
    out->truncated = driver.groups.len || driver.expansion.truncated;
    CppPpExpandToken end = {.lex = {.kind = CPP_LEX_END, .directive_line = -1}};
    if (count) {
        end.lex.start = raw[count - 1].lex.start;
        end.lex.end = raw[count - 1].lex.end;
    }
    array_push(&out->tokens, end);
    array_free(&driver.groups);
    array_free(&driver.kept);
    array_free(&driver.events);
    cpp_pp_expansion_clear(&driver.expansion);
}

void cpp_pp_run_lexed(CppPpDriver *out, const CppLexResult *lex, size_t line_count,
                      const StrView *defines, size_t define_count, bool collect_errors) {
    const size_t count = lex->tokens.len;
    CppPpExpandToken *raw = xmalloc(xmul(count, sizeof *raw));
    for (size_t i = 0; i < count; i++) raw[i] = (CppPpExpandToken){.lex = lex->tokens.items[i]};
    run(out, raw, count, line_count, defines, define_count, collect_errors);
    free(raw);
}

void cpp_pp_driver_free(CppPpDriver *out) {
    for (size_t i = 0; i < out->directives.len; i++) cpp_pp_directive_free(&out->directives.items[i]);
    for (size_t i = 0; i < out->errors.len; i++) str_free(&out->errors.items[i].message);
    array_free(&out->directives);
    array_free(&out->errors);
    array_free(&out->tokens);
    arena_free(&out->spellings);
    cpp_pp_macros_free(&out->macros);
    free(out->line_active);
}
