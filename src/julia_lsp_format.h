#ifndef MEP_JULIA_LSP_FORMAT_H
#define MEP_JULIA_LSP_FORMAT_H

#include "julia_lsp_syntax.h"
#include "julia_lsp_wire.h"

void julia_lsp_format_edits(const JuliaLspSource *source, JuliaWireResult *result);

#endif
