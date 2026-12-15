#ifndef MEP_OCAML_LSP_CLI_H
#define MEP_OCAML_LSP_CLI_H

#ifdef __cplusplus
extern "C" {
#endif

// Returns -1 when the arguments select the stdio server, otherwise the exit code.
int ocaml_lsp_run_cli(int argc, char **argv);

#ifdef __cplusplus
}
#endif
#endif
