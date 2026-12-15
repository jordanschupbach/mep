#ifndef RUST_LEX_KEYWORD_H
#define RUST_LEX_KEYWORD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t RustLexEdition;
enum {
    RUST_EDITION_E2015, RUST_EDITION_E2018, RUST_EDITION_E2021, RUST_EDITION_E2024,
};

typedef uint8_t RustLexKeyword;
enum {
    RUST_KW_None,
    // Special reserved identifiers.
    RUST_KW_Underscore,
    // Used keywords (always).
    RUST_KW_As, RUST_KW_Break, RUST_KW_Const, RUST_KW_Continue, RUST_KW_Crate, RUST_KW_Else, RUST_KW_Enum,
    RUST_KW_Extern, RUST_KW_False, RUST_KW_Fn, RUST_KW_For, RUST_KW_If, RUST_KW_Impl, RUST_KW_In,
    RUST_KW_Let, RUST_KW_Loop, RUST_KW_Match, RUST_KW_Mod, RUST_KW_Move, RUST_KW_Mut, RUST_KW_Pub,
    RUST_KW_Ref, RUST_KW_Return, RUST_KW_SelfLower, RUST_KW_SelfUpper, RUST_KW_Static, RUST_KW_Struct,
    RUST_KW_Super, RUST_KW_Trait, RUST_KW_True, RUST_KW_Type, RUST_KW_Unsafe, RUST_KW_Use, RUST_KW_Where,
    RUST_KW_While,
    // Unused keywords (always).
    RUST_KW_Abstract, RUST_KW_Become, RUST_KW_Box, RUST_KW_Do, RUST_KW_Final, RUST_KW_Macro,
    RUST_KW_Override, RUST_KW_Priv, RUST_KW_Typeof, RUST_KW_Unsized, RUST_KW_Virtual, RUST_KW_Yield,
    // Edition-dependent used keywords (2018+).
    RUST_KW_Async, RUST_KW_Await, RUST_KW_Dyn,
    // Edition-dependent unused keywords: gen (2024+), try (2018+).
    RUST_KW_Gen, RUST_KW_Try,
    // Weak keywords.
    RUST_KW_Auto, RUST_KW_Builtin, RUST_KW_Catch, RUST_KW_ContractEnsures, RUST_KW_ContractRequires,
    RUST_KW_Default, RUST_KW_MacroRules, RUST_KW_Raw, RUST_KW_Reuse, RUST_KW_Safe, RUST_KW_Union,
    RUST_KW_Yeet,
    // Other symbols the parser compares names against (`sym::...`), not keywords.
    RUST_KW_SymIs, RUST_KW_SymPin, RUST_KW_SymOffsetOf, RUST_KW_SymFieldOf, RUST_KW_SymNull,
    RUST_KW_SymCfgSelect, RUST_KW_SymUnsafeBinderCast, RUST_KW_SymWrapBinder, RUST_KW_SymUnwrapBinder,
    RUST_KW_SymBikeshed,
};

const char* rust_lex_kw_str(RustLexKeyword k);
RustLexKeyword rust_lex_kw_lookup(const char* name, size_t size);
bool rust_lex_kw_is_special(RustLexKeyword k);
bool rust_lex_kw_is_used_keyword(RustLexKeyword k, RustLexEdition e);
bool rust_lex_kw_is_unused_keyword(RustLexKeyword k, RustLexEdition e);
bool rust_lex_kw_is_reserved(RustLexKeyword k, RustLexEdition e);
bool rust_lex_kw_is_path_segment_keyword(RustLexKeyword k);

#ifdef __cplusplus
}
#endif

#endif
