#include "rust_format_overflow_core.h"

bool rust_format_overflow_special(StrView callee, bool macro, bool attribute, bool modern, size_t* before) {
    static const struct { const char* name; size_t before; } macros[] = {
        // format! like macros
        // From the Rust Standard Library.
        {"eprint!", 0},
        {"eprintln!", 0},
        {"format!", 0},
        {"format_args!", 0},
        {"print!", 0},
        {"println!", 0},
        {"panic!", 0},
        {"unreachable!", 0},
        // From the `log` crate.
        {"debug!", 0},
        {"error!", 0},
        {"info!", 0},
        {"warn!", 0},
        // write! like macros
        {"assert!", 1},
        {"debug_assert!", 1},
        {"write!", 1},
        {"writeln!", 1},
        // assert_eq! like macros
        {"assert_eq!", 2},
        {"assert_ne!", 2},
        {"debug_assert_eq!", 2},
        {"debug_assert_ne!", 2},
    };
    if (macro) {
        for (size_t i = 0; i < sizeof(macros) / sizeof(macros[0]); ++i) {
            if (sv_eq_cstr(callee, macros[i].name)) {
                *before = macros[i].before;
                return true;
            }
        }
        if (!modern || !sv_eq_cstr(callee, "trace!")) return false;
    } else if (!attribute || !sv_eq_cstr(callee, "fail")) {
        return false;
    }
    *before = 0;
    return true;
}

RustFormatOverflowShapes rust_format_overflow_shapes(RustFormatShape shape, StrView callee,
                                                     size_t tab_spaces, size_t max_width) {
    size_t used = rust_format_extra_offset(callee, shape.indent.block + shape.offset);
    size_t width = shape.width > used + 2 ? shape.width - used - 2 : 0;

    RustFormatShape single = shape;
    size_t prefix = rust_format_last_line_width(callee) + 1;
    if (rust_format_sub_shape(&single, prefix, false) && rust_format_sub_shape(&single, 1, false)) {
        single.offset += prefix;
    } else {
        single = shape;
        single.width = 0;
    }

    RustFormatShape nested = shape;
    nested.indent.alignment = 0;
    nested = rust_format_block_shape(nested, tab_spaces);
    nested.width = max_width > nested.indent.block ? max_width - nested.indent.block - 1 : 0;
    return (RustFormatOverflowShapes){single, nested, width};
}

void rust_format_spell_overflow_call(Str* out, RustFormatOverflowCall call) {
    size_t used = rust_format_last_line_width(call.callee);
    size_t width = call.width > used ? call.width - used : 0;
    size_t extension = call.items.len ? rust_format_first_line_width(call.items) + 1 : 2;
    bool inline_call = !call.block_indent || (call.extendable && extension <= width) ||
        (!call.modern && call.in_macro && call.items.len + 2 <= width &&
         sv_find_char(call.items, '\n', 0) == SV_NPOS);
    str_append(out, call.callee);
    str_append(out, call.open);
    if (!inline_call && call.items.len) str_append(out, call.inner_indent);
    str_append(out, call.items);
    if (!inline_call) str_append(out, call.outer_indent);
    str_append(out, call.close);
}

bool rust_format_overflow_last_shape(RustFormatShape* shape, size_t count, bool single_nested_call,
                                      size_t args_max_width, RustFormatOverflowTextAt at, const void* context) {
    if (count == 1 && !single_nested_call) return true;

    size_t offset = 0;
    for (size_t i = 0; i + 1 < count; ++i) offset += 2 + at(context, i).len;
    if (shape->width > args_max_width) shape->width = args_max_width;
    if (!rust_format_sub_shape(shape, offset, false)) return false;
    shape->offset += offset;
    return true;
}

uint8_t rust_format_overflow_last_action(size_t count, bool horizontal, StrView candidate) {
    if (!horizontal || !candidate.ptr) return RUST_OVERFLOW_REWRITE_LAST;
    if (count == 1) {
        RustFormatNewlines breaks = rust_format_count_lf_crlf(candidate);
        if (breaks.lf + breaks.crlf == 1) return RUST_OVERFLOW_TRY_UNBROKEN;
    }
    return RUST_OVERFLOW_KEEP_LAST;
}

bool rust_format_overflow_single_arg(StrView arg, bool has_comment, size_t used, size_t budget) {
    return budget && !has_comment && used <= budget && sv_find_char(arg, '\n', 0) == SV_NPOS;
}

typedef struct {
    RustFormatListMeasureAt measure;
    const void* context;
    size_t start;
} ItemRange;

static RustFormatListMeasure measure_range(const void* opaque, size_t index) {
    const ItemRange* range = opaque;
    return range->measure(range->context, range->start + index);
}

uint8_t rust_format_overflow_tactic(size_t count, size_t auto_width, size_t inline_width,
                                    size_t nested_width, size_t short_width, const RustFormatOverflowTacticOps* ops,
                                    const void* context, size_t* special) {
    if (count == 1) {
        RustFormatListMeasure arg = ops->measure(context, 0);
        if (rust_format_overflow_single_arg(arg.text, arg.pre_comment.ptr || arg.post_comment.ptr,
                                           rust_format_list_item_width(arg), inline_width))
            return RUST_LIST_HORIZONTAL;
    }

    uint8_t tactic = rust_format_choose_list_layout(count, ops->measure, context, RUST_LIST_WANT_LIMITED,
                                                   auto_width, inline_width, 2);
    if (tactic != RUST_LIST_VERTICAL) return tactic;
    size_t before;
    bool simple;
    if (ops->special(context, &before, &simple)) {
        if (!simple || before >= count) return tactic;
        if (rust_format_choose_list_layout(before, ops->measure, context, RUST_LIST_WANT_HORIZONTAL_VERTICAL,
                                           nested_width, nested_width, 2) != RUST_LIST_HORIZONTAL)
            return tactic;
        ItemRange rest = {ops->measure, context, before + 1};
        if (rust_format_choose_list_layout(count - rest.start, measure_range, &rest,
                RUST_LIST_WANT_HORIZONTAL_VERTICAL, nested_width, nested_width, 2) == RUST_LIST_HORIZONTAL) {
            *special = before;
            return RUST_LIST_SPECIAL_MACRO;
        }
    } else if (ops->simple(context)) {
        for (size_t i = 0; i < count; ++i) {
            if (ops->measure(context, i).text.len > short_width) return tactic;
        }
        return RUST_LIST_MIXED;
    }
    return tactic;
}

bool rust_format_overflow_ends_with_newline(uint8_t tactic, bool block_indent) {
    return block_indent && (tactic == RUST_LIST_VERTICAL || tactic == RUST_LIST_MIXED);
}
