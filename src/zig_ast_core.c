// Zig AST primitives, ported from Zig under the license in zig_ast_core.h.
#include "zig_ast_core.h"

_Static_assert(ZIG_TOKEN_TAG_COUNT <= UINT8_MAX + 1u, "Zig token tags fit in a byte");
_Static_assert(ZIG_NODE_TAG_COUNT <= UINT8_MAX + 1u, "Zig node tags fit in a byte");
_Static_assert(ZIG_ERROR_TAG_COUNT <= UINT8_MAX + 1u, "Zig error tags fit in a byte");

StrView zig_node_tag_name(ZigNodeTag tag) {
    static const StrView names[] = {
#define ZIG_X(name, spelling) {spelling, sizeof(spelling) - 1},
        ZIG_NODE_TAGS(ZIG_X)
#undef ZIG_X
    };
    return tag < ZIG_NODE_TAG_COUNT ? names[tag] : SV_LIT("");
}

ZigAstLocation zig_ast_token_location(StrView source, ZigByteOffset start_offset, ZigByteOffset token_start) {
    ZigAstLocation loc = {0, 0, start_offset, source.len};
    for (;;) {
        size_t newline = sv_find_char(source, '\n', loc.line_start);
        if (newline == SV_NPOS || newline >= token_start) break;
        loc.line++;
        loc.line_start = newline + 1;
    }
    size_t offset = loc.line_start;
    for (size_t i = offset; i < source.len; i++) {
        if (i == token_start) {
            size_t newline = sv_find_char(source, '\n', i);
            loc.line_end = newline == SV_NPOS ? source.len : newline;
            return loc;
        }
        if (source.ptr[i] == '\n') {
            loc.line++;
            loc.column = 0;
            loc.line_start = i - offset + 1;
        } else {
            loc.column++;
        }
    }
    return loc;
}

ZigNodeSlice zig_ast_extra_slice(const uint32_t *extra, ZigExtraIndex start, uint32_t len) {
    return (ZigNodeSlice){start ? extra + start : extra, len};
}
