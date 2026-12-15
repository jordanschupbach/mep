#include "lisp_lsp_diagnostics.h"

#include "base/sort.h"
#include "lisp_lsp_binding.h"
#include "lisp_reader.h"

typedef ARRAY(LispReaderRange) DiagnosticRanges;

typedef struct DataMentions {
    DiagnosticRanges ranges;
    bool in_template;
} DataMentions;

static void add_diagnostic(LispDocumentDiagnostics *out, LispReaderRange range, LispCallSeverity severity,
                           StrView code, Str message) {
    LispDocumentDiagnostic diagnostic = {range, severity, str_from(code), message};
    array_push(out, diagnostic);
}

static void add_reader_errors(LispDocumentDiagnostics *out, const LispReaderTree *tree, bool custom_readtable) {
    for (size_t i = 0; i < tree->errors.len; ++i) {
        const LispReaderError *e = &tree->errors.items[i];
        StrView code = str_view(&e->code);
        if (custom_readtable && (sv_eq_cstr(code, "unknown-dispatch") || sv_eq_cstr(code, "unreadable-object"))) continue;
        LispCallSeverity severity = sv_eq_cstr(code, "unknown-character-name") || sv_eq_cstr(code, "too-deep")
                                        ? LISP_CALL_WARNING : LISP_CALL_ERROR;
        add_diagnostic(out, e->range, severity, code, str_from(str_view(&e->message)));
    }
}

static void add_binding_diagnostics(LispDocumentDiagnostics *out, const LispBindingIndex *ix) {
    size_t constants = 0, globals = 0, constant_hints = 0, global_hints = 0;
    for (size_t i = 0; i < ix->bindings.len; ++i) {
        const LispBinding *b = &ix->bindings.items[i];
        if (b->scope != 0 || b->ns != LISP_SCOPE_VAR) continue;
        if (b->kind == LISP_BIND_CONSTANT) constants++;
        if (b->kind == LISP_BIND_GLOBAL && !sv_eq_cstr(str_view(&b->origin), "declaim special")) globals++;
    }
    for (size_t i = 0; i < ix->diagnostics.len; ++i) {
        StrView code = sv_from_cstr(ix->diagnostics.items[i].code);
        if (sv_eq_cstr(code, "defconstant-naming")) constant_hints++;
        if (sv_eq_cstr(code, "defvar-naming")) global_hints++;
    }
    // Suppress naming hints when most of at least three definitions follow another convention.
    bool quiet_constants = constants >= 3 && constant_hints > constants / 2;
    bool quiet_globals = globals >= 3 && global_hints > globals / 2;
    for (size_t i = 0; i < ix->diagnostics.len; ++i) {
        const LispBindingDiagnostic *d = &ix->diagnostics.items[i];
        StrView code = sv_from_cstr(d->code);
        if (quiet_constants && sv_eq_cstr(code, "defconstant-naming")) continue;
        if (quiet_globals && sv_eq_cstr(code, "defvar-naming")) continue;
        add_diagnostic(out, d->range, d->severity, code, str_from(str_view(&d->message)));
    }
}

static bool contains_range_start(LispReaderRange scope, const LispReaderRange *ranges, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (lisp_reader_range_contains(scope, ranges[i].line, ranges[i].col)) return true;
    }
    return false;
}

static bool mentioned_in_scope(const LispBinding *b, const LispScopeIndex *graph, const StrMap *data_mentions) {
    const DataMentions *mentions = strmap_get(data_mentions, str_view(&b->name));
    if (mentions && mentions->in_template) return true;
    LispReaderRange scope = graph->scopes.items[b->scope].range;
    return contains_range_start(scope, graph->capturing_calls.items, graph->capturing_calls.len) ||
           contains_range_start(scope, graph->read_evals.items, graph->read_evals.len) ||
           (mentions && contains_range_start(scope, mentions->ranges.items, mentions->ranges.len));
}

static Str lower_name(const Str *name) {
    Str lower = str_from(str_view(name));
    str_ascii_lower(&lower);
    return lower;
}

static void add_usage_diagnostics(LispDocumentDiagnostics *out, const LispReaderTree *tree, const LispBindingIndex *ix) {
    const LispScopeIndex *graph = &ix->scopes;
    StrMap data_mentions;
    strmap_init(&data_mentions, sizeof(DataMentions));
    // Quoted names within the scope can be used through generated code. Backquoted names can be captured by macros.
    for (size_t i = 0; i < graph->occurrences.len; ++i) {
        const LispOccurrence *o = &graph->occurrences.items[i];
        if (o->ns != LISP_SCOPE_DATA) continue;
        DataMentions *mentions = strmap_put(&data_mentions, str_view(&tree->nodes.items[o->node].name), NULL);
        array_push(&mentions->ranges, o->range);
        mentions->in_template |= o->in_template;
    }
    for (size_t i = 0; i < ix->bindings.len; ++i) {
        const LispBinding *b = &ix->bindings.items[i];
        const LispBindingUses *uses = &graph->uses.items[i];
        bool unused = b->check_unused && !b->ignored && !b->ignorable && uses->reads == 0;
        if (b->ns == LISP_SCOPE_VAR && unused && !b->special) {
            StrView name = str_view(&b->name);
            if (!name.len || name.ptr[0] == '_' || mentioned_in_scope(b, graph, &data_mentions)) continue;
            Str lower = lower_name(&b->name);
            Str message = str_from_cstr("`");
            str_append(&message, str_view(&lower));
            str_append_cstr(&message, uses->writes > 0 ? "` is assigned but never read" : "` is never used");
            str_append_cstr(&message, "; declare it `(declare (ignore ");
            str_append(&message, str_view(&lower));
            str_append_cstr(&message, "))` if that is deliberate.");
            str_free(&lower);
            add_diagnostic(out, b->range, LISP_CALL_WARNING, SV_LIT("unused-variable"), message);
        }
        if (b->ns == LISP_SCOPE_VAR && b->ignored && uses->checked_reads > 0) {
            Str lower = lower_name(&b->name);
            Str message = str_from_cstr("`");
            str_append(&message, str_view(&lower));
            str_append_cstr(&message, "` is declared `ignore` but is used; declare it `ignorable` instead, or drop the use.");
            str_free(&lower);
            add_diagnostic(out, b->range, LISP_CALL_WARNING, SV_LIT("used-ignored-variable"), message);
        }
        if (b->ns == LISP_SCOPE_FUNC && b->kind == LISP_BIND_LOCAL_FUNCTION && unused &&
            !mentioned_in_scope(b, graph, &data_mentions)) {
            Str lower = lower_name(&b->name);
            Str message = str_from_cstr("The local function `");
            str_append(&message, str_view(&lower));
            str_append_cstr(&message, "` is never called.");
            str_free(&lower);
            add_diagnostic(out, b->range, LISP_CALL_WARNING, SV_LIT("unused-function"), message);
        }
    }
    for (size_t i = 0; i < strmap_len(&data_mentions); ++i) {
        DataMentions *mentions = strmap_value_at(&data_mentions, i);
        array_free(&mentions->ranges);
    }
    strmap_free(&data_mentions);
}

static StrMap unknown_names(const LispPackageContext *package, const LispReaderTree *tree,
                            const LispUnresolvedName *unresolved, size_t count) {
    StrMap names;
    strmap_init(&names, sizeof(bool));
    for (size_t i = 0; i < count; ++i) {
        StrView name = str_view(&tree->nodes.items[unresolved[i].node].name);
        if (!strmap_has(&package->extra_known, name)) strmap_put(&names, name, NULL);
    }
    return names;
}

static void add_unknown_calls(LispDocumentDiagnostics *out, const LispReaderTree *tree, const LispBindingIndex *ix,
                              const StrMap *names) {
    for (size_t i = 0; i < ix->scopes.unknown_calls.len; ++i) {
        const LispUnresolvedName *u = &ix->scopes.unknown_calls.items[i];
        const Str *name = &tree->nodes.items[u->node].name;
        if (!strmap_has(names, str_view(name))) continue;
        StrView near = lisp_lsp_closest_operator(&ix->scopes, ix->bindings.items, lisp_lsp_binding_name_at, str_view(name));
        // In CL-USER an unknown name may be an implementation extension.
        if (ix->package.cl_user && !near.len) continue;
        Str lower = lower_name(name);
        Str message = str_from_cstr("`");
        str_append(&message, str_view(&lower));
        str_append_cstr(&message, "` is not defined in this file and is not a COMMON-LISP operator.");
        str_free(&lower);
        if (near.len) {
            Str suggestion = str_from(near);
            str_ascii_lower(&suggestion);
            str_append_cstr(&message, " Did you mean `");
            str_append(&message, str_view(&suggestion));
            str_append_cstr(&message, "`?");
            str_free(&suggestion);
        }
        add_diagnostic(out, u->range, LISP_CALL_WARNING, SV_LIT("undefined-function"), message);
    }
}

static void add_unknown_writes(LispDocumentDiagnostics *out, const LispReaderTree *tree, const LispScopeIndex *graph,
                               const StrMap *names) {
    for (size_t i = 0; i < graph->unknown_writes.len; ++i) {
        const LispUnresolvedName *u = &graph->unknown_writes.items[i];
        const Str *name = &tree->nodes.items[u->node].name;
        if (!strmap_has(names, str_view(name))) continue;
        Str lower = lower_name(name);
        Str message = str_from_cstr("`");
        str_append(&message, str_view(&lower));
        str_append_cstr(&message, "` is assigned here, but nothing binds it or declares it with "
                                  "`defvar`/`defparameter`; the result is undefined.");
        str_free(&lower);
        add_diagnostic(out, u->range, LISP_CALL_WARNING, SV_LIT("setq-undefined"), message);
    }
}

static void add_unresolved_diagnostics(LispDocumentDiagnostics *out, const LispReaderTree *tree,
                                       const LispBindingIndex *ix) {
    if (!ix->package.names_known) return;
    const LispScopeIndex *graph = &ix->scopes;
    StrMap calls = unknown_names(&ix->package, tree, graph->unknown_calls.items, graph->unknown_calls.len);
    StrMap writes = unknown_names(&ix->package, tree, graph->unknown_writes.items, graph->unknown_writes.len);
    // More unknown names suggest definitions in other files that are outside the document index.
    if (strmap_len(&calls) + strmap_len(&writes) <= 5) {
        add_unknown_calls(out, tree, ix, &calls);
        add_unknown_writes(out, tree, graph, &writes);
    }
    strmap_free(&calls);
    strmap_free(&writes);
}

static int compare_position(const void *a, const void *b, void *ctx) {
    (void)ctx;
    LispReaderRange left = ((const LispDocumentDiagnostic *)a)->range;
    LispReaderRange right = ((const LispDocumentDiagnostic *)b)->range;
    if (left.line != right.line) return left.line < right.line ? -1 : 1;
    return (left.col > right.col) - (left.col < right.col);
}

LispDocumentDiagnostics lisp_lsp_diagnostics(const StrView *lines, size_t count) {
    LispDocumentDiagnostics out = {0};
    LispReaderTree tree = lisp_reader_read(lines, count);
    LispBindingIndex index = lisp_lsp_binding_index(&tree, lines, count);
    add_reader_errors(&out, &tree, index.package.custom_readtable);
    add_binding_diagnostics(&out, &index);
    add_usage_diagnostics(&out, &tree, &index);
    add_unresolved_diagnostics(&out, &tree, &index);
    sort_stable(out.items, out.len, sizeof(*out.items), compare_position, NULL);
    lisp_lsp_binding_index_free(&index);
    lisp_reader_tree_free(&tree);
    return out;
}

void lisp_lsp_diagnostics_free(LispDocumentDiagnostics *diagnostics) {
    for (size_t i = 0; i < diagnostics->len; ++i) {
        str_free(&diagnostics->items[i].code);
        str_free(&diagnostics->items[i].message);
    }
    array_free(diagnostics);
}

static const char *severity_word(LispCallSeverity severity) {
    switch (severity) {
        case LISP_CALL_ERROR: return "error";
        case LISP_CALL_WARNING: return "warning";
        case LISP_CALL_INFORMATION: return "info";
        case LISP_CALL_HINT: return "hint";
    }
    return "error";
}

Str lisp_lsp_format_diagnostic(StrView path, LispReaderRange range, LispCallSeverity severity, StrView code, StrView message) {
    Str out = str_from(sv_eq_cstr(path, "-") ? SV_LIT("<stdin>") : path);
    str_appendf(&out, ":%d:%d: %s: ", range.line + 1, range.col + 1, severity_word(severity));
    str_append(&out, message);
    str_append_cstr(&out, " [");
    str_append(&out, code);
    str_push(&out, ']');
    return out;
}

bool lisp_lsp_diagnostic_fails(LispCallSeverity severity) {
    return severity == LISP_CALL_ERROR || severity == LISP_CALL_WARNING;
}
