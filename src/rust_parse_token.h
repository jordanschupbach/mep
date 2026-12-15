#ifndef RUST_PARSE_TOKEN_H
#define RUST_PARSE_TOKEN_H

#include "rust_lex_keyword.h"
#include "rust_lex_token.h"

#ifdef __cplusplus
extern "C" {
#endif

bool rust_parse_split_token(RustLexTokenKind k, RustLexTokenKind* first, RustLexTokenKind* second);
bool rust_parse_ident_can_begin_expr(RustLexKeyword keyword, bool raw, RustLexEdition edition);
bool rust_parse_ident_can_begin_type(RustLexKeyword keyword, bool raw, RustLexEdition edition);
bool rust_parse_tok_can_begin_expr(RustLexTokenKind kind, RustLexKeyword keyword, bool raw, RustLexEdition edition);
bool rust_parse_tok_can_begin_pattern(RustLexTokenKind kind, bool pat_with_or);
bool rust_parse_tok_can_begin_type(RustLexTokenKind kind, RustLexKeyword keyword, bool raw, RustLexEdition edition);
bool rust_parse_tok_can_begin_const_arg(RustLexTokenKind kind, RustLexKeyword keyword, bool raw);
bool rust_parse_tok_can_begin_item(RustLexTokenKind kind, RustLexKeyword keyword);
bool rust_parse_tok_can_begin_literal_maybe_minus(RustLexTokenKind kind, RustLexKeyword keyword, bool raw);
bool rust_parse_ident_is_raw_guess(const char* name, size_t size, RustLexEdition edition);

typedef struct {
    uint32_t pos;
    uint32_t bumps;
    uint32_t splits;
} RustParseCursor;

bool rust_parse_cursor_advance(RustParseCursor* cursor, uint32_t limit, uint64_t* work, uint64_t budget);
bool rust_parse_cursor_lookahead(const RustParseCursor* cursor, uint32_t limit, size_t distance, size_t* index);

enum {
    RUST_EXPECT_Eq, RUST_EXPECT_Lt, RUST_EXPECT_Le, RUST_EXPECT_EqEq, RUST_EXPECT_Gt, RUST_EXPECT_AndAnd,
    RUST_EXPECT_OrOr, RUST_EXPECT_Bang, RUST_EXPECT_Tilde, RUST_EXPECT_Plus, RUST_EXPECT_Minus,
    RUST_EXPECT_Star, RUST_EXPECT_And, RUST_EXPECT_Or, RUST_EXPECT_At, RUST_EXPECT_Dot, RUST_EXPECT_DotDot,
    RUST_EXPECT_DotDotDot, RUST_EXPECT_DotDotEq, RUST_EXPECT_Comma, RUST_EXPECT_Semi, RUST_EXPECT_Colon,
    RUST_EXPECT_PathSep, RUST_EXPECT_RArrow, RUST_EXPECT_FatArrow, RUST_EXPECT_Pound, RUST_EXPECT_Question,
    RUST_EXPECT_OpenParen, RUST_EXPECT_CloseParen, RUST_EXPECT_OpenBrace, RUST_EXPECT_CloseBrace,
    RUST_EXPECT_OpenBracket, RUST_EXPECT_CloseBracket, RUST_EXPECT_Eof, RUST_EXPECT_Operator, RUST_EXPECT_Ident,
    RUST_EXPECT_Lifetime, RUST_EXPECT_Path, RUST_EXPECT_Type, RUST_EXPECT_Const, RUST_EXPECT_KwAs,
    RUST_EXPECT_KwAsync, RUST_EXPECT_KwAuto, RUST_EXPECT_KwAwait, RUST_EXPECT_KwBecome, RUST_EXPECT_KwBox,
    RUST_EXPECT_KwBreak, RUST_EXPECT_KwCatch, RUST_EXPECT_KwConst, RUST_EXPECT_KwContinue,
    RUST_EXPECT_KwContractEnsures, RUST_EXPECT_KwContractRequires, RUST_EXPECT_KwCrate, RUST_EXPECT_KwDefault,
    RUST_EXPECT_KwDyn, RUST_EXPECT_KwElse, RUST_EXPECT_KwEnum, RUST_EXPECT_KwExtern, RUST_EXPECT_KwFinal,
    RUST_EXPECT_KwFn, RUST_EXPECT_KwFor, RUST_EXPECT_KwGen, RUST_EXPECT_KwIf, RUST_EXPECT_KwImpl,
    RUST_EXPECT_KwIn, RUST_EXPECT_KwLet, RUST_EXPECT_KwLoop, RUST_EXPECT_KwMacro, RUST_EXPECT_KwMacroRules,
    RUST_EXPECT_KwMatch, RUST_EXPECT_KwMod, RUST_EXPECT_KwMove, RUST_EXPECT_KwMut, RUST_EXPECT_KwPub,
    RUST_EXPECT_KwRaw, RUST_EXPECT_KwRef, RUST_EXPECT_KwReturn, RUST_EXPECT_KwReuse, RUST_EXPECT_KwSafe,
    RUST_EXPECT_KwSelfUpper, RUST_EXPECT_KwStatic, RUST_EXPECT_KwStruct, RUST_EXPECT_KwSuper,
    RUST_EXPECT_KwTrait, RUST_EXPECT_KwTry, RUST_EXPECT_KwType, RUST_EXPECT_KwUnderscore, RUST_EXPECT_KwUnsafe,
    RUST_EXPECT_KwUse, RUST_EXPECT_KwWhere, RUST_EXPECT_KwWhile, RUST_EXPECT_KwYield, RUST_EXPECT_SymAttSyntax,
    RUST_EXPECT_SymBikeshed, RUST_EXPECT_SymClobberAbi, RUST_EXPECT_SymInlateout, RUST_EXPECT_SymInout,
    RUST_EXPECT_SymIs, RUST_EXPECT_SymLabel, RUST_EXPECT_SymLateout, RUST_EXPECT_SymMayUnwind,
    RUST_EXPECT_SymNomem, RUST_EXPECT_SymNoreturn, RUST_EXPECT_SymNostack, RUST_EXPECT_SymNull,
    RUST_EXPECT_SymOptions, RUST_EXPECT_SymOut, RUST_EXPECT_SymPin, RUST_EXPECT_SymPreservesFlags,
    RUST_EXPECT_SymPure, RUST_EXPECT_SymReadonly, RUST_EXPECT_SymSym, RUST_EXPECT_Count_,
};

typedef struct { uint64_t words[2]; } RustParseExpected;

void rust_parse_expected_insert(RustParseExpected* expected, unsigned type);
bool rust_parse_expected_contains(const RustParseExpected* expected, unsigned type);
bool rust_parse_expected_empty(const RustParseExpected* expected);

/* Supply RUST_EXPECT_Count_ item slots. Results are in grammar order. */
size_t rust_parse_expected_items(const RustParseExpected* expected, uint8_t* items);
const char* rust_parse_expected_spelling(uint8_t type);

#ifdef __cplusplus
}
#endif

#endif
