#ifndef RUST_FORMAT_CHAIN_CORE_H
#define RUST_FORMAT_CHAIN_CORE_H

#include "rust_format_shape.h"
#include "rust_format_text.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    StrView (*text)(const void* context, size_t index);
    bool (*comment)(const void* context, size_t index);
    bool (*rewrite)(void* context, RustFormatShape shape, StrView* out);
} RustFormatChainLastOps;

typedef struct {
    RustFormatShape outer, child;
    size_t total_children, children, rewrites, tries, chain_width, rhs_overhead;
    bool may_extend;
} RustFormatChainLast;

enum { RUST_CHAIN_LAST_OK, RUST_CHAIN_LAST_OUTER_WIDTH, RUST_CHAIN_LAST_CHILD_WIDTH, RUST_CHAIN_LAST_REWRITE };
uint8_t rust_format_chain_last(RustFormatChainLast input, const RustFormatChainLastOps* ops, void* context,
                               StrView* out, bool* fits_single_line);

typedef bool (*RustFormatChainChildComment)(const void* context, size_t index);
typedef bool (*RustFormatChainRootRewrite)(void* context, size_t index, RustFormatShape shape, Str* out);
bool rust_format_chain_extend_root(Str* root, size_t count, RustFormatShape shape, size_t tab_spaces,
                                   RustFormatChainChildComment comment, RustFormatChainRootRewrite rewrite,
                                   void* context, size_t* consumed, bool* ends_with_block);
typedef StrView (*RustFormatChainTextAt)(const void* context, size_t index);
void rust_format_chain_join(Str* out, size_t count, size_t children, StrView connector, bool single_line,
                            RustFormatChainTextAt text, RustFormatChainChildComment back_comment,
                            const void* context);
bool rust_format_chain_post_comment(StrView snippet);
bool rust_format_chain_maybe_post_comment(StrView snippet);

typedef struct { StrView text; uint32_t value; bool normal; } RustFormatChainChar;
typedef RustFormatChainChar (*RustFormatChainCharAt)(const void* context, size_t index);
void rust_format_chain_trim_tries(Str* out, size_t count, RustFormatChainCharAt at, const void* context);
bool rust_format_chain_only_tries(StrView text);

typedef void (*RustFormatChainPrefix)(void* context, const void* expr, bool method_receiver);
void rust_format_chain_prefixes(const void* expr, RustFormatExprInspect inspect,
                                 RustFormatChainPrefix append, void* context);

#ifdef __cplusplus
}
#endif

#endif
