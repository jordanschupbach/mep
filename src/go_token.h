#ifndef MEP_GO_TOKEN_H
#define MEP_GO_TOKEN_H

// Go token spellings and Unicode rules. Copyright 2009 The Go Authors.
// BSD-style license; the full notice is in go_parse.c.

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t GoToken;
enum {
#define GO_TOKEN_KIND(name, spelling) GO_TOK_##name,
#include "go_token_kinds.inc"
#undef GO_TOKEN_KIND
};

enum { GO_LOWEST_PREC = 0, GO_UNARY_PREC = 6, GO_HIGHEST_PREC = 7 };

const char *go_token_string(GoToken token);
int go_token_precedence(GoToken token);
GoToken go_token_lookup(StrView text);
bool go_token_is_identifier(StrView text);
bool go_token_is_exported(StrView text);

bool go_unicode_is_letter(uint32_t rune);
bool go_unicode_is_digit(uint32_t rune);
bool go_unicode_is_space(uint32_t rune);
bool go_unicode_is_upper(uint32_t rune);
bool go_unicode_is_lower(uint32_t rune);
bool go_unicode_is_punct(uint32_t rune);
bool go_unicode_is_print(uint32_t rune);
/** @brief Removes Go Unicode whitespace from both ends of borrowed text. */
StrView go_unicode_trim_space(StrView text);

/** @brief Decodes the final rune. Malformed input consumes one byte. */
uint32_t go_unicode_decode_last(StrView text, int *width);

#ifdef __cplusplus
}

// --- C++ shim
#include <string>
#include <string_view>

namespace goast {

enum class Tok : uint8_t {
#define GO_TOKEN_KIND(name, spelling) name = GO_TOK_##name,
#include "go_token_kinds.inc"
#undef GO_TOKEN_KIND
};

constexpr int LowestPrec = GO_LOWEST_PREC;
constexpr int UnaryPrec = GO_UNARY_PREC;
constexpr int HighestPrec = GO_HIGHEST_PREC;
constexpr uint32_t RuneError = UTF8_REPLACEMENT;

inline const char *TokString(Tok t) { return go_token_string(static_cast<GoToken>(t)); }
inline int Precedence(Tok t) { return go_token_precedence(static_cast<GoToken>(t)); }
inline Tok Lookup(std::string_view s) {
    return static_cast<Tok>(go_token_lookup(sv_make(s.data(), s.size())));
}

inline bool IsLiteral(Tok t) { return t >= Tok::IDENT && t <= Tok::STRING; }
inline bool IsOperator(Tok t) { return t >= Tok::ADD && t <= Tok::TILDE; }
inline bool IsKeyword(Tok t) { return t >= Tok::BREAK; }
inline bool IsKeywordName(std::string_view s) { return Lookup(s) != Tok::IDENT; }
inline bool IsIdentifier(std::string_view s) { return go_token_is_identifier(sv_make(s.data(), s.size())); }
inline bool IsExported(std::string_view s) { return go_token_is_exported(sv_make(s.data(), s.size())); }

inline bool UnicodeIsLetter(uint32_t r) { return go_unicode_is_letter(r); }
inline bool UnicodeIsDigit(uint32_t r) { return go_unicode_is_digit(r); }
inline bool UnicodeIsSpace(uint32_t r) { return go_unicode_is_space(r); }
inline bool UnicodeIsUpper(uint32_t r) { return go_unicode_is_upper(r); }
inline bool UnicodeIsLower(uint32_t r) { return go_unicode_is_lower(r); }
inline bool UnicodeIsPunct(uint32_t r) { return go_unicode_is_punct(r); }
inline bool UnicodeIsPrint(uint32_t r) { return go_unicode_is_print(r); }

inline uint32_t DecodeRune(std::string_view s, size_t i, int *width) {
    if (i >= s.size()) {
        *width = 0;
        return RuneError;
    }
    uint32_t rune;
    *width = static_cast<int>(utf8_decode(s.data() + i, s.size() - i, &rune));
    return rune;
}
inline uint32_t DecodeLastRune(std::string_view s, int *width) {
    return go_unicode_decode_last(sv_make(s.data(), s.size()), width);
}
inline int RuneCount(std::string_view s) {
    return static_cast<int>(utf8_count(sv_make(s.data(), s.size())));
}
inline void AppendRune(std::string &out, uint32_t rune) {
    char bytes[4];
    const size_t len = utf8_encode(rune, bytes);
    out.append(bytes, len);
}

}  // namespace goast
#endif

#endif
