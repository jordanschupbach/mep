#ifndef MEP_R_FORMAT_OUTPUT_H
#define MEP_R_FORMAT_OUTPUT_H

#include "base/str.h"

#ifdef __cplusplus
#include "base/cxx_fields.h"
extern "C" {
#define RF_OUTPUT_STRING mep_cxx::StrField
#else
#define RF_OUTPUT_STRING Str
#endif

typedef struct {
    RF_OUTPUT_STRING out, line;
    bool probe, broke;
} RFOutput;

#undef RF_OUTPUT_STRING

void r_format_output_push(RFOutput *output);
void r_format_output_indent(RFOutput *output, int indent);
void r_format_output_newline(RFOutput *output, int indent);
Str r_format_output_finish(RFOutput *output);
void r_format_output_free(RFOutput *output);

#ifdef __cplusplus
}
#endif
#endif
