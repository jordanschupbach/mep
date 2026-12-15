#include "lisp_lsp_scope.h"

#include "lisp_reader.h"

void lisp_scope_index_free(LispScopeIndex *index) {
    for (size_t i = 0; i < index->scopes.len; ++i) array_free(&index->scopes.items[i].bindings);
    array_free(&index->scopes);
    array_free(&index->occurrences);
    array_free(&index->uses);
    array_free(&index->read_evals);
    array_free(&index->capturing_calls);
    array_free(&index->unknown_calls);
    array_free(&index->unknown_writes);
}

int lisp_scope_add(LispScopeIndex *index, int parent, LispReaderRange range) {
    LispLexicalScope scope = {.parent = parent, .range = range};
    array_push(&index->scopes, scope);
    return (int)(index->scopes.len - 1);
}

void lisp_scope_add_binding(LispScopeIndex *index, int scope, int binding) {
    array_push(&index->scopes.items[scope].bindings, binding);
    if ((size_t)binding >= index->uses.len) array_resize(&index->uses, (size_t)binding + 1);
}

int lisp_scope_add_occurrence(LispScopeIndex *index, LispOccurrence occurrence) {
    array_push(&index->occurrences, occurrence);
    return (int)(index->occurrences.len - 1);
}

void lisp_scope_drop_occurrence(LispScopeIndex *index) {
    --index->occurrences.len;
}

int lisp_scope_occurrence_at(const LispScopeIndex *index, int node) {
    if (node < 0) return -1;
    for (size_t i = 0; i < index->occurrences.len; ++i)
        if (index->occurrences.items[i].node == node) return (int)i;
    return -1;
}

int lisp_scope_lookup(const LispScopeIndex *index, const void *bindings, LispBindingNameAt at,
                      StrView name, LispScopeNamespace ns, int scope, bool inherit) {
    for (int s = scope; s >= 0;) {
        const LispLexicalScope *current = &index->scopes.items[s];
        for (size_t i = current->bindings.len; i > 0; --i) {
            int id = current->bindings.items[i - 1];
            LispBindingName binding = at(bindings, id);
            if (binding.ns == ns && sv_eq(binding.name, name)) return id;
        }
        s = inherit ? current->parent : -1;
    }
    return -1;
}

int lisp_scope_first_global(const LispScopeIndex *index, const void *bindings, LispBindingNameAt at,
                            StrView name, LispScopeNamespace ns) {
    const LispReaderIndices *ids = &index->scopes.items[0].bindings;
    for (size_t i = 0; i < ids->len; ++i) {
        int id = ids->items[i];
        LispBindingName binding = at(bindings, id);
        if (binding.ns == ns && sv_eq(binding.name, name)) return id;
    }
    return -1;
}

int lisp_scope_global_by_name(const LispScopeIndex *index, const void *bindings, LispBindingNameAt at, StrView name) {
    const LispReaderIndices *ids = &index->scopes.items[0].bindings;
    int first = -1;
    for (size_t i = 0; i < ids->len; ++i) {
        int id = ids->items[i];
        LispBindingName binding = at(bindings, id);
        if (!sv_eq(binding.name, name)) continue;
        if (binding.ns == LISP_SCOPE_FUNC) return id;
        if (first < 0) first = id;
    }
    return first;
}

void lisp_scope_count_use(LispScopeIndex *index, int binding, bool write, bool checked) {
    LispBindingUses *uses = &index->uses.items[binding];
    if (write) ++uses->writes;
    else {
        ++uses->reads;
        if (checked) ++uses->checked_reads;
    }
}

static const LispReaderNode *syntax_node(const LispReaderTree *tree, int index) {
    static const LispReaderNode empty;
    return index >= 0 && (size_t)index < tree->nodes.len ? &tree->nodes.items[index] : &empty;
}

static bool cl_package(StrView package) {
    return !package.len || sv_eq_cstr(package, "CL") || sv_eq_cstr(package, "COMMON-LISP");
}

void lisp_scope_resolve(LispScopeIndex *index, const LispReaderTree *tree, const StrMap *own_packages,
                        const void *bindings, LispBindingNameAt at) {
    for (size_t i = 0; i < index->occurrences.len; ++i) {
        LispOccurrence *occurrence = &index->occurrences.items[i];
        if (occurrence->binding >= 0 || occurrence->ns == LISP_SCOPE_DATA) continue;
        const LispReaderNode *node = syntax_node(tree, occurrence->node);
        StrView package = str_view(&node->package);
        if (!cl_package(package) && !strmap_has(own_packages, package)) continue;
        occurrence->binding = lisp_scope_lookup(index, bindings, at, str_view(&node->name),
                                                occurrence->ns, occurrence->scope, true);
        if (occurrence->binding >= 0)
            lisp_scope_count_use(index, occurrence->binding, occurrence->write, occurrence->checked);
    }
}

int lisp_scope_symbol_at(const LispReaderTree *tree, int line, int col) {
    int last = -1;
    for (size_t i = 0; i < tree->nodes.len; ++i) {
        const LispReaderNode *node = &tree->nodes.items[i];
        if (node->kind != LISP_READER_SYMBOL) continue;
        if (lisp_reader_range_contains(node->range, line, col)) return (int)i;
        if (node->range.end_line == line && node->range.end_col == col) last = (int)i;
    }
    return last;
}

int lisp_scope_binding_at(const LispScopeIndex *index, const LispReaderTree *tree, const void *bindings,
                          LispBindingNameAt at, int line, int col, int *node) {
    int symbol = lisp_scope_symbol_at(tree, line, col);
    if (node) *node = symbol;
    int id = lisp_scope_occurrence_at(index, symbol);
    if (id < 0) return -1;
    const LispOccurrence *occurrence = &index->occurrences.items[id];
    if (occurrence->binding >= 0) return occurrence->binding;
    if (occurrence->ns == LISP_SCOPE_DATA)
        return lisp_scope_global_by_name(index, bindings, at, str_view(&syntax_node(tree, occurrence->node)->name));
    return -1;
}

static bool is_keyword(const LispReaderNode *node) {
    return node->kind == LISP_READER_SYMBOL && sv_eq_cstr(str_view(&node->package), "KEYWORD");
}

static int compare_references(const void *left, const void *right) {
    const LispScopeReference *a = left, *b = right;
    if (a->range.line != b->range.line) return a->range.line < b->range.line ? -1 : 1;
    return (a->range.col > b->range.col) - (a->range.col < b->range.col);
}

static void add_reference(LispScopeReferences *refs, IntMap *seen, const LispOccurrence *occurrence) {
    uint64_t key = ((uint64_t)(uint32_t)occurrence->range.line << 32) | (uint32_t)occurrence->range.col;
    bool added;
    intmap_put(seen, key, &added);
    if (added) {
        LispScopeReference reference = {occurrence->range, occurrence->write, occurrence->def};
        array_push(refs, reference);
    }
}

static bool shares_binding(const LispOccurrence *occurrence, const LispReaderNode *symbol, int wanted,
                           LispBindingName binding, const void *bindings, LispBindingNameAt at) {
    if (occurrence->binding == wanted) return true;
    if (binding.scope != 0) return false;
    if (occurrence->binding < 0)
        return occurrence->ns == LISP_SCOPE_DATA && sv_eq(str_view(&symbol->name), binding.name);
    LispBindingName other = at(bindings, occurrence->binding);
    return other.scope == 0 && other.ns == binding.ns && sv_eq(other.name, binding.name);
}

LispScopeReferences lisp_scope_references(const LispScopeIndex *index, const LispReaderTree *tree, const void *bindings,
                                         LispBindingNameAt at, int line, int col) {
    LispScopeReferences refs = {0};
    int symbol_id;
    int wanted = lisp_scope_binding_at(index, tree, bindings, at, line, col, &symbol_id);
    if (symbol_id < 0) return refs;
    const LispReaderNode *target = syntax_node(tree, symbol_id);
    StrView name = str_view(&target->name), package = str_view(&target->package);
    if (is_keyword(target)) {
        // Keywords refer to the same object everywhere, in syntax tree order.
        for (size_t i = 0; i < tree->nodes.len; ++i) {
            const LispReaderNode *symbol = &tree->nodes.items[i];
            if (!is_keyword(symbol) || !sv_eq(str_view(&symbol->name), name)) continue;
            LispScopeReference reference = {.range = symbol->range};
            reference.range.col = symbol->name_col;
            array_push(&refs, reference);
        }
        return refs;
    }

    IntMap seen;
    intmap_init(&seen, 1);
    LispBindingName binding = wanted >= 0 ? at(bindings, wanted) : (LispBindingName){0};
    for (size_t i = 0; i < index->occurrences.len; ++i) {
        const LispOccurrence *occurrence = &index->occurrences.items[i];
        const LispReaderNode *symbol = syntax_node(tree, occurrence->node);
        if (wanted >= 0) {
            if (shares_binding(occurrence, symbol, wanted, binding, bindings, at))
                add_reference(&refs, &seen, occurrence);
        } else if (sv_eq(str_view(&symbol->name), name)) {
            if (occurrence->binding >= 0 && at(bindings, occurrence->binding).scope != 0) continue;
            StrView other_package = str_view(&symbol->package);
            if (sv_eq(package, other_package) || (cl_package(package) && cl_package(other_package)))
                add_reference(&refs, &seen, occurrence);
        }
    }
    intmap_free(&seen);
    if (refs.len > 1) qsort(refs.items, refs.len, sizeof(*refs.items), compare_references);
    return refs;
}
