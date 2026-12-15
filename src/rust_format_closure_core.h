#ifndef RUST_FORMAT_CLOSURE_CORE_H
#define RUST_FORMAT_CLOSURE_CORE_H

#include "rust_format_text.h"
#include "rust_format_shape.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef bool (*RustFormatClosureComment)(const void* context, const void* block);
bool rust_format_closure_needs_block(size_t statements, bool unsafe_block, bool has_attrs, bool labeled,
                                      StrView prefix, RustFormatClosureComment comment,
                                      const void* context, const void* block);
bool rust_format_closure_veto_wrap(RustAstExprKind body, RustAstExprKind left);
bool rust_format_closure_force_block(const void* expr, bool in_macro, bool modern, RustFormatExprInspect inspect);
bool rust_format_closure_allow_multiline(const void* expr, RustFormatExprInspect inspect);

enum { RUST_CLOSURE_EMPTY, RUST_CLOSURE_UNWRAP, RUST_CLOSURE_KEEP_BLOCK,
       RUST_CLOSURE_EXPRESSION, RUST_CLOSURE_WRAP };
typedef bool (*RustFormatClosureRewrite)(void* context, uint8_t action);
void rust_format_rewrite_closure_body(bool block, bool empty_without_comments, bool default_return,
                                      bool in_macro, RustFormatClosureRewrite rewrite, void* context);

typedef const void* (*RustFormatClosureUnwrap)(const void* context, const void* expr);
const void* rust_format_unwrap_closure(const void* body, RustFormatClosureUnwrap unwrap, const void* context);
bool rust_format_closure_retry_inline(StrView wrapped, bool default_return);
bool rust_format_closure_wrap_condition(StrView condition, size_t width);

enum { RUST_CLOSURE_CAPTURE_REF, RUST_CLOSURE_CAPTURE_MOVE, RUST_CLOSURE_CAPTURE_USE };
void rust_format_closure_prefix(Str* out, bool binder, StrView lifetimes, bool constant,
                                bool immovable, uint8_t coroutine, uint8_t capture);
bool rust_format_closure_param_shapes(RustFormatShape shape, size_t prefix_width, RustFormatShape* nested,
                                      RustFormatShape* param, size_t* failure_width);
size_t rust_format_closure_decl(Str* out, StrView prefix, StrView params, StrView return_type, StrView indent);

#ifdef __cplusplus
}
#endif

#endif
