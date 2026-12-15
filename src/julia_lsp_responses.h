#ifndef MEP_JULIA_LSP_RESPONSES_H
#define MEP_JULIA_LSP_RESPONSES_H

#include "json.h"
#include "julia_lsp_wire.h"

#ifdef __cplusplus
extern "C" {
#endif

JsonValue julia_lsp_diagnostics_json(const JuliaWireResult *result);
JsonValue julia_lsp_result_json(const JuliaWireQuery *query, const JuliaWireResult *result);

#ifdef __cplusplus
}
#endif
#endif
