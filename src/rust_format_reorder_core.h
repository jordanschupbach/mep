#ifndef RUST_FORMAT_REORDER_CORE_H
#define RUST_FORMAT_REORDER_CORE_H

#include "base/str.h"
#include "rust_ast_kinds.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { uint32_t lo, hi; } RustFormatReorderRange;
typedef struct {
    RustAstItemKind kind;
    bool module_declaration, macro_use, skip;
} RustFormatReorderItem;

typedef struct {
    RustFormatReorderItem (*item)(void* context, size_t index);
    RustFormatReorderRange (*range)(void* context, size_t index);
    void (*visit)(void* context, size_t index);
    void (*rewrite)(void* context, size_t first, size_t end, RustFormatReorderRange range);
} RustFormatReorderOps;

void rust_format_reorder_items(size_t count, StrView source, bool imports, bool modules,
                                const RustFormatReorderOps* ops, void* context);

typedef struct {
    bool (*normalize)(void* context, size_t index);
    void (*attach_comments)(void* context, size_t count);
    void (*sort)(void* context);
    void (*rewrite)(void* context, size_t index, size_t width, size_t prefix);
} RustFormatReorderUses;

/* Returns the available width at the failed budget check via failed_width. */
bool rust_format_prepare_uses(size_t count, size_t width, const RustFormatReorderUses* ops,
                              void* context, size_t* failed_width);

int rust_format_version_compare(StrView left, StrView right);

typedef struct {
    StrView name, original;
    bool aliased;
} RustFormatDeclName;
typedef int (*RustFormatIndexCompare)(const void* context, size_t left, size_t right);
void rust_format_sort_indices(size_t* order, size_t count, RustFormatIndexCompare compare, const void* context);
int rust_format_compare_declarations(RustFormatDeclName a, RustFormatDeclName b, bool version);

#ifdef __cplusplus
}
#endif

#endif
