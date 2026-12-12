#ifndef MEP_TEX_REGEX_H
#define MEP_TEX_REGEX_H

// \pdfmatch's regular expressions: POSIX extended syntax (optionally
// ignoring case), matched exactly as the C++ engine matched them with
// std::regex_search(subject, m, std::regex(pattern, extended | icase))
// from GCC's libstdc++ -- its grammar (what is an error, what an escaped
// character means), its depth-first matcher (the longest match from the
// leftmost position, alternatives and repeats tried in its order) and its
// submatch positions. That engine is transcribed in tex_regex.c, so a
// document's \pdfmatch results do not change with the rewrite; it is
// neither glibc's regcomp nor mep's own regex.h, which differ from it in
// both errors and submatches.
//
// Characters are bytes, compared as signed chars (as std::regex<char>
// on x86 and x86-64 compares them); case and character classes are the
// "C" locale's.

#include <stdbool.h>
#include <stdint.h>

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief One submatch: bytes [start, end) of the subject, when `matched`. */
typedef struct TexRegexGroup {
    int64_t start, end;
    bool matched;
} TexRegexGroup;

typedef ARRAY(TexRegexGroup) TexRegexGroups;

/**
 * @brief Searches `subject` for `pattern`.
 * @return -1 if the pattern is not a valid expression, 0 if it does not
 * match, 1 if it does: then `groups` (cleared first) holds the whole
 * match and each parenthesized group, in order.
 */
int tex_regex_search(StrView pattern, bool icase, StrView subject, TexRegexGroups *groups);

#ifdef __cplusplus
}
#endif

#endif
