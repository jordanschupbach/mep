#ifndef MEP_GO_PARSE_CURSOR_H
#define MEP_GO_PARSE_CURSOR_H

#include "go_ast_nodes.h"
#include "go_parse_state.h"
#include "go_scan.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GoParseCursor {
    GoParseState *state;
    GoScanner scanner;
    GoAstCommentGroupArray comments;
    GoAstCommentGroup *lead_comment, *line_comment;
    Str literal;
    GoAstToken token;
    GoAstPos pos, string_end;
    bool parse_comments;
} GoParseCursor;

/** @brief Initializes a zeroed cursor. The parser state and source must outlive it. */
void go_parse_cursor_init(GoParseCursor *cursor, GoParseState *state, StrView source, bool parse_comments);
void go_parse_cursor_free(GoParseCursor *cursor);
/** @brief Advances to the next grammar token and assigns adjacent comment groups. */
void go_parse_cursor_next(GoParseCursor *cursor);

/** @brief Expectation functions return false when the diagnostic limit calls for bailout. */
bool go_parse_error_expected(GoParseCursor *cursor, GoAstPos pos, StrView expected);
bool go_parse_expect(GoParseCursor *cursor, GoToken token, bool require_match, GoAstPos *pos);
bool go_parse_expect_closing(GoParseCursor *cursor, GoToken token, StrView context, GoAstPos *pos);
bool go_parse_at_comma(GoParseCursor *cursor, StrView context, GoToken follow, bool *comma);
void go_parse_advance(GoParseCursor *cursor, const uint64_t set[2]);
bool go_parse_expect_semi(GoParseCursor *cursor, const uint64_t sync[2], GoAstCommentGroup **comment);

/** @brief Returns NULL if parsing the identifier or branch statement calls for bailout. */
GoAstIdent *go_parse_ident(GoParseCursor *cursor);
GoAstBranchStmt *go_parse_branch(GoParseCursor *cursor, GoToken token, const uint64_t sync[2]);
/** @brief Consumes the current numeric, character or string literal. */
GoAstBasicLit *go_parse_basic_lit(GoParseCursor *cursor);
/** @brief Parses one import spec, returning NULL when parsing calls for bailout. */
GoAstImportSpec *go_parse_import_spec(GoParseCursor *cursor, GoAstCommentGroup *doc,
                                     const uint64_t stmt_start[2], const uint64_t expr_end[2]);

#ifdef __cplusplus
}
#endif
#endif
