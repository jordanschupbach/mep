#ifndef MEP_CSHARP_FORMAT_TEST_SCRAMBLE_H
#define MEP_CSHARP_FORMAT_TEST_SCRAMBLE_H

#include "csharp_syntax_kind_facts.h"
#include "base/str.h"

#include <uchar.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    CsSyntaxKind kind;
    CsSyntaxKind parent_kind;
    int start;
    int end;
    bool empty;
    char16_t first;
    char16_t last;
    int leading_eols;
    int trailing_eols;
    bool leading_nonspace;
    bool trailing_nonspace;
} CsScrambleToken;

void cs_format_scramble_text(const char16_t* text, size_t length, const CsScrambleToken* tokens, size_t count,
                             unsigned long long* seed, int level, void* output,
                             void (*append)(void*, const char16_t*, size_t));

void cs_format_scramble_signature(StrView source, StrList* signature);
void cs_scramble_signature_token(StrList* signature, CsSyntaxKind kind, StrView text);
void cs_scramble_signature_trivia(StrList* signature, CsSyntaxKind kind);
void cs_scramble_signature_error(StrList* signature, StrView id);
bool cs_scramble_signatures_equal(const StrList* expected, const StrList* actual);
unsigned long long cs_format_scramble_path_hash(const char* path);
bool cs_format_scramble_try(StrView source, const StrList* signature, unsigned long long* seed,
                            int level, Str* result);

#ifdef __cplusplus
}
#endif
#endif
