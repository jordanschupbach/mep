#ifndef MEP_LISP_READER_SCAN_H
#define MEP_LISP_READER_SCAN_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Checks whether parentheses balance outside literals, escapes, and comments. */
bool lisp_reader_parens_balance(StrView text);
/** @brief Scans from the body of a block comment and returns the next byte. */
size_t lisp_reader_block_comment_end(StrView text, size_t body, bool *closed);
/** @brief Recognizes a potential recovery point at the head of a list. */
bool lisp_reader_definition_head(StrView text, size_t offset);
/** @brief Skips a form without allocating tree nodes, for nesting-limit recovery. */
size_t lisp_reader_skip_raw_form(StrView text, size_t offset);
/** @brief Returns the index of the last line start at or before offset. */
size_t lisp_reader_line_at(const size_t *starts, size_t count, size_t offset);

#ifdef __cplusplus
}
#endif
#endif
