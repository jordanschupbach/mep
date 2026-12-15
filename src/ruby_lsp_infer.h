#ifndef MEP_RUBY_LSP_INFER_H
#define MEP_RUBY_LSP_INFER_H

#include "ruby_lsp_completion.h"
#include "ruby_lsp_source.h"
#include "ruby_lsp_world.h"
#include "ruby_lsp_yard.h"
#include "ruby_lsp_locals.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    Str name, element;
    bool meta;
} RubyInferredType;

typedef struct {
    const void *file;
    const RubyWorld *world;
    StrView source;
    TSNode root;
} RubyInferOps;

RubyInferredType ruby_infer_local_type(const RubyInferOps *ops, const RubyLocal *local, uint32_t offset, int depth);
RubyInferredType ruby_infer_self(const RubyInferOps *ops, uint32_t offset);
RubyInferredType ruby_infer_ivar(const RubyInferOps *ops, StrView name, uint32_t offset, int depth);
RubyInferredType ruby_infer_expression(const RubyInferOps *ops, StrView source, TSNode node, uint32_t offset, int depth);
RubyInferredType ruby_infer_yard_type(const RubyWorld *world, StrView types, RubyTypeName receiver,
                                     StrView owner, const StrView *nesting, size_t count);
StrView ruby_infer_return_annotation(const YardDoc *doc, StrView fallback);
size_t ruby_infer_block_parameter(TSNode block, TSNode definition);
bool ruby_infer_iterator(StrView method);
StrList ruby_infer_ivar_candidates(StrView source, TSNode root, uint32_t offset, StrView prefix);
RubyInferredType ruby_infer_call_result(const RubyWorld *world, RubyTypeName receiver, StrView name,
                                       bool implicit_receiver, bool *found);
RubyInferredType ruby_infer_constant_type(const RubyWorld *world, StrView name, const StrView *nesting, size_t count);
RubyWorldMatches ruby_infer_lookup(const RubyWorld *world, RubyTypeName receiver, StrView method);
void ruby_inferred_type_free(RubyInferredType *type);

#ifdef __cplusplus
}
#endif
#endif
