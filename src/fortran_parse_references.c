#include "fortran_parse_references.h"

void fortran_refs_add(FortranParsedReferences *records, FortranExprRef ref) {
    FortranParsedRef item = {
        str_from(ref.name), ref.pos, ref.end, ref.context, -1, ref.base, ref.has_args,
    };
    array_push(&records->refs, item);
}

void fortran_refs_add_label(FortranParsedReferences *records, FortranExprToken token) {
    FortranParsedLabel label = {str_from(fortran_label_significant(token.text)), token.pos};
    array_push(&records->labels, label);
}

FortranExprRef fortran_refs_get(const FortranParsedReferences *records, size_t index) {
    const FortranParsedRef *ref = &records->refs.items[index];
    return (FortranExprRef){str_view(&ref->name), ref->pos, ref->end, ref->context, ref->base, ref->has_args};
}

void fortran_refs_truncate(FortranParsedReferences *records, size_t count) {
    while (records->refs.len > count) {
        FortranParsedRef *last = &array_last(&records->refs);
        str_free(&last->name);
        records->refs.len--;
    }
}

typedef struct FortranScanRefs {
    FortranParsedReferences *records;
    void (*depth_error)(void *, size_t);
    void *ctx;
} FortranScanRefs;

static int add_reference(void *ctx, const FortranExprRef *ref) {
    FortranScanRefs *scan = ctx;
    int index = (int)scan->records->refs.len;
    fortran_refs_add(scan->records, *ref);
    return index;
}

static void set_args(void *ctx, int index, int count) {
    FortranScanRefs *scan = ctx;
    scan->records->refs.items[index].args = count;
}

static void scan_depth_error(void *ctx, size_t index) {
    FortranScanRefs *scan = ctx;
    scan->depth_error(scan->ctx, index);
}

bool fortran_refs_scan(FortranParsedReferences *records, FortranExprTokens tokens, size_t start, size_t end,
                       FortranRefContext first, size_t max_depth, void (*depth_error)(void *, size_t), void *ctx) {
    FortranScanRefs scan = {records, depth_error, ctx};
    const FortranExprSink sink = {&scan, add_reference, set_args, scan_depth_error};
    return fortran_expr_scan(tokens, start, end, first, max_depth, &sink);
}

void fortran_refs_free(FortranParsedReferences *records) {
    fortran_refs_truncate(records, 0);
    for (size_t i = 0; i < records->labels.len; i++) str_free(&records->labels.items[i].text);
    array_free(&records->refs);
    array_free(&records->labels);
}
