#include "octave_lsp_diagnostics.h"

#include "base/mem.h"
#include "base/sort.h"
#include "m_dialect.h"

#include <string.h>

typedef struct LocalUse {
    bool read, written;
    int first_write;
} LocalUse;

static int compare_position(const void *left, const void *right, void *context) {
    (void)context;
    const OctaveLspRange *a = &((const OctaveLspNativeDiagnostic *)left)->range;
    const OctaveLspRange *b = &((const OctaveLspNativeDiagnostic *)right)->range;
    if (a->line != b->line) return a->line < b->line ? -1 : 1;
    if (a->col != b->col) return a->col < b->col ? -1 : 1;
    return 0;
}

static void push_diagnostic(const OctaveLspDiagnosticInput *input, OctaveLspDiagnosticsList *out,
                            OctaveLspNativeDiagnostic diagnostic) {
    const size_t line = (size_t)diagnostic.range.line;
    if (line < input->line_count && sv_find(input->lines[line], SV_LIT("%#ok"), 0) != SV_NPOS) {
        str_free(&diagnostic.message);
        return;
    }
    array_push(out, diagnostic);
}

static void syntax_diagnostic(const OctaveLspDiagnosticInput *input, OctaveLspDiagnosticsList *out) {
    OctaveLspNativeDiagnostic diagnostic = {.severity = OCTAVE_LSP_ERROR, .code = "syntax-error"};
    str_set(&diagnostic.message, input->error);
    const OctaveLexToken *token = NULL;
    if (input->error_tok >= 0 && (size_t)input->error_tok < input->original_tokens->len)
        token = &input->original_tokens->items[input->error_tok];
    if (token && !token->synthetic && token->kind != OCTAVE_TOKEN_Eof && token->end > token->begin) {
        octave_lsp_token_range(token, &diagnostic.range);
    } else {
        const int last = input->line_count ? (int)input->line_count - 1 : 0;
        const int line = input->error_line > 0 ? input->error_line - 1 : 0;
        diagnostic.range.line = diagnostic.range.end_line = line < last ? line : last;
        const int length = input->line_count ? (int)input->lines[diagnostic.range.line].len : 0;
        const int col = input->error_col > 0 ? input->error_col - 1 : 0;
        if (col >= length) {
            diagnostic.range.col = length ? length - 1 : 0;
            diagnostic.range.end_col = length;
        } else {
            diagnostic.range.col = col;
            diagnostic.range.end_col = col + 1;
        }
    }
    array_push(out, diagnostic);
}

static void unused_locals(const OctaveLspDiagnosticInput *input, OctaveLspDiagnosticsList *out) {
    const OctaveLspScopes *analysis = input->analysis;
    const size_t count = analysis->scopes.len;
    StrMap *uses = xcalloc(count, sizeof(*uses));
    bool *dynamic = xcalloc(count, sizeof(*dynamic));
    for (size_t i = 0; i < count; ++i) {
        strmap_init(&uses[i], sizeof(LocalUse));
        const OctaveLspScope *scope = &analysis->scopes.items[i];
        if (scope->dynamic) {
            for (int j = (int)i; j >= 0 && !dynamic[j]; j = analysis->scopes.items[j].parent) dynamic[j] = true;
        }
    }
    for (size_t i = 0; i < analysis->occ.len; ++i) {
        const OctaveLspOccurrence *occ = &analysis->occ.items[i];
        const StrView name = str_view(&input->tokens->items[occ->tok].text);
        const int owner = octave_lsp_scope_resolve(analysis, name, occ->scope);
        if (owner < 0) continue;
        const OctaveLspScope *scope = &analysis->scopes.items[owner];
        if (scope->fn < 0 || scope->anon || dynamic[owner]) continue;
        const unsigned excluded =
            OCTAVE_LSP_PARAMETER | OCTAVE_LSP_OUTPUT | OCTAVE_LSP_GLOBAL | OCTAVE_LSP_LOOP_VARIABLE;
        if (octave_lsp_scope_flags(scope, name) & excluded) continue;
        if (sv_eq_cstr(name, "ans") || sv_eq_cstr(name, "varargout") || sv_eq_cstr(name, "varargin")) continue;
        LocalUse *use = strmap_put(&uses[owner], name, NULL);
        if (occ->read) use->read = true;
        if (occ->write && !use->written) {
            use->written = true;
            use->first_write = occ->tok;
        }
    }
    for (size_t i = 0; i < count; ++i) {
        const StrMap *map = &uses[i];
        size_t *order = strmap_sorted_order(map);
        for (size_t k = 0; k < strmap_len(map); ++k) {
            const size_t j = order[k];
            const LocalUse *use = strmap_value_at(map, j);
            if (!use->written || use->read) continue;
            OctaveLspNativeDiagnostic diagnostic = {
                .severity = OCTAVE_LSP_HINT,
                .code = "unused-local",
                .unnecessary = true,
            };
            octave_lsp_token_range(&input->tokens->items[use->first_write], &diagnostic.range);
            str_push(&diagnostic.message, '\'');
            str_append(&diagnostic.message, strmap_key_at(map, j));
            str_append(&diagnostic.message, SV_LIT("' is assigned but never used"));
            push_diagnostic(input, out, diagnostic);
        }
        free(order);
        strmap_free(&uses[i]);
    }
    free(dynamic);
    free(uses);
}

static bool node_range(const OctaveLspDiagnosticInput *input, int index, OctaveLspRange *range) {
    return octave_lsp_node_range(&input->nodes->items[index], input->tokens, input->line_starts,
                                 input->line_start_count, range);
}

void octave_lsp_diagnostics(const OctaveLspDiagnosticInput *input, OctaveLspDiagnosticsList *out) {
    if (strcmp(m_dialect(input->source), "objc") == 0) return;
    if (input->error.len) {
        syntax_diagnostic(input, out);
        return;
    }
    unused_locals(input, out);
    for (size_t i = 0; i < input->analysis->unreachable.len; ++i) {
        OctaveLspNativeDiagnostic diagnostic = {
            .severity = OCTAVE_LSP_HINT,
            .code = "unreachable-code",
            .unnecessary = true,
        };
        if (!node_range(input, input->analysis->unreachable.items[i], &diagnostic.range)) continue;
        str_set(&diagnostic.message, SV_LIT("unreachable code"));
        push_diagnostic(input, out, diagnostic);
    }
    for (size_t i = 0; i < input->analysis->duplicate_cases.len; ++i) {
        const OctaveLspCasePair pair = input->analysis->duplicate_cases.items[i];
        OctaveLspNativeDiagnostic diagnostic = {.severity = OCTAVE_LSP_WARNING, .code = "duplicate-case"};
        if (!node_range(input, pair.first, &diagnostic.range)) continue;
        OctaveLspRange first = {0};
        node_range(input, pair.second, &first);
        str_appendf(&diagnostic.message, "this case label repeats the one on line %d; only the first is ever taken",
                    first.line + 1);
        push_diagnostic(input, out, diagnostic);
    }
    // Preserve the old diagnostic order when two hints share a position.
    sort_like_std(out->items, out->len, sizeof(*out->items), compare_position, NULL);
}

void octave_lsp_diagnostics_free(OctaveLspDiagnosticsList *out) {
    for (size_t i = 0; i < out->len; ++i) str_free(&out->items[i].message);
    array_free(out);
}

void octave_lsp_format_diagnostic(StrView path, const OctaveLspRange *range, int severity, StrView message,
                                  StrView code, Str *out) {
    const char *level = severity == OCTAVE_LSP_ERROR         ? "error"
                        : severity == OCTAVE_LSP_WARNING     ? "warning"
                        : severity == OCTAVE_LSP_INFORMATION ? "info"
                                                             : "hint";
    str_set(out, path);
    str_appendf(out, ":%d:%d: %s: ", range->line + 1, range->col + 1, level);
    str_append(out, message);
    str_append(out, SV_LIT(" ["));
    str_append(out, code);
    str_push(out, ']');
}

bool octave_lsp_diagnostic_fails(int severity) {
    return severity == OCTAVE_LSP_ERROR || severity == OCTAVE_LSP_WARNING;
}
