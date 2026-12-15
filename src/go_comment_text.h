#ifndef MEP_GO_COMMENT_TEXT_H
#define MEP_GO_COMMENT_TEXT_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Recognizes a Go directive in the text after the comment marker. */
bool go_comment_is_directive(StrView text);
/** @brief Replaces out with the normalized text of a Go AST comment group. */
void go_comment_group_text(const StrView *comments, size_t count, Str *out);

#ifdef __cplusplus
}
#endif

#endif
