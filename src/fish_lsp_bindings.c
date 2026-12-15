#include "fish_lsp_bindings.h"

#include "base/map.h"

void fish_lsp_resolve_scopes(const FishLspBinding *bindings, size_t count, int *scopes) {
    StrMap globals;
    IntMap locals;
    strmap_init(&globals, sizeof(char));
    intmap_init(&locals, sizeof(StrMap));
    for (size_t i = 0; i < count; i++) {
        const FishLspBinding *binding = &bindings[i];
        if (binding->definition && (binding->function < 0 || binding->explicit_global))
            strmap_put(&globals, binding->name, NULL);
    }
    for (size_t i = 0; i < count; i++) {
        const FishLspBinding *binding = &bindings[i];
        if (!binding->definition || binding->function < 0 || binding->explicit_global) continue;
        if (binding->set_definition && !binding->explicit_local && strmap_has(&globals, binding->name)) continue;
        bool added;
        StrMap *scope = intmap_put(&locals, (uint64_t)binding->function, &added);
        if (added) strmap_init(scope, sizeof(char));
        strmap_put(scope, binding->name, NULL);
    }
    for (size_t i = 0; i < count; i++) {
        const FishLspBinding *binding = &bindings[i];
        scopes[i] = -1;
        if (binding->function < 0 || (binding->definition && binding->explicit_global)) continue;
        const StrMap *scope = intmap_get(&locals, (uint64_t)binding->function);
        if (scope && strmap_has(scope, binding->name)) scopes[i] = binding->function;
    }
    for (size_t i = 0; i < intmap_len(&locals); i++) strmap_free(intmap_value_at(&locals, i));
    intmap_free(&locals);
    strmap_free(&globals);
}

static size_t name_end(FishCheckText word, size_t start) {
    while (start < word.len && fish_valid_var_name_char(word.data[start])) start++;
    return start;
}

void fish_lsp_scan_variables(FishCheckText word, const FishCheckRange *substitutions, size_t count,
                             FishLspVariable emit, void *ctx) {
    enum { Unquoted, Single, Double } mode = Unquoted;
    size_t sub_index = 0;
    size_t i = 0;
    while (i < word.len) {
        while (sub_index < count && substitutions[sub_index].start + substitutions[sub_index].len <= i)
            sub_index++;
        if (sub_index < count && i >= substitutions[sub_index].start) {
            i = substitutions[sub_index].start + substitutions[sub_index].len;
            continue;
        }
        char32_t c = word.data[i++];
        if (c == U'\\') {
            if (i < word.len) i++;
        } else if (mode == Single) {
            if (c == U'\'') mode = Unquoted;
        } else if (c == U'\'' && mode == Unquoted) {
            mode = Single;
        } else if (c == U'"') {
            mode = mode == Double ? Unquoted : Double;
        } else if (c == U'$') {
            while (i < word.len && word.data[i] == U'$') i++;
            size_t end = name_end(word, i);
            if (end > i) emit(ctx, i, end - i);
            i = end;
        }
    }
}

size_t fish_lsp_variable_name_length(FishCheckText word) {
    size_t end = name_end(word, 0);
    return end < word.len && word.data[end] != U'[' ? 0 : end;
}
