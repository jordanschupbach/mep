#ifndef MEP_ZIG_PARSE_COMMON_H
#define MEP_ZIG_PARSE_COMMON_H

#include "zig_parse_state.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum ZigPayloadKind {
    ZIG_PAYLOAD_SIMPLE,
    ZIG_PAYLOAD_POINTER,
    ZIG_PAYLOAD_POINTER_INDEX
} ZigPayloadKind;

typedef struct ZigPtrModifiers {
    ZigNodeIndex align, addrspace, bit_start, bit_end;
} ZigPtrModifiers;

/* Leave a closing brace or EOF available to the enclosing rule. */
void zig_parse_recover(ZigParseState *parser, bool container);
bool zig_parse_expect_token(ZigParseState *parser, ZigTokenTag tag, ZigTokenIndex *token);
bool zig_parse_expect_semicolon(ZigParseState *parser, ZigErrorTag tag, bool recoverable);
bool zig_parse_payload(ZigParseState *parser, ZigPayloadKind kind, ZigTokenIndex *payload);
ZigTokenIndex zig_parse_label(ZigParseState *parser, bool block);
bool zig_parse_prefix_tag(ZigTokenTag token, ZigNodeTag *tag);
ZigNodeIndex zig_parse_add_pointer(ZigParseState *parser, ZigTokenIndex token, ZigNodeIndex sentinel,
                                    ZigPtrModifiers modifiers, ZigNodeIndex element, bool single);

ZigNodeIndex zig_parse_primary_leaf(ZigParseState *parser);
bool zig_parse_error_expression(ZigParseState *parser, ZigNodeIndex *out);
/* Returns false after consuming an anytype or varargs parameter. */
bool zig_parse_parameter_prefix(ZigParseState *parser);

#ifdef __cplusplus
}
#endif
#endif
