#include "tcl_lsp_walk.h"
#include "tcl_lsp_text.h"

bool tcl_lsp_walk_word(StrView source, const TclParseToken *tokens, size_t count,
                       size_t index, TclLspWord *out, Str *value) {
    if (index >= count) return false;
    const TclParseToken *token = &tokens[index];
    const bool expand = token->type == TCL_TOKEN_EXPANDWORD;
    if (!expand && token->type != TCL_TOKEN_WORD && token->type != TCL_TOKEN_SIMPLEWORD) return false;

    const int start = token->start;
    const int end = start + token->size;
    const char first = token->size > 0 && start >= 0 && (size_t)start < source.len ? source.ptr[start] : '\0';
    const bool braced = !expand && first == '{';
    const bool quoted = !expand && first == '"';
    const bool delimited = braced || quoted;
    str_clear(value);
    *out = (TclLspWord){
        .token = index,
        .next = index + (size_t)token->num_components + 1,
        .start = start,
        .end = end,
        .content_start = start + delimited,
        .content_end = end - delimited,
        .braced = braced,
        .quoted = quoted,
        .expand = expand,
        .literal = !expand && tcl_parse_word_literal(source, tokens, count, index, value),
    };
    return true;
}

void tcl_lsp_walk_substitutions(const TclParseToken *tokens, size_t count, size_t from, size_t to,
                                void *context, TclLspSubstitutionFn variable, TclLspSubstitutionFn script) {
    size_t i = from;
    while (i < to && i < count) {
        const TclParseToken *token = &tokens[i];
        if (token->type == TCL_TOKEN_VARIABLE) {
            if (i + 1 < count) {
                const TclParseToken *name = &tokens[i + 1];
                variable(context, name->start, name->start + name->size);
            }
            const size_t next = i + 1 + (size_t)token->num_components;
            tcl_lsp_walk_substitutions(tokens, count, i + 2, next, context, variable, script);
            i = next;
        } else {
            if (token->type == TCL_TOKEN_COMMAND)
                script(context, token->start + 1, token->start + token->size);
            ++i;
        }
    }
}

bool tcl_lsp_walk_single_substitution(const TclParseToken *tokens, size_t count, size_t word) {
    if (word >= count || count - word < 2) return false;
    const TclParseToken *first = &tokens[word + 1];
    return (first->type == TCL_TOKEN_VARIABLE || first->type == TCL_TOKEN_COMMAND) &&
           first->num_components + 1 == tokens[word].num_components;
}

enum { MAX_ANALYSIS_DEPTH = 200 };

static void append_report(Str *report, const char *kind, int start, int end, bool failed,
                          int error_pos, StrView message) {
    if (!report) return;
    str_appendf(report, "%s %d %d", kind, start, end);
    if (!failed) {
        str_append_cstr(report, " ok\n");
        return;
    }
    str_appendf(report, " error %d ", error_pos);
    for (size_t i = 0; i < message.len; ++i) {
        switch (message.ptr[i]) {
        case '\n': str_append_cstr(report, "\\n"); break;
        case '\\': str_append_cstr(report, "\\\\"); break;
        default: str_push(report, message.ptr[i]); break;
        }
    }
    str_push(report, '\n');
}

bool tcl_lsp_walk_script(StrView source, int start, int end, bool nested, int depth,
                         const char *kind, Str *report, TclParseScript *out) {
    if (depth > MAX_ANALYSIS_DEPTH || start > end) return false;
    tcl_parse_script(source, start, end, nested, out);
    append_report(report, kind, start, end, out->message != NULL, out->error_pos,
                  out->message ? sv_from_cstr(out->message) : (StrView){0});
    return true;
}

bool tcl_lsp_walk_expr(StrView source, int start, int end, int depth,
                       Str *report, TclParseExpr *out) {
    if (depth > MAX_ANALYSIS_DEPTH) return false;
    tcl_parse_expr(source, start, end, out);
    append_report(report, "expr", start, end, out->failed, out->error_pos, str_view(&out->message));
    return true;
}

static bool literal_is(const TclLspArgument *args, size_t i, const char *value) {
    return args[i].literal && sv_eq_cstr(args[i].value, value);
}

static void step(TclLspArgumentPlan *plan, size_t word, TclLspArgumentAction action) {
    array_push(plan, ((TclLspArgumentStep){word, action}));
}

static void if_plan(const TclLspArgument *args, size_t count, TclLspArgumentPlan *plan) {
    const size_t initial = plan->len;
    size_t i = 1;
    for (;;) {
        if (i >= count) break;
        step(plan, i++, TCL_WALK_EXPR);
        if (i < count && literal_is(args, i, "then")) ++i;
        if (i >= count) break;
        step(plan, i++, TCL_WALK_SCRIPT);
        if (i == count) return;
        if (literal_is(args, i, "elseif")) {
            ++i;
            continue;
        }
        if (literal_is(args, i, "else")) ++i;
        if (i + 1 == count) {
            step(plan, i, TCL_WALK_SCRIPT);
            return;
        }
        break;
    }
    plan->len = initial;
}

static void try_plan(const TclLspArgument *args, size_t count, TclLspArgumentPlan *plan) {
    if (count < 2) return;
    step(plan, 1, TCL_WALK_SCRIPT);
    for (size_t i = 2; i < count;) {
        if (count - i >= 4 && (literal_is(args, i, "on") || literal_is(args, i, "trap"))) {
            step(plan, i + 2, TCL_WALK_LIST_DEFS);
            step(plan, i + 3, literal_is(args, i + 3, "-") ? TCL_WALK_IGNORE : TCL_WALK_SCRIPT);
            i += 4;
        } else if (count - i >= 2 && literal_is(args, i, "finally")) {
            step(plan, i + 1, TCL_WALK_SCRIPT);
            i += 2;
        } else {
            break;
        }
    }
}

static void dict_plan(StrView sub, const TclLspArgument *args, size_t count, TclLspArgumentPlan *plan) {
    if (count == 5 && (sv_eq_cstr(sub, "for") || sv_eq_cstr(sub, "map"))) {
        step(plan, 2, TCL_WALK_LIST_DEFS);
        step(plan, 4, TCL_WALK_SCRIPT);
    } else if (count >= 4 && sv_eq_cstr(sub, "with")) {
        step(plan, 2, TCL_WALK_VAR_USE);
        step(plan, 0, TCL_WALK_DYNAMIC);
        step(plan, count - 1, TCL_WALK_SCRIPT);
    } else if (count >= 6 && count % 2 == 0 && sv_eq_cstr(sub, "update")) {
        step(plan, 2, TCL_WALK_VAR_USE);
        for (size_t i = 4; i + 1 < count; i += 2) step(plan, i, TCL_WALK_VAR_DEF);
        step(plan, count - 1, TCL_WALK_SCRIPT);
    } else if (count >= 3 && (sv_eq_cstr(sub, "set") || sv_eq_cstr(sub, "unset") ||
                              sv_eq_cstr(sub, "lappend") || sv_eq_cstr(sub, "append") || sv_eq_cstr(sub, "incr"))) {
        step(plan, 2, TCL_WALK_VAR_USE);
    } else if (count == 6 && sv_eq_cstr(sub, "filter") &&
               (literal_is(args, 3, "script") || literal_is(args, 3, "s"))) {
        step(plan, 4, TCL_WALK_LIST_DEFS);
        step(plan, 5, TCL_WALK_SCRIPT);
    }
}

static bool test_option(const TclLspArgument *args, size_t i) {
    return literal_is(args, i, "-body") || literal_is(args, i, "-setup") || literal_is(args, i, "-cleanup");
}

static void test_plan(const TclLspArgument *args, size_t count, TclLspArgumentPlan *plan) {
    bool options = false;
    for (size_t i = 3; i < count; ++i)
        if (test_option(args, i)) options = true;
    if (options) {
        for (size_t i = 3; i + 1 < count; ++i)
            if (test_option(args, i)) step(plan, ++i, TCL_WALK_SCRIPT);
    } else if (count == 5 || count == 6) {
        step(plan, count - 2, TCL_WALK_SCRIPT);
    }
}

static bool option_word(const TclLspArgument *args, size_t i) {
    return args[i].literal && args[i].value.len && args[i].value.ptr[0] == '-';
}

static void switch_plan(const TclLspArgument *args, size_t count, TclLspArgumentPlan *plan) {
    size_t i = 1;
    while (i < count && option_word(args, i)) {
        step(plan, i, TCL_WALK_IGNORE);
        if (literal_is(args, i, "--")) {
            ++i;
            break;
        }
        if (literal_is(args, i, "-matchvar") || literal_is(args, i, "-indexvar")) {
            ++i;
            if (i < count) step(plan, i, TCL_WALK_VAR_DEF);
        }
        ++i;
    }
    if (i >= count) return;
    ++i;
    if (count - i == 1 && args[i].braced) {
        step(plan, i, TCL_WALK_SWITCH_LIST);
    } else if ((count - i) % 2 == 0) {
        for (size_t k = i + 1; k < count; k += 2)
            if (!literal_is(args, k, "-")) step(plan, k, TCL_WALK_SCRIPT);
    }
}

bool tcl_lsp_walk_switch_bodies(StrView source, int start, int end, TclParseListElements *out) {
    TclParseListElements list = ARRAY_INIT;
    Str error = STR_INIT;
    int error_pos = 0;
    const bool parsed = tcl_parse_split_list(source, start, end, &list, &error, &error_pos);
    const bool ok = parsed && list.len % 2 == 0;
    if (ok) {
        Str value = STR_INIT;
        for (size_t i = 1; i < list.len; i += 2) {
            const TclParseListElement item = list.items[i];
            if (!item.braced && !item.literal) continue;
            str_clear(&value);
            tcl_parse_element_value(source, &item, &value);
            if (!sv_eq_cstr(str_view(&value), "-")) array_push(out, item);
        }
        str_free(&value);
    }
    str_free(&error);
    array_free(&list);
    return ok;
}

static void regex_vars(const TclLspArgument *args, size_t count, bool regexp, TclLspArgumentPlan *plan) {
    size_t i = 1;
    while (i < count && option_word(args, i)) {
        const bool stop = literal_is(args, i, "--");
        if (literal_is(args, i, "-start")) ++i;
        ++i;
        if (stop) break;
    }
    if (regexp) {
        for (size_t k = i + 2; k < count; ++k) step(plan, k, TCL_WALK_VAR_DEF);
    } else if (i + 3 < count) {
        step(plan, i + 3, TCL_WALK_VAR_DEF);
    }
}

static void variable_plan(StrView command, StrView sub, const TclLspArgument *args,
                            size_t count, bool procedure, TclLspArgumentPlan *plan) {
    if (sv_eq_cstr(command, "set")) {
        if (count == 3) step(plan, 1, TCL_WALK_PLAIN_DEF);
        else if (count == 2) step(plan, 1, TCL_WALK_VAR_USE);
    } else if (sv_eq_cstr(command, "unset")) {
        for (size_t i = 1; i < count; ++i)
            if (!option_word(args, i)) step(plan, i, TCL_WALK_VAR_USE);
    } else if (sv_eq_cstr(command, "incr") || sv_eq_cstr(command, "append") || sv_eq_cstr(command, "lappend") ||
               sv_eq_cstr(command, "lset") || sv_eq_cstr(command, "vwait")) {
        if (count >= 2) step(plan, 1, TCL_WALK_VAR_USE);
    } else if (sv_eq_cstr(command, "global")) {
        for (size_t i = 1; i < count; ++i) step(plan, i, TCL_WALK_LINK_GLOBAL);
    } else if (sv_eq_cstr(command, "variable")) {
        if (procedure) step(plan, 0, TCL_WALK_NAMESPACE);
        for (size_t i = 1; i < count; i += 2)
            step(plan, i, procedure ? TCL_WALK_LINK_NAMESPACE : TCL_WALK_VAR_DEF);
        if (!procedure && count >= 2 && args[1].literal) step(plan, 1, TCL_WALK_VAR_SYMBOL);
    } else if (sv_eq_cstr(command, "upvar")) {
        for (size_t i = count % 2 == 0 ? 2 : 1; i + 1 < count; i += 2)
            step(plan, i + 1, TCL_WALK_LINK_LOCAL);
    } else if (count == 3 && sv_eq_cstr(command, "gets")) {
        step(plan, 2, TCL_WALK_VAR_DEF);
    } else if (sv_eq_cstr(command, "scan") || sv_eq_cstr(command, "lassign") ||
               (sv_eq_cstr(command, "binary") && sv_eq_cstr(sub, "scan"))) {
        const size_t first = sv_eq_cstr(command, "scan") ? 3 : sv_eq_cstr(command, "lassign") ? 2 : 4;
        for (size_t i = first; i < count; ++i) step(plan, i, TCL_WALK_VAR_DEF);
    } else if (sv_eq_cstr(command, "regexp") || sv_eq_cstr(command, "regsub")) {
        regex_vars(args, count, sv_eq_cstr(command, "regexp"), plan);
    } else if (sv_eq_cstr(command, "info") && count >= 2) {
        if (count >= 3 && sv_eq_cstr(sub, "exists")) step(plan, 2, TCL_WALK_VAR_USE);
        if (sv_eq_cstr(sub, "locals") || sv_eq_cstr(sub, "vars") || sv_eq_cstr(sub, "level"))
            step(plan, 0, TCL_WALK_DYNAMIC);
        if (count == 5 && sv_eq_cstr(sub, "default")) step(plan, 4, TCL_WALK_VAR_DEF);
    } else if (count >= 3 && sv_eq_cstr(command, "array")) {
        step(plan, 2, TCL_WALK_VAR_USE);
    } else if (count >= 4 && sv_eq_cstr(command, "trace")) {
        if ((sv_eq_cstr(sub, "add") || sv_eq_cstr(sub, "remove") || sv_eq_cstr(sub, "info")) &&
            literal_is(args, 2, "variable"))
            step(plan, 3, TCL_WALK_VAR_USE);
        else if (sv_eq_cstr(sub, "variable") || sv_eq_cstr(sub, "vdelete") || sv_eq_cstr(sub, "vinfo"))
            step(plan, 2, TCL_WALK_VAR_USE);
    } else if (sv_eq_cstr(command, "subst")) {
        step(plan, 0, TCL_WALK_DYNAMIC);
    } else if (count == 3 && sv_eq_cstr(command, "rename")) {
        for (size_t i = 1; i < count; ++i)
            if (args[i].literal) step(plan, i, TCL_WALK_SHADOW);
    } else if (count >= 4 && sv_eq_cstr(command, "interp") && literal_is(args, 1, "alias") && args[3].literal) {
        step(plan, 3, TCL_WALK_SHADOW);
    }
}

void tcl_lsp_walk_params(StrView source, int start, int end, TclLspParameters *params, Str *label) {
    TclParseListElements list = ARRAY_INIT, parts = ARRAY_INIT;
    Str error = STR_INIT, spec = STR_INIT;
    int error_pos = 0;
    if (tcl_parse_split_list(source, start, end, &list, &error, &error_pos)) {
        for (size_t i = 0; i < list.len; ++i) {
            const TclParseListElement element = list.items[i];
            array_clear(&parts);
            str_clear(&error);
            if (!tcl_parse_split_list(source, element.start, element.start + element.size,
                                      &parts, &error, &error_pos) || !parts.len) continue;
            const TclParseListElement name = parts.items[0];
            TclLspParameter param = {.start = name.start, .end = name.start + name.size, .optional = parts.len > 1};
            tcl_parse_element_value(source, &name, &param.name);
            array_push(params, param);
            str_clear(&spec);
            tcl_parse_element_value(source, &element, &spec);
            if (label->len) str_push(label, ' ');
            if (element.braced) str_push(label, '{');
            str_append(label, str_view(&spec));
            if (element.braced) str_push(label, '}');
        }
    }
    str_free(&spec);
    str_free(&error);
    array_free(&parts);
    array_free(&list);
}

void tcl_lsp_walk_params_free(TclLspParameters *params) {
    for (size_t i = 0; i < params->len; ++i) str_free(&params->items[i].name);
    array_free(params);
}

static bool variable_option(StrView value) {
    return sv_eq_cstr(value, "-set") || sv_eq_cstr(value, "-append") || sv_eq_cstr(value, "-prepend") ||
           sv_eq_cstr(value, "-remove") || sv_eq_cstr(value, "-clear") || sv_eq_cstr(value, "--");
}

static void append_list_values(StrView source, int start, int end, StrList *out) {
    TclParseListElements list = ARRAY_INIT;
    Str error = STR_INIT, value = STR_INIT;
    int error_pos = 0;
    if (tcl_parse_split_list(source, start, end, &list, &error, &error_pos)) {
        for (size_t i = 0; i < list.len; ++i) {
            str_clear(&value);
            tcl_parse_element_value(source, &list.items[i], &value);
            strlist_push(out, str_view(&value));
        }
    }
    str_free(&value);
    str_free(&error);
    array_free(&list);
}

void tcl_lsp_walk_class(StrView source, int start, int end, StrList *supers, StrList *variables) {
    TclParseScript script = {0};
    tcl_parse_script(source, start, end, false, &script);
    Str value = STR_INIT;
    for (size_t i = 0; i < script.commands.len; ++i) {
        const TclParseTokens *tokens = &script.commands.items[i].tokens;
        TclLspWord word;
        if (!tcl_lsp_walk_word(source, tokens->items, tokens->len, 0, &word, &value) || !word.literal) continue;
        const bool superclass = supers && sv_eq_cstr(str_view(&value), "superclass");
        const bool variable = sv_eq_cstr(str_view(&value), "variable");
        if (!superclass && !variable) continue;
        for (size_t j = word.next; tcl_lsp_walk_word(source, tokens->items, tokens->len, j, &word, &value);
             j = word.next) {
            const StrView text = str_view(&value);
            if (superclass) {
                if (word.literal && !sv_starts_with(text, SV_LIT("-"))) strlist_push(supers, text);
            } else if (word.literal && !variable_option(text)) {
                strlist_push(variables, text);
            } else if (word.expand && word.end - word.start > 5 && source.ptr[word.start + 3] == '{') {
                append_list_values(source, word.start + 4, word.end - 1, variables);
            }
        }
    }
    str_free(&value);
    tcl_parse_script_free(&script);
}

static bool comment_text(StrView source, const int *starts, size_t line, StrView *text) {
    const int end = starts[line + 1] - 1;
    int i = starts[line];
    while (i < end && (source.ptr[i] == ' ' || source.ptr[i] == '\t')) ++i;
    if (i >= end || source.ptr[i] != '#') return false;
    do { ++i; } while (i < end && source.ptr[i] == '#');
    if (i < end && source.ptr[i] == ' ') ++i;
    *text = sv_make(source.ptr + i, (size_t)(end - i));
    return true;
}

void tcl_lsp_walk_comment(StrView source, const int *starts, size_t count, int offset, Str *out) {
    int line, col;
    tcl_lsp_text_pos(starts, count, offset, &line, &col);
    size_t first = (size_t)line;
    StrView text;
    while (first && comment_text(source, starts, first - 1, &text)) --first;
    for (size_t i = first; i < (size_t)line; ++i) {
        if (comment_text(source, starts, i, &text)) str_append(out, text);
        str_push(out, '\n');
    }
}

static void namespace_plan(StrView sub, const TclLspArgument *args, size_t count, TclLspArgumentPlan *plan) {
    if (count == 4 && args[2].literal && sv_eq_cstr(sub, "eval")) {
        step(plan, 2, TCL_WALK_IGNORE);
        step(plan, 3, TCL_WALK_NAMESPACE_BODY);
    } else if (count >= 3 && sv_eq_cstr(sub, "ensemble")) {
        for (size_t i = 3; i < count; ++i)
            if (args[i].literal && !tcl_lsp_name_tail(args[i].value)) step(plan, i, TCL_WALK_EXTEND);
        if (count >= 4 && args[3].literal) step(plan, 3, TCL_WALK_EXTEND_TAIL);
    } else if (count >= 4 && sv_eq_cstr(sub, "upvar")) {
        for (size_t i = 3; i + 1 < count; i += 2) step(plan, i + 1, TCL_WALK_LINK_LOCAL);
    }
}

void tcl_lsp_walk_control(StrView command, StrView subcommand, const TclLspArgument *args,
                          size_t count, bool procedure, TclLspArgumentPlan *plan) {
    if (sv_eq_cstr(command, "if")) {
        if_plan(args, count, plan);
    } else if (sv_eq_cstr(command, "try")) {
        try_plan(args, count, plan);
    } else if (sv_eq_cstr(command, "switch")) {
        switch_plan(args, count, plan);
    } else if (count >= 2 && args[1].literal && sv_eq_cstr(command, "dict")) {
        dict_plan(subcommand, args, count, plan);
    } else if (count >= 4 && args[1].literal && sv_eq_cstr(command, "test")) {
        test_plan(args, count, plan);
    } else if (count == 3 && sv_eq_cstr(command, "while")) {
        step(plan, 1, TCL_WALK_EXPR);
        step(plan, 2, TCL_WALK_SCRIPT);
    } else if (count == 5 && sv_eq_cstr(command, "for")) {
        step(plan, 1, TCL_WALK_SCRIPT);
        step(plan, 2, TCL_WALK_EXPR);
        step(plan, 3, TCL_WALK_SCRIPT);
        step(plan, 4, TCL_WALK_SCRIPT);
    } else if (count >= 4 && count % 2 == 0 &&
               (sv_eq_cstr(command, "foreach") || sv_eq_cstr(command, "lmap"))) {
        for (size_t i = 1; i + 1 < count; i += 2) step(plan, i, TCL_WALK_LIST_DEFS);
        step(plan, count - 1, TCL_WALK_SCRIPT);
    } else if (sv_eq_cstr(command, "expr")) {
        if (count == 2) {
            step(plan, 1, TCL_WALK_EXPR);
        } else {
            bool substitutions = false;
            for (size_t i = 1; i < count; ++i) {
                step(plan, i, TCL_WALK_SUBSTS);
                if (!args[i].literal) substitutions = true;
            }
            if (substitutions) step(plan, 1, TCL_WALK_UNBRACED_EXPR);
        }
    } else if (count >= 2 && count <= 4 && sv_eq_cstr(command, "catch")) {
        step(plan, 1, TCL_WALK_SCRIPT);
        for (size_t i = 2; i < count; ++i) step(plan, i, TCL_WALK_VAR_DEF);
    } else if (count >= 2 && (sv_eq_cstr(command, "eval") || sv_eq_cstr(command, "time"))) {
        const bool eval = sv_eq_cstr(command, "eval");
        if (eval) step(plan, 0, TCL_WALK_DYNAMIC);
        if (count == 2 || !eval) step(plan, 1, TCL_WALK_SCRIPT);
    } else if (count >= 2 && sv_eq_cstr(command, "uplevel")) {
        if (count == 3 && (literal_is(args, 1, "0") || literal_is(args, 1, "#0")))
            step(plan, 0, TCL_WALK_DYNAMIC);
        step(plan, count - 1, count <= 3 ? TCL_WALK_DETACHED : TCL_WALK_SUBSTS);
    } else if (count >= 2 && args[1].literal && sv_eq_cstr(command, "namespace")) {
        namespace_plan(subcommand, args, count, plan);
    } else if (sv_eq_cstr(command, "after")) {
        if (count == 3 && args[2].braced) step(plan, 2, TCL_WALK_DETACHED);
    } else {
        variable_plan(command, subcommand, args, count, procedure, plan);
    }
}

void tcl_lsp_walk_qualify(StrView ns, StrView name, Str *out) {
    if (!sv_starts_with(name, SV_LIT("::"))) {
        if (!sv_eq_cstr(ns, "::")) str_append(out, ns);
        str_append_cstr(out, "::");
    }
    str_append(out, name);
}

void tcl_lsp_walk_declaration(StrView command, const TclLspArgument *args, size_t n,
                              int class_context, TclLspDeclaration *out) {
    *out = (TclLspDeclaration){.name = SIZE_MAX, .params = SIZE_MAX, .body = SIZE_MAX, .label = ""};
    const bool proc = sv_eq_cstr(command, "proc");
    if (proc && n == 4) {
        *out = (TclLspDeclaration){TCL_DECL_PROC, 1, 2, 3, 1, ""};
    } else if (class_context && n >= 4 &&
               (proc || sv_eq_cstr(command, "method") || sv_eq_cstr(command, "typemethod"))) {
        *out = (TclLspDeclaration){TCL_DECL_METHOD, 1, 2, n - 1, 1, ""};
    } else if (class_context && n >= 3 && sv_eq_cstr(command, "constructor")) {
        *out = (TclLspDeclaration){TCL_DECL_METHOD, SIZE_MAX, 1, n - 1, 1, "constructor"};
    } else if (class_context && n == 2 &&
               (sv_eq_cstr(command, "destructor") || sv_eq_cstr(command, "typeconstructor"))) {
        const char *label = sv_eq_cstr(command, "destructor") ? "destructor" : "typeconstructor";
        *out = (TclLspDeclaration){TCL_DECL_METHOD, SIZE_MAX, SIZE_MAX, 1, 1, label};
    } else if (n >= 2 && args[1].braced && sv_eq_cstr(command, "apply")) {
        out->kind = TCL_DECL_APPLY;
    } else if (n >= 3 && args[1].literal) {
        const bool oo_class = sv_eq_cstr(command, "oo::class");
        if (oo_class || sv_eq_cstr(command, "itcl::class") ||
            (!class_context && sv_eq_cstr(command, "class"))) {
            out->kind = TCL_DECL_SKIP;
            if (oo_class && literal_is(args, 1, "create"))
                *out = (TclLspDeclaration){TCL_DECL_OO_CLASS, 2, SIZE_MAX, n == 4 ? 3 : SIZE_MAX, 2, ""};
            else if (!oo_class && n == 3)
                *out = (TclLspDeclaration){TCL_DECL_LEGACY_CLASS, 1, SIZE_MAX, 2, 1, ""};
        } else if (n == 3 && (sv_eq_cstr(command, "snit::type") || sv_eq_cstr(command, "snit::widget") ||
                              sv_eq_cstr(command, "snit::widgetadaptor") || sv_eq_cstr(command, "itcl::type"))) {
            *out = (TclLspDeclaration){TCL_DECL_LEGACY_CLASS, 1, SIZE_MAX, 2, 1, ""};
        }
    }

    if (out->kind != TCL_DECL_NONE ||
        (!sv_eq_cstr(command, "oo::define") && !sv_eq_cstr(command, "oo::objdefine"))) return;
    if (n == 3 && args[1].literal) {
        *out = (TclLspDeclaration){TCL_DECL_OO_BODY, 1, SIZE_MAX, 2, 2, ""};
    } else if (n >= 4 && args[2].literal) {
        out->kind = TCL_DECL_SKIP;
        if (n == 6 && literal_is(args, 2, "method"))
            *out = (TclLspDeclaration){TCL_DECL_OO_METHOD, 3, 4, 5, 3, ""};
        else if (n == 5 && literal_is(args, 2, "constructor"))
            *out = (TclLspDeclaration){TCL_DECL_OO_METHOD, SIZE_MAX, 3, 4, 3, "constructor"};
    }
}

bool tcl_lsp_walk_lambda(StrView source, int start, int end, TclParseListElement *params,
                         TclParseListElement *body) {
    TclParseListElements list = ARRAY_INIT;
    Str error = STR_INIT;
    int error_pos = 0;
    const bool parsed = tcl_parse_split_list(source, start, end, &list, &error, &error_pos);
    const bool ok = parsed && (list.len == 2 || list.len == 3) && list.items[1].braced;
    if (ok) {
        *params = list.items[0];
        *body = list.items[1];
    }
    str_free(&error);
    array_free(&list);
    return ok;
}
