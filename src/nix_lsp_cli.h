#ifndef MEP_NIX_LSP_CLI_H
#define MEP_NIX_LSP_CLI_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Returns true and sets the exit status when a command-line mode was handled.
bool nix_lsp_cli(int argc, char **argv, int *status);

#ifdef __cplusplus
}
#endif
#endif
