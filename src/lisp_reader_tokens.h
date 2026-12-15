#ifndef MEP_LISP_READER_TOKENS_H
#define MEP_LISP_READER_TOKENS_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

bool lisp_reader_is_digit(char ch);
bool lisp_reader_is_whitespace(char ch);
bool lisp_reader_is_terminating(char ch);
char lisp_reader_upcase_ascii(char ch);
size_t lisp_reader_utf8_width(unsigned char lead);
bool lisp_reader_is_rational(StrView token, int radix, bool *zero_denominator);
bool lisp_reader_is_number(StrView token);
/** @brief Returns a static spelling suggestion, or NULL if there is none. */
const char *lisp_reader_character_suggestion(StrView name);

#ifdef __cplusplus
}
#endif
#endif
