#include "r_lsp_analyze.h"

#include "base/fs.h"
#include "r_lsp_cursor.h"
#include "r_lsp_flow.h"
#include "r_lsp_vocab.h"

#include <ctype.h>

typedef struct {
    const RAst *ast;
    const StrView *lines;
    size_t count;
    StrView directory;
    bool check_files;
    RScopeTable *scopes;
    RAnalysisDiagnostics *diagnostics;
    IntMap condition_assignments;
} Analysis;

typedef struct {
    int scope;
    bool in_loop, in_function, has_dots, soft;
} Context;

static void visit(Analysis *analysis, int index, Context context);

static const RAstNode *node_at(const RAst *ast, int index) {
    static const RAstNode empty = {0};
    return index >= 0 && (size_t)index < ast->nodes.len ? &ast->nodes.items[index] : &empty;
}

static void report(Analysis *analysis, RLexRange range, RDiagnosticSeverity severity, const char *code, Str message) {
    r_lsp_diagnostic_add(&analysis->diagnostics->items, range, severity, code, message);
}

static void record_use(Analysis *analysis, const RAstNode *node, Context context, bool write, bool call) {
    StrView name = str_view(&node->text);
    int binding = r_lsp_record_use(analysis->scopes, name, node->range, context.scope, write);
    if (binding < 0 && !write && !context.soft) {
        r_lsp_unresolved_name(analysis->diagnostics, name, node->range, call, analysis->ast->errors.len == 0);
    }
}

static void check_condition(Analysis *analysis, int index, const char *keyword) {
    if (r_lsp_check_condition(&analysis->diagnostics->items, analysis->ast, index, keyword)) {
        intmap_put(&analysis->condition_assignments, (uint64_t)index, NULL);
    }
}

static void visit_function(Analysis *analysis, const RAstNode *node, Context context) {
    context.scope = r_lsp_scope_add(analysis->scopes, context.scope, node->range);
    context.in_function = true;
    context.in_loop = false;
    context.has_dots = false;

    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    for (size_t i = 0; i < node->args.len; ++i) {
        const RAstArg *formal = &node->args.items[i];
        StrView name = str_view(&formal->name);
        if (!name.len) continue;
        if (sv_eq_cstr(name, "...")) context.has_dots = true;
        bool added;
        strmap_put(&seen, name, &added);
        if (!added) {
            Str message = str_from(SV_LIT("'"));
            str_append(&message, name);
            str_append(&message, SV_LIT("' is declared twice in this function's arguments."));
            report(analysis, formal->name_range, R_DIAG_ERROR, "duplicate-parameter", message);
            continue;
        }
        r_lsp_bind(analysis->scopes, name, formal->name_range, R_BIND_PARAMETER, formal->value, context.scope);
    }
    strmap_free(&seen);

    // Gather local bindings before visiting defaults and the body so forward references resolve.
    for (size_t i = 0; i < node->kids.len; ++i) {
        r_lsp_collect_bindings(analysis->scopes, analysis->ast, node->kids.items[i], context.scope);
    }
    for (size_t i = 0; i < node->args.len; ++i) visit(analysis, node->args.items[i].value, context);
    for (size_t i = 0; i < node->kids.len; ++i) visit(analysis, node->kids.items[i], context);
}

static bool named(StrView name, const char *const *list, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (sv_eq_cstr(name, list[i])) return true;
    }
    return false;
}

static int nse_arguments(StrView name) {
    static const char *const quoted[] = {
        "quote", "bquote", "expression", "substitute", "missing", "library", "require", "requireNamespace",
        "loadNamespace", "attachNamespace", "help", "vignette", "aes", "aes_string", "vars", "alist",
    };
    static const char *const leading[] = {
        "with", "within", "subset", "transform", "attach", "curve", "mutate", "filter", "summarise",
        "summarize", "arrange", "select", "group_by", "rename", "count",
    };
    if (named(name, quoted, sizeof(quoted) / sizeof(quoted[0]))) return 0;
    if (named(name, leading, sizeof(leading) / sizeof(leading[0]))) return 1;
    return -1;
}

static StrView formal_name(StrView text) {
    text = sv_sub(text, 0, sv_find_char(text, '=', 0));
    while (text.len && isspace((unsigned char)text.ptr[0])) text = sv_tail(text, 1);
    while (text.len && isspace((unsigned char)text.ptr[text.len - 1])) --text.len;
    return text;
}

typedef ARRAY(StrView) FormalNames;

static void unknown_argument(Analysis *analysis, const RAstArg *arg, StrView callee, const FormalNames *formals) {
    StrView name = str_view(&arg->name), best = {0};
    int best_distance = 3;
    for (size_t i = 0; i < formals->len; ++i) {
        StrView formal = formals->items[i];
        if (sv_starts_with(formal, name)) return;
        int distance = r_lsp_edit_distance(name, formal, 2);
        if (distance < best_distance) {
            best_distance = distance;
            best = formal;
        }
    }
    Str message = str_from(SV_LIT("'"));
    str_append(&message, name);
    str_append(&message, SV_LIT("' is not an argument of "));
    str_append(&message, callee);
    str_append(&message, SV_LIT("()."));
    if (best.len) {
        str_append(&message, SV_LIT(" Did you mean '"));
        str_append(&message, best);
        str_append(&message, SV_LIT("'?"));
    }
    str_append(&message, SV_LIT(" It takes "));
    if (!formals->len) str_append(&message, SV_LIT("no arguments"));
    for (size_t i = 0; i < formals->len; ++i) {
        if (i) str_append(&message, i + 1 == formals->len ? SV_LIT(" and ") : SV_LIT(", "));
        str_push(&message, '\'');
        str_append(&message, formals->items[i]);
        str_push(&message, '\'');
    }
    str_push(&message, '.');
    report(analysis, arg->name_range, R_DIAG_WARNING, "unknown-argument", message);
}

static void check_call_arguments(Analysis *analysis, const RAstNode *node, StrView callee) {
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    size_t positional = 0;
    for (size_t i = 0; i < node->args.len; ++i) {
        const RAstArg *arg = &node->args.items[i];
        StrView name = str_view(&arg->name);
        if (!name.len) {
            ++positional;
            if (arg->value < 0 && callee.len && node->args.len > 1 && i + 1 == node->args.len) {
                Str message = str_from(SV_LIT("The argument list of "));
                str_append(&message, callee);
                str_append(&message, SV_LIT("() ends with a stray comma."));
                report(analysis, node->range, R_DIAG_WARNING, "empty-argument", message);
            }
            continue;
        }
        bool added;
        strmap_put(&seen, name, &added);
        if (!added) {
            Str message = str_from(SV_LIT("'"));
            str_append(&message, name);
            str_append(&message, SV_LIT("' is passed twice to "));
            str_append(&message, callee.len ? callee : SV_LIT("this call"));
            str_append(&message, callee.len ? SV_LIT("().") : SV_LIT("."));
            report(analysis, arg->name_range, R_DIAG_ERROR, "duplicate-argument", message);
        }
    }
    strmap_free(&seen);
    const RLspFunctionEntry *entry = callee.len ? r_lsp_find_function(callee) : NULL;
    if (!entry) return;

    StrList params = r_lsp_split_params(sv_from_cstr(entry->params));
    FormalNames formals = {0};
    bool dots = false;
    for (size_t i = 0; i < params.len; ++i) {
        StrView name = formal_name(str_view(&params.items[i]));
        if (sv_eq_cstr(name, "...")) dots = true;
        else array_push(&formals, name);
    }
    if (!dots) {
        for (size_t i = 0; i < node->args.len; ++i) {
            if (node->args.items[i].name.len) unknown_argument(analysis, &node->args.items[i], callee, &formals);
        }
        if (positional > formals.len) {
            Str message = str_printf("%s() takes %zu argument%s but is given %zu here.", entry->name, formals.len,
                                     formals.len == 1 ? "" : "s", positional);
            report(analysis, node->range, R_DIAG_WARNING, "too-many-arguments", message);
        }
    }
    array_free(&formals);
    strlist_free(&params);
}

static void check_source(Analysis *analysis, int index) {
    if (!analysis->check_files || !analysis->directory.len) return;
    const RAstNode *node = node_at(analysis->ast, index);
    if (node->kind != R_AST_STR || !node->text.len) return;
    Str path = path_join(analysis->directory, str_view(&node->text));
    bool found = fs_exists(str_cstr(&path));
    str_free(&path);
    if (!found) {
        Str message = str_from(SV_LIT("source() names a file that is not there: "));
        str_append(&message, str_view(&node->text));
        report(analysis, node->range, R_DIAG_WARNING, "missing-file", message);
    }
}

static void check_known_call(Analysis *analysis, const RAstNode *node, StrView name, Context context) {
    if (sv_eq_cstr(name, "library") || sv_eq_cstr(name, "require")) {
        if (!context.in_function) return;
        Str message = str_from(name);
        str_append(&message, SV_LIT("() inside a function changes the search path for the whole session. Use pkg::fun() instead."));
        report(analysis, node->range, R_DIAG_WARNING, "library-in-function", message);
    } else if (sv_eq_cstr(name, "attach")) {
        report(analysis, node->range, R_DIAG_WARNING, "attach-call",
               str_from(SV_LIT("attach() puts a data frame on the search path, where later code silently picks up its "
                               "columns. Use with() or a plain $ instead.")));
    } else if (sv_eq_cstr(name, "return") && !context.in_function) {
        report(analysis, node->range, R_DIAG_WARNING, "return-outside-function",
               str_from(SV_LIT("return() only means something inside a function.")));
    } else if (sv_eq_cstr(name, "source") && node->args.len) {
        check_source(analysis, node->args.items[0].value);
    } else if (sv_eq_cstr(name, "setwd")) {
        report(analysis, node->range, R_DIAG_HINT, "setwd-call",
               str_from(SV_LIT("setwd() makes a script depend on where it was run from. Prefer paths relative to the project.")));
    }
}

static void visit_call(Analysis *analysis, const RAstNode *node, Context context) {
    if (!node->kids.len) return;
    int index = node->kids.items[0];
    const RAstNode *callee = node_at(analysis->ast, index);
    StrView name = str_view(&callee->text);
    if (callee->kind == R_AST_IDENT) {
        record_use(analysis, callee, context, false, true);
    } else {
        if (callee->kind == R_AST_BINARY && callee->kids.len == 2 &&
            (sv_eq_cstr(name, "::") || sv_eq_cstr(name, ":::"))) {
            name = str_view(&node_at(analysis->ast, callee->kids.items[1])->text);
        } else {
            name = (StrView){0};
        }
        visit(analysis, index, context);
    }
    check_call_arguments(analysis, node, name);
    check_known_call(analysis, node, name, context);
    int real = nse_arguments(name);
    for (size_t i = 0; i < node->args.len; ++i) {
        Context arg = context;
        if (real >= 0 && i >= (size_t)real) arg.soft = true;
        visit(analysis, node->args.items[i].value, arg);
    }
}

static void visit_binary(Analysis *analysis, const RAstNode *node, int index, Context context) {
    const RAst *ast = analysis->ast;
    if (node->kids.len < 2) {
        for (size_t i = 0; i < node->kids.len; ++i) visit(analysis, node->kids.items[i], context);
        return;
    }
    int lhs = node->kids.items[0], rhs = node->kids.items[1];
    StrView op = str_view(&node->text);
    if (sv_eq_cstr(op, "$") || sv_eq_cstr(op, "@")) {
        visit(analysis, lhs, context);
        return;
    }
    RDiagnostics *out = &analysis->diagnostics->items;
    if (sv_eq_cstr(op, "::") || sv_eq_cstr(op, ":::")) {
        r_lsp_check_namespace(out, ast, index);
        return;
    }
    if (sv_eq_cstr(op, "~")) context.soft = true;
    bool rightward = sv_eq_cstr(op, "->") || sv_eq_cstr(op, "->>");
    if (rightward || sv_eq_cstr(op, "<-") || sv_eq_cstr(op, "=") || sv_eq_cstr(op, "<<-") || sv_eq_cstr(op, ":=")) {
        int target = rightward ? rhs : lhs, value = rightward ? lhs : rhs;
        const RAstNode *target_node = node_at(ast, target);
        RLexRange range = node->range.line == target_node->range.line ? target_node->range : node->range;
        r_lsp_assignment_hint(analysis->diagnostics, op, range,
                              intmap_get(&analysis->condition_assignments, (uint64_t)index) != NULL);
        visit(analysis, value, context);
        if (target_node->kind == R_AST_IDENT) {
            record_use(analysis, target_node, context, true, false);
            r_lsp_check_shadow(out, str_view(&target_node->text), target_node->range, node_at(ast, value)->kind);
        } else if (target_node->kind != R_AST_STR) {
            visit(analysis, target, context);
        }
        return;
    }
    if (sv_eq_cstr(op, "==") || sv_eq_cstr(op, "!=")) r_lsp_check_comparison(out, ast, index);
    if (sv_eq_cstr(op, ":")) r_lsp_check_sequence(out, ast, analysis->lines, analysis->count, index);
    visit(analysis, lhs, context);
    visit(analysis, rhs, context);
}

static void visit(Analysis *analysis, int index, Context context) {
    if (index < 0) return;
    const RAstNode *node = node_at(analysis->ast, index);
    const RAstIndices *kids = &node->kids;
    switch (node->kind) {
    case R_AST_IDENT: record_use(analysis, node, context, false, false); return;
    case R_AST_DOTS:
        if (sv_eq_cstr(str_view(&node->text), "...") && (!context.in_function || !context.has_dots)) {
            StrView message = context.in_function
                ? SV_LIT("'...' is used here but this function does not have a '...' formal argument.")
                : SV_LIT("'...' only means something inside a function.");
            report(analysis, node->range, R_DIAG_WARNING, "dots-outside-function", str_from(message));
        }
        return;
    case R_AST_BREAK:
    case R_AST_NEXT:
        if (!context.in_loop) {
            Str message = str_from(SV_LIT("'"));
            str_append(&message, str_view(&node->text));
            str_append(&message, SV_LIT("' is only allowed inside a loop."));
            report(analysis, node->range, R_DIAG_ERROR,
                   node->kind == R_AST_BREAK ? "break-outside-loop" : "next-outside-loop", message);
        }
        return;
    case R_AST_FUNCTION: visit_function(analysis, node, context); return;
    case R_AST_BINARY: visit_binary(analysis, node, index, context); return;
    case R_AST_CALL: visit_call(analysis, node, context); return;
    case R_AST_IF:
        if (kids->len) check_condition(analysis, kids->items[0], "if");
        for (size_t i = 0; i < kids->len; ++i) visit(analysis, kids->items[i], context);
        return;
    case R_AST_FOR: {
        Context loop = context;
        loop.in_loop = true;
        if (kids->len > 1) visit(analysis, kids->items[1], context);
        if (kids->len > 2) visit(analysis, kids->items[2], loop);
        if (kids->len) {
            const RAstNode *var = node_at(analysis->ast, kids->items[0]);
            if (var->kind == R_AST_IDENT) record_use(analysis, var, context, true, false);
        }
        return;
    }
    case R_AST_WHILE:
        if (kids->len) {
            check_condition(analysis, kids->items[0], "while");
            visit(analysis, kids->items[0], context);
        }
        context.in_loop = true;
        if (kids->len > 1) visit(analysis, kids->items[1], context);
        return;
    case R_AST_REPEAT:
        context.in_loop = true;
        for (size_t i = 0; i < kids->len; ++i) visit(analysis, kids->items[i], context);
        return;
    case R_AST_BLOCK: {
        int stop = -1;
        for (size_t i = 0; i < kids->len; ++i) {
            int statement = kids->items[i];
            stop = r_lsp_check_block_step(&analysis->diagnostics->items, analysis->ast, statement, stop);
            visit(analysis, statement, context);
        }
        return;
    }
    default: break;
    }
    for (size_t i = 0; i < kids->len; ++i) visit(analysis, kids->items[i], context);
    for (size_t i = 0; i < node->args.len; ++i) visit(analysis, node->args.items[i].value, context);
}

void r_lsp_analyze(const RAst *ast, const StrView *lines, size_t count, StrView directory, bool check_files,
                   RScopeTable *scopes, RAnalysisDiagnostics *diagnostics) {
    Analysis analysis = {.ast = ast, .lines = lines, .count = count, .directory = directory,
                         .check_files = check_files, .scopes = scopes, .diagnostics = diagnostics};
    intmap_init(&analysis.condition_assignments, sizeof(bool));
    int end_line = count ? (int)(count - 1) : 0;
    int end_col = count ? (int)lines[count - 1].len + 1 : 0;
    r_lsp_scope_add(scopes, -1, (RLexRange){0, 0, end_line, end_col});
    diagnostics->opaque_environment = r_lsp_environment_opaque(ast);
    for (size_t i = 0; i < ast->roots.len; ++i) r_lsp_collect_bindings(scopes, ast, ast->roots.items[i], 0);
    for (size_t i = 0; i < ast->roots.len; ++i) visit(&analysis, ast->roots.items[i], (Context){0});
    r_lsp_analysis_diagnostics_finish(diagnostics, scopes, ast->errors.len == 0);
    intmap_free(&analysis.condition_assignments);
}
