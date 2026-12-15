#ifndef MEP_OCTAVE_LSP_CLI_H
#define MEP_OCTAVE_LSP_CLI_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Returns -1 for stdio mode, otherwise the command's exit code. */
int octave_lsp_run_cli(int argc, char **argv);
void octave_lsp_env_path(StrList *dirs);

#ifdef __cplusplus
}
#endif
#endif
