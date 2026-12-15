#include "rust_format_match_core.h"


static bool multiline(StrView text) { return sv_find_char(text, '\n', 0) != SV_NPOS; }

const char* rust_format_match_comma(bool trailing_block_comma, bool plain_block) {
    return trailing_block_comma || !plain_block ? "," : "";
}

bool rust_format_match_inline_allowed(StrView pattern, bool guard, bool empty_block, bool attrs) {
    return !attrs && (!guard || !multiline(pattern) || empty_block);
}

bool rust_format_match_inline_fits(StrView body, size_t width, bool block) {
    return block || (!multiline(body) && rust_format_display_width(body) <= width);
}

bool rust_format_match_choose_next(StrView original, bool next_ok, bool prefer_next, bool extend, size_t width) {
    if (!original.ptr) return true;
    if (!next_ok) return false;
    if (prefer_next) return true;
    if (extend && rust_format_first_line_width(original) <= width) return false;
    return multiline(original);
}

void rust_format_spell_match_arm(Str* out, RustFormatMatchArm arm) {
    str_append(out, arm.pattern);
    str_append_cstr(out, " =>");
    if (arm.inline_body) {
        str_push(out, ' ');
    } else {
        if (arm.comment.len) {
            str_append(out, arm.block ? arm.inner_indent : arm.outer_indent);
            str_append(out, arm.comment);
        }
        if (!arm.block && arm.wrap) {
            if (arm.forbid_inline || arm.comment.len) str_append(out, arm.outer_indent);
            else str_push(out, ' ');
            str_push(out, '{');
        }
        str_append(out, arm.inner_indent);
    }

    str_append(out, arm.body);
    if (arm.inline_body || arm.block) {
        str_append(out, arm.comma);
    } else if (arm.wrap) {
        if (arm.semicolon) str_push(out, ';');
        str_append(out, arm.outer_indent);
        str_push(out, '}');
        if (arm.trailing_block_comma) str_push(out, ',');
    } else {
        str_push(out, ',');
    }
}

uint8_t rust_format_rewrite_guard(RustFormatShape shape, size_t pattern_width, bool multiline_pattern,
                                  size_t tab_spaces, size_t max_width, RustFormatGuardRewrite rewrite,
                                  void* context, StrView* out, RustFormatIndent* indent) {
    if (!multiline_pattern) {
        RustFormatShape inline_shape = shape;
        size_t prefix = pattern_width + 4;
        if (rust_format_sub_shape(&inline_shape, prefix, false) &&
            rust_format_sub_shape(&inline_shape, 5, false)) {
            inline_shape.offset += prefix;
            if (rewrite(context, inline_shape, out) && (!multiline(*out) || pattern_width <= tab_spaces))
                return RUST_GUARD_INLINE;
        }
    }

    RustFormatIndent nested = rust_format_block_indent(shape.indent, tab_spaces);
    size_t used = nested.block + nested.alignment;
    RustFormatShape next = {max_width > used ? max_width - used : 0, nested, nested.alignment};
    if (!rust_format_sub_shape(&next, 3, false) || !rust_format_sub_shape(&next, 5, false))
        return RUST_GUARD_WIDTH;
    next.offset += 3;
    *indent = next.indent;
    return rewrite(context, next, out) ? RUST_GUARD_INDENTED : RUST_GUARD_FAILED;
}

uint8_t rust_format_match_collapse(StrView text, size_t width) {
    if (width < 2 || !sv_starts_with(text, SV_LIT("{"))) return RUST_MATCH_BLOCK_KEEP;
    StrView rest = rust_format_trim_start(sv_tail(text, 1));
    if (!rest.len) return RUST_MATCH_BLOCK_INVALID;
    return rest.len == 1 ? RUST_MATCH_BLOCK_COLLAPSE : RUST_MATCH_BLOCK_KEEP;
}

bool rust_format_match_can_flatten(const void* expression, RustFormatExprInspect inspect) {
    while (expression) {
        RustFormatExprView expr = inspect(expression);
        switch (expr.kind) {
        case RUST_AST_EXPR_Loop:
        case RUST_AST_EXPR_Match:
        case RUST_AST_EXPR_Block:
        case RUST_AST_EXPR_Closure:
        case RUST_AST_EXPR_Array:
        case RUST_AST_EXPR_Call:
        case RUST_AST_EXPR_MethodCall:
        case RUST_AST_EXPR_MacCall:
        case RUST_AST_EXPR_Struct:
        case RUST_AST_EXPR_Tup:
            return true;
        case RUST_AST_EXPR_AddrOf:
        case RUST_AST_EXPR_Try:
        case RUST_AST_EXPR_Unary:
        case RUST_AST_EXPR_Index:
        case RUST_AST_EXPR_Cast:
            expression = expr.lhs;
            break;
        default:
            return false;
        }
    }
    return false;
}

uint8_t rust_format_match_rewrite_body(RustFormatShape shape, RustFormatIndent next_indent, size_t max_width,
                                       StrView pattern, size_t comma_width, bool forbid_inline, bool block,
                                       bool extend, RustFormatArmRewrite rewrite, RustFormatArmPreferNext prefer,
                                       void* context, StrView* out) {
    StrView original = {0};
    RustFormatShape inline_shape = shape;
    size_t prefix = rust_format_extra_offset(pattern, shape.indent.block + shape.offset) + 4;
    bool inline_ok = !forbid_inline && rust_format_sub_shape(&inline_shape, prefix, false) &&
                     rust_format_sub_shape(&inline_shape, comma_width, false);
    if (inline_ok) {
        inline_shape.offset += prefix;
        if (rewrite(context, inline_shape, false, &original) &&
            rust_format_match_inline_fits(original, inline_shape.width, block)) {
            *out = original;
            return RUST_ARM_INLINE;
        }
    }

    size_t indent = next_indent.block + next_indent.alignment;
    RustFormatShape next_shape = {max_width > indent ? max_width - indent : 0,
                                 next_indent, next_indent.alignment};
    StrView next;
    bool next_ok = rewrite(context, next_shape, true, &next);
    bool prefer_next = original.ptr && next_ok && prefer(original, next);
    if (rust_format_match_choose_next(original, next_ok, prefer_next, extend, inline_shape.width)) {
        if (!next_ok) return RUST_ARM_FAILED;
        *out = next;
        return RUST_ARM_NEXT;
    }
    *out = original;
    return RUST_ARM_INLINE;
}

size_t rust_format_match_pattern_overhead(bool labeled_block, size_t label_width) {
    return labeled_block ? 7 + label_width : 5;
}

bool rust_format_match_condition_shape(RustFormatShape* shape, size_t max_width) {
    size_t used = shape->indent.block + shape->offset;
    shape->width = max_width > used ? max_width - used : 0;
    if (!rust_format_sub_shape(shape, 6, false)) return false;
    shape->offset += 6;
    return true;
}

void rust_format_spell_match(Str* out, RustFormatMatch match) {
    if (match.empty) {
        if (!rust_format_trim_start(match.empty_body).len) {
            str_append_cstr(out, "match ");
            str_append(out, match.condition);
            str_append_cstr(out, " {}");
        } else {
            str_append(out, match.original);
        }
        return;
    }

    if (!match.postfix) str_append_cstr(out, "match ");
    str_append(out, match.condition);
    if (match.postfix) str_append_cstr(out, ".match");
    bool separate = !rust_format_last_line_extendable(match.condition) &&
                    (multiline(match.condition) || match.condition.len + 2 > match.condition_width);
    if (separate) {
        str_push(out, '\n');
        str_append(out, match.outer_indent);
    } else {
        str_push(out, ' ');
    }
    str_append_cstr(out, "{\n");
    if (match.attrs.ptr) {
        str_append(out, match.inner_indent);
        str_append(out, match.attrs);
        str_push(out, '\n');
    }
    str_append(out, match.inner_indent);
    str_append(out, match.arms);
    str_push(out, '\n');
    str_append(out, match.outer_indent);
    str_push(out, '}');
}

bool rust_format_match_arrow_comment(StrView snippet, bool legacy, RustFormatMatchArrowSearch search,
                                      StrView* comment) {
    snippet = rust_format_trim_end(rust_format_trim_start(snippet));
    size_t arrow = SV_NPOS;
    if (legacy) {
        for (size_t i = snippet.len; i >= 2; --i) {
            if (snippet.ptr[i - 2] == '=' && snippet.ptr[i - 1] == '>') {
                arrow = i - 2;
                break;
            }
        }
    } else {
        arrow = search(snippet);
    }
    if (arrow == SV_NPOS) return false;
    *comment = rust_format_trim_end(rust_format_trim_start(sv_tail(snippet, arrow + 2)));
    return true;
}

const void* rust_format_match_flatten(const void* body, bool try_condition, bool force_multiline,
                                     RustFormatMatchInspectBlock block, RustFormatExprInspect inspect,
                                     RustFormatMatchMultilineCond condition, const void* context, bool* extend) {
    for (;;) {
        RustFormatMatchBlock view = block(context, body);
        if (!view.simple) break;
        if (!view.inner) {
            *extend = false;
            return body;
        }
        if (!view.inner_block) {
            if (try_condition && condition(context, view.inner)) {
                *extend = false;
                return body;
            }
            body = view.inner;
            break;
        }
        if (view.inner_attrs) {
            *extend = true;
            return body;
        }
        body = view.inner;
        try_condition = false;
    }
    *extend = !force_multiline && rust_format_match_can_flatten(body, inspect);
    return body;
}

uint32_t rust_format_match_arm_lo(StrView pattern, uint32_t arm_lo, uint32_t pattern_lo) {
    return sv_starts_with(pattern, SV_LIT("|")) && pattern_lo < arm_lo ? pattern_lo : arm_lo;
}
