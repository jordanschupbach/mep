#ifndef MEP_GO_PARSE_H
#define MEP_GO_PARSE_H

// mep's Go parser: a port of Go's go/scanner and go/parser (Go 1.26), so
// syntax errors carry go/parser's messages at its positions, and the tree
// is go/ast's (go_ast.h). gofmt -e is the oracle (`just go-parse-check`).
//
// One difference by design: go/parser stops at a nesting depth of 100,000
// (Go's stacks grow); this parser stops at Options::max_nest (default
// 10,000; 2,500 in sanitizer builds) with the same message, because it runs on a fixed stack
// inside the editor.

#include "go_ast_nodes.h"
#include "go_lines.h"
#include "go_scan.h"

// Sanitizers make every frame several times larger; keep the same 8 MB stack safe there.
#if defined(__SANITIZE_ADDRESS__)
#define GO_PARSE_DEFAULT_MAX_NEST 2500
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define GO_PARSE_DEFAULT_MAX_NEST 2500
#else
#define GO_PARSE_DEFAULT_MAX_NEST 10000
#endif
#else
#define GO_PARSE_DEFAULT_MAX_NEST 10000
#endif

typedef struct GoParseError {
    int offset, line, column;
    Str message;
} GoParseError;
typedef ARRAY(GoParseError) GoParseErrors;

typedef struct GoParseOptions {
    bool all_errors;
    bool parse_comments;
    int max_nest;
} GoParseOptions;

typedef struct GoParseResult {
    GoAstStorage *arena;
    GoAstFile *file;
    GoParseErrors errors;
    GoLineOffsets lines;
} GoParseResult;

typedef struct GoParseToken {
    GoAstPos pos, end;
    GoToken token;
    Str literal;
} GoParseToken;
typedef ARRAY(GoParseToken) GoParseTokens;

/** @brief Initializes an owned result. The file is always present, even on parse failure. */
void go_parse_file(StrView source, GoParseOptions options, GoParseResult *out);
void go_parse_result_free(GoParseResult *result);

/** @brief Initializes an owned token array, optionally collecting diagnostics in scan order. */
void go_parse_scan(StrView source, GoParseTokens *tokens, GoParseErrors *errors);
void go_parse_tokens_free(GoParseTokens *tokens);
void go_parse_errors_free(GoParseErrors *errors);

#endif  // MEP_GO_PARSE_H
