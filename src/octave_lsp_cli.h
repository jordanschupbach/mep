#ifndef MEP_OCTAVE_LSP_CLI_H
#define MEP_OCTAVE_LSP_CLI_H

#include "base/str.h"

/** Returns -1 for stdio mode, otherwise the command's exit code. */
int octave_lsp_run_cli(int argc, char **argv);
void octave_lsp_env_path(StrList *dirs);

#endif
