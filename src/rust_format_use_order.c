#include "rust_format_use_order.h"

#include "rust_format_reorder_core.h"
#include "rust_format_text.h"

// Decodes one UTF-8 char at s[i] (the text is valid UTF-8: it is source text).
static uint32_t decode_char(StrView s, size_t i, size_t* len) {
    unsigned char b = (unsigned char)s.ptr[i];
    if (b < 0x80) {
        *len = 1;
        return b;
    }
    size_t n = b >= 0xF0 ? 4 : (b >= 0xE0 ? 3 : 2);
    uint32_t c = b & (n == 2 ? 0x1Fu : (n == 3 ? 0x0Fu : 0x07u));
    for (size_t k = 1; k < n && i + k < s.len; k++) c = (c << 6) | ((unsigned char)s.ptr[i + k] & 0x3Fu);
    *len = n;
    return c;
}

// char::is_uppercase (the Unicode Uppercase property). ASCII is exact; the
// non-ASCII part covers the common alphabets (Latin-1, Latin Extended-A,
// Latin Extended Additional, Greek, Cyrillic, Armenian, fullwidth, circled
// letters, Roman numerals), not the whole table.
static bool char_is_uppercase(uint32_t c) {
    if (c < 0x80) return c >= 'A' && c <= 'Z';
    if ((c >= 0xC0 && c <= 0xD6) || (c >= 0xD8 && c <= 0xDE)) return true;
    if (c >= 0x100 && c <= 0x137) return (c & 1) == 0;
    if (c >= 0x139 && c <= 0x148) return (c & 1) == 1;
    if (c >= 0x14A && c <= 0x177) return (c & 1) == 0;
    if (c == 0x178 || c == 0x179 || c == 0x17B || c == 0x17D) return true;
    if (c == 0x386 || (c >= 0x388 && c <= 0x38A) || c == 0x38C || c == 0x38E || c == 0x38F) return true;
    if ((c >= 0x391 && c <= 0x3A1) || (c >= 0x3A3 && c <= 0x3AB)) return true;
    if (c >= 0x400 && c <= 0x42F) return true;
    if ((c >= 0x460 && c <= 0x481) || (c >= 0x48A && c <= 0x4BF)) return (c & 1) == 0;
    if (c >= 0x531 && c <= 0x556) return true;
    if ((c >= 0x1E00 && c <= 0x1E94) || (c >= 0x1EA0 && c <= 0x1EFE)) return (c & 1) == 0;
    if (c >= 0x2160 && c <= 0x216F) return true;
    if (c >= 0x24B6 && c <= 0x24CF) return true;
    if (c >= 0xFF21 && c <= 0xFF3A) return true;
    return false;
}

// char::is_numeric (general categories Nd, Nl, No). ASCII is exact; the
// non-ASCII part covers the common decimal digit blocks and number forms.
static bool char_is_numeric(uint32_t c) {
    if (c < 0x80) return c >= '0' && c <= '9';
    if (c == 0xB2 || c == 0xB3 || c == 0xB9 || (c >= 0xBC && c <= 0xBE)) return true;
    static const uint32_t zeros[] = {0x660, 0x6F0, 0x7C0, 0x966, 0x9E6, 0xA66, 0xAE6, 0xB66, 0xBE6, 0xC66,
                                      0xCE6, 0xD66, 0xDE6, 0xE50, 0xED0, 0xF20, 0x1040, 0x1090, 0x17E0,
                                      0x1810, 0xFF10};
    for (size_t i = 0; i < sizeof(zeros) / sizeof(zeros[0]); ++i)
        if (c >= zeros[i] && c <= zeros[i] + 9) return true;
    if (c >= 0x2150 && c <= 0x2189) return true;
    if (c >= 0x2460 && c <= 0x249B) return true;
    return false;
}

// is_upper_snake_case (inside Ord for UseSegment).
static bool is_upper_snake_case(StrView s) {
    for (size_t i = 0; i < s.len;) {
        size_t len = 1;
        uint32_t c = decode_char(s, i, &len);
        if (!(char_is_uppercase(c) || c == '_' || char_is_numeric(c))) return false;
        i += len;
    }
    return true;
}

// ident.starts_with(char::is_uppercase)
static bool starts_with_uppercase(StrView s) {
    if (!s.len) return false;
    size_t len = 1;
    return char_is_uppercase(decode_char(s, 0, &len));
}

static int count_compare(size_t a, size_t b) { return (a > b) - (a < b); }

static StrView unraw(StrView text) {
    while (sv_starts_with(text, SV_LIT("r#"))) text = sv_tail(text, 2);
    return text;
}

static int text_compare(StrView a, StrView b, bool modern) {
    if (modern) return rust_format_version_compare(unraw(a), unraw(b));
    int cmp = sv_cmp(a, b);
    return (cmp > 0) - (cmp < 0);
}

static int alias_compare(StrView a, StrView b, bool modern) {
    if (!a.ptr || !b.ptr) return count_compare(a.ptr != NULL, b.ptr != NULL);
    return text_compare(a, b, modern);
}

int rust_format_compare_use_segment(RustFormatUseSegment a, RustFormatUseSegment b,
                                    const RustFormatUseOrder* order) {
    static const uint8_t rank[] = {3, 0, 1, 2, 4, 5};
    if (a.tag != b.tag) return count_compare(rank[a.tag], rank[b.tag]);

    switch (a.tag) {
    case RUST_USE_SELF:
    case RUST_USE_SUPER:
    case RUST_USE_CRATE:
        return alias_compare(a.alias, b.alias, a.modern);
    case RUST_USE_IDENT: {
        if (!a.modern) {
            int cmp = count_compare(is_upper_snake_case(a.ident), is_upper_snake_case(b.ident));
            if (cmp) return cmp;
            cmp = count_compare(starts_with_uppercase(a.ident), starts_with_uppercase(b.ident));
            if (cmp) return cmp;
        }
        int cmp = text_compare(a.ident, b.ident, a.modern);
        return cmp ? cmp : alias_compare(a.alias, b.alias, a.modern);
    }
    case RUST_USE_LIST: {
        size_t count = a.count < b.count ? a.count : b.count;
        for (size_t i = 0; i < count; ++i) {
            int cmp = rust_format_compare_use_path(order->tree(a.list, i), order->tree(b.list, i), order);
            if (cmp) return cmp;
        }
        return count_compare(a.count, b.count);
    }
    default:
        return 0;
    }
}

int rust_format_compare_use_path(RustFormatUsePath a, RustFormatUsePath b, const RustFormatUseOrder* order) {
    size_t count = a.count < b.count ? a.count : b.count;
    for (size_t i = 0; i < count; ++i) {
        RustFormatUseSegment left = order->segment(a.path, i);
        RustFormatUseSegment right = order->segment(b.path, i);
        int cmp = rust_format_compare_use_segment(left, right, order);
        if (!cmp) continue;

        /* An alias alone does not determine the order of different-length paths. */
        if (!left.alias.ptr && !right.alias.ptr) return cmp;
        left.alias = sv_make(NULL, 0);
        right.alias = sv_make(NULL, 0);
        if (rust_format_compare_use_segment(left, right, order)) return cmp;
    }
    return count_compare(a.count, b.count);
}

uint8_t rust_format_use_name_tag(StrView name) {
    if (sv_eq_cstr(name, "self")) return RUST_USE_SELF;
    if (sv_eq_cstr(name, "super")) return RUST_USE_SUPER;
    if (sv_eq_cstr(name, "crate")) return RUST_USE_CRATE;
    return RUST_USE_IDENT;
}

uint8_t rust_format_use_alias_action(StrView imported, StrView renamed) {
    if (sv_eq_cstr(renamed, "underscore_imports")) return RUST_USE_ALIAS_UNDERSCORE;
    return sv_eq(imported, renamed) ? RUST_USE_ALIAS_NONE : RUST_USE_ALIAS_EXPLICIT;
}

uint8_t rust_format_use_normalize(RustFormatUseSegment last, const RustFormatUseSegment* previous,
                                  bool has_attrs, bool has_visibility, bool sole_self, bool sole_comment) {
    if (last.tag == RUST_USE_LIST) {
        if (!has_attrs && !last.count) return RUST_USE_CLEAR;
        if (last.count == 1 && !sole_self && !sole_comment) return RUST_USE_FLATTEN_LIST;
        return RUST_USE_NORMALIZE_LIST;
    }
    if (last.tag != RUST_USE_SELF) return RUST_USE_KEEP;
    if (last.alias.ptr) {
        if (previous && previous->tag == RUST_USE_IDENT && !previous->alias.ptr) return RUST_USE_MOVE_ALIAS;
        return RUST_USE_KEEP;
    }
    if (!has_attrs && !previous && has_visibility) return RUST_USE_CLEAR;
    if (previous && previous->tag != RUST_USE_SELF) return RUST_USE_DROP_LAST;
    return RUST_USE_KEEP;
}

static bool spell_leaf(Str* out, RustFormatUseSegment seg, bool debug) {
    switch (seg.tag) {
    case RUST_USE_IDENT: str_append(out, seg.ident); break;
    case RUST_USE_SELF: str_append_cstr(out, "self"); break;
    case RUST_USE_SUPER: str_append_cstr(out, "super"); break;
    case RUST_USE_CRATE: str_append_cstr(out, "crate"); break;
    case RUST_USE_GLOB: str_push(out, '*'); return true;
    default: return false;
    }
    if (seg.alias.ptr && (!debug || seg.tag == RUST_USE_IDENT)) {
        str_append_cstr(out, " as ");
        str_append(out, seg.alias);
    }
    return true;
}

void rust_format_spell_use_segment(Str* out, RustFormatUseSegment segment, const RustFormatUseOrder* order) {
    if (spell_leaf(out, segment, true) || segment.tag != RUST_USE_LIST) return;
    str_push(out, '{');
    for (size_t i = 0; i < segment.count; ++i) {
        if (i) str_append_cstr(out, ", ");
        rust_format_spell_use_path(out, order->tree(segment.list, i), order);
    }
    str_push(out, '}');
}

void rust_format_spell_use_path(Str* out, RustFormatUsePath path, const RustFormatUseOrder* order) {
    for (size_t i = 0; i < path.count; ++i) {
        if (i) str_append_cstr(out, "::");
        rust_format_spell_use_segment(out, order->segment(path.path, i), order);
    }
}

uint8_t rust_format_render_use_path(Str* out, RustFormatUsePath path, const RustFormatUseOrder* order,
                                    RustFormatShape* shape, RustFormatUseNested nested, void* context) {
    for (size_t i = 0; i < path.count; ++i) {
        RustFormatUseSegment segment = order->segment(path.path, i);
        size_t start = out->len;
        if (segment.tag == RUST_USE_LIST) {
            RustFormatShape inner = *shape;
            if (!rust_format_sub_shape(&inner, 2, false)) return RUST_USE_RENDER_INVALID;
            ++inner.offset;
            if (!nested(context, segment.list, inner, out)) return RUST_USE_RENDER_NESTED;
        } else if (!spell_leaf(out, segment, false)) {
            return RUST_USE_RENDER_INVALID;
        }
        if (i + 1 < path.count) {
            size_t used = out->len - start + 2;
            if (!rust_format_sub_shape(shape, used, false)) return RUST_USE_RENDER_WIDTH;
            shape->offset += used;
            str_append_cstr(out, "::");
        }
    }
    return RUST_USE_RENDER_OK;
}

void rust_format_wrap_use_list(Str* out, StrView body, StrView inner_indent, StrView outer_indent,
                               size_t width, bool vertical) {
    bool multiline = vertical || body.len > width || sv_find_char(body, '\n', 0) != SV_NPOS;
    str_push(out, '{');
    if (multiline) {
        str_push(out, '\n');
        str_append(out, inner_indent);
    }
    str_append(out, body);
    if (multiline) {
        str_push(out, '\n');
        str_append(out, outer_indent);
    }
    str_push(out, '}');
}

void rust_format_spell_use_statement(Str* out, StrView visibility, StrView path) {
    if (!path.len) return;
    str_append(out, visibility);
    str_append_cstr(out, "use ");
    str_append(out, path);
    str_push(out, ';');
}

bool rust_format_inline_use_attribute(size_t count, bool doc, size_t width, StrView attrs, StrView statement) {
    return count == 1 && !doc && attrs.len + 1 + statement.len <= width;
}

void rust_format_visit_use(uint32_t lo, uint32_t hi, uint32_t previous, StrView gap, StrView rewritten,
                           const RustFormatUseVisitor* visitor, void* context) {
    if (rewritten.ptr && !rewritten.len) {
        uint32_t end = previous + (uint32_t)rust_format_trim_end(gap).len;
        visitor->missing(context, end, false);
        visitor->trim_removed_newline(context);
        visitor->advance(context, hi);
        return;
    }
    visitor->missing(context, lo, true);
    if (rewritten.ptr) {
        visitor->emit(context, rewritten);
        visitor->advance(context, hi);
    } else {
        visitor->missing(context, hi, false);
    }
}

bool rust_format_equal_use_segment(RustFormatUseSegment a, RustFormatUseSegment b,
                                   const RustFormatUseOrder* order) {
    if (a.tag != b.tag || a.edition != b.edition) return false;
    if (a.tag == RUST_USE_GLOB) return true;
    if (a.tag == RUST_USE_LIST) {
        if (a.count != b.count) return false;
        for (size_t i = 0; i < a.count; ++i) {
            if (!rust_format_equal_use_path(order->tree(a.list, i), order->tree(b.list, i), order)) return false;
        }
        return true;
    }
    if (a.tag == RUST_USE_IDENT && !sv_eq(a.ident, b.ident)) return false;
    return (a.alias.ptr != NULL) == (b.alias.ptr != NULL) && sv_eq(a.alias, b.alias);
}

bool rust_format_equal_use_path(RustFormatUsePath a, RustFormatUsePath b, const RustFormatUseOrder* order) {
    if (a.count != b.count) return false;
    for (size_t i = 0; i < a.count; ++i) {
        if (!rust_format_equal_use_segment(order->segment(a.path, i), order->segment(b.path, i), order))
            return false;
    }
    return true;
}

size_t rust_format_dedup_uses(size_t count, RustFormatUseEqualAt equal, RustFormatUseMove move, void* context) {
    if (!count) return 0;
    size_t write = 1;
    for (size_t read = 1; read < count; ++read) {
        if (equal(context, read, write - 1)) continue;
        if (read != write) move(context, write, read);
        ++write;
    }
    return write;
}

bool rust_format_prepare_nested_uses(RustFormatShape outer, size_t max_width, size_t tab_spaces, size_t count,
                                     const RustFormatNestedUseOps* ops, void* context,
                                     RustFormatNestedUseLayout* out) {
    RustFormatShape shape = rust_format_block_shape(outer, tab_spaces);
    size_t indent = shape.indent.block + shape.indent.alignment;
    shape.width = max_width > indent ? max_width - indent : 0;
    if (!rust_format_sub_shape(&shape, 1, false)) return false;
    for (size_t i = 0; i < count; ++i) {
        bool defer_error = ops->has_comments(context, i);
        if (!ops->rewrite(context, i, shape, defer_error)) return false;
    }

    bool nested = false;
    for (size_t i = 0; i < count && !nested; ++i) nested = ops->nested(context, i);
    size_t width = !nested && outer.width > 2 ? outer.width - 2 : 0;
    uint8_t tactic = rust_format_choose_list_layout(count, ops->measure, context,
                                                    RUST_LIST_WANT_MIXED, width, width, 2);
    *out = (RustFormatNestedUseLayout){shape, width, tactic, nested};
    return true;
}
