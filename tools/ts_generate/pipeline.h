#ifndef MEP_TS_GENERATE_PIPELINE_H
#define MEP_TS_GENERATE_PIPELINE_H

#include "parse_grammar.h"

#ifdef __cplusplus
extern "C" {
#endif


typedef struct TsGenVersion {
    uint8_t major, minor, patch;
} TsGenVersion;

// Replaces the initialized output buffers. A null version selects the
// ABI 14 layout where no grammar version is available.
void tsgen_render_grammar(const TsGrammar *grammar, size_t abi, const TsGenVersion *version,
                          Str *parser, Str *node_types);

#ifdef __cplusplus
}
#endif
#endif
