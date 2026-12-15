#include "fortran_lsp_complete.h"

#include "base/map.h"
#include "fortran_lsp_call.h"
#include "fortran_lsp_text.h"
#include "fortran_lsp_vocab.h"

static const char *const keywords[] = {
    "program", "end", "module", "submodule", "subroutine", "function", "contains", "use", "only", "implicit",
    "none", "integer", "real", "complex", "logical", "character", "double precision", "type", "class",
    "procedure", "interface", "abstract", "parameter", "allocatable", "pointer", "target", "dimension",
    "intent", "in", "out", "inout", "optional", "save", "public", "private", "protected", "value", "volatile",
    "external", "intrinsic", "if", "then", "else", "elseif", "endif", "do", "while", "concurrent", "enddo",
    "select", "case", "default", "where", "elsewhere", "forall", "associate", "block", "critical", "cycle",
    "exit", "return", "stop", "error stop", "call", "allocate", "deallocate", "nullify", "print", "read",
    "write", "open", "close", "inquire", "format", "go to", "continue", "result", "recursive", "pure",
    "elemental", "impure", "bind", "extends", "deferred", "nopass", "pass", "generic", "final", "sequence",
    "import", "kind", "len", "data", "common", "namelist", "equivalence", "entry", "include", "enum",
    "enumerator", "rank", "is", "contiguous", "asynchronous", "codimension", "sync all", "lock", "unlock"};

struct FortranCompletionFilter {
    StrMap seen;
    Str prefix;
};

bool fortran_completion_accept(FortranCompletionFilter *filter, StrView name) {
    if (name.len < filter->prefix.len ||
        !sv_eq_ignore_ascii_case(sv_sub(name, 0, filter->prefix.len), str_view(&filter->prefix))) return false;
    Str key = str_from(name);
    str_ascii_lower(&key);
    bool added;
    strmap_put(&filter->seen, str_view(&key), &added);
    str_free(&key);
    return added;
}

static void vocabulary(const FortranCompletionSource *source, FortranCompletionFilter *filter,
                       bool modules, int start, int end) {
    size_t count;
    const FortranVocabEntry *entries = FortranVocab(&count);
    for (size_t i = 0; i < count; i++) {
        const FortranVocabEntry *entry = &entries[i];
        StrView name = sv_from_cstr(entry->name);
        if (modules) {
            if (entry->kind == FORTRAN_VOCAB_MODULE && fortran_completion_accept(filter, name)) {
                source->item(source->ctx, name, FORTRAN_COMPLETE_MODULE_KIND, SV_LIT("intrinsic module"),
                             sv_from_cstr(entry->summary), start, end);
            }
        } else {
            if (entry->kind == FORTRAN_VOCAB_MODULE || entry->kind == FORTRAN_VOCAB_KEYWORD ||
                !fortran_completion_accept(filter, name)) continue;
            FortranCompletionKind kind = entry->kind == FORTRAN_VOCAB_CONSTANT ? FORTRAN_COMPLETE_CONSTANT :
                                         entry->kind == FORTRAN_VOCAB_TYPE ? FORTRAN_COMPLETE_STRUCT :
                                                                           FORTRAN_COMPLETE_FUNCTION;
            source->item(source->ctx, name, kind, fortran_signature_first_line(sv_from_cstr(entry->signature)),
                         sv_from_cstr(entry->summary), start, end);
        }
    }
    if (modules) return;
    for (size_t i = 0; i < sizeof keywords / sizeof *keywords; i++) {
        StrView name = sv_from_cstr(keywords[i]);
        if (fortran_completion_accept(filter, name)) {
            source->item(source->ctx, name, FORTRAN_COMPLETE_KEYWORD, SV_LIT("keyword"), SV_LIT(""), start, end);
        }
    }
}

static size_t last_char(StrView text, char c) {
    for (size_t i = text.len; i-- > 0;) {
        if (text.ptr[i] == c) return i;
    }
    return SV_NPOS;
}

static void complete(StrView line, const FortranCompletionSource *source, FortranCompletionFilter *filter,
                     int start, int end) {
    int percent = start - 1;
    while (percent >= 0 && line.ptr[percent] == ' ') percent--;
    if (percent >= 0 && line.ptr[percent] == '%') {
        source->group(source->ctx, FORTRAN_COMPLETE_MEMBER, percent, SV_LIT(""), filter, start, end);
        return;
    }
    StrView before = sv_sub(line, 0, (size_t)start);
    size_t k = 0;
    while (k < before.len && (before.ptr[k] == ' ' || before.ptr[k] == '	')) k++;
    bool use = before.len - k >= 3 && sv_eq_ignore_ascii_case(sv_sub(before, k, 3), SV_LIT("use")) &&
               (before.len == k + 3 || !fortran_lsp_name_char(before.ptr[k + 3]));
    if (use) {
        size_t comma = last_char(before, ',');
        if (comma == SV_NPOS) {
            source->group(source->ctx, FORTRAN_COMPLETE_MODULE, 0, SV_LIT(""), filter, start, end);
            vocabulary(source, filter, true, start, end);
            return;
        }
        size_t module = k + 3;
        while (module < before.len && (before.ptr[module] == ' ' || before.ptr[module] == ':')) module++;
        size_t stop = module;
        while (stop < before.len && fortran_lsp_name_char(before.ptr[stop])) stop++;
        bool rename = false;
        for (size_t i = comma + 1; i + 1 < before.len; i++) {
            if (before.ptr[i] == '=' && before.ptr[i + 1] == '>') rename = true;
        }
        if (!rename && stop > module) {
            Str name = str_from(sv_sub(before, module, stop - module));
            str_ascii_lower(&name);
            bool found = source->group(source->ctx, FORTRAN_COMPLETE_EXPORT, 0, str_view(&name), filter, start, end);
            str_free(&name);
            if (found) return;
        }
    }

    for (int scope = source->scope; scope >= 0; scope = source->parent(source->ctx, scope)) {
        source->group(source->ctx, FORTRAN_COMPLETE_SCOPE, scope, SV_LIT(""), filter, start, end);
        if (!scope) break;
    }
    source->group(source->ctx, FORTRAN_COMPLETE_GLOBAL, 0, SV_LIT(""), filter, start, end);
    for (int scope = source->scope; scope > 0; scope = source->parent(source->ctx, scope)) {
        source->group(source->ctx, FORTRAN_COMPLETE_LOCAL_USE, scope, SV_LIT(""), filter, start, end);
    }
    if (filter->prefix.len) vocabulary(source, filter, false, start, end);
}

void fortran_completion_run(StrView line, int col, const FortranCompletionSource *source) {
    if (col < 0) return;
    int start = 0;
    fortran_lsp_word_at(line, col, &start, NULL);
    FortranCompletionFilter filter = {.prefix = str_from(sv_sub(line, (size_t)start, (size_t)(col - start)))};
    str_ascii_lower(&filter.prefix);
    strmap_init(&filter.seen, sizeof(bool));
    complete(line, source, &filter, start, col);
    strmap_free(&filter.seen);
    str_free(&filter.prefix);
}

typedef struct CompletionLookupRun {
    const FortranCompletionLookup *lookup;
    StrView line;
    int scope;
} CompletionLookupRun;

typedef struct CompletionCandidates {
    const FortranCompletionLookup *lookup;
    FortranCompletionFilter *filter;
    FortranCompletionGroup group;
    int start, end;
    bool found;
} CompletionCandidates;

static void lookup_candidate(CompletionCandidates *candidates, FortranLookupTarget target,
                             FortranCompletionPresentation presentation, FortranCompletionKind fallback) {
    const FortranCompletionLookup *lookup = candidates->lookup;
    StrView spelling = lookup->spelling(target);
    if (fortran_completion_accept(candidates->filter, spelling))
        lookup->target(lookup->ctx, spelling, target, presentation, fallback, candidates->start, candidates->end);
}

static void lookup_member(void *ctx, FortranLookupTarget target) {
    lookup_candidate(ctx, target, FORTRAN_COMPLETION_TARGET, FORTRAN_COMPLETE_VARIABLE);
}

static void lookup_export(void *ctx, StrView name, FortranLookupTarget target) {
    (void)name;
    CompletionCandidates *candidates = ctx;
    candidates->found = true;
    lookup_member(ctx, target);
}

static FortranCompletionKind scoped_kind(FortranSymbolKind kind) {
    switch (kind) {
    case FORTRAN_SYMBOL_FUNCTION:
    case FORTRAN_SYMBOL_SUBROUTINE:
    case FORTRAN_SYMBOL_INTERFACE: return FORTRAN_COMPLETE_FUNCTION;
    case FORTRAN_SYMBOL_MODULE: return FORTRAN_COMPLETE_MODULE_KIND;
    case FORTRAN_SYMBOL_TYPE: return FORTRAN_COMPLETE_STRUCT;
    case FORTRAN_SYMBOL_PARAMETER: return FORTRAN_COMPLETE_CONSTANT;
    default: return FORTRAN_COMPLETE_VARIABLE;
    }
}

static void lookup_local(void *ctx, StrView name, int symbol) {
    (void)name;
    CompletionCandidates *candidates = ctx;
    const FortranCompletionLookup *lookup = candidates->lookup;
    FortranLookupTarget target = {lookup->document, symbol};
    if (candidates->group != FORTRAN_COMPLETE_SCOPE) {
        FortranCompletionKind kind = candidates->group == FORTRAN_COMPLETE_GLOBAL
                                           ? FORTRAN_COMPLETE_FUNCTION : FORTRAN_COMPLETE_VARIABLE;
        lookup_candidate(candidates, target, FORTRAN_COMPLETION_DETAIL_ONLY, kind);
        return;
    }
    StrView spelling = lookup->spelling(target);
    if (!fortran_completion_accept(candidates->filter, spelling)) return;
    const FortranLookupOps *ops = lookup->members->lookup;
    FortranMemberSymbol record = lookup->members->symbol(target.doc, target.symbol);
    FortranCompletionPresentation presentation = FORTRAN_COMPLETION_SCOPE_SYMBOL;
    if (record.kind == FORTRAN_SYMBOL_USE) {
        FortranLookupTarget resolved = fortran_follow_use(ops, target.doc, target.symbol, 0);
        if (resolved.doc != target.doc || resolved.symbol != target.symbol) {
            target = resolved;
            presentation = FORTRAN_COMPLETION_TARGET;
        }
    }
    lookup->target(lookup->ctx, spelling, target, presentation, scoped_kind(record.kind),
                   candidates->start, candidates->end);
}

static void lookup_module_name(CompletionCandidates *candidates, StrView name) {
    const FortranCompletionLookup *lookup = candidates->lookup;
    if (fortran_completion_accept(candidates->filter, name))
        lookup->item(lookup->ctx, name, FORTRAN_COMPLETE_MODULE_KIND, SV_LIT("module"), SV_LIT(""),
                     candidates->start, candidates->end);
}

static void lookup_used_modules(CompletionCandidates *candidates, int scope, bool local) {
    const FortranCompletionLookup *lookup = candidates->lookup;
    const FortranLookupOps *ops = lookup->members->lookup;
    const void *doc = lookup->document;
    size_t count = ops->scope(doc, scope).use_count;
    for (size_t i = 0; i < count; i++) {
        FortranLookupUse use = ops->use(doc, scope, i);
        int module = ops->module(doc, use.module);
        if (local) {
            if (module >= 0) ops->names(doc, module, lookup_local, candidates);
        } else if (!use.only && module < 0 && ops->import(doc, use.module)) {
            fortran_module_exports(ops, doc, use.module, use.renamed, lookup_export, candidates);
        }
    }
}

static bool lookup_group(void *ctx, FortranCompletionGroup group, int index, StrView name,
                         FortranCompletionFilter *filter, int start, int end) {
    const CompletionLookupRun *run = ctx;
    const FortranCompletionLookup *lookup = run->lookup;
    const FortranLookupOps *ops = lookup->members->lookup;
    const void *doc = lookup->document;
    CompletionCandidates candidates = {lookup, filter, group, start, end, false};
    switch (group) {
    case FORTRAN_COMPLETE_MEMBER: {
        StrList chain = fortran_lsp_member_chain(run->line, index);
        FortranLookupTarget base = fortran_resolve_member_chain(lookup->members, doc, run->scope, &chain);
        strlist_free(&chain);
        FortranLookupTarget type = fortran_type_of(lookup->members, base);
        fortran_type_members(lookup->members, type, lookup_member, &candidates);
        break;
    }
    case FORTRAN_COMPLETE_EXPORT:
        fortran_module_exports(ops, doc, name, NULL, lookup_export, &candidates);
        return candidates.found;
    case FORTRAN_COMPLETE_MODULE:
        for (size_t i = 0; i < strmap_len(&lookup->modules->entries); i++) {
            int id;
            lookup_module_name(&candidates, fortran_name_index_at(lookup->modules, i, &id));
        }
        for (size_t i = 0; i < lookup->known_module_count; i++)
            lookup_module_name(&candidates, lookup->known_module(doc, i));
        break;
    case FORTRAN_COMPLETE_SCOPE:
        ops->names(doc, index, lookup_local, &candidates);
        lookup_used_modules(&candidates, index, false);
        break;
    case FORTRAN_COMPLETE_GLOBAL:
        ops->names(doc, 0, lookup_local, &candidates);
        break;
    case FORTRAN_COMPLETE_LOCAL_USE:
        lookup_used_modules(&candidates, index, true);
        break;
    }
    return false;
}

static int lookup_parent(void *ctx, int scope) {
    const FortranCompletionLookup *lookup = ((const CompletionLookupRun *)ctx)->lookup;
    return lookup->members->lookup->scope(lookup->document, scope).parent;
}

static void lookup_item(void *ctx, StrView name, FortranCompletionKind kind, StrView detail,
                        StrView documentation, int start, int end) {
    const FortranCompletionLookup *lookup = ((const CompletionLookupRun *)ctx)->lookup;
    lookup->item(lookup->ctx, name, kind, detail, documentation, start, end);
}

void fortran_completion_lookup_run(StrView line, int col, int scope, const FortranCompletionLookup *lookup) {
    CompletionLookupRun run = {lookup, line, scope};
    const FortranCompletionSource source = {&run, scope, lookup_parent, lookup_group, lookup_item};
    fortran_completion_run(line, col, &source);
}
