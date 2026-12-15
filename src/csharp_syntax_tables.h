#ifndef MEP_CSHARP_SYNTAX_TABLES_H
#define MEP_CSHARP_SYNTAX_TABLES_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    CS_SYNTAX_Hidden, CS_SYNTAX_Info, CS_SYNTAX_Warning, CS_SYNTAX_Error
};

typedef struct {
    const char* message;
    uint8_t severity;
} CsSyntaxErrorEntry;

const char* cs_syntax_kind_name(uint16_t kind);
CsSyntaxErrorEntry cs_syntax_error(uint16_t code);

enum { CS_SYNTAX_ERROR_ID_CAPACITY = 8 };
void cs_syntax_error_id(uint16_t code, char out[CS_SYNTAX_ERROR_ID_CAPACITY]);
typedef struct {
    void (*text)(void* context, const char* text, size_t length);
    void (*argument)(void* context, size_t index);
} CsSyntaxDiagnosticSink;
void cs_syntax_format_error(uint16_t code, size_t arg_count, const CsSyntaxDiagnosticSink* sink, void* context);

#ifdef __cplusplus
}
#endif

#endif
