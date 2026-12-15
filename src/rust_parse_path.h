#ifndef RUST_PARSE_PATH_H
#define RUST_PARSE_PATH_H

#include "rust_lex_keyword.h"
#include "rust_lex_token.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t RustParsePathStyle;
enum { RUST_PATH_Expr, RUST_PATH_Pat, RUST_PATH_Type, RUST_PATH_Mod };

bool rust_parse_path_generic_ambiguity(RustParsePathStyle style);
bool rust_parse_path_args_start(RustLexTokenKind kind);
bool rust_parse_path_const_arg_end(RustLexTokenKind kind);
bool rust_parse_path_const_arg_operator(RustLexTokenKind kind, RustLexKeyword keyword, bool raw);

typedef struct {
    void (*append_segment)(void* context, RustParsePathStyle style, bool recover_extra_angles);
    bool (*is_import_coupler)(void* context);
    bool (*eat_separator)(void* context);
    bool (*single_colon_before_identifier)(void* context);
    void (*recover_adjacent_colon)(void* context);
} RustParsePathOps;

void rust_parse_path_segments(const RustParsePathOps* ops, void* context, RustParsePathStyle style);

#ifdef __cplusplus
}
#endif

#endif
