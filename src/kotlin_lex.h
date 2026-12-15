#ifndef MEP_KOTLIN_LEX_H
#define MEP_KOTLIN_LEX_H

#include "base/array.h"
#include "base/str.h"
#include "kotlin_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct KtLexToken {
    KtTypeId type;
    uint32_t start;
} KtLexToken;

typedef ARRAY(KtLexToken) KtLexTokens;

/** @brief Tokenizes LF-normalized text, including trivia; ends with {KT_TYPE_NONE, text.len}. */
KtLexTokens kt_lex(StrView text);
void kt_lex_free(KtLexTokens *tokens);

#ifdef __cplusplus
}

// --- C++ shim
#include <string_view>
#include <vector>

namespace kt {

struct KtLexeme {
    KtType type;
    uint32_t start;
};

inline std::vector<KtLexeme> KtLex(std::string_view text) {
    struct OwnedTokens {
        KtLexTokens value;
        ~OwnedTokens() { kt_lex_free(&value); }
    } tokens{kt_lex(sv_make(text.data(), text.size()))};
    std::vector<KtLexeme> result;
    result.reserve(tokens.value.len);
    for (size_t i = 0; i < tokens.value.len; ++i) {
        const KtLexToken &token = tokens.value.items[i];
        result.push_back({static_cast<KtType>(token.type), token.start});
    }
    return result;
}

}  // namespace kt
#endif

#endif
