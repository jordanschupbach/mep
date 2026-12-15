#ifndef MEP_CRYSTAL_LSP_RECOVERY_H
#define MEP_CRYSTAL_LSP_RECOVERY_H

#include "crystal_lsp_positions.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    StrView message;
    int line, column;
} CrystalParseFailure;
typedef bool (*CrystalRecoveryParse)(void* context, StrView text, bool initial, CrystalParseFailure* error);
typedef struct {
    bool ok, repaired;
    Str error;
    int line, column;
} CrystalRecoveryResult;

/* The caller releases result.error with str_free. */
CrystalRecoveryResult crystal_lsp_parse_recover(size_t line_count, CrystalPositionLine line_at,
                                                CrystalRecoveryParse parse, void* context);

bool crystal_lsp_parse_warning(StrView warning, size_t line_count, CrystalPositionLine line_at,
                               const void* context, CrystalDiagSite* result);

#ifdef __cplusplus
}
#endif

#endif
