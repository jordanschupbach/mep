#ifndef MEP_ZIG_FORMAT_TEXT_H
#define MEP_ZIG_FORMAT_TEXT_H

#include "base/str.h"
#include "zig_ast_layout.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ZigFormatWriter {
    Str text;
    bool no_newline;
} ZigFormatWriter;

bool zig_format_write(ZigFormatWriter *writer, StrView bytes);
bool zig_format_write_repeat(ZigFormatWriter *writer, char byte, size_t count);
size_t zig_format_column_width(StrView text, size_t nonprintable);

StrView zig_format_token_slice(StrView source, ZigAstView ast, ZigTokenIndex token);
bool zig_format_token_range_has_tag(ZigAstView ast, ZigTokenIndex start, ZigTokenIndex end, ZigTokenTag tag);
bool zig_format_token_range_has_comment(StrView source, ZigAstView ast, ZigTokenIndex start, ZigTokenIndex end);
bool zig_format_token_has_trailing_comment(StrView source, ZigAstView ast, ZigTokenIndex token);
bool zig_format_token_has_blank_line(StrView source, ZigAstView ast, ZigTokenIndex token);
int zig_format_cast_kind(StrView name);
bool zig_format_same_tokens(StrView before, ZigAstView before_ast, StrView after, ZigAstView after_ast);
void zig_format_escape_string(StrView bytes, Str *out);
bool zig_format_parse_escape(StrView bytes, size_t *offset, uint32_t *out);
bool zig_format_is_primitive(StrView name);
bool zig_format_is_identifier(StrView bytes);
bool zig_format_can_unquote(StrView contents, bool preserve_primitives, bool unquote_underscore);
bool zig_format_has_blank_line(StrView text);
bool zig_format_whitespace_has_blank_line(StrView text);
Str zig_format_canonical_comment(StrView comment);

#ifdef __cplusplus
}
#endif
#endif
