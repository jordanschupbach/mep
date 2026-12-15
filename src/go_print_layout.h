#ifndef MEP_GO_PRINT_LAYOUT_H
#define MEP_GO_PRINT_LAYOUT_H

#include "base/map.h"
#include "go_ast_nodes.h"

#ifdef __cplusplus
extern "C" {
#endif

bool go_print_combines_with_name(const GoAstNode *expr);
int go_print_binary_cutoff(const GoAstBinaryExpr *expr, int depth);
int go_print_precedence_delta(const GoAstNode *expr, int precedence);
/** @brief Removes control-clause parentheses where no named composite literal needs them. */
GoAstNode *go_print_strip_parens(GoAstNode *expr);
/** @brief Returns the layout choice for the contiguous declaration run starting at first. */
bool go_print_type_column_run(const GoAstNodeArray *specs, size_t first, size_t *end);
GoToken go_print_decl_token(const GoAstNode *decl);
bool go_print_decl_has_doc(const GoAstNode *decl);
bool go_print_indent_list(const GoAstNodeArray *list, const int *lines, size_t count, int source_size);

/** @brief Returns a canonical literal if needed, allocating it in the caller's scratch arena. */
GoAstBasicLit *go_print_sanitize_import(GoAstStorage **scratch, GoAstBasicLit *literal);

typedef struct GoPrintSizeCache {
    IntMap sizes;
} GoPrintSizeCache;

void go_print_size_cache_init(GoPrintSizeCache *cache);
void go_print_size_cache_free(GoPrintSizeCache *cache);
bool go_print_cached_size(const GoPrintSizeCache *cache, const GoAstNode *node, int *size);
void go_print_store_size(GoPrintSizeCache *cache, const GoAstNode *node, int size);
int go_print_measure_size(StrView text, int max_size);

#ifdef __cplusplus
}
#endif
#endif
