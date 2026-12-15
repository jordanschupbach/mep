#include "rust_format_type_core.h"

bool rust_format_bounds_ordered(size_t count, RustFormatBoundLifetimeAt lifetime, const void* context) {
    bool found_lifetime = false;
    for (size_t i = 0; i < count; ++i) {
        if (lifetime(context, i)) found_lifetime = true;
        else if (found_lifetime) return false;
    }
    return true;
}

bool rust_format_bound_extendable(StrView text, bool lifetime) {
    return lifetime || rust_format_last_line_extendable(text);
}

bool rust_format_bound_retry(StrView text, size_t width, size_t count, bool forced, bool legacy) {
    return !forced && (count > 1 || (!legacy && count == 1)) &&
           (sv_find_char(text, '\n', 0) != SV_NPOS || text.len > width);
}

void rust_format_bound_joiner(Str* out, StrView indent, bool newline, bool leading_comment, bool trailing_comment) {
    if (!trailing_comment) {
        if (newline) str_append(out, indent);
        else str_push(out, ' ');
    }
    str_push(out, '+');
    if (!leading_comment) str_push(out, ' ');
}

bool rust_format_type_fn_arg_width(StrView output, size_t width, size_t* budget) {
    if (sv_find_char(output, '\n', 0) != SV_NPOS) return false;
    size_t used = output.len + 2;
    *budget = width > used ? width - used : 0;
    return true;
}

bool rust_format_type_path_separator(bool expression, bool in_macro, StrView snippet) {
    return expression || (in_macro && sv_starts_with(rust_format_trim_start(snippet), SV_LIT("::")));
}

static uint8_t append_segments(Str* out, size_t start, size_t end, bool qualified_trait, RustFormatShape shape,
                               const RustFormatTypePathOps* ops, void* context, uint32_t span_lo,
                               size_t* failure_width, uint32_t* failure_lo) {
    bool first = true;
    shape = rust_format_visual_shape(shape, 0);
    for (size_t i = start; i < end; ++i) {
        if (ops->root(context, i)) continue;
        if (!first) str_append_cstr(out, "::");
        first = false;
        size_t extra = rust_format_extra_offset(str_view(out), shape.indent.block + shape.offset);
        RustFormatShape segment = shape;
        if (!rust_format_sub_shape(&segment, extra, true)) {
            *failure_width = shape.width;
            *failure_lo = span_lo;
            return RUST_TYPE_PATH_WIDTH;
        }
        if (!ops->segment(context, i, qualified_trait, segment, &span_lo, out)) return RUST_TYPE_PATH_REWRITE;
    }
    return RUST_TYPE_PATH_OK;
}

uint8_t rust_format_type_path(Str* out, RustFormatTypePath path, RustFormatShape shape,
                              const RustFormatTypePathOps* ops, void* context,
                              size_t* failure_width, uint32_t* failure_lo) {
    bool global = path.global && !path.import_path;
    uint32_t lo = path.span_lo;
    if (path.qualified) {
        str_push(out, '<');
        if (!ops->self_type(context, shape, out)) return RUST_TYPE_PATH_REWRITE;
        if (path.skip) {
            str_append_cstr(out, global ? " as ::" : " as ");
            RustFormatShape trait = shape;
            if (!rust_format_sub_shape(&trait, 3, false)) {
                *failure_width = shape.width;
                *failure_lo = lo;
                return RUST_TYPE_PATH_WIDTH;
            }
            size_t end = path.skip < path.count ? path.skip : path.count;
            uint8_t status = append_segments(out, 0, end, true, trait, ops, context, lo, failure_width, failure_lo);
            if (status != RUST_TYPE_PATH_OK) return status;
        }
        str_append_cstr(out, ">::");
        lo = path.self_end + 1;
    } else if (global) {
        str_append_cstr(out, "::");
    }
    return append_segments(out, path.skip, path.count, false, shape, ops, context, lo, failure_width, failure_lo);
}

bool rust_format_function_shapes(RustFormatShape shape, size_t tab_spaces, size_t max_width,
                                  RustFormatShape* return_shape, RustFormatShape* list_shape) {
    *return_shape = shape;
    if (!rust_format_sub_shape(return_shape, 4, false)) return false;
    return_shape->offset += 4;

    RustFormatIndent indent = {shape.indent.block + tab_spaces, 0};
    size_t width = max_width > indent.block ? max_width - indent.block : 0;
    *list_shape = (RustFormatShape){width, indent, 0};
    return true;
}

void rust_format_function_empty_args(Str* out, StrView snippet, StrView inner, StrView outer) {
    StrView comment = rust_format_trim_end(rust_format_trim_start(snippet));
    bool line_comment = sv_starts_with(comment, SV_LIT("//"));
    if (line_comment) str_append(out, inner);
    str_append(out, comment);
    if (line_comment) str_append(out, outer);
}

void rust_format_spell_function_type(Str* out, StrView args, StrView result, StrView inner, StrView outer,
                                      StrView return_indent, size_t width, bool vertical) {
    str_push(out, '(');
    if (vertical) str_append(out, inner);
    str_append(out, args);
    if (vertical) str_append(out, outer);
    str_push(out, ')');
    if (result.len && rust_format_last_line_width(str_view(out)) + rust_format_first_line_width(result) > width) {
        str_push(out, '\n');
        str_append(out, return_indent);
        result = rust_format_trim_start(result);
    }
    str_append(out, result);
}

static bool append_param_default(Str* out, RustFormatShape* shape, size_t start, bool type_default) {
    str_append_cstr(out, " = ");
    size_t used = out->len - start;
    if (!rust_format_sub_shape(shape, used, false)) return false;
    if (type_default) shape->indent.alignment += used;
    shape->offset = shape->indent.alignment;
    return true;
}

uint8_t rust_format_type_param(Str* out, RustFormatTypeParam param, RustFormatShape shape,
                               RustFormatTypeParamRewrite rewrite, void* context) {
    size_t start = out->len;
    if (param.constant) str_append_cstr(out, "const ");
    str_append(out, param.name);
    if (param.constant) {
        str_append_cstr(out, ": ");
        if (!rewrite(context, RUST_TYPE_PARAM_CONST_TYPE, shape, out)) return RUST_TYPE_PARAM_REWRITE;
        if (param.const_default) {
            RustFormatShape nested = shape;
            if (!append_param_default(out, &nested, start, false)) return RUST_TYPE_PARAM_WIDTH;
            if (!rewrite(context, RUST_TYPE_PARAM_CONST_DEFAULT, nested, out)) return RUST_TYPE_PARAM_REWRITE;
        }
    }
    if (param.bounds) {
        str_append(out, param.colon);
        if (!rewrite(context, RUST_TYPE_PARAM_BOUNDS, shape, out)) return RUST_TYPE_PARAM_REWRITE;
    }
    if (param.type_default) {
        RustFormatShape nested = shape;
        if (!append_param_default(out, &nested, start, true)) return RUST_TYPE_PARAM_WIDTH;
        if (!rewrite(context, RUST_TYPE_PARAM_TYPE_DEFAULT, nested, out)) return RUST_TYPE_PARAM_REWRITE;
    }
    return RUST_TYPE_PARAM_OK;
}

void rust_format_type_param_attach(Str* out, StrView attrs, StrView param, StrView indent, bool doc) {
    str_append(out, attrs);
    if (doc) str_append(out, indent);
    else if (attrs.len) str_push(out, ' ');
    str_append(out, param);
}

static bool ref_subshape(RustFormatShape* shape, size_t used) {
    if (!rust_format_sub_shape(shape, used, false)) return false;
    shape->indent.alignment += used;
    shape->offset = shape->indent.alignment;
    return true;
}

uint8_t rust_format_type_ref(Str* out, RustFormatTypeRef ref, RustFormatShape shape,
                             const RustFormatTypeRefOps* ops, void* context) {
    str_push(out, '&');
    uint32_t comment_lo = ops->after(context, SV_LIT("&"));
    if (ref.lifetime) {
        RustFormatShape nested = shape;
        if (!ref_subshape(&nested, ref.mut ? 6 : 2)) return RUST_TYPE_PARAM_WIDTH;
        StrView lifetime;
        if (!ops->rewrite(context, true, nested, &lifetime)) return RUST_TYPE_PARAM_REWRITE;
        if (ops->comment(context, comment_lo, ref.lifetime_lo)) {
            if (!ops->combine(context, out, lifetime, comment_lo, ref.lifetime_lo, false))
                return RUST_TYPE_PARAM_REWRITE;
        } else {
            str_append(out, lifetime);
        }
        str_push(out, ' ');
        comment_lo = ref.lifetime_hi;
    }

    if (ref.pinned) str_append_cstr(out, ref.mut ? "pin " : "pin const ");
    if (ref.mut) {
        uint32_t mut_hi = ops->after(context, SV_LIT("mut"));
        if (ops->comment(context, comment_lo, mut_hi - 3)) {
            if (!ops->combine(context, out, SV_LIT("mut "), comment_lo, mut_hi - 3, true))
                return RUST_TYPE_PARAM_REWRITE;
        } else {
            str_append_cstr(out, "mut ");
        }
        comment_lo = mut_hi;
    }

    StrView inner;
    bool comment = ops->comment(context, comment_lo, ref.inner_lo);
    if (!comment && !ref_subshape(&shape, rust_format_last_line_width(str_view(out)))) return RUST_TYPE_PARAM_WIDTH;
    if (!ops->rewrite(context, false, shape, &inner)) return RUST_TYPE_PARAM_REWRITE;
    if (comment) {
        if (!ops->combine(context, out, inner, comment_lo, ref.inner_lo, true))
            return RUST_TYPE_PARAM_REWRITE;
    } else {
        str_append(out, inner);
    }
    return RUST_TYPE_PARAM_OK;
}

const char* rust_format_type_pointer_prefix(bool mut) { return mut ? "*mut " : "*const "; }

static void type_indent(Str* out, size_t width) {
    str_push(out, '\n');
    for (size_t i = 0; i < width; ++i) str_push(out, ' ');
}

uint8_t rust_format_type_delimited(Str* out, RustFormatShape shape, bool slice, bool legacy,
                                   size_t max_width, size_t tab_spaces,
                                   RustFormatTypeInnerRewrite rewrite, void* context) {
    RustFormatShape inner = shape;
    StrView text;
    bool multiline = false;
    if (slice || legacy) {
        if (!rust_format_sub_shape(&inner, slice ? 4 : 2, false)) return RUST_TYPE_PARAM_WIDTH;
        ++inner.indent.alignment;
        inner.offset = inner.indent.alignment;
        if (!rewrite(context, inner, &text)) return RUST_TYPE_PARAM_REWRITE;
    } else {
        bool horizontal = rust_format_sub_shape(&inner, 2, false) && rewrite(context, inner, &text) &&
                          sv_find_char(text, '\n', 0) == SV_NPOS;
        if (!horizontal) {
            inner = rust_format_block_shape(shape, tab_spaces);
            size_t indent = inner.indent.block + inner.indent.alignment;
            inner.width = max_width > indent ? max_width - indent : 0;
            if (!rewrite(context, inner, &text)) return RUST_TYPE_PARAM_REWRITE;
            multiline = true;
        }
    }

    str_push(out, slice ? '[' : '(');
    if (multiline) type_indent(out, inner.indent.block + inner.offset);
    str_append(out, text);
    if (multiline) type_indent(out, shape.indent.block + shape.indent.alignment);
    str_push(out, slice ? ']' : ')');
    return RUST_TYPE_PARAM_OK;
}

void rust_format_spell_impl_trait(Str* out, StrView bounds) {
    str_append_cstr(out, "impl");
    if (bounds.len) {
        str_push(out, ' ');
        str_append(out, bounds);
    }
}

void rust_format_spell_field_type(Str* out, StrView type, StrView variant, bool raw_variant,
                                  StrView field, bool raw_field) {
    str_append_cstr(out, "builtin # field_of(");
    str_append(out, type);
    str_append_cstr(out, ", ");
    if (variant.ptr) {
        if (raw_variant) str_append_cstr(out, "r#");
        str_append(out, variant);
        str_push(out, '.');
    }
    if (raw_field) str_append_cstr(out, "r#");
    str_append(out, field);
    str_push(out, ')');
}

void rust_format_spell_type_binder(Str* out, bool unsafe_binder, StrView parameters) {
    str_append_cstr(out, unsafe_binder ? "unsafe<" : "for<");
    str_append(out, parameters);
    str_append_cstr(out, "> ");
}

bool rust_format_spell_trait_prefix(Str* out, RustFormatShape* shape, StrView binder,
                                    uint8_t constness, bool async, uint8_t polarity) {
    if (binder.ptr) {
        size_t used = binder.len + 6;
        if (!rust_format_sub_shape(shape, used, false)) return false;
        shape->offset += used;
        rust_format_spell_type_binder(out, false, binder);
    }

    const char* keyword = "";
    if (constness == RUST_BOUND_CONST_ALWAYS) keyword = "const ";
    if (constness == RUST_BOUND_CONST_MAYBE) keyword = "[const] ";
    StrView prefix = sv_from_cstr(keyword);
    size_t used = prefix.len + (polarity == RUST_BOUND_NEGATIVE || polarity == RUST_BOUND_MAYBE);
    if (!rust_format_sub_shape(shape, used, false)) return false;
    shape->offset += used;

    str_append(out, prefix);
    if (async) str_append_cstr(out, "async ");
    if (polarity == RUST_BOUND_NEGATIVE) str_push(out, '!');
    if (polarity == RUST_BOUND_MAYBE) str_push(out, '?');
    return true;
}

uint8_t rust_format_assoc_constraint(Str* out, StrView name, bool args, bool equality, RustFormatShape shape,
                                      RustFormatAssocRewrite rewrite, void* context) {
    size_t start = out->len;
    str_append(out, name);
    if (args) {
        RustFormatShape nested = shape;
        if (!ref_subshape(&nested, name.len)) return RUST_TYPE_PARAM_WIDTH;
        if (!rewrite(context, nested, true, out)) return RUST_TYPE_PARAM_REWRITE;
    }
    str_append_cstr(out, equality ? " = " : ": ");
    if (!ref_subshape(&shape, out->len - start)) return RUST_TYPE_PARAM_WIDTH;
    return rewrite(context, shape, false, out) ? RUST_TYPE_PARAM_OK : RUST_TYPE_PARAM_REWRITE;
}

void rust_format_where_left(Str* out, StrView binder, StrView type, StrView colon, bool equality) {
    if (binder.ptr) rust_format_spell_type_binder(out, false, binder);
    str_append(out, type);
    if (equality) str_append_cstr(out, " =");
    else str_append(out, rust_format_trim_end(colon));
}

void rust_format_where_attach(Str* out, StrView attrs, StrView predicate, StrView indent,
                              size_t count, size_t inline_width, bool doc) {
    str_append(out, attrs);
    if (count) {
        size_t width = rust_format_last_line_width(attrs) + 1 + rust_format_first_line_width(predicate);
        if (doc || count > 1 || width > inline_width) str_append(out, indent);
        else str_push(out, ' ');
    }
    str_append(out, predicate);
}
