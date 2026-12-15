#ifndef MEP_LISP_READER_ATOMS_H
#define MEP_LISP_READER_ATOMS_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LispReaderString {
    Str value;
    size_t end;
    bool closed;
} LispReaderString;

typedef struct LispReaderToken {
    StrView raw;
    Str canonical;
    size_t start;
    size_t end;
    size_t pending_escape;  // SV_NPOS unless an opening bar remains unmatched.
    size_t colon_count, first_colon, second_colon;
    bool escaped;
} LispReaderToken;

/** @brief Decodes a string from its opening quote at start. Free the value with str_free. */
LispReaderString lisp_reader_read_string(StrView text, size_t start);
/** @brief Scans an atom. The raw view borrows text. Free canonical with str_free. */
LispReaderToken lisp_reader_scan_token(StrView text, size_t start);
/** @brief Maps a canonical package name boundary back into its raw token. */
size_t lisp_reader_symbol_name_offset(StrView raw, size_t canonical_offset);

#ifdef __cplusplus
}
#endif
#endif
