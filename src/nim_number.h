#ifndef MEP_NIM_NUMBER_H
#define MEP_NIM_NUMBER_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum NimNumberKind {
    NIM_NUM_INT,
    NIM_NUM_INT8,
    NIM_NUM_INT16,
    NIM_NUM_INT32,
    NIM_NUM_INT64,
    NIM_NUM_UINT,
    NIM_NUM_UINT8,
    NIM_NUM_UINT16,
    NIM_NUM_UINT32,
    NIM_NUM_UINT64,
    NIM_NUM_FLOAT,
    NIM_NUM_FLOAT32,
    NIM_NUM_FLOAT64,
    NIM_NUM_FLOAT128,
    NIM_NUM_CUSTOM,
} NimNumberKind;

typedef struct NimNumber {
    NimNumberKind kind;
    Str literal;
    int base;
    int end;
    int64_t integer;
    double floating;
} NimNumber;

// Message text is borrowed for the duration of the call.
typedef void (*NimNumberDiagnostic)(void *context, int offset, StrView message, bool warning);

// Scans at an in-range numeric token start. Release literal with str_free.
NimNumber nim_number_scan(StrView source, int start, NimNumberDiagnostic diagnostic, void *context);

#ifdef __cplusplus
}
#endif
#endif
