#ifndef MEP_RUBY_LSP_TARGET_H
#define MEP_RUBY_LSP_TARGET_H

#include "ruby_lsp_diagnostic.h"
#include "ruby_lsp_infer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RUBY_TARGET_NONE, RUBY_TARGET_METHOD, RUBY_TARGET_CONSTANT, RUBY_TARGET_LOCAL,
    RUBY_TARGET_IVAR, RUBY_TARGET_REQUIRE, RUBY_TARGET_SELF,
} RubyTargetKind;

typedef struct {
    RubyTargetKind kind;
    RubyWorldMatches definitions;
    RubyInferredType type;
    RubyLocal local;
    TSNode node;
    StrView name;
    Str require_path;
    bool constructor;
} RubyTarget;

RubyTarget ruby_lsp_target(const RubyInferOps *doc, uint32_t offset, StrView file, const StrView *extra,
                           size_t extra_count, const RubyRequireView *requirements, size_t require_count);
void ruby_lsp_target_free(RubyTarget *target);

#ifdef __cplusplus
}
#endif
#endif
