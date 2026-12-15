#ifndef MEP_GAP_LSP_SERVER_BRIDGE_H
#define MEP_GAP_LSP_SERVER_BRIDGE_H

#ifdef __cplusplus
extern "C" {
#endif

int gap_lsp_run_stdio(void);
int gap_lsp_run_lint(int count, char **paths);

#ifdef __cplusplus
}
#endif
#endif
