#include "rust_lex_keyword.h"

#include <string.h>

typedef struct {
    RustLexKeyword kw;
    const char* name;
} KwName;
static const KwName kKwNames[] = {
    {RUST_KW_Underscore, "_"},
    {RUST_KW_As, "as"}, {RUST_KW_Break, "break"}, {RUST_KW_Const, "const"}, {RUST_KW_Continue, "continue"},
    {RUST_KW_Crate, "crate"},
    {RUST_KW_Else, "else"}, {RUST_KW_Enum, "enum"}, {RUST_KW_Extern, "extern"}, {RUST_KW_False, "false"},
    {RUST_KW_Fn, "fn"},
    {RUST_KW_For, "for"}, {RUST_KW_If, "if"}, {RUST_KW_Impl, "impl"}, {RUST_KW_In, "in"}, {RUST_KW_Let, "let"},
    {RUST_KW_Loop, "loop"},
    {RUST_KW_Match, "match"}, {RUST_KW_Mod, "mod"}, {RUST_KW_Move, "move"}, {RUST_KW_Mut, "mut"}, {RUST_KW_Pub,
    "pub"},
    {RUST_KW_Ref, "ref"}, {RUST_KW_Return, "return"}, {RUST_KW_SelfLower, "self"}, {RUST_KW_SelfUpper, "Self"},
    {RUST_KW_Static, "static"}, {RUST_KW_Struct, "struct"}, {RUST_KW_Super, "super"}, {RUST_KW_Trait, "trait"},
    {RUST_KW_True, "true"},
    {RUST_KW_Type, "type"}, {RUST_KW_Unsafe, "unsafe"}, {RUST_KW_Use, "use"}, {RUST_KW_Where, "where"},
    {RUST_KW_While, "while"},
    {RUST_KW_Abstract, "abstract"}, {RUST_KW_Become, "become"}, {RUST_KW_Box, "box"}, {RUST_KW_Do, "do"},
    {RUST_KW_Final, "final"},
    {RUST_KW_Macro, "macro"}, {RUST_KW_Override, "override"}, {RUST_KW_Priv, "priv"}, {RUST_KW_Typeof, "typeof"},
    {RUST_KW_Unsized, "unsized"}, {RUST_KW_Virtual, "virtual"}, {RUST_KW_Yield, "yield"},
    {RUST_KW_Async, "async"}, {RUST_KW_Await, "await"}, {RUST_KW_Dyn, "dyn"}, {RUST_KW_Gen, "gen"},
    {RUST_KW_Try, "try"},
    {RUST_KW_Auto, "auto"}, {RUST_KW_Builtin, "builtin"}, {RUST_KW_Catch, "catch"}, {RUST_KW_ContractEnsures,
    "contract_ensures"},
    {RUST_KW_ContractRequires, "contract_requires"}, {RUST_KW_Default, "default"}, {RUST_KW_MacroRules,
    "macro_rules"},
    {RUST_KW_Raw, "raw"}, {RUST_KW_Reuse, "reuse"}, {RUST_KW_Safe, "safe"}, {RUST_KW_Union, "union"},
    {RUST_KW_Yeet, "yeet"},
    {RUST_KW_SymIs, "is"}, {RUST_KW_SymPin, "pin"}, {RUST_KW_SymOffsetOf, "offset_of"}, {RUST_KW_SymFieldOf,
    "field_of"},
    {RUST_KW_SymNull, "null"}, {RUST_KW_SymCfgSelect, "cfg_select"}, {RUST_KW_SymUnsafeBinderCast,
    "unsafe_binder_cast"},
    {RUST_KW_SymWrapBinder, "wrap_binder"}, {RUST_KW_SymUnwrapBinder, "unwrap_binder"}, {RUST_KW_SymBikeshed,
    "bikeshed"},
};

const char* rust_lex_kw_str(RustLexKeyword k) {
    for (size_t i = 0; i < sizeof(kKwNames) / sizeof(*kKwNames); ++i)
        if (kKwNames[i].kw == k) return kKwNames[i].name;
    return "";
}

RustLexKeyword rust_lex_kw_lookup(const char* name, size_t size) {
    if (size == 0 || size > 18) return RUST_KW_None;
    char c = name[0];
    if (!((c >= 'a' && c <= 'z') || c == 'S' || c == '_')) return RUST_KW_None;
    for (size_t i = 0; i < sizeof(kKwNames) / sizeof(*kKwNames); ++i) {
        const char* spelling = kKwNames[i].name;
        if (strlen(spelling) == size && memcmp(name, spelling, size) == 0)
            return kKwNames[i].kw;
    }
    return RUST_KW_None;
}

bool rust_lex_kw_is_special(RustLexKeyword k) { return k == RUST_KW_Underscore; }
static bool used_always(RustLexKeyword k) { return k >= RUST_KW_As && k <= RUST_KW_While; }
static bool unused_always(RustLexKeyword k) { return k >= RUST_KW_Abstract && k <= RUST_KW_Yield; }
static bool used_cond(RustLexKeyword k, RustLexEdition e) { return k >= RUST_KW_Async && k <= RUST_KW_Dyn && e >= RUST_EDITION_E2018; }
static bool unused_cond(RustLexKeyword k, RustLexEdition e) {
    return (k == RUST_KW_Gen && e >= RUST_EDITION_E2024) || (k == RUST_KW_Try && e >= RUST_EDITION_E2018);
}
bool rust_lex_kw_is_used_keyword(RustLexKeyword k, RustLexEdition e) { return used_always(k) || used_cond(k, e); }
bool rust_lex_kw_is_unused_keyword(RustLexKeyword k, RustLexEdition e) { return unused_always(k) || unused_cond(k, e); }
bool rust_lex_kw_is_reserved(RustLexKeyword k, RustLexEdition e) {
    return rust_lex_kw_is_special(k) || used_always(k) || unused_always(k) || used_cond(k, e) || unused_cond(k, e);
}
bool rust_lex_kw_is_path_segment_keyword(RustLexKeyword k) {
    return k == RUST_KW_Super || k == RUST_KW_SelfLower || k == RUST_KW_SelfUpper || k == RUST_KW_Crate;
}
