#ifndef MEP_CSHARP_FORMAT_OPERATIONS_H
#define MEP_CSHARP_FORMAT_OPERATIONS_H

#include <stdbool.h>

#include "csharp_text_span.h"

typedef enum { CS_FORMAT_PRESERVE_LINES, CS_FORMAT_FORCE_LINES, CS_FORMAT_FORCE_LINES_IF_SINGLE } CsFormatLineMode;

typedef enum {
    CS_FORMAT_PRESERVE_SPACES,
    CS_FORMAT_DEFAULT_SPACES_IF_SINGLE,
    CS_FORMAT_FORCE_SPACES_IF_SINGLE,
    CS_FORMAT_FORCE_SPACES,
    CS_FORMAT_DYNAMIC_SPACES_IF_SINGLE
} CsFormatSpaceMode;

enum {
    CS_FORMAT_INDENT_FIRST_ON_LINE = 0x2,
    CS_FORMAT_INDENT_ABSOLUTE = 0x8,
    CS_FORMAT_INDENT_CONDITION = 0x10,
};

enum {
    CS_FORMAT_NO_WRAP_SINGLE = 0x1,
    CS_FORMAT_NO_WRAP_MULTIPLE = 0x2,
    CS_FORMAT_NO_WRAP = CS_FORMAT_NO_WRAP_SINGLE | CS_FORMAT_NO_WRAP_MULTIPLE,
    CS_FORMAT_NO_SPACE_SINGLE = 0x4,
    CS_FORMAT_NO_SPACE_MULTIPLE = 0x8,
    CS_FORMAT_NO_SPACE = CS_FORMAT_NO_SPACE_SINGLE | CS_FORMAT_NO_SPACE_MULTIPLE,
    CS_FORMAT_IGNORE_ELASTIC_WRAP = 0x10,
    CS_FORMAT_DISABLE = 0x20,
};

typedef const struct CsPositionedNode *CsFormatToken;
typedef struct CsFormatLines {
    bool valid;
    int line;
    int option;
} CsFormatLines;

typedef struct CsFormatSpaces {
    bool valid;
    int space;
    int option;
} CsFormatSpaces;

typedef struct CsFormatIndent {
    CsFormatToken base_token;
    CsTextSpan span;
    int option;
    CsFormatToken start_token;
    CsFormatToken end_token;
    bool is_relative;
    int delta;
} CsFormatIndent;

typedef struct CsFormatSuppress {
    CsTextSpan span;
    int option;
    CsFormatToken start_token;
    CsFormatToken end_token;
} CsFormatSuppress;

typedef struct CsFormatAnchor {
    CsFormatToken anchor_token;
    CsTextSpan span;
    CsFormatToken end_token;
} CsFormatAnchor;

int cs_format_compare_indents(const CsFormatIndent *first, const CsFormatIndent *second);
unsigned cs_format_active_suppression(const CsFormatSuppress *operation, bool same_line);

#endif
