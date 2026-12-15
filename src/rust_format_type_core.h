#ifndef RUST_FORMAT_TYPE_CORE_H
#define RUST_FORMAT_TYPE_CORE_H

#include "rust_format_shape.h"
#include "rust_format_text.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef bool (*RustFormatBoundLifetimeAt)(const void* context, size_t index);
bool rust_format_bounds_ordered(size_t count, RustFormatBoundLifetimeAt lifetime, const void* context);
bool rust_format_bound_extendable(StrView text, bool lifetime);
bool rust_format_bound_retry(StrView text, size_t width, size_t count, bool forced, bool legacy);
void rust_format_bound_joiner(Str* out, StrView indent, bool newline, bool leading_comment, bool trailing_comment);
bool rust_format_type_fn_arg_width(StrView output, size_t width, size_t* budget);
bool rust_format_type_path_separator(bool expression, bool in_macro, StrView snippet);

typedef struct {
    bool (*root)(const void* context, size_t index);
    bool (*segment)(void* context, size_t index, bool qualified_trait, RustFormatShape shape,
                    uint32_t* span_lo, Str* out);
    bool (*self_type)(void* context, RustFormatShape shape, Str* out);
} RustFormatTypePathOps;
typedef struct {
    size_t count, skip;
    uint32_t span_lo, self_end;
    bool global, qualified, import_path;
} RustFormatTypePath;
enum { RUST_TYPE_PATH_OK, RUST_TYPE_PATH_WIDTH, RUST_TYPE_PATH_REWRITE };
uint8_t rust_format_type_path(Str* out, RustFormatTypePath path, RustFormatShape shape,
                              const RustFormatTypePathOps* ops, void* context,
                              size_t* failure_width, uint32_t* failure_lo);

bool rust_format_function_shapes(RustFormatShape shape, size_t tab_spaces, size_t max_width,
                                  RustFormatShape* return_shape, RustFormatShape* list_shape);
void rust_format_function_empty_args(Str* out, StrView snippet, StrView inner, StrView outer);
void rust_format_spell_function_type(Str* out, StrView args, StrView result, StrView inner, StrView outer,
                                      StrView return_indent, size_t width, bool vertical);

enum { RUST_TYPE_PARAM_CONST_TYPE, RUST_TYPE_PARAM_CONST_DEFAULT, RUST_TYPE_PARAM_BOUNDS,
       RUST_TYPE_PARAM_TYPE_DEFAULT };
typedef bool (*RustFormatTypeParamRewrite)(void* context, uint8_t part, RustFormatShape shape, Str* out);
typedef struct {
    StrView name, colon;
    bool constant, bounds, const_default, type_default;
} RustFormatTypeParam;
enum { RUST_TYPE_PARAM_OK, RUST_TYPE_PARAM_WIDTH, RUST_TYPE_PARAM_REWRITE };
uint8_t rust_format_type_param(Str* out, RustFormatTypeParam param, RustFormatShape shape,
                               RustFormatTypeParamRewrite rewrite, void* context);
void rust_format_type_param_attach(Str* out, StrView attrs, StrView param, StrView indent, bool doc);

typedef struct {
    uint32_t lifetime_lo, lifetime_hi, inner_lo;
    bool lifetime, pinned, mut;
} RustFormatTypeRef;
typedef struct {
    uint32_t (*after)(void* context, StrView token);
    bool (*comment)(void* context, uint32_t lo, uint32_t hi);
    bool (*rewrite)(void* context, bool lifetime, RustFormatShape shape, StrView* out);
    bool (*combine)(void* context, Str* prefix, StrView right, uint32_t lo, uint32_t hi, bool trim);
} RustFormatTypeRefOps;
uint8_t rust_format_type_ref(Str* out, RustFormatTypeRef ref, RustFormatShape shape,
                             const RustFormatTypeRefOps* ops, void* context);
const char* rust_format_type_pointer_prefix(bool mut);

typedef bool (*RustFormatTypeInnerRewrite)(void* context, RustFormatShape shape, StrView* out);
uint8_t rust_format_type_delimited(Str* out, RustFormatShape shape, bool slice, bool legacy,
                                   size_t max_width, size_t tab_spaces,
                                   RustFormatTypeInnerRewrite rewrite, void* context);
void rust_format_spell_impl_trait(Str* out, StrView bounds);
void rust_format_spell_field_type(Str* out, StrView type, StrView variant, bool raw_variant,
                                  StrView field, bool raw_field);

enum { RUST_BOUND_CONST_NEVER, RUST_BOUND_CONST_ALWAYS, RUST_BOUND_CONST_MAYBE };
enum { RUST_BOUND_POSITIVE, RUST_BOUND_NEGATIVE, RUST_BOUND_MAYBE };
void rust_format_spell_type_binder(Str* out, bool unsafe_binder, StrView parameters);
bool rust_format_spell_trait_prefix(Str* out, RustFormatShape* shape, StrView binder,
                                    uint8_t constness, bool async, uint8_t polarity);

typedef bool (*RustFormatAssocRewrite)(void* context, RustFormatShape shape, bool args, Str* out);
uint8_t rust_format_assoc_constraint(Str* out, StrView name, bool args, bool equality, RustFormatShape shape,
                                      RustFormatAssocRewrite rewrite, void* context);
void rust_format_where_left(Str* out, StrView binder, StrView type, StrView colon, bool equality);
void rust_format_where_attach(Str* out, StrView attrs, StrView predicate, StrView indent,
                              size_t count, size_t inline_width, bool doc);

#ifdef __cplusplus
}
#endif

#endif
