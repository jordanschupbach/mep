#ifndef MEP_CSHARP_SYNTAX_TEXT_H
#define MEP_CSHARP_SYNTAX_TEXT_H

#include <stddef.h>
#include <uchar.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*CsSyntaxTextSink)(void* context, const char* bytes, size_t count);
void cs_syntax_utf16_to_utf8(const char16_t* text, size_t size, CsSyntaxTextSink sink, void* context);
/* The destination must hold at least size UTF-16 code units. */
size_t cs_syntax_utf8_to_utf16(const char* text, size_t size, char16_t* out);

#ifdef __cplusplus
}
#endif

#endif
