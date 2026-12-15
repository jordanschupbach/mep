#ifndef MEP_VB_LSP_RESPONSES_H
#define MEP_VB_LSP_RESPONSES_H

#include "json.h"
#include "vb_lsp_native.h"
#include "vb_lsp_resolve.h"

JsonValue vb_lsp_capabilities(void);
JsonValue vb_lsp_diagnostics_json(const VbNativeDocument *doc, StrView uri);
JsonValue vb_lsp_completion_json(const VbResolveContext *ctx, int line, int col);
JsonValue vb_lsp_hover_json(const VbResolveContext *ctx, int line, int col);
JsonValue vb_lsp_symbols_json(const VbNativeDocument *doc);
JsonValue vb_lsp_folds_json(const VbNativeDocument *doc);
JsonValue vb_lsp_definition_json(const VbResolveContext *ctx, StrView uri, int line, int col);
JsonValue vb_lsp_references_json(const VbResolveContext *ctx, StrView uri, int line, int col,
                                 bool highlights, bool include_declaration);
JsonValue vb_lsp_prepare_rename_json(const VbNativeDocument *doc, int line, int col);
JsonValue vb_lsp_rename_json(const VbResolveContext *ctx, StrView uri, int line, int col, StrView name, Str *error);
JsonValue vb_lsp_signature_json(const VbResolveContext *ctx, int line, int col);
JsonValue vb_lsp_format_json(const StrView *lines, size_t count, int indent, int first, int last, Str *error);

#endif
