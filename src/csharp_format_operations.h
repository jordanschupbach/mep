#ifndef MEP_CSHARP_FORMAT_OPERATIONS_H
#define MEP_CSHARP_FORMAT_OPERATIONS_H

#include <stdbool.h>

#include "csharp_text_span.h"

typedef enum {
    CS_FORMAT_PRESERVE_LINES,
    CS_FORMAT_FORCE_LINES,
    CS_FORMAT_FORCE_LINES_IF_SINGLE
} CsFormatLineMode;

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

#ifdef __cplusplus
namespace csharp { struct SyntaxNode; }

using CsFormatToken = const csharp::SyntaxNode*;

namespace csfmt {
enum class NewLinesOption : int {
    PreserveLines = CS_FORMAT_PRESERVE_LINES,
    ForceLines = CS_FORMAT_FORCE_LINES,
    ForceLinesIfOnSingleLine = CS_FORMAT_FORCE_LINES_IF_SINGLE,
};
enum class SpacesOption : int {
    PreserveSpaces = CS_FORMAT_PRESERVE_SPACES,
    DefaultSpacesIfOnSingleLine = CS_FORMAT_DEFAULT_SPACES_IF_SINGLE,
    ForceSpacesIfOnSingleLine = CS_FORMAT_FORCE_SPACES_IF_SINGLE,
    ForceSpaces = CS_FORMAT_FORCE_SPACES,
    DynamicSpaceToIndentationIfOnSingleLine = CS_FORMAT_DYNAMIC_SPACES_IF_SINGLE,
};
}
#define CS_FORMAT_LINE_OPTION csfmt::NewLinesOption
#define CS_FORMAT_SPACE_OPTION csfmt::SpacesOption
#define CS_FORMAT_DEFAULT(value) = value
#else
typedef const struct CsFormatSyntaxNode* CsFormatToken;
#define CS_FORMAT_LINE_OPTION int
#define CS_FORMAT_SPACE_OPTION int
#define CS_FORMAT_DEFAULT(value)
#endif

typedef struct CsFormatLines {
    bool valid CS_FORMAT_DEFAULT(false);
    int line CS_FORMAT_DEFAULT(0);
    CS_FORMAT_LINE_OPTION option CS_FORMAT_DEFAULT(csfmt::NewLinesOption::PreserveLines);
} CsFormatLines;

typedef struct CsFormatSpaces {
    bool valid CS_FORMAT_DEFAULT(false);
    int space CS_FORMAT_DEFAULT(0);
    CS_FORMAT_SPACE_OPTION option CS_FORMAT_DEFAULT(csfmt::SpacesOption::PreserveSpaces);
} CsFormatSpaces;

typedef struct CsFormatIndent {
    CsFormatToken base_token CS_FORMAT_DEFAULT(nullptr);
    CsTextSpan span;
    int option CS_FORMAT_DEFAULT(0);
    CsFormatToken start_token CS_FORMAT_DEFAULT(nullptr);
    CsFormatToken end_token CS_FORMAT_DEFAULT(nullptr);
    bool is_relative CS_FORMAT_DEFAULT(false);
    int delta CS_FORMAT_DEFAULT(0);
} CsFormatIndent;

typedef struct CsFormatSuppress {
    CsTextSpan span;
    int option CS_FORMAT_DEFAULT(0);
    CsFormatToken start_token CS_FORMAT_DEFAULT(nullptr);
    CsFormatToken end_token CS_FORMAT_DEFAULT(nullptr);
} CsFormatSuppress;

typedef struct CsFormatAnchor {
    CsFormatToken anchor_token CS_FORMAT_DEFAULT(nullptr);
    CsTextSpan span;
    CsFormatToken end_token CS_FORMAT_DEFAULT(nullptr);
} CsFormatAnchor;

#undef CS_FORMAT_LINE_OPTION
#undef CS_FORMAT_SPACE_OPTION
#undef CS_FORMAT_DEFAULT

#ifdef __cplusplus
extern "C" {
#endif

int cs_format_compare_indents(const CsFormatIndent* first, const CsFormatIndent* second);
unsigned cs_format_active_suppression(const CsFormatSuppress* operation, bool same_line);

#ifdef __cplusplus
}
#endif

#endif
