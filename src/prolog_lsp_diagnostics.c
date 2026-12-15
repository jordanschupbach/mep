#include "prolog_lsp_diagnostics.h"

#include <stdlib.h>
#include <string.h>

#include "base/map.h"
#include "prolog_lsp_text.h"

static PrologDiagnostic diagnostic_at(TSNode node, const char *code, bool warning) {
    const TSPoint a = ts_node_start_point(node), b = ts_node_end_point(node);
    return (PrologDiagnostic){(int)a.row, (int)a.column, (int)b.row, (int)b.column, code, {0}, warning};
}

static PrologDiagnostic missing(TSNode node) {
    PrologDiagnostic diag = diagnostic_at(node, "missing", false);
    diag.end_line = diag.line;
    diag.end_col = diag.col;
    const char *type = ts_node_type(node);
    const char *token = NULL;
    if (!strcmp(type, "end")) token = "`.` (end of clause)";
    else if (!strcmp(type, "close")) token = "`)`";
    else if (!strcmp(type, "close_list")) token = "`]`";
    else if (!strcmp(type, "close_curly")) token = "`}`";
    diag.message = token ? str_printf("syntax error: missing %s", token) : str_printf("syntax error: missing `%s`", type);
    return diag;
}

static PrologDiagnostic syntax_error(const PrologSource *source, TSNode node) {
    PrologDiagnostic diag = diagnostic_at(node, "syntax-error", false);
    const StrView line = prolog_lsp_source_line(source, ts_node_start_point(node).row);
    if (diag.end_line > diag.line) {
        diag.end_line = diag.line;
        diag.end_col = (int)line.len;
    }
    const StrView near = sv_trim(sv_sub(line, (size_t)diag.col, 30));
    diag.message = str_from_cstr("syntax error");
    if (near.len) {
        str_append_cstr(&diag.message, " near `");
        str_append(&diag.message, near);
        str_push(&diag.message, '`');
    }
    return diag;
}

static bool nested_error(TSNode node) {
    if (ts_node_end_point(node).row <= ts_node_start_point(node).row) return false;
    PrologNodes children = prolog_node_children(node);
    bool found = false;
    for (size_t i = 0; i < children.len && !found; ++i) {
        const TSNode child = children.items[i];
        found = ts_node_is_error(child) || ts_node_is_missing(child) || ts_node_has_error(child);
    }
    prolog_nodes_free(&children);
    return found;
}

static void collect_errors(PrologDiagnostics *out, const PrologSource *source, TSNode node, int depth) {
    if (out->len >= 100 || depth > 500) return;
    if (ts_node_is_missing(node)) {
        array_push(out, missing(node));
        return;
    }
    const bool error = ts_node_is_error(node);
    if (error && !nested_error(node)) {
        array_push(out, syntax_error(source, node));
        return;
    }
    if (!error && !ts_node_has_error(node)) return;
    TSTreeCursor cursor = ts_tree_cursor_new(node);
    if (ts_tree_cursor_goto_first_child(&cursor)) {
        do {
            collect_errors(out, source, ts_tree_cursor_current_node(&cursor), depth + 1);
        } while (ts_tree_cursor_goto_next_sibling(&cursor));
    }
    ts_tree_cursor_delete(&cursor);
}

typedef struct {
    size_t count;
    TSNode first, second;
} VariableUse;

static void append_code(Str *out, StrView name) {
    Str code = prolog_lsp_code_span(name);
    str_append(out, str_view(&code));
    str_free(&code);
}

static PrologDiagnostic singleton(TSNode node, StrView name, bool marked) {
    PrologDiagnostic diag = diagnostic_at(node, marked ? "multiton" : "singleton", true);
    diag.message = str_from_cstr(marked ? "singleton-marked variable " : "singleton variable ");
    append_code(&diag.message, name);
    if (marked) {
        str_append_cstr(&diag.message, " appears more than once");
    } else {
        Str ignored = str_from_cstr("_");
        str_append(&ignored, name);
        str_append_cstr(&diag.message, " (use ");
        append_code(&diag.message, str_view(&ignored));
        str_append_cstr(&diag.message, " or `_` if it is unused)");
        str_free(&ignored);
    }
    return diag;
}

static void check_variables(PrologDiagnostics *out, StrView source, TSNode clause, int *warnings) {
    PrologNodes variables = prolog_node_variables(clause);
    if (!variables.len) {
        prolog_nodes_free(&variables);
        return;
    }
    StrMap uses;
    strmap_init(&uses, sizeof(VariableUse));
    for (size_t i = 0; i < variables.len; ++i) {
        const TSNode var = variables.items[i];
        const StrView spelling = prolog_node_text(source, var);
        if (!spelling.len || sv_eq_cstr(spelling, "_")) continue;
        VariableUse *use = strmap_put(&uses, spelling, NULL);
        if (!use->count) use->first = var;
        else if (use->count == 1) use->second = var;
        ++use->count;
    }
    size_t *order = strmap_sorted_order(&uses);
    for (size_t i = 0; i < strmap_len(&uses) && *warnings < 200; ++i) {
        const StrView name = strmap_key_at(&uses, order[i]);
        const VariableUse *use = strmap_value_at(&uses, order[i]);
        const bool marked = name.ptr[0] == '_';
        if (!marked && use->count == 1) {
            array_push(out, singleton(use->first, name, false));
            ++*warnings;
        } else if (marked && use->count > 1 && name.len > 1 && name.ptr[1] != '_') {
            array_push(out, singleton(use->second, name, true));
            ++*warnings;
        }
    }
    free(order);
    strmap_free(&uses);
    prolog_nodes_free(&variables);
}

static PrologDiagnostic separated_clause(const PrologSource *source, const PrologClauseOrder *entry,
                                         const PrologPredicate *predicate) {
    const int line = entry->line;
    PrologDiagnostic diag = {line, 0, line, (int)prolog_lsp_source_line(source, (size_t)line).len, "discontiguous", {0}, true};
    Str indicator = predicate ? prolog_lsp_indicator(str_view(&predicate->name), predicate->arity, predicate->dcg)
                              : str_from(str_view(&entry->key));
    diag.message = str_from_cstr("clauses of ");
    append_code(&diag.message, str_view(&indicator));
    str_appendf(&diag.message, " are not together (first at line %d; declare `:- discontiguous ",
                (predicate ? predicate->line : 0) + 1);
    str_append(&diag.message, str_view(&indicator));
    str_append_cstr(&diag.message, ".`)");
    str_free(&indicator);
    return diag;
}

static void check_clause_order(PrologDiagnostics *out, const PrologSource *source, const PrologDeclarations *file,
                               int warnings) {
    StrMap closed, reported;
    strmap_init(&closed, sizeof(bool));
    strmap_init(&reported, sizeof(bool));
    StrView previous = SV_LIT("");
    for (size_t i = 0; i < file->order.len && warnings < 200; ++i) {
        const PrologClauseOrder *entry = &file->order.items[i];
        const StrView key = str_view(&entry->key);
        if (sv_eq(key, previous)) continue;
        if (previous.len) strmap_put(&closed, previous, NULL);
        previous = key;
        if (!strmap_has(&closed, key) || strmap_has(&reported, key) || strmap_has(&file->lookup.discontiguous, key) ||
            sv_find_char(key, ':', 0) != SV_NPOS) continue;
        const int index = prolog_predicate_index_find(&file->lookup, key);
        const PrologPredicate *p = index < 0 ? NULL : &file->predicates.items[index];
        const StrView declared = prolog_predicate_index_declaration(&file->lookup, key);
        if (p && (sv_eq_cstr(declared, "dynamic") || sv_eq_cstr(declared, "multifile"))) continue;
        array_push(out, separated_clause(source, entry, p));
        strmap_put(&reported, key, NULL);
        ++warnings;
    }
    strmap_free(&reported);
    strmap_free(&closed);
}

PrologDiagnostics prolog_lsp_tree_diagnostics(const PrologSource *source, const PrologDeclarations *file) {
    PrologDiagnostics out = ARRAY_INIT;
    int warnings = 0;
    if (!source->tree) return out;
    const TSNode root = ts_tree_root_node(source->tree);
    collect_errors(&out, source, root, 0);
    TSTreeCursor cursor = ts_tree_cursor_new(root);
    if (ts_tree_cursor_goto_first_child(&cursor)) {
        do {
            const TSNode clause = ts_tree_cursor_current_node(&cursor);
            if (prolog_node_is(clause, "clause_term") && !ts_node_has_error(clause))
                check_variables(&out, str_view(&source->text), clause, &warnings);
        } while (warnings < 200 && ts_tree_cursor_goto_next_sibling(&cursor));
    }
    ts_tree_cursor_delete(&cursor);
    if (warnings < 200) check_clause_order(&out, source, file, warnings);
    return out;
}

void prolog_lsp_tree_diagnostics_free(PrologDiagnostics *diagnostics) {
    for (size_t i = 0; i < diagnostics->len; ++i) str_free(&diagnostics->items[i].message);
    array_free(diagnostics);
}

enum { DIAGNOSTIC_ERROR = 1, DIAGNOSTIC_WARNING = 2, DIAGNOSTIC_INFORMATION = 3 };

Str prolog_lsp_format_diagnostic(StrView path, int line, int col, int severity, StrView code, StrView message) {
    const char *level = "hint";
    switch (severity) {
        case DIAGNOSTIC_ERROR: level = "error"; break;
        case DIAGNOSTIC_WARNING: level = "warning"; break;
        case DIAGNOSTIC_INFORMATION: level = "info"; break;
    }
    Str out = str_from(path);
    str_appendf(&out, ":%lld:%lld: %s: ", (long long)line + 1, (long long)col + 1, level);
    str_append(&out, message);
    str_append_cstr(&out, " [");
    str_append(&out, code);
    str_push(&out, ']');
    return out;
}

bool prolog_lsp_diagnostic_fails(int severity) {
    return severity == DIAGNOSTIC_ERROR || severity == DIAGNOSTIC_WARNING;
}
