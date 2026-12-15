#ifndef RUST_LEX_TEXT_H
#define RUST_LEX_TEXT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Decode at a byte offset strictly within the input. */
uint32_t rust_lex_decode_utf8(const char* s, size_t size, size_t i, size_t* len);
bool rust_lex_is_whitespace(uint32_t c);
bool rust_lex_is_horizontal_whitespace(uint32_t c);
bool rust_lex_is_id_start(uint32_t c);
bool rust_lex_is_id_continue(uint32_t c);
bool rust_lex_is_emoji_char(uint32_t c);
const char* rust_lex_ascii_substitution(uint32_t c);

/* A null output counts line starts. Supply that many slots on the fill pass. */
size_t rust_lex_line_starts(const char* src, size_t size, bool include_trailing_line, uint32_t* starts);
size_t rust_lex_line_at(const uint32_t* starts, size_t count, uint32_t offset);

#ifdef __cplusplus
}
#endif

#endif
