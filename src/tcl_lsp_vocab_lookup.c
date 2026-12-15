#include "tcl_lsp_vocab_lookup.h"

static TclVocabGroup group_of(const TclLspApi *api) {
    const StrView kind = sv_from_cstr(api->kind);
    if (sv_eq_cstr(kind, "subcommand")) return TCL_VOCAB_SUBCOMMAND;
    if (sv_eq_cstr(kind, "function")) return TCL_VOCAB_FUNCTION;
    if (sv_eq_cstr(kind, "variable")) return TCL_VOCAB_VARIABLE;
    return TCL_VOCAB_COMMAND;
}

// The generator emits commands, subcommands, functions, then variables, each sorted by name.
static size_t lower_bound(const TclLspApi *api, size_t count, TclVocabGroup group, StrView name) {
    size_t lo = 0, hi = count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const TclVocabGroup g = group_of(&api[mid]);
        if (g < group || (g == group && sv_cmp(sv_from_cstr(api[mid].name), name) < 0))
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

const TclLspApi *tcl_lsp_vocab_group(TclVocabGroup group, size_t *count) {
    size_t size;
    const TclLspApi *api = TclLspApiTable(&size);
    const size_t start = lower_bound(api, size, group, (StrView){0});
    const size_t end = group == TCL_VOCAB_VARIABLE ? size :
                       lower_bound(api, size, (TclVocabGroup)(group + 1), (StrView){0});
    *count = end - start;
    return api + start;
}

const TclLspApi *tcl_lsp_vocab_find(TclVocabGroup group, StrView name) {
    size_t count;
    const TclLspApi *api = TclLspApiTable(&count);
    const size_t i = lower_bound(api, count, group, name);
    return i < count && group_of(&api[i]) == group && sv_eq_cstr(name, api[i].name) ? &api[i] : NULL;
}

const TclLspApi *tcl_lsp_vocab_subcommands(StrView ensemble, size_t *count) {
    size_t size;
    const TclLspApi *api = TclLspApiTable(&size);
    Str prefix = str_from(ensemble);
    str_push(&prefix, ' ');
    const StrView name = str_view(&prefix);
    const size_t start = lower_bound(api, size, TCL_VOCAB_SUBCOMMAND, name);
    size_t i = start;
    while (i < size && group_of(&api[i]) == TCL_VOCAB_SUBCOMMAND &&
           sv_starts_with(sv_from_cstr(api[i].name), name)) ++i;
    str_free(&prefix);
    *count = i - start;
    return api + start;
}

StrView tcl_lsp_vocab_subname(const TclLspApi *api) {
    const StrView name = sv_from_cstr(api->name);
    const size_t split = sv_find_char(name, ' ', 0);
    return split == SV_NPOS ? (StrView){0} : sv_sub(name, split + 1, name.len - split - 1);
}

const TclLspApi *tcl_lsp_vocab_resolve(StrView ensemble, StrView word) {
    if (!word.len) return NULL;
    size_t count;
    const TclLspApi *rows = tcl_lsp_vocab_subcommands(ensemble, &count);
    const TclLspApi *found = NULL;
    bool ambiguous = false;
    for (size_t i = 0; i < count; ++i) {
        const StrView name = tcl_lsp_vocab_subname(&rows[i]);
        if (sv_eq(name, word)) return &rows[i];
        if (sv_starts_with(name, word)) {
            if (found) ambiguous = true;
            found = &rows[i];
        }
    }
    return ambiguous ? NULL : found;
}

void tcl_lsp_vocab_doc(StrView name, Str *out) {
    if (sv_starts_with(name, SV_LIT("::"))) name = sv_sub(name, 2, name.len - 2);
    const TclLspApi *api = tcl_lsp_vocab_find(TCL_VOCAB_COMMAND, name);
    if (!api) api = tcl_lsp_vocab_find(TCL_VOCAB_SUBCOMMAND, name);
    if (!api) {
        const size_t split = sv_find_char(name, ' ', 0);
        if (split != SV_NPOS) api = tcl_lsp_vocab_resolve(sv_sub(name, 0, split), sv_sub(name, split + 1, name.len - split - 1));
    }
    if (!api) return;
    str_append_cstr(out, api->usage);
    str_push(out, '\n');
    if (api->doc && *api->doc) {
        str_push(out, '\n');
        str_append_cstr(out, api->doc);
        str_push(out, '\n');
    }
    if (sv_eq_cstr(sv_from_cstr(api->kind), "ensemble")) {
        size_t count;
        const TclLspApi *rows = tcl_lsp_vocab_subcommands(name, &count);
        if (count) str_append_cstr(out, "\nSubcommands:\n");
        for (size_t i = 0; i < count; ++i) {
            str_append_cstr(out, "  ");
            str_append_cstr(out, rows[i].usage);
            str_push(out, '\n');
        }
    }
}
