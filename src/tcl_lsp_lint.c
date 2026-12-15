#include "tcl_lsp_lint.h"

#include "tcl_parse_scan.h"
#include "tcl_lsp_vocab_lookup.h"

#include <ctype.h>

StrView tcl_lsp_var_base(StrView name) {
    const size_t bracket = sv_find_char(name, '(', 0);
    return bracket == SV_NPOS ? name : sv_sub(name, 0, bracket);
}

bool tcl_lsp_local_name(StrView name) {
    return name.len && tcl_lsp_name_tail(name) == 0;
}

size_t tcl_lsp_lint_value_argument(StrView command, StrView label, size_t count) {
    if (!count) return SIZE_MAX;
    if (count == 2 && (sv_eq_cstr(command, "return") || sv_eq_cstr(command, "llength"))) return 1;
    if (count == 4 && sv_eq_cstr(command, "lrange")) return 1;
    if (count >= 2 && (sv_eq_cstr(command, "lindex") || sv_eq_cstr(command, "join"))) return 1;
    if (count >= 2 && sv_eq_cstr(command, "lsort")) return count - 1;
    if (count == 3 && sv_eq_cstr(label, "string length")) return 2;
    if (count >= 3 && (sv_eq_cstr(label, "dict get") || sv_eq_cstr(label, "dict exists"))) return 2;
    return SIZE_MAX;
}

bool tcl_lsp_lint_missing_dollar(StrView name, int start, const TclLspVarSite *sites, size_t count) {
    if (!tcl_lsp_plain_name(name) || isdigit((unsigned char)name.ptr[0])) return false;
    for (size_t i = 0; i < count; ++i)
        if (sites[i].def && sites[i].start < start) return true;
    return false;
}

static bool recorded_site(const TclLspVarSite *sites, size_t count, size_t offset) {
    for (size_t i = 0; i < count; ++i)
        if ((size_t)sites[i].start == offset) return true;
    return false;
}

bool tcl_lsp_lint_unused(StrView text, int start, int end, StrView name,
                         const TclLspVarSite *sites, size_t count) {
    if (!count || !name.len || start < 0 || end <= start) return false;
    size_t pos = (size_t)start;
    while ((pos = sv_find(text, name, pos)) != SV_NPOS && pos < (size_t)end) {
        const size_t after = pos + name.len;
        const bool prefix = pos && tcl_parse_is_bareword(text.ptr[pos - 1]);
        const bool suffix = after < text.len && tcl_parse_is_bareword(text.ptr[after]);
        if (!prefix && !suffix && !recorded_site(sites, count, pos)) return false;
        ++pos;
    }
    return true;
}

bool tcl_lsp_lint_arity_visible(bool shadowed, bool extended, StrView code, StrView subcommand) {
    return !shadowed && !extended &&
           !(sv_eq_cstr(code, "unknown-subcommand") && tcl_lsp_new_subcommand(subcommand));
}

void tcl_lsp_lint_subcommand_message(Str *out, StrView word, const StrView *options, size_t count) {
    str_append_cstr(out, "unknown or ambiguous subcommand \"");
    str_append(out, word);
    str_append_cstr(out, "\": must be ");
    for (size_t i = 0; i < count; ++i) {
        if (i) str_append_cstr(out, i + 1 == count ? ", or " : ", ");
        str_append(out, options[i]);
    }
}

void tcl_lsp_lint_wrong_args_message(Str *out, StrView usage) {
    str_append_cstr(out, "wrong # args: should be \"");
    str_append(out, usage);
    str_push(out, '"');
}

void tcl_lsp_lint_missing_dollar_message(Str *out, StrView name) {
    str_push(out, '"');
    str_append(out, name);
    str_append_cstr(out, "\" is a variable here: did you mean \"$");
    str_append(out, name);
    str_append_cstr(out, "\"?");
}

void tcl_lsp_lint_unused_message(Str *out, StrView name) {
    str_append_cstr(out, "variable \"");
    str_append(out, name);
    str_append_cstr(out, "\" is set but never read");
}

typedef ARRAY(TclLspDiagRow) Diagnostics;

typedef struct {
    Str command, subcommand;
    TclLspDiagRow row;
} PendingDiag;

typedef ARRAY(PendingDiag) PendingDiags;

struct TclLspLint {
    Diagnostics rows;
    PendingDiags pending;
    StrMap shadowed, extended;
    IntMap syntax_offsets;
};

TclLspLint *tcl_lsp_lint_new(void) {
    TclLspLint *lint = calloc(1, sizeof(*lint));
    if (!lint) abort();
    strmap_init(&lint->shadowed, sizeof(char));
    strmap_init(&lint->extended, sizeof(char));
    intmap_init(&lint->syntax_offsets, sizeof(char));
    return lint;
}

static void diag_free(TclLspDiagRow *row) {
    str_free(&row->code);
    str_free(&row->message);
}

static void pending_free(PendingDiag *pending) {
    str_free(&pending->command);
    str_free(&pending->subcommand);
    diag_free(&pending->row);
}

void tcl_lsp_lint_free(TclLspLint *lint) {
    if (!lint) return;
    for (size_t i = 0; i < lint->rows.len; ++i) diag_free(&lint->rows.items[i]);
    for (size_t i = 0; i < lint->pending.len; ++i) pending_free(&lint->pending.items[i]);
    array_free(&lint->rows);
    array_free(&lint->pending);
    strmap_free(&lint->shadowed);
    strmap_free(&lint->extended);
    intmap_free(&lint->syntax_offsets);
    free(lint);
}

void tcl_lsp_lint_add(TclLspLint *lint, int start, int end, TclLspDiagSeverity severity,
                     StrView code, StrView message, bool unnecessary) {
    const TclLspDiagRow row = {start, end < start ? start : end, severity,
                               str_from(code), str_from(message), unnecessary};
    array_push(&lint->rows, row);
}

void tcl_lsp_lint_syntax(TclLspLint *lint, StrView source, int position, StrView message) {
    const int size = (int)source.len;
    const int start = position < 0 ? 0 : position > size ? size : position;
    bool added;
    intmap_put(&lint->syntax_offsets, (uint64_t)start, &added);
    if (!added) return;
    const int end = start < size ? start + 1 : start;
    Str cleaned = str_from(message);
    for (size_t i = 0; i < cleaned.len; ++i)
        if (cleaned.ptr[i] == '\n') cleaned.ptr[i] = ' ';
    const TclLspDiagRow row = {start, end, TCL_LSP_DIAG_ERROR,
                               str_from(SV_LIT("syntax-error")), cleaned, false};
    array_push(&lint->rows, row);
}

void tcl_lsp_lint_shadow(TclLspLint *lint, StrView name) {
    strmap_put(&lint->shadowed, name, NULL);
}

void tcl_lsp_lint_extend(TclLspLint *lint, StrView name) {
    strmap_put(&lint->extended, name, NULL);
}

void tcl_lsp_lint_defer(TclLspLint *lint, StrView command, StrView subcommand,
                        int start, int end, TclLspDiagSeverity severity, StrView code, StrView message) {
    const PendingDiag pending = {str_from(command), str_from(subcommand),
                                 {start, end, severity, str_from(code), str_from(message), false}};
    array_push(&lint->pending, pending);
}

void tcl_lsp_lint_finish(TclLspLint *lint) {
    for (size_t i = 0; i < lint->pending.len; ++i) {
        PendingDiag *pending = &lint->pending.items[i];
        const StrView command = str_view(&pending->command);
        if (tcl_lsp_lint_arity_visible(strmap_has(&lint->shadowed, command), strmap_has(&lint->extended, command),
                                        str_view(&pending->row.code), str_view(&pending->subcommand))) {
            array_push(&lint->rows, pending->row);
            pending->row = (TclLspDiagRow){0};
        }
        pending_free(pending);
    }
    array_free(&lint->pending);
}

TclLspDiagRow *tcl_lsp_lint_rows(const TclLspLint *lint, size_t *count) {
    *count = lint->rows.len;
    return lint->rows.items;
}

void tcl_lsp_lint_format(Str *out, StrView path, int line, int col, TclLspDiagSeverity severity,
                        StrView code, StrView message) {
    const char *label = severity == TCL_LSP_DIAG_ERROR ? "error" :
                        severity == TCL_LSP_DIAG_WARNING ? "warning" :
                        severity == TCL_LSP_DIAG_INFO ? "info" : "hint";
    str_append(out, path);
    str_appendf(out, ":%d:%d: %s: ", line + 1, col + 1, label);
    str_append(out, message);
    str_append_cstr(out, " [");
    str_append(out, code);
    str_push(out, ']');
}

bool tcl_lsp_lint_fails(TclLspDiagSeverity severity) {
    return severity == TCL_LSP_DIAG_ERROR || severity == TCL_LSP_DIAG_WARNING;
}

static void unknown_subcommand(TclLspLint *lint, StrView command, const TclLspArgument *word,
                               const TclLspApi *subs, size_t count) {
    TclLspWordViews options = ARRAY_INIT;
    for (size_t i = 0; i < count; ++i) array_push(&options, tcl_lsp_vocab_subname(&subs[i]));
    Str message = STR_INIT, full = str_from(command);
    str_push(&full, ' ');
    str_append(&full, word->value);
    tcl_lsp_lint_subcommand_message(&message, word->value, options.items, options.len);
    tcl_lsp_lint_defer(lint, command, str_view(&full), word->start, word->end, TCL_LSP_DIAG_WARNING,
                       SV_LIT("unknown-subcommand"), str_view(&message));
    str_free(&full);
    str_free(&message);
    array_free(&options);
}

void tcl_lsp_lint_command(TclLspLint *lint, const TclLspVarIndex *vars, const TclLspScopes *scopes,
                          int scope, StrView name, const TclLspArgument *args, size_t count) {
    if (!count) return;
    const TclLspScope *sc = tcl_lsp_scopes_get(scopes, scope);
    if (sv_starts_with(str_view(&sc->ns), SV_LIT("::tcl::"))) return;
    const TclLspApi *target = tcl_lsp_vocab_find(TCL_VOCAB_COMMAND, name);
    if (!target) target = tcl_lsp_vocab_find(TCL_VOCAB_SUBCOMMAND, name);
    if (!target) return;
    int nargs = (int)count - 1;
    StrView label = name;
    if (count >= 2 && args[1].literal && sv_eq_cstr(sv_from_cstr(target->kind), "ensemble")) {
        size_t sub_count;
        const TclLspApi *subs = tcl_lsp_vocab_subcommands(name, &sub_count);
        if (sub_count) {
            target = tcl_lsp_vocab_resolve(name, args[1].value);
            if (!target) {
                unknown_subcommand(lint, name, &args[1], subs, sub_count);
                return;
            }
            --nargs;
            label = sv_from_cstr(target->name);
        }
    }
    Str message = STR_INIT;
    if (!tcl_lsp_accepts_arity(target->mask, target->more, nargs)) {
        tcl_lsp_lint_wrong_args_message(&message, sv_from_cstr(target->usage));
        tcl_lsp_lint_defer(lint, name, (StrView){0}, args[0].start, args[count - 1].end,
                           TCL_LSP_DIAG_ERROR, SV_LIT("wrong-args"), str_view(&message));
        str_clear(&message);
    }
    if (sc->kind == TCL_SCOPE_PROC) {
        const size_t i = tcl_lsp_lint_value_argument(name, label, count);
        if (i < count && args[i].literal && !args[i].braced && !args[i].quoted) {
            const TclLspArgument *word = &args[i];
            const TclLspVariable *var = tcl_lsp_var_find(vars, scope, word->value);
            if (var && tcl_lsp_lint_missing_dollar(word->value, word->start, var->sites.items, var->sites.len)) {
                tcl_lsp_lint_missing_dollar_message(&message, word->value);
                tcl_lsp_lint_add(lint, word->start, word->end, TCL_LSP_DIAG_WARNING,
                                 SV_LIT("missing-dollar"), str_view(&message), false);
            }
        }
    }
    str_free(&message);
}

void tcl_lsp_lint_finish_variables(TclLspLint *lint, const TclLspVarIndex *vars,
                                   const TclLspScopes *scopes, StrView source) {
    Str message = STR_INIT;
    for (size_t i = 0; i < tcl_lsp_scopes_count(scopes); ++i) {
        const int scope = (int)i;
        const TclLspScope *sc = tcl_lsp_scopes_get(scopes, scope);
        if (sc->kind != TCL_SCOPE_PROC || sc->dynamic) continue;
        const size_t count = tcl_lsp_var_count(vars, scope);
        for (size_t j = 0; j < count; ++j) {
            StrView name;
            const TclLspVariable *v = tcl_lsp_var_row(vars, scope, j, &name);
            if (v->param || v->linked || v->read || v->other_def || !v->sites.len) continue;
            if (!tcl_lsp_lint_unused(source, sc->body_start, sc->body_end, name, v->sites.items, v->sites.len))
                continue;
            const TclLspVarSite site = v->sites.items[0];
            str_clear(&message);
            tcl_lsp_lint_unused_message(&message, name);
            tcl_lsp_lint_add(lint, site.start, site.end, TCL_LSP_DIAG_WARNING,
                             SV_LIT("unused-variable"), str_view(&message), true);
        }
    }
    str_free(&message);
}
