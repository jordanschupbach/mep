#ifndef MEP_FISH_FORMAT_WORDS_H
#define MEP_FISH_FORMAT_WORDS_H

#include "fish_unescape.h"

#ifdef __cplusplus
extern "C" {
#endif

/* On a mismatch, line receives the original token's 1-based line, or zero at EOF. */
bool fish_format_same_words(const char32_t *before, size_t before_len,
                            const char32_t *after, size_t after_len, int *line);

/* Returns true when a nonempty bare word can replace the original spelling. */
bool fish_format_bare_word(const char32_t *text, size_t len, FishUnescaped *out);

#ifdef __cplusplus
}
#endif
#endif
