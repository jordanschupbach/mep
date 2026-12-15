#ifndef MEP_RUBY_LSP_SIGNATURE_H
#define MEP_RUBY_LSP_SIGNATURE_H

#include "ruby_lsp_infer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { Str label, documentation; } RubySignatureParameter;
typedef struct {
    Str label, documentation;
    ARRAY(RubySignatureParameter) parameters;
} RubySignature;
typedef struct {
    ARRAY(RubySignature) signatures;
    int active_signature, active_parameter;
} RubySignatureHelp;

RubySignatureHelp ruby_lsp_signature_help(const RubyInferOps *doc, uint32_t start, uint32_t offset);
void ruby_lsp_signature_help_free(RubySignatureHelp *help);

#ifdef __cplusplus
}
#endif
#endif
