#include "rust_format_pattern_core.h"

static uint8_t short_kind(const void* pattern, bool legacy, RustFormatPatternInspect inspect,
                          RustFormatPatternElement element, uint32_t* error_offset) {
    RustFormatPatternView p = inspect(pattern);
    switch (p.kind) {
    case RUST_AST_PAT_Missing:
        *error_offset = p.offset;
        return RUST_PATTERN_MISSING;
    case RUST_AST_PAT_Rest:
    case RUST_AST_PAT_Never:
    case RUST_AST_PAT_Wild:
    case RUST_AST_PAT_Err:
        return RUST_PATTERN_SHORT;
    case RUST_AST_PAT_Expr:
        switch (p.expr_kind) {
        case RUST_AST_EXPR_Lit: return RUST_PATTERN_SHORT;
        case RUST_AST_EXPR_Unary:
            if (p.negated && p.operand_kind == RUST_AST_EXPR_Lit) return RUST_PATTERN_SHORT;
            *error_offset = p.expr_offset;
            return p.negated ? RUST_PATTERN_BAD_NEGATED : RUST_PATTERN_BAD_EXPR;
        case RUST_AST_EXPR_ConstBlock:
        case RUST_AST_EXPR_Path:
            return legacy ? RUST_PATTERN_SHORT : RUST_PATTERN_LONG;
        default:
            *error_offset = p.expr_offset;
            return RUST_PATTERN_BAD_EXPR;
        }
    case RUST_AST_PAT_Ident:
        return p.sub ? RUST_PATTERN_LONG : RUST_PATTERN_SHORT;
    case RUST_AST_PAT_Tuple:
        return p.elements <= 1 ? RUST_PATTERN_SHORT : RUST_PATTERN_LONG;
    case RUST_AST_PAT_TupleStruct:
        return p.path_segments <= 1 && p.elements <= 1 ? RUST_PATTERN_SHORT : RUST_PATTERN_LONG;
    case RUST_AST_PAT_Box:
    case RUST_AST_PAT_Deref:
    case RUST_AST_PAT_Ref:
    case RUST_AST_PAT_Paren:
        return short_kind(p.sub, legacy, inspect, element, error_offset);
    case RUST_AST_PAT_Or:
        for (size_t i = 0; i < p.elements; ++i) {
            uint8_t result = short_kind(element(pattern, i), legacy, inspect, element, error_offset);
            if (result != RUST_PATTERN_SHORT) return result;
        }
        return RUST_PATTERN_SHORT;
    default:
        return RUST_PATTERN_LONG;
    }
}

uint8_t rust_format_short_pattern(const void* pattern, StrView text, bool legacy,
                                  RustFormatPatternInspect inspect, RustFormatPatternElement element,
                                  uint32_t* error_offset) {
    if (text.len > 20 || sv_find_char(text, '\n', 0) != SV_NPOS) return RUST_PATTERN_LONG;
    return short_kind(pattern, legacy, inspect, element, error_offset);
}

bool rust_format_pattern_overflow(const void* pattern, size_t count, bool block_indent,
                                  RustFormatPatternInspect inspect, RustFormatPatternExprOverflow expr_overflow,
                                  const void* context) {
    while (pattern) {
        RustFormatPatternView p = inspect(pattern);
        switch (p.kind) {
        case RUST_AST_PAT_Path:
        case RUST_AST_PAT_Tuple:
        case RUST_AST_PAT_Struct:
        case RUST_AST_PAT_TupleStruct:
            return block_indent && count == 1;
        case RUST_AST_PAT_Ref:
        case RUST_AST_PAT_Box:
            pattern = p.sub;
            break;
        case RUST_AST_PAT_Expr:
            return expr_overflow(context, p.expr, count);
        default:
            return false;
        }
    }
    return false;
}

void rust_format_pattern_rest(Str* out, StrView fields, StrView indent, size_t width, bool trailing_comma) {
    str_append(out, fields);
    if (fields.len > width || sv_find_char(fields, '\n', 0) != SV_NPOS) {
        if (!trailing_comma) str_push(out, ',');
        str_push(out, '\n');
        str_append(out, indent);
    } else if (fields.len) {
        if (!trailing_comma) str_push(out, ',');
        str_push(out, ' ');
    }
    str_append_cstr(out, "..");
}

bool rust_format_tuple_pattern_comma(size_t count, bool has_path, bool last_rest) {
    return count == 1 && !has_path && !last_rest;
}

bool rust_format_pattern_field_inline(StrView name, StrView pattern, size_t width) {
    return name.len <= width && width - name.len >= 2 && pattern.len <= width - name.len - 2;
}

void rust_format_spell_pattern_field(Str* out, StrView name, StrView pattern, StrView indent, bool inline_field) {
    str_append(out, name);
    str_append_cstr(out, inline_field ? ": " : ":\n");
    if (!inline_field) str_append(out, indent);
    str_append(out, pattern);
}

const char* rust_format_pattern_range_operator(uint8_t kind) {
    switch (kind) {
    case RUST_PATTERN_RANGE_EXCLUDED: return "..";
    case RUST_PATTERN_RANGE_DOTS: return "...";
    case RUST_PATTERN_RANGE_INCLUDED: return "..=";
    default: return "";
    }
}

uint8_t rust_format_rewrite_binding(RustFormatBinding b, const RustFormatBindingOps* ops, void* context,
                                    StrView* out) {
    StrView sub = {0};
    if (b.has_sub) {
        size_t used = b.mut.len + b.ref.len + b.pin.len + b.ref_mut.len + b.name.len + 2;
        if (used > b.width) return RUST_BINDING_WIDTH;
        uint32_t lo = ops->find(context, b.lo, b.hi, SV_LIT("@"), true);
        StrView text;
        if (!ops->rewrite_sub(context, b.width - used, &text) ||
            !ops->combine(context, SV_LIT("@"), text, lo, b.sub_lo, &sub)) return RUST_BINDING_REWRITE_FAILED;
    }

    StrView prefix = {0};
    uint32_t prefix_end = b.lo;
    if (b.mut.len && b.ref.len) {
        uint32_t mut_end = ops->find(context, b.lo, b.hi, SV_LIT("mut"), true);
        uint32_t ref_start = ops->find(context, b.lo, b.hi, SV_LIT("ref"), false);
        prefix_end = ops->find(context, b.lo, b.hi, SV_LIT("ref"), true);
        if (!ops->combine(context, b.mut, b.ref, mut_end, ref_start, &prefix)) return RUST_BINDING_REWRITE_FAILED;
    } else if (b.mut.len || b.ref.len) {
        prefix = b.mut.len ? b.mut : b.ref;
        prefix_end = ops->find(context, b.lo, b.hi, prefix, true);
    }

    if (b.pin.len) {
        if (!prefix.len) return RUST_BINDING_PIN;
        uint32_t ref_end = ops->find(context, b.lo, b.hi, SV_LIT("ref"), true);
        uint32_t pin_start = ops->find(context, b.lo, b.hi, SV_LIT("pin"), false);
        prefix_end = ops->find(context, b.lo, b.hi, SV_LIT("pin"), true);
        if (!ops->combine(context, prefix, b.pin, ref_end, pin_start, &prefix)) return RUST_BINDING_REWRITE_FAILED;
    } else if (!prefix.len) {
        prefix_end = b.lo;
    }

    if (b.ref_mut.len) {
        if (!prefix.len) return RUST_BINDING_REF_MUT;
        StrView previous = b.pin.len ? SV_LIT("pin") : SV_LIT("ref");
        uint32_t previous_end = ops->find(context, b.lo, b.hi, previous, true);
        uint32_t mut_start = ops->find(context, prefix_end, b.hi, b.ref_mut, false);
        prefix_end = ops->find(context, prefix_end, b.hi, b.ref_mut, true);
        if (!ops->combine(context, prefix, b.ref_mut, previous_end, mut_start, &prefix))
            return RUST_BINDING_REWRITE_FAILED;
    } else if (!prefix.len) {
        prefix_end = b.lo;
    }

    StrView name = b.name;
    if (sub.len) {
        uint32_t at = ops->find(context, b.lo, b.hi, SV_LIT("@"), false);
        if (!ops->combine(context, name, sub, b.name_hi, at, &name)) return RUST_BINDING_REWRITE_FAILED;
    }
    return ops->combine(context, prefix, name, prefix_end, b.name_lo, out)
        ? RUST_BINDING_OK : RUST_BINDING_REWRITE_FAILED;
}
