#ifndef MEP_PERL_LSP_CLI_H
#define MEP_PERL_LSP_CLI_H

#include "perl_lsp.h"

PerlLspDocument *perl_lsp_analyze_text(StrView source, StrView path);
int perl_lsp_cli(int argc, char **argv);

#endif
