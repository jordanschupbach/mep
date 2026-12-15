#ifndef MEP_TCL_LSP_VOCAB_LOOKUP_H
#define MEP_TCL_LSP_VOCAB_LOOKUP_H

#include "base/str.h"
#include "tcl_lsp_vocab.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    TCL_VOCAB_COMMAND, TCL_VOCAB_SUBCOMMAND, TCL_VOCAB_FUNCTION, TCL_VOCAB_VARIABLE
} TclVocabGroup;

const TclLspApi *tcl_lsp_vocab_group(TclVocabGroup group, size_t *count);
const TclLspApi *tcl_lsp_vocab_find(TclVocabGroup group, StrView name);
const TclLspApi *tcl_lsp_vocab_subcommands(StrView ensemble, size_t *count);
const TclLspApi *tcl_lsp_vocab_resolve(StrView ensemble, StrView word);
StrView tcl_lsp_vocab_subname(const TclLspApi *api);
void tcl_lsp_vocab_doc(StrView name, Str *out);

#ifdef __cplusplus
}
#endif

#endif
