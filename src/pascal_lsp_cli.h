#ifndef MEP_PASCAL_LSP_CLI_H
#define MEP_PASCAL_LSP_CLI_H

#include "pascal_lsp_query.h"

PascalLspDocument *pascal_lsp_analyze_text(StrView text, StrView filename);
int pascal_lsp_cli(int argc, char **argv);

#endif
