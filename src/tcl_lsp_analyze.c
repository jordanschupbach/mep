#include "tcl_lsp_analyze.h"
#include "tcl_lsp_vocab_lookup.h"

typedef struct {
    TclLspWord word;
    Str value;
} TclLspAnalyzedWord;

enum { SYMBOL_NAMESPACE = 3, SYMBOL_CLASS = 5, SYMBOL_METHOD = 6, SYMBOL_FUNCTION = 12, SYMBOL_VARIABLE = 13 };

static const char unbraced[] =
    "expression with substitutions is not braced: Tcl substitutes it twice and cannot compile it (write {...})";

void tcl_lsp_analyze_fold(TclLspAnalysis *a, int start, int end) {
    TclLspTextRange range;
    tcl_lsp_text_range(a->line_starts, a->line_count, start, end, &range);
    if (range.end_line > range.line) array_push(a->folds, ((TclLspSpan){start, end}));
}

static void analyze_command(TclLspAnalysis *a, const TclParseCommand *cmd, int scope, int depth);

void tcl_lsp_analyze_script(TclLspAnalysis *a, int start, int end, bool nested,
                            int scope, int depth, const char *kind) {
    TclParseScript script = {0};
    if (!tcl_lsp_walk_script(a->source, start, end, nested, depth, kind, a->report, &script)) return;
    for (size_t i = 0; i < script.commands.len; ++i)
        analyze_command(a, &script.commands.items[i], scope, depth);
    if (script.message)
        tcl_lsp_lint_syntax(a->lint, a->source, script.error_pos, sv_from_cstr(script.message));
    tcl_parse_script_free(&script);
}

typedef struct {
    TclLspAnalysis *analysis;
    int scope, depth;
} Substitutions;

static void variable(void *opaque, int start, int end) {
    Substitutions *sub = opaque;
    TclLspAnalysis *a = sub->analysis;
    const StrView name = sv_sub(a->source, (size_t)start, (size_t)(end - start));
    tcl_lsp_var_read(a->variables, sub->scope, name, start, end);
}

static void command(void *opaque, int start, int end) {
    Substitutions *sub = opaque;
    tcl_lsp_analyze_script(sub->analysis, start, end, true, sub->scope, sub->depth + 1, "cmd");
}

static void substitutions(TclLspAnalysis *a, const TclParseToken *tokens, size_t count,
                           size_t from, size_t to, int scope, int depth) {
    Substitutions sub = {a, scope, depth};
    tcl_lsp_walk_substitutions(tokens, count, from, to, &sub, variable, command);
}

void tcl_lsp_analyze_substitutions(TclLspAnalysis *a, const TclParseToken *tokens, size_t count,
                                   size_t word, int scope, int depth) {
    if (word >= count) return;
    substitutions(a, tokens, count, word + 1, word + 1 + (size_t)tokens[word].num_components, scope, depth);
}

static void expression(TclLspAnalysis *a, int start, int end, int scope, int depth) {
    TclParseExpr expr = {0};
    if (!tcl_lsp_walk_expr(a->source, start, end, depth, a->report, &expr)) return;
    if (expr.failed) {
        tcl_lsp_lint_syntax(a->lint, a->source, expr.error_pos, str_view(&expr.message));
    } else {
        substitutions(a, expr.tokens.items, expr.tokens.len, 0, expr.tokens.len, scope, depth + 1);
        for (size_t i = 0; i < expr.functions.len; ++i) {
            const TclParseName name = expr.functions.items[i];
            array_push(a->functions, ((TclLspSpan){name.start, name.start + name.size}));
        }
    }
    tcl_parse_expr_free(&expr);
}

void tcl_lsp_analyze_script_arg(TclLspAnalysis *a, const TclParseToken *tokens, size_t count,
                               const TclLspWord *word, int scope, int depth) {
    if (word->braced) {
        tcl_lsp_analyze_script(a, word->content_start, word->content_end, false, scope, depth + 1, "script");
        tcl_lsp_analyze_fold(a, word->start, word->end);
    } else {
        tcl_lsp_analyze_substitutions(a, tokens, count, word->token, scope, depth);
    }
}

void tcl_lsp_analyze_expr_arg(TclLspAnalysis *a, const TclParseToken *tokens, size_t count,
                             const TclLspWord *word, int scope, int depth) {
    if (word->braced) {
        expression(a, word->content_start, word->content_end, scope, depth + 1);
        return;
    }
    tcl_lsp_analyze_substitutions(a, tokens, count, word->token, scope, depth);
    if (word->literal) {
        expression(a, word->content_start, word->content_end, scope, depth + 1);
        return;
    }
    const TclParseToken *token = &tokens[word->token];
    const bool single = token->num_components == 1 || (token->num_components >= 1 && !word->quoted &&
                        tcl_lsp_walk_single_substitution(tokens, count, word->token));
    if (!single)
        tcl_lsp_lint_add(a->lint, word->start, word->end, TCL_LSP_DIAG_WARNING, SV_LIT("unbraced-expr"),
                         sv_from_cstr(unbraced), false);
}

void tcl_lsp_analyze_run(TclLspAnalysis *a) {
    a->symbol_parent = -1;
    a->class_record = -1;
    const int end = (int)a->source.len;
    const int root = tcl_lsp_scopes_namespace(a->scopes, SV_LIT("::"));
    tcl_lsp_scopes_region(a->scopes, 0, end, root);
    if (sv_find(a->source, SV_LIT("dicttool"), 0) != SV_NPOS || sv_find(a->source, SV_LIT("clay"), 0) != SV_NPOS)
        tcl_lsp_lint_extend(a->lint, SV_LIT("dict"));
    if (sv_find(a->source, SV_LIT("itcl"), 0) != SV_NPOS || sv_find(a->source, SV_LIT("Itcl"), 0) != SV_NPOS)
        tcl_lsp_lint_extend(a->lint, SV_LIT("info"));
    tcl_lsp_analyze_script(a, 0, end, false, root, 0, "script");
    tcl_lsp_var_index_complete(a->variables);
    tcl_lsp_lint_finish_variables(a->lint, a->variables, a->scopes, a->source);
    tcl_lsp_lint_finish(a->lint);
    if (!a->report) tcl_lsp_records_index_procs(a->records, a->procs);
    strlist_free(&a->class_variables);
}

static void word_subs(TclLspAnalysis *a, const TclParseCommand *cmd, const TclLspWord *word,
                      int scope, int depth) {
    tcl_lsp_analyze_substitutions(a, cmd->tokens.items, cmd->tokens.len, word->token, scope, depth);
}

static int content_start(const TclLspWord *word) {
    return word->braced || word->quoted ? word->content_start : word->start;
}

static void define_word(TclLspAnalysis *a, int scope, const TclLspAnalyzedWord *w, bool read, bool plain) {
    if (!w->word.literal) {
        tcl_lsp_scopes_dynamic(a->scopes, scope);
        return;
    }
    tcl_lsp_var_write(a->variables, scope, str_view(&w->value), content_start(&w->word), read, plain);
}

static void list_defs(TclLspAnalysis *a, int scope, const TclLspWord *word) {
    if (!word->literal) {
        tcl_lsp_scopes_dynamic(a->scopes, scope);
        return;
    }
    TclParseListElements list = ARRAY_INIT;
    Str error = STR_INIT, value = STR_INIT;
    int pos = 0;
    const bool ok = tcl_parse_split_list(a->source, word->content_start, word->content_end, &list, &error, &pos);
    if (ok) {
        for (size_t i = 0; i < list.len; ++i) {
            const TclParseListElement *item = &list.items[i];
            str_clear(&value);
            tcl_parse_element_value(a->source, item, &value);
            tcl_lsp_var_write(a->variables, scope, str_view(&value), item->start, false, false);
        }
    }
    str_free(&value);
    str_free(&error);
    array_free(&list);
}

static void symbol(TclLspAnalysis *a, const TclParseCommand *cmd, const TclLspAnalyzedWord *w, int kind) {
    tcl_lsp_records_symbol(a->records, str_view(&w->value), (StrView){0}, kind,
                           (TclLspSpan){cmd->command_start, cmd->command_start + cmd->command_size},
                           (TclLspSpan){w->word.start, w->word.end}, a->symbol_parent);
}

static void namespace_body(TclLspAnalysis *a, const TclParseCommand *cmd, const TclLspAnalyzedWord *name,
                           const TclLspWord *body, int scope, int depth) {
    Str ns = STR_INIT;
    tcl_lsp_walk_qualify(str_view(&tcl_lsp_scopes_get(a->scopes, scope)->ns), str_view(&name->value), &ns);
    symbol(a, cmd, name, SYMBOL_NAMESPACE);
    const int id = tcl_lsp_scopes_namespace(a->scopes, str_view(&ns));
    str_free(&ns);
    if (!body->braced) {
        word_subs(a, cmd, body, scope, depth);
        return;
    }
    const int parent = a->symbol_parent;
    a->symbol_parent = (int)tcl_lsp_records_symbol_count(a->records) - 1;
    tcl_lsp_scopes_region(a->scopes, body->content_start, body->content_end, id);
    tcl_lsp_analyze_script(a, body->content_start, body->content_end, false, id, depth + 1, "script");
    a->symbol_parent = parent;
    tcl_lsp_analyze_fold(a, body->start, body->end);
}

static void detached(TclLspAnalysis *a, const TclParseCommand *cmd, const TclLspWord *word, int scope, int depth) {
    if (!word->braced) {
        word_subs(a, cmd, word, scope, depth);
        return;
    }
    const StrView ns = str_view(&tcl_lsp_scopes_get(a->scopes, scope)->ns);
    const int id = tcl_lsp_scopes_add(a->scopes, TCL_SCOPE_DETACHED, ns, (StrView){0},
                                      word->content_start, word->content_end, true);
    tcl_lsp_scopes_region(a->scopes, word->content_start, word->content_end, id);
    tcl_lsp_analyze_script(a, word->content_start, word->content_end, false, id, depth + 1, "script");
    tcl_lsp_analyze_fold(a, word->start, word->end);
}

static void switch_list(TclLspAnalysis *a, const TclLspWord *word, int scope, int depth) {
    TclParseListElements bodies = ARRAY_INIT;
    if (tcl_lsp_walk_switch_bodies(a->source, word->content_start, word->content_end, &bodies)) {
        for (size_t i = 0; i < bodies.len; ++i) {
            const TclParseListElement body = bodies.items[i];
            tcl_lsp_analyze_script(a, body.start, body.start + body.size, false, scope, depth + 1, "script");
            tcl_lsp_analyze_fold(a, body.start - 1, body.start + body.size + 1);
        }
        tcl_lsp_analyze_fold(a, word->start, word->end);
    }
    array_free(&bodies);
}

static StrView tail(StrView name) {
    const size_t offset = tcl_lsp_name_tail(name);
    return sv_sub(name, offset, name.len - offset);
}

static void control(TclLspAnalysis *a, const TclParseCommand *cmd, const TclLspAnalyzedWord *words,
                    const TclLspArgument *args, size_t count, StrView name, bool *handled, int scope, int depth) {
    StrView sub = {0};
    if (count >= 2 && args[1].literal &&
        (sv_eq_cstr(name, "binary") || sv_eq_cstr(name, "info") || sv_eq_cstr(name, "trace") ||
         sv_eq_cstr(name, "dict") || sv_eq_cstr(name, "namespace"))) {
        const TclLspApi *api = tcl_lsp_vocab_resolve(name, args[1].value);
        if (api) sub = tcl_lsp_vocab_subname(api);
    }
    TclLspArgumentPlan plan = ARRAY_INIT;
    tcl_lsp_walk_control(name, sub, args, count, tcl_lsp_scopes_get(a->scopes, scope)->kind == TCL_SCOPE_PROC, &plan);
    int namespace_scope = -1;
    for (size_t i = 0; i < plan.len; ++i) {
        const TclLspArgumentStep step = plan.items[i];
        if (step.action == TCL_WALK_DYNAMIC) {
            tcl_lsp_scopes_dynamic(a->scopes, scope);
            continue;
        }
        if (step.action == TCL_WALK_NAMESPACE) {
            namespace_scope = tcl_lsp_scopes_namespace(a->scopes, str_view(&tcl_lsp_scopes_get(a->scopes, scope)->ns));
            continue;
        }
        if (step.action != TCL_WALK_SHADOW && step.action != TCL_WALK_EXTEND && step.action != TCL_WALK_EXTEND_TAIL)
            handled[step.word] = true;
        const TclLspAnalyzedWord *w = &words[step.word];
        const TclLspWord *word = &w->word;
        const StrView value = str_view(&w->value);
        switch (step.action) {
        case TCL_WALK_SCRIPT: tcl_lsp_analyze_script_arg(a, cmd->tokens.items, cmd->tokens.len, word, scope, depth); break;
        case TCL_WALK_EXPR: tcl_lsp_analyze_expr_arg(a, cmd->tokens.items, cmd->tokens.len, word, scope, depth); break;
        case TCL_WALK_LIST_DEFS: list_defs(a, scope, word); break;
        case TCL_WALK_VAR_DEF: define_word(a, scope, w, false, false); break;
        case TCL_WALK_VAR_USE: define_word(a, scope, w, true, false); break;
        case TCL_WALK_PLAIN_DEF: define_word(a, scope, w, false, true); break;
        case TCL_WALK_SWITCH_LIST: switch_list(a, word, scope, depth); break;
        case TCL_WALK_LINK_LOCAL:
        case TCL_WALK_LINK_GLOBAL:
        case TCL_WALK_LINK_NAMESPACE:
            if (word->literal) {
                const int target = step.action == TCL_WALK_LINK_GLOBAL ? 0 :
                                   step.action == TCL_WALK_LINK_NAMESPACE ? namespace_scope : -1;
                tcl_lsp_var_link(a->variables, scope, value, content_start(word), target);
            }
            break;
        case TCL_WALK_VAR_SYMBOL: symbol(a, cmd, w, SYMBOL_VARIABLE); break;
        case TCL_WALK_SHADOW: tcl_lsp_lint_shadow(a->lint, tail(value)); break;
        case TCL_WALK_SUBSTS: word_subs(a, cmd, word, scope, depth); break;
        case TCL_WALK_UNBRACED_EXPR:
            tcl_lsp_lint_add(a->lint, word->start, words[count - 1].word.end, TCL_LSP_DIAG_WARNING,
                             SV_LIT("unbraced-expr"), sv_from_cstr(unbraced), false);
            break;
        case TCL_WALK_DETACHED: detached(a, cmd, word, scope, depth); break;
        case TCL_WALK_NAMESPACE_BODY: namespace_body(a, cmd, &words[step.word - 1], word, scope, depth); break;
        case TCL_WALK_EXTEND: tcl_lsp_lint_extend(a->lint, value); break;
        case TCL_WALK_EXTEND_TAIL: tcl_lsp_lint_extend(a->lint, tail(value)); break;
        case TCL_WALK_NAMESPACE:
        case TCL_WALK_IGNORE:
        case TCL_WALK_DYNAMIC: break;
        }
    }
    array_free(&plan);
}

static void method_name(Str *out, StrView klass, StrView name) {
    str_append(out, klass);
    str_push(out, ' ');
    str_append(out, name);
}

static void parameters(TclLspAnalysis *a, const TclLspWord *word, int scope, TclLspProcRecord *proc) {
    TclLspParameters parsed = ARRAY_INIT;
    tcl_lsp_walk_params(a->source, word->content_start, word->content_end, &parsed, &proc->params_label);
    Str optional = STR_INIT;
    for (size_t i = 0; i < parsed.len; ++i) {
        const TclLspParameter *p = &parsed.items[i];
        const StrView name = str_view(&p->name);
        tcl_lsp_var_param(a->variables, scope, name, p->start, p->end);
        if (p->optional) {
            str_clear(&optional);
            str_push(&optional, '?');
            str_append(&optional, name);
            str_push(&optional, '?');
            strlist_push(&proc->params, str_view(&optional));
        } else {
            strlist_push(&proc->params, name);
        }
    }
    str_free(&optional);
    tcl_lsp_walk_params_free(&parsed);
}

static void define_proc(TclLspAnalysis *a, const TclParseCommand *cmd, const TclLspAnalyzedWord *name,
                         const TclLspWord *params, const TclLspWord *body, int scope, int depth,
                         bool method, StrView label) {
    const StrView outer = str_view(&tcl_lsp_scopes_get(a->scopes, scope)->ns);
    StrView ns = outer;
    const bool named = name && name->word.literal;
    const StrView written = named ? str_view(&name->value) : label;
    TclLspProcRecord proc = {.method = method, .written = str_from(written),
                              .cmd_start = cmd->command_start, .cmd_end = cmd->command_start + cmd->command_size};
    if (method && a->class_name.len) tcl_lsp_walk_qualify(outer, a->class_name, &proc.klass);
    if (named) {
        proc.name_start = content_start(&name->word);
        proc.name_end = proc.name_start + (int)written.len;
        if (method) {
            method_name(&proc.qname, a->class_name, written);
        } else {
            tcl_lsp_walk_qualify(outer, written, &proc.qname);
            const StrView qualified = str_view(&proc.qname);
            const size_t split = tcl_lsp_name_tail(qualified);
            ns = split <= 2 ? SV_LIT("::") : sv_sub(qualified, 0, split - 2);
            if (sv_starts_with(ns, SV_LIT("::tcl::"))) tcl_lsp_lint_extend(a->lint, tail(ns));
        }
    } else {
        method_name(&proc.qname, a->class_name, label);
        proc.name_start = cmd->tokens.items[0].start;
        proc.name_end = proc.name_start + cmd->tokens.items[0].size;
    }
    tcl_lsp_walk_comment(a->source, a->line_starts, a->line_count, cmd->command_start, &proc.doc);
    const int id = tcl_lsp_scopes_add(a->scopes, TCL_SCOPE_PROC, ns, written, body->content_start,
                                      body->content_end, method && a->class_context == 2);
    if (params->literal) parameters(a, params, id, &proc);
    else word_subs(a, cmd, params, scope, depth);

    if (method && a->class_context == 1)
        for (size_t i = 0; i < a->class_variables.len; ++i)
            tcl_lsp_var_instance(a->variables, id, str_view(&a->class_variables.items[i]));

    Str detail = STR_INIT;
    if (proc.params_label.len) {
        str_push(&detail, '{');
        str_append(&detail, str_view(&proc.params_label));
        str_push(&detail, '}');
    }
    tcl_lsp_records_symbol(a->records, written, str_view(&detail), method ? SYMBOL_METHOD : SYMBOL_FUNCTION,
                           (TclLspSpan){proc.cmd_start, proc.cmd_end},
                           (TclLspSpan){proc.name_start, proc.name_end}, a->symbol_parent);
    str_free(&detail);
    tcl_lsp_records_proc(a->records, &proc);
    tcl_lsp_scopes_region(a->scopes, body->content_start, body->content_end, id);
    if (body->braced) {
        const int saved_class = a->class_context, saved_parent = a->symbol_parent;
        a->class_context = 0;
        a->symbol_parent = (int)tcl_lsp_records_symbol_count(a->records) - 1;
        tcl_lsp_analyze_script(a, body->content_start, body->content_end, false, id, depth + 1, "script");
        a->class_context = saved_class;
        a->symbol_parent = saved_parent;
        tcl_lsp_analyze_fold(a, body->start, body->end);
    } else {
        word_subs(a, cmd, body, scope, depth);
        tcl_lsp_scopes_dynamic(a->scopes, id);
    }
}

static void class_body(TclLspAnalysis *a, const TclParseCommand *cmd, const TclLspWord *word,
                       int scope, int depth, int context, StrView name) {
    if (!word->braced) {
        word_subs(a, cmd, word, scope, depth);
        return;
    }
    const int saved_context = a->class_context;
    const StrView saved_name = a->class_name;
    const size_t saved_vars = a->class_variables.len;
    a->class_context = context;
    a->class_name = name;
    if (context == 1) {
        StrList supers = {0};
        tcl_lsp_walk_class(a->source, word->content_start, word->content_end,
                           a->class_record >= 0 ? &supers : NULL, &a->class_variables);
        for (size_t i = 0; i < supers.len; ++i)
            tcl_lsp_records_super(a->records, a->class_record, str_view(&supers.items[i]));
        strlist_free(&supers);
    }
    tcl_lsp_analyze_script(a, word->content_start, word->content_end, false, scope, depth + 1, "script");
    tcl_lsp_analyze_fold(a, word->start, word->end);
    a->class_context = saved_context;
    a->class_name = saved_name;
    while (a->class_variables.len > saved_vars) str_free(&a->class_variables.items[--a->class_variables.len]);
}

static void lambda(TclLspAnalysis *a, const TclParseCommand *cmd, const TclLspWord *word, int scope, int depth) {
    TclParseListElement p, b;
    if (!tcl_lsp_walk_lambda(a->source, word->content_start, word->content_end, &p, &b)) return;
    const int pend = p.start + p.size, bend = b.start + b.size;
    const TclLspWord params = {.start = p.start, .end = pend, .content_start = p.start, .content_end = pend,
                                .braced = p.braced, .literal = true};
    const TclLspWord body = {.start = b.start - 1, .end = bend + 1, .content_start = b.start,
                              .content_end = bend, .braced = true};
    define_proc(a, cmd, NULL, &params, &body, scope, depth, false, SV_LIT("apply"));
    tcl_lsp_records_pop_symbol(a->records);
    tcl_lsp_records_pop_proc(a->records);
}

static void declaration(TclLspAnalysis *a, const TclParseCommand *cmd, const TclLspAnalyzedWord *words,
                        size_t count, TclLspDeclaration decl, bool *handled, int scope, int depth) {
    switch (decl.kind) {
    case TCL_DECL_NONE:
    case TCL_DECL_SKIP:
        return;
    case TCL_DECL_PROC:
    case TCL_DECL_METHOD:
    case TCL_DECL_OO_METHOD: {
        for (size_t i = decl.first_handled; i < count; ++i) handled[i] = true;
        const TclLspAnalyzedWord *name = decl.name < count ? &words[decl.name] : NULL;
        const TclLspWord empty = {.literal = true};
        const TclLspWord *params = decl.params < count ? &words[decl.params].word : &empty;
        const StrView saved_name = a->class_name;
        const int saved_context = a->class_context;
        if (decl.kind == TCL_DECL_OO_METHOD) {
            a->class_name = words[1].word.literal ? str_view(&words[1].value) : (StrView){0};
            a->class_context = 1;
        }
        define_proc(a, cmd, name, params, &words[decl.body].word, scope, depth, decl.kind != TCL_DECL_PROC,
                    sv_from_cstr(decl.label));
        a->class_name = saved_name;
        a->class_context = saved_context;
        if (decl.kind == TCL_DECL_PROC && name && name->word.literal)
            tcl_lsp_lint_shadow(a->lint, tail(str_view(&name->value)));
        return;
    }
    case TCL_DECL_APPLY:
        handled[1] = true;
        lambda(a, cmd, &words[1].word, scope, depth);
        return;
    case TCL_DECL_OO_BODY:
        handled[decl.body] = true;
        class_body(a, cmd, &words[decl.body].word, scope, depth, 1, str_view(&words[decl.name].value));
        return;
    case TCL_DECL_OO_CLASS:
    case TCL_DECL_LEGACY_CLASS: {
        handled[decl.name] = true;
        const TclLspAnalyzedWord *name = &words[decl.name];
        const bool oo = decl.kind == TCL_DECL_OO_CLASS;
        const int saved_class = a->class_record;
        if (oo) a->class_record = -1;
        if (name->word.literal) {
            symbol(a, cmd, name, SYMBOL_CLASS);
            if (oo) {
                Str doc = STR_INIT;
                tcl_lsp_walk_comment(a->source, a->line_starts, a->line_count, cmd->command_start, &doc);
                a->class_record = tcl_lsp_records_class(a->records, str_view(&name->value),
                    str_view(&tcl_lsp_scopes_get(a->scopes, scope)->ns), str_view(&doc), cmd->command_start);
                str_free(&doc);
            }
        }
        if (decl.body < count) {
            handled[decl.body] = true;
            const int saved_parent = a->symbol_parent;
            a->symbol_parent = (int)tcl_lsp_records_symbol_count(a->records) - 1;
            class_body(a, cmd, &words[decl.body].word, scope, depth, oo ? 1 : 2,
                        name->word.literal ? str_view(&name->value) : (StrView){0});
            a->symbol_parent = saved_parent;
        }
        if (oo) a->class_record = saved_class;
        return;
    }
    }
}

typedef ARRAY(TclLspAnalyzedWord) AnalyzedWords;
typedef ARRAY(TclLspArgument) Arguments;
typedef ARRAY(bool) Handled;

static void analyze_command(TclLspAnalysis *a, const TclParseCommand *cmd, int scope, int depth) {
    AnalyzedWords words = ARRAY_INIT;
    TclLspSpans spans = ARRAY_INIT;
    Arguments args = ARRAY_INIT;
    Handled handled = ARRAY_INIT;
    bool expanded = false;
    for (size_t i = 0; i < cmd->tokens.len;) {
        TclLspAnalyzedWord w = {0};
        if (!tcl_lsp_walk_word(a->source, cmd->tokens.items, cmd->tokens.len, i, &w.word, &w.value)) break;
        const TclLspWord word = w.word;
        array_push(&words, w);
        array_push(&spans, ((TclLspSpan){word.start, word.end}));
        array_push(&args, ((TclLspArgument){str_view(&w.value), word.literal, word.braced, word.quoted,
                                            word.start, word.end}));
        expanded |= word.expand;
        i = word.next;
    }
    const size_t count = words.len;
    if (count) {
        const StrView written = args.items[0].literal ? args.items[0].value : (StrView){0};
        tcl_lsp_records_command(a->records, cmd->command_start, cmd->command_start + cmd->command_size,
                                scope, written, spans.items, count);
        if (written.len && !a->report)
            tcl_lsp_proc_index_call(a->procs, written, str_view(&tcl_lsp_scopes_get(a->scopes, scope)->ns), spans.items[0]);
        const StrView name = tcl_lsp_builtin_name(written);
        array_resize(&handled, count);
        if (!expanded) {
            TclLspDeclaration decl;
            tcl_lsp_walk_declaration(name, args.items, count, a->class_context, &decl);
            if (decl.kind == TCL_DECL_NONE)
                control(a, cmd, words.items, args.items, count, name, handled.items, scope, depth);
            else if (decl.kind != TCL_DECL_SKIP)
                declaration(a, cmd, words.items, count, decl, handled.items, scope, depth);
        }
        for (size_t i = 1; i < count; ++i)
            if (!handled.items[i]) word_subs(a, cmd, &words.items[i].word, scope, depth);
        if (!args.items[0].literal) word_subs(a, cmd, &words.items[0].word, scope, depth);
        if (!expanded && name.len && a->class_context == 0)
            tcl_lsp_lint_command(a->lint, a->variables, a->scopes, scope, name, args.items, count);
    }
    for (size_t i = 0; i < count; ++i) str_free(&words.items[i].value);
    array_free(&handled);
    array_free(&args);
    array_free(&spans);
    array_free(&words);
}
