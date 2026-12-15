#ifndef MEP_APL_LSP_CLI_H
#define MEP_APL_LSP_CLI_H

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Dispatches APL command-line modes, returning -1 for the stdio server. */
int apl_lsp_run_cli(int argc, char **argv);

#ifdef __cplusplus
}
#endif
#endif
