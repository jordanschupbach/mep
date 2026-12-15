#ifndef MEP_ZIG_PARSE_TOKEN_H
#define MEP_ZIG_PARSE_TOKEN_H

#include "base/array.h"
#include "zig_ast_layout.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(ZigAstTokenEntry) ZigParseTokens;

typedef struct ZigOperator {
    int8_t precedence;
    ZigNodeTag node_tag;
    bool non_associative;
} ZigOperator;

/* Source must be NUL-terminated. Release the result with array_free. */
ZigParseTokens zig_parse_collect_tokens(StrView source);
ZigOperator zig_parse_binary_operator(ZigTokenTag token);
bool zig_parse_assignment_tag(ZigTokenTag token, ZigNodeTag *tag);
bool zig_parse_whitespace(char byte);
void zig_parse_normalize_error(StrView source, ZigAstView ast, ZigAstError *error);
ZigTokenIndex zig_parse_eat_token(ZigAstView ast, ZigTokenIndex *cursor, ZigTokenTag tag);
ZigTokenIndex zig_parse_eat_tokens(ZigAstView ast, ZigTokenIndex *cursor, const ZigTokenTag *tags, size_t count);
ZigTokenIndex zig_parse_eat_doc_comments(StrView source, ZigAstView ast, ZigTokenIndex *cursor,
                                         ZigTokenIndex *same_line);

#ifdef __cplusplus
}
#endif
#endif
