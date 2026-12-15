// Token lookahead rules ported from rustc_parse (MIT OR Apache-2.0).
#include "rust_parse_token.h"

bool rust_parse_split_token(RustLexTokenKind k, RustLexTokenKind* first, RustLexTokenKind* second) {
    switch (k) {
    case RUST_TOK_Le: *first = RUST_TOK_Lt; *second = RUST_TOK_Eq; return true;
    case RUST_TOK_EqEq: *first = RUST_TOK_Eq; *second = RUST_TOK_Eq; return true;
    case RUST_TOK_Ne: *first = RUST_TOK_Bang; *second = RUST_TOK_Eq; return true;
    case RUST_TOK_Ge: *first = RUST_TOK_Gt; *second = RUST_TOK_Eq; return true;
    case RUST_TOK_AndAnd: *first = RUST_TOK_And; *second = RUST_TOK_And; return true;
    case RUST_TOK_OrOr: *first = RUST_TOK_Or; *second = RUST_TOK_Or; return true;
    case RUST_TOK_Shl: *first = RUST_TOK_Lt; *second = RUST_TOK_Lt; return true;
    case RUST_TOK_Shr: *first = RUST_TOK_Gt; *second = RUST_TOK_Gt; return true;
    case RUST_TOK_PlusEq: *first = RUST_TOK_Plus; *second = RUST_TOK_Eq; return true;
    case RUST_TOK_MinusEq: *first = RUST_TOK_Minus; *second = RUST_TOK_Eq; return true;
    case RUST_TOK_StarEq: *first = RUST_TOK_Star; *second = RUST_TOK_Eq; return true;
    case RUST_TOK_SlashEq: *first = RUST_TOK_Slash; *second = RUST_TOK_Eq; return true;
    case RUST_TOK_PercentEq: *first = RUST_TOK_Percent; *second = RUST_TOK_Eq; return true;
    case RUST_TOK_CaretEq: *first = RUST_TOK_Caret; *second = RUST_TOK_Eq; return true;
    case RUST_TOK_AndEq: *first = RUST_TOK_And; *second = RUST_TOK_Eq; return true;
    case RUST_TOK_OrEq: *first = RUST_TOK_Or; *second = RUST_TOK_Eq; return true;
    case RUST_TOK_ShlEq: *first = RUST_TOK_Lt; *second = RUST_TOK_Le; return true;
    case RUST_TOK_ShrEq: *first = RUST_TOK_Gt; *second = RUST_TOK_Ge; return true;
    case RUST_TOK_DotDot: *first = RUST_TOK_Dot; *second = RUST_TOK_Dot; return true;
    case RUST_TOK_DotDotDot: *first = RUST_TOK_Dot; *second = RUST_TOK_DotDot; return true;
    case RUST_TOK_PathSep: *first = RUST_TOK_Colon; *second = RUST_TOK_Colon; return true;
    case RUST_TOK_RArrow: *first = RUST_TOK_Minus; *second = RUST_TOK_Gt; return true;
    case RUST_TOK_LArrow: *first = RUST_TOK_Lt; *second = RUST_TOK_Minus; return true;
    case RUST_TOK_FatArrow: *first = RUST_TOK_Eq; *second = RUST_TOK_Gt; return true;
    default: return false;
    }
}

bool rust_parse_ident_can_begin_expr(RustLexKeyword keyword, bool raw, RustLexEdition edition) {
    if (raw || !rust_lex_kw_is_reserved(keyword, edition) || rust_lex_kw_is_path_segment_keyword(keyword)) return true;
    switch (keyword) {
    case RUST_KW_Async: case RUST_KW_Do: case RUST_KW_Box: case RUST_KW_Break: case RUST_KW_Const: case RUST_KW_Continue: case RUST_KW_False:
    case RUST_KW_For: case RUST_KW_Gen: case RUST_KW_If: case RUST_KW_Let: case RUST_KW_Loop: case RUST_KW_Match: case RUST_KW_Move:
    case RUST_KW_Return: case RUST_KW_True: case RUST_KW_Try: case RUST_KW_Unsafe: case RUST_KW_While: case RUST_KW_Yield: case RUST_KW_Safe:
    case RUST_KW_Static:
        return true;
    default:
        return false;
    }
}

bool rust_parse_ident_can_begin_type(RustLexKeyword keyword, bool raw, RustLexEdition edition) {
    if (raw || !rust_lex_kw_is_reserved(keyword, edition) || rust_lex_kw_is_path_segment_keyword(keyword)) return true;
    switch (keyword) {
    case RUST_KW_Underscore: case RUST_KW_For: case RUST_KW_Impl: case RUST_KW_Fn: case RUST_KW_Unsafe: case RUST_KW_Extern: case RUST_KW_Typeof:
    case RUST_KW_Dyn:
        return true;
    default:
        return false;
    }
}

bool rust_parse_tok_can_begin_expr(RustLexTokenKind kind, RustLexKeyword keyword, bool raw, RustLexEdition edition) {
    switch (kind) {
    case RUST_TOK_Ident: return rust_parse_ident_can_begin_expr(keyword, raw, edition);
    case RUST_TOK_OpenParen: case RUST_TOK_OpenBrace: case RUST_TOK_OpenBracket: case RUST_TOK_Literal: case RUST_TOK_Bang:
    case RUST_TOK_Minus: case RUST_TOK_Star: case RUST_TOK_Or: case RUST_TOK_OrOr: case RUST_TOK_And: case RUST_TOK_AndAnd:
    case RUST_TOK_DotDot: case RUST_TOK_DotDotDot: case RUST_TOK_DotDotEq: case RUST_TOK_Lt: case RUST_TOK_Shl: case RUST_TOK_PathSep:
    case RUST_TOK_Lifetime: case RUST_TOK_Pound:
        return true;
    default:
        return false;
    }
}

bool rust_parse_tok_can_begin_pattern(RustLexTokenKind kind, bool pat_with_or) {
    switch (kind) {
    case RUST_TOK_Ident: case RUST_TOK_OpenParen: case RUST_TOK_OpenBracket: case RUST_TOK_And: case RUST_TOK_Minus: case RUST_TOK_AndAnd:
    case RUST_TOK_Literal: case RUST_TOK_DotDot: case RUST_TOK_DotDotDot: case RUST_TOK_PathSep: case RUST_TOK_Lt: case RUST_TOK_Shl:
        return true;
    case RUST_TOK_Or: return pat_with_or;
    default: return false;
    }
}

bool rust_parse_tok_can_begin_type(RustLexTokenKind kind, RustLexKeyword keyword, bool raw, RustLexEdition edition) {
    switch (kind) {
    case RUST_TOK_Ident: return rust_parse_ident_can_begin_type(keyword, raw, edition);
    case RUST_TOK_OpenParen: case RUST_TOK_OpenBracket: case RUST_TOK_Bang: case RUST_TOK_Star: case RUST_TOK_And: case RUST_TOK_AndAnd:
    case RUST_TOK_Question: case RUST_TOK_Lifetime: case RUST_TOK_Lt: case RUST_TOK_Shl: case RUST_TOK_PathSep:
        return true;
    default:
        return false;
    }
}

bool rust_parse_tok_can_begin_const_arg(RustLexTokenKind kind, RustLexKeyword keyword, bool raw) {
    switch (kind) {
    case RUST_TOK_OpenBrace: case RUST_TOK_Literal: case RUST_TOK_Minus: return true;
    case RUST_TOK_Ident: return !raw && (keyword == RUST_KW_True || keyword == RUST_KW_False);
    default: return false;
    }
}

bool rust_parse_tok_can_begin_item(RustLexTokenKind kind, RustLexKeyword keyword) {
    if (kind != RUST_TOK_Ident) return false;
    switch (keyword) {
    case RUST_KW_Fn: case RUST_KW_Use: case RUST_KW_Struct: case RUST_KW_Enum: case RUST_KW_Pub: case RUST_KW_Trait: case RUST_KW_Extern:
    case RUST_KW_Impl: case RUST_KW_Unsafe: case RUST_KW_Const: case RUST_KW_Safe: case RUST_KW_Static: case RUST_KW_Union: case RUST_KW_Macro:
    case RUST_KW_Mod: case RUST_KW_Type:
        return true;
    default:
        return false;
    }
}

bool rust_parse_tok_can_begin_literal_maybe_minus(RustLexTokenKind kind, RustLexKeyword keyword, bool raw) {
    switch (kind) {
    case RUST_TOK_Literal: case RUST_TOK_Minus: return true;
    case RUST_TOK_Ident: return !raw && (keyword == RUST_KW_True || keyword == RUST_KW_False);
    default: return false;
    }
}

bool rust_parse_ident_is_raw_guess(const char* name, size_t size, RustLexEdition edition) {
    RustLexKeyword k = rust_lex_kw_lookup(name, size);
    bool can_be_raw = size != 0 && k != RUST_KW_Underscore && !rust_lex_kw_is_path_segment_keyword(k);
    return can_be_raw && rust_lex_kw_is_reserved(k, edition);
}

bool rust_parse_cursor_advance(RustParseCursor* cursor, uint32_t limit, uint64_t* work, uint64_t budget) {
    if (cursor->pos < limit) ++cursor->pos;
    ++cursor->bumps;
    cursor->splits = 0;
    if (++*work <= budget) return true;
    *work = 0;
    return false;
}

bool rust_parse_cursor_lookahead(const RustParseCursor* cursor, uint32_t limit, size_t distance, size_t* index) {
    if (distance == 0 || cursor->pos >= limit || distance > limit - cursor->pos) return false;
    *index = cursor->pos + distance - 1;
    return true;
}

void rust_parse_expected_insert(RustParseExpected* expected, unsigned type) {
    if (type < 128) expected->words[type / 64] |= UINT64_C(1) << (type % 64);
}

bool rust_parse_expected_contains(const RustParseExpected* expected, unsigned type) {
    return type < 128 && ((expected->words[type / 64] >> (type % 64)) & UINT64_C(1)) != 0;
}

bool rust_parse_expected_empty(const RustParseExpected* expected) {
    return (expected->words[0] | expected->words[1]) == 0;
}

_Static_assert(RUST_EXPECT_Count_ <= 128, "expected-token bitset is too small");

size_t rust_parse_expected_items(const RustParseExpected* expected, uint8_t* items) {
    size_t count = 0;
    for (unsigned type = 0; type < RUST_EXPECT_Count_; ++type)
        if (rust_parse_expected_contains(expected, type)) items[count++] = (uint8_t)type;
    return count;
}

const char* rust_parse_expected_spelling(uint8_t t) {
    switch (t) {
    case RUST_EXPECT_Eq: return "`=`";
    case RUST_EXPECT_Lt: return "`<`";
    case RUST_EXPECT_Le: return "`<=`";
    case RUST_EXPECT_EqEq: return "`==`";
    case RUST_EXPECT_Gt: return "`>`";
    case RUST_EXPECT_AndAnd: return "`&&`";
    case RUST_EXPECT_OrOr: return "`||`";
    case RUST_EXPECT_Bang: return "`!`";
    case RUST_EXPECT_Tilde: return "`~`";
    case RUST_EXPECT_Plus: return "`+`";
    case RUST_EXPECT_Minus: return "`-`";
    case RUST_EXPECT_Star: return "`*`";
    case RUST_EXPECT_And: return "`&`";
    case RUST_EXPECT_Or: return "`|`";
    case RUST_EXPECT_At: return "`@`";
    case RUST_EXPECT_Dot: return "`.`";
    case RUST_EXPECT_DotDot: return "`..`";
    case RUST_EXPECT_DotDotDot: return "`...`";
    case RUST_EXPECT_DotDotEq: return "`..=`";
    case RUST_EXPECT_Comma: return "`,`";
    case RUST_EXPECT_Semi: return "`;`";
    case RUST_EXPECT_Colon: return "`:`";
    case RUST_EXPECT_PathSep: return "`::`";
    case RUST_EXPECT_RArrow: return "`->`";
    case RUST_EXPECT_FatArrow: return "`=>`";
    case RUST_EXPECT_Pound: return "`#`";
    case RUST_EXPECT_Question: return "`?`";
    case RUST_EXPECT_OpenParen: return "`(`";
    case RUST_EXPECT_CloseParen: return "`)`";
    case RUST_EXPECT_OpenBrace: return "`{`";
    case RUST_EXPECT_CloseBrace: return "`}`";
    case RUST_EXPECT_OpenBracket: return "`[`";
    case RUST_EXPECT_CloseBracket: return "`]`";
    case RUST_EXPECT_Eof: return "<eof>";
    case RUST_EXPECT_Operator: return "an operator";
    case RUST_EXPECT_Ident: return "identifier";
    case RUST_EXPECT_Lifetime: return "lifetime";
    case RUST_EXPECT_Path: return "path";
    case RUST_EXPECT_Type: return "type";
    case RUST_EXPECT_Const: return "a const expression";
    case RUST_EXPECT_KwAs: return "`as`";
    case RUST_EXPECT_KwAsync: return "`async`";
    case RUST_EXPECT_KwAuto: return "`auto`";
    case RUST_EXPECT_KwAwait: return "`await`";
    case RUST_EXPECT_KwBecome: return "`become`";
    case RUST_EXPECT_KwBox: return "`box`";
    case RUST_EXPECT_KwBreak: return "`break`";
    case RUST_EXPECT_KwCatch: return "`catch`";
    case RUST_EXPECT_KwConst: return "`const`";
    case RUST_EXPECT_KwContinue: return "`continue`";
    case RUST_EXPECT_KwContractEnsures: return "`contract_ensures`";
    case RUST_EXPECT_KwContractRequires: return "`contract_requires`";
    case RUST_EXPECT_KwCrate: return "`crate`";
    case RUST_EXPECT_KwDefault: return "`default`";
    case RUST_EXPECT_KwDyn: return "`dyn`";
    case RUST_EXPECT_KwElse: return "`else`";
    case RUST_EXPECT_KwEnum: return "`enum`";
    case RUST_EXPECT_KwExtern: return "`extern`";
    case RUST_EXPECT_KwFinal: return "`final`";
    case RUST_EXPECT_KwFn: return "`fn`";
    case RUST_EXPECT_KwFor: return "`for`";
    case RUST_EXPECT_KwGen: return "`gen`";
    case RUST_EXPECT_KwIf: return "`if`";
    case RUST_EXPECT_KwImpl: return "`impl`";
    case RUST_EXPECT_KwIn: return "`in`";
    case RUST_EXPECT_KwLet: return "`let`";
    case RUST_EXPECT_KwLoop: return "`loop`";
    case RUST_EXPECT_KwMacro: return "`macro`";
    case RUST_EXPECT_KwMacroRules: return "`macro_rules`";
    case RUST_EXPECT_KwMatch: return "`match`";
    case RUST_EXPECT_KwMod: return "`mod`";
    case RUST_EXPECT_KwMove: return "`move`";
    case RUST_EXPECT_KwMut: return "`mut`";
    case RUST_EXPECT_KwPub: return "`pub`";
    case RUST_EXPECT_KwRaw: return "`raw`";
    case RUST_EXPECT_KwRef: return "`ref`";
    case RUST_EXPECT_KwReturn: return "`return`";
    case RUST_EXPECT_KwReuse: return "`reuse`";
    case RUST_EXPECT_KwSafe: return "`safe`";
    case RUST_EXPECT_KwSelfUpper: return "`Self`";
    case RUST_EXPECT_KwStatic: return "`static`";
    case RUST_EXPECT_KwStruct: return "`struct`";
    case RUST_EXPECT_KwSuper: return "`super`";
    case RUST_EXPECT_KwTrait: return "`trait`";
    case RUST_EXPECT_KwTry: return "`try`";
    case RUST_EXPECT_KwType: return "`type`";
    case RUST_EXPECT_KwUnderscore: return "`_`";
    case RUST_EXPECT_KwUnsafe: return "`unsafe`";
    case RUST_EXPECT_KwUse: return "`use`";
    case RUST_EXPECT_KwWhere: return "`where`";
    case RUST_EXPECT_KwWhile: return "`while`";
    case RUST_EXPECT_KwYield: return "`yield`";
    case RUST_EXPECT_SymAttSyntax: return "`att_syntax`";
    case RUST_EXPECT_SymBikeshed: return "`bikeshed`";
    case RUST_EXPECT_SymClobberAbi: return "`clobber_abi`";
    case RUST_EXPECT_SymInlateout: return "`inlateout`";
    case RUST_EXPECT_SymInout: return "`inout`";
    case RUST_EXPECT_SymIs: return "`is`";
    case RUST_EXPECT_SymLabel: return "`label`";
    case RUST_EXPECT_SymLateout: return "`lateout`";
    case RUST_EXPECT_SymMayUnwind: return "`may_unwind`";
    case RUST_EXPECT_SymNomem: return "`nomem`";
    case RUST_EXPECT_SymNoreturn: return "`noreturn`";
    case RUST_EXPECT_SymNostack: return "`nostack`";
    case RUST_EXPECT_SymNull: return "`null`";
    case RUST_EXPECT_SymOptions: return "`options`";
    case RUST_EXPECT_SymOut: return "`out`";
    case RUST_EXPECT_SymPin: return "`pin`";
    case RUST_EXPECT_SymPreservesFlags: return "`preserves_flags`";
    case RUST_EXPECT_SymPure: return "`pure`";
    case RUST_EXPECT_SymReadonly: return "`readonly`";
    case RUST_EXPECT_SymSym: return "`sym`";
    case RUST_EXPECT_Count_: break;
    }
    return "";
}
