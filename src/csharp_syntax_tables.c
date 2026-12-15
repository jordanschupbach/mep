#include "csharp_syntax_tables.h"

#include <stdio.h>

const char* cs_syntax_kind_name(uint16_t kind) {
    switch (kind) {
#define CS_KIND(name, value) case value: return #name;
#include "csharp_syntax_kinds.inc"
#undef CS_KIND
        default: return "?";
    }
}

CsSyntaxErrorEntry cs_syntax_error(uint16_t code) {
    switch (code) {
#define CS_ERROR(name, number, severity, message) case number: return (CsSyntaxErrorEntry){message, CS_SYNTAX_##severity};
#include "csharp_errors.inc"
#undef CS_ERROR
        default: return (CsSyntaxErrorEntry){"", CS_SYNTAX_Error};
    }
}

void cs_syntax_error_id(uint16_t code, char out[CS_SYNTAX_ERROR_ID_CAPACITY]) {
    snprintf(out, CS_SYNTAX_ERROR_ID_CAPACITY, "CS%04u", (unsigned)code);
}

static int decimal_digit(char c) {
    return c >= '0' && c <= '9';
}

void cs_syntax_format_error(uint16_t code, size_t arg_count, const CsSyntaxDiagnosticSink* sink, void* context) {
    const char* p = cs_syntax_error(code).message;
    while (*p) {
        if ((*p == '{' || *p == '}') && p[1] == *p) {
            sink->text(context, p, 1);
            p += 2;
        } else if (*p == '{' && decimal_digit(p[1])) {
            size_t index = 0;
            ++p;
            while (decimal_digit(*p)) {
                const size_t digit = (size_t)(*p++ - '0');
                if (index > (SIZE_MAX - digit) / 10) index = SIZE_MAX;
                else index = index * 10 + digit;
            }
            while (*p && *p != '}') ++p;
            if (*p) ++p;
            if (index < arg_count) sink->argument(context, index);
        } else {
            const char* start = p++;
            while (*p && *p != '{' && *p != '}') ++p;
            sink->text(context, start, (size_t)(p - start));
        }
    }
}
