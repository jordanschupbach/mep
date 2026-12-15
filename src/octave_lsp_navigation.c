#include "octave_lsp_navigation.h"

#include <ctype.h>

typedef ARRAY(int) MatchTokens;

static int compare_index(const void *left, const void *right) {
    const int a = *(const int *)left, b = *(const int *)right;
    return (a > b) - (a < b);
}

void octave_lsp_name_range(const OctaveLexToken *token, OctaveLspRange *range) {
    octave_lsp_token_range(token, range);
    if (token->kind == OCTAVE_TOKEN_FcnHandle) ++range->col;
    if (token->kind == OCTAVE_TOKEN_Name && token->end - token->begin > (int)token->text.len) {
        range->end_col = range->col + (int)token->text.len;
    }
}

bool octave_lsp_is_identifier(StrView name) {
    if (!name.len || (!isalpha((unsigned char)name.ptr[0]) && name.ptr[0] != '_')) return false;
    for (size_t i = 1; i < name.len; ++i)
        if (!isalnum((unsigned char)name.ptr[i]) && name.ptr[i] != '_') return false;
    return true;
}

static const OctaveLspFunction *find_function(const OctaveLspScopes *analysis, StrView name, int tok) {
    const OctaveLspFunction *own_token = NULL;
    for (size_t i = 0; i < analysis->functions.len; ++i) {
        const OctaveLspFunction *function = &analysis->functions.items[i];
        if (sv_eq(function->name, name)) return function;
        if (function->name_tok == tok) own_token = function;
    }
    return own_token;
}

static void add_reference(OctaveLspNameMatch *match, const OctaveLexToken *token, bool definition) {
    OctaveLspNativeReference reference = {.is_definition = definition};
    octave_lsp_name_range(token, &reference.range);
    array_push(&match->references, reference);
}

static void match_variable(const OctaveTokenBuffer *tokens, const OctaveLspScopes *analysis,
                           StrView name, int owner, OctaveLspNameMatch *match) {
    MatchTokens hits = {0};
    int definition = -1;
    for (size_t i = 0; i < analysis->occ.len; ++i) {
        const OctaveLspOccurrence *occ = &analysis->occ.items[i];
        const OctaveLexToken *token = &tokens->items[occ->tok];
        if (occ->command || occ->handle || !sv_eq(str_view(&token->text), name)) continue;
        if (octave_lsp_scope_resolve(analysis, name, occ->scope) != owner) continue;
        array_push(&hits, occ->tok);
        if (occ->write && definition < 0) definition = occ->tok;
    }
    if (definition >= 0) {
        match->has_definition = true;
        octave_lsp_name_range(&tokens->items[definition], &match->definition);
    }
    for (size_t i = 0; i < hits.len; ++i) {
        const int tok = hits.items[i];
        const int last = analysis->tok_occ.items[tok];
        add_reference(match, &tokens->items[tok], tok == definition || (last >= 0 && analysis->occ.items[last].write));
    }
    array_free(&hits);
}

static void match_function(const OctaveTokenBuffer *tokens, const OctaveLspScopes *analysis,
                           StrView name, int selected, OctaveLspNameMatch *match) {
    const OctaveLspFunction *function = find_function(analysis, name, selected);
    if (!function) return;
    MatchTokens hits = {0};
    if (function->name_tok >= 0) {
        match->has_definition = true;
        octave_lsp_name_range(&tokens->items[function->name_tok], &match->definition);
        array_push(&hits, function->name_tok);
    }
    for (size_t i = 0; i < analysis->occ.len; ++i) {
        const OctaveLspOccurrence *occ = &analysis->occ.items[i];
        if (!sv_eq(str_view(&tokens->items[occ->tok].text), name)) continue;
        if (!occ->command && !occ->handle && octave_lsp_scope_resolve(analysis, name, occ->scope) >= 0) continue;
        array_push(&hits, occ->tok);
    }
    if (hits.len > 1) qsort(hits.items, hits.len, sizeof(*hits.items), compare_index);
    for (size_t i = 0; i < hits.len; ++i) {
        const int tok = hits.items[i];
        if (i && tok == hits.items[i - 1]) continue;
        add_reference(match, &tokens->items[tok], tok == function->name_tok);
    }
    array_free(&hits);
}

void octave_lsp_match_name(const OctaveTokenBuffer *tokens, const OctaveLspScopes *analysis,
                           int line, int col, OctaveLspNameMatch *match) {
    *match = (OctaveLspNameMatch){0};
    const int selected = octave_lsp_token_at(tokens, line, col);
    if (selected < 0) return;
    const OctaveLexToken *token = &tokens->items[selected];
    if (token->kind != OCTAVE_TOKEN_Name && token->kind != OCTAVE_TOKEN_FcnHandle) return;
    const StrView name = str_view(&token->text);
    const int index = analysis->tok_occ.items[selected];
    int owner = -1;
    if (index >= 0 && token->kind == OCTAVE_TOKEN_Name) {
        const OctaveLspOccurrence *occ = &analysis->occ.items[index];
        if (!occ->command) owner = octave_lsp_scope_resolve(analysis, name, occ->scope);
    }
    if (owner >= 0) match_variable(tokens, analysis, name, owner, match);
    else match_function(tokens, analysis, name, selected, match);
    if (match->references.len) {
        octave_lsp_name_range(token, &match->selected);
        match->placeholder = name;
    }
}

bool octave_lsp_match_rename(const OctaveTokenBuffer *tokens, const OctaveLspScopes *analysis,
                             int line, int col, bool syntax_ok, StrView name, OctaveLspNameMatch *match, Str *error) {
    if (!octave_lsp_is_identifier(name) || octave_keyword(name)) {
        *match = (OctaveLspNameMatch){0};
        str_set(error, SV_LIT("'"));
        str_append(error, name);
        str_append(error, SV_LIT("' is not a valid Octave name"));
        return false;
    }
    octave_lsp_match_name(tokens, analysis, line, col, match);
    if (!match->references.len) {
        str_set(error, SV_LIT("nothing to rename here"));
        return false;
    }
    if (!syntax_ok) {
        str_set(error, SV_LIT("the file has a syntax error; fix it before renaming"));
        return false;
    }
    return true;
}
