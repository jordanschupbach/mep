#ifndef MEP_VB_LSP_SOURCE_H
#define MEP_VB_LSP_SOURCE_H

#include "vb_format_lex.h"
#include <tree_sitter/api.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct VbLspSource VbLspSource;

/* Copies the lines, removes trailing CR bytes, and parses the joined source. */
VbLspSource *vb_lsp_source_create(TSParser *parser, const StrView *lines, size_t count);
VbLspSource *vb_lsp_source_read(TSParser *parser, const char *path);
void vb_lsp_source_free(VbLspSource *source);
StrView vb_lsp_source_text(const VbLspSource *source);
size_t vb_lsp_source_line_count(const VbLspSource *source);
StrView vb_lsp_source_line(const VbLspSource *source, size_t line);
const TSTree *vb_lsp_source_tree(const VbLspSource *source);
/* Returns cached tokens borrowing the document lines, without newline tokens. */
const VbLexTokens *vb_lsp_source_tokens(VbLspSource *source, size_t line);

#ifdef __cplusplus
}
#endif

#endif
