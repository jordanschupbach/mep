#include "fortran_lsp_refs.h"

#include "base/array.h"
#include "base/map.h"
#include "fortran_lsp_text.h"

static bool contains(FortranRefSpan span, int line, int col) {
    return span.line == line && col >= span.start && col <= span.end;
}

int fortran_symbol_at(const FortranRefSource *source, int line, int col, FortranRefSpan *span) {
    for (size_t i = 0; i < source->reference_count; i++) {
        FortranReferenceView ref = source->reference(source->ctx, i);
        if (ref.symbol >= 0 && contains(ref.span, line, col)) {
            if (span) *span = ref.span;
            return ref.symbol;
        }
    }
    for (size_t i = 0; i < source->symbol_count; i++) {
        FortranSymbolView sym = source->symbol(source->ctx, i);
        if (contains(sym.span, line, col)) {
            if (span) *span = sym.span;
            return (int)i;
        }
    }
    return -1;
}

static uint64_t span_key(FortranRefSpan span) {
    return ((uint64_t)(uint32_t)span.line << 32) | (uint32_t)span.start;
}

static int compare_spans(const void *left, const void *right) {
    const FortranRefSpan *a = left, *b = right;
    if (a->line != b->line) return a->line < b->line ? -1 : 1;
    return (a->start > b->start) - (a->start < b->start);
}

static void collect_references(const FortranRefSource *source, int id, FortranRefEmit emit, void *ctx) {
    FortranSymbolView symbol = source->symbol(source->ctx, (size_t)id);
    emit(ctx, symbol.span, true);
    IntMap seen;
    intmap_init(&seen, sizeof(bool));
    intmap_put(&seen, span_key(symbol.span), NULL);
    ARRAY(FortranRefSpan) spans = ARRAY_INIT;
    // Prefer resolved references when both passes see the same position.
    for (int pass = 0; pass < (symbol.named_end ? 2 : 1); pass++) {
        for (size_t i = 0; i < source->reference_count; i++) {
            FortranReferenceView ref = source->reference(source->ctx, i);
            bool match = pass == 0 ? ref.symbol == id : ref.construct && sv_eq(ref.name, symbol.name);
            if (!match) continue;
            bool added;
            intmap_put(&seen, span_key(ref.span), &added);
            if (added) array_push(&spans, ref.span);
        }
    }
    if (spans.len > 1) qsort(spans.items, spans.len, sizeof *spans.items, compare_spans);
    for (size_t i = 0; i < spans.len; i++) emit(ctx, spans.items[i], false);
    array_free(&spans);
    intmap_free(&seen);
}

bool fortran_prepare_rename(const FortranRefSource *source, int line, int col, FortranRefSpan *span) {
    int symbol = fortran_symbol_at(source, line, col, span);
    return symbol >= 0 && !source->symbol(source->ctx, (size_t)symbol).imported;
}

void fortran_references(const FortranRefSource *source, int line, int col, FortranRefEmit emit, void *ctx) {
    int symbol = fortran_symbol_at(source, line, col, NULL);
    if (symbol >= 0) collect_references(source, symbol, emit, ctx);
}

static bool valid_name(StrView name) {
    if (!name.len || name.len > 63) return false;
    char first = name.ptr[0];
    if (!((first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z'))) return false;
    for (size_t i = 1; i < name.len; i++) {
        if (!fortran_lsp_name_char(name.ptr[i])) return false;
    }
    return true;
}

static void name_error(Str *error, StrView name, const char *suffix) {
    str_set(error, SV_LIT("'"));
    str_append(error, name);
    str_append_cstr(error, suffix);
}

bool fortran_rename(const FortranRefSource *source, int line, int col, StrView name,
                    FortranRefEmit emit, void *ctx, Str *error) {
    int id = fortran_symbol_at(source, line, col, NULL);
    if (id < 0) {
        str_set(error, SV_LIT("nothing to rename here"));
        return false;
    }
    FortranSymbolView symbol = source->symbol(source->ctx, (size_t)id);
    if (symbol.imported) {
        str_set(error, SV_LIT("nothing to rename here"));
        return false;
    }
    if (!valid_name(name)) {
        name_error(error, name, "' is not a Fortran name");
        return false;
    }
    if (symbol.scope >= 0) {
        Str key = str_from(name);
        str_ascii_lower(&key);
        int found = source->lookup(source->ctx, symbol.scope, str_view(&key));
        str_free(&key);
        if (found >= 0 && found != id) {
            name_error(error, name, "' is already declared here");
            return false;
        }
    }
    collect_references(source, id, emit, ctx);
    return true;
}
