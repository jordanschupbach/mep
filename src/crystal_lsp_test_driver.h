#ifndef MEP_CRYSTAL_LSP_TEST_DRIVER_H
#define MEP_CRYSTAL_LSP_TEST_DRIVER_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void (*tree)(void* context, StrView dump);
    void (*error)(void* context, StrView message, int line, int column);
    void (*warning)(void* context, StrView warning);
} CrystalParserTestOutput;

bool crystal_parser_test_parse(StrView source, const char* path, const CrystalParserTestOutput* ops, void* context);
int crystal_lsp_test_fixtures(void);

#ifdef __cplusplus
}
#endif

#endif
