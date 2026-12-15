#ifndef RUST_FORMAT_PAIRS_H
#define RUST_FORMAT_PAIRS_H

#include "base/array.h"
#include "base/str.h"
#include "rust_format_shape.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const void* lhs;
    const void* rhs;
    uint8_t op;
    bool binary;
} RustFormatBinaryNode;
typedef RustFormatBinaryNode (*RustFormatReadBinary)(const void* node);
typedef ARRAY(const void*) RustFormatOperands;

RustFormatOperands rust_format_flatten_pairs(const void* root, uint8_t op, RustFormatReadBinary read);
bool rust_format_pair_fits(StrView lhs, StrView rhs, size_t infix, size_t suffix, size_t width, size_t tab_spaces);
bool rust_format_pair_tail_fits(StrView result, StrView last, size_t prefix_len, size_t width, size_t tab_spaces);

typedef struct {
    bool (*rewrite)(void* context, bool rhs, RustFormatShape shape, StrView* output);
    void (*append)(void* context, StrView text);
    StrView (*output)(void* context);
    void (*newline_indent)(void* context, RustFormatIndent indent);
    void (*exceeds)(void* context, size_t width);
} RustFormatPairOps;

bool rust_format_rewrite_pair(StrView prefix, StrView infix, StrView suffix, RustFormatShape shape,
                              bool separator_back, size_t max_width, size_t tab_spaces,
                              const RustFormatPairOps* ops, void* context);

typedef struct {
    bool (*default_operand)(void* context, size_t index, StrView* output);
    bool (*rewrite_operand)(void* context, size_t index, RustFormatShape shape, StrView* output);
    void (*append)(void* context, StrView text);
    StrView (*output)(void* context);
    void (*reset)(void* context);
    void (*newline_indent)(void* context, RustFormatIndent indent);
    void (*exceeds)(void* context, size_t width);
    bool (*fits)(void* context);
} RustFormatChainOps;

bool rust_format_rewrite_chain(size_t count, StrView separator, RustFormatShape shape,
                               size_t max_width, size_t tab_spaces, bool allow_horizontal,
                               const RustFormatChainOps* ops, void* context);

#ifdef __cplusplus
}
#endif

#endif
