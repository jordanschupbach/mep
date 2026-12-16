#ifndef MEP_CSHARP_SYNTAX_H
#define MEP_CSHARP_SYNTAX_H

// mep's C# syntax trees: a C port of Roslyn's green trees (the immutable,
// position-free nodes Roslyn's parser builds -- Microsoft.CodeAnalysis's
// GreenNode and the C# InternalSyntax classes), with Roslyn's node and token
// kinds (SyntaxKind, numbered as Roslyn numbers them) and its syntax
// diagnostics (ErrorCode, worded as CSharpResources.resx words them).
//
// Roslyn is MIT-licensed: Copyright (c) .NET Foundation and Contributors
// (https://github.com/dotnet/roslyn/blob/main/License.txt). This file, the
// lexer (csharp_lexer*.c) and the parsers (csharp_parser*.c,
// csharp_directive_parser.c, csharp_doc_parser.c) are translations of
// Roslyn's src/Compilers/{Core,CSharp}/Portable/{Syntax,Parser} at the
// commit the .NET 10 SDK's compiler was built from (5.6.0-2.26329.109,
// dotnet/dotnet 35b593be).
//
// The tree, for tools built on it (the language server, a formatter):
//   - Text is UTF-16, like Roslyn's: every width and position is in UTF-16
//     code units, so positions are Roslyn's own. ParseText (csharp_parser.h)
//     takes UTF-8 and keeps a UTF-8 <-> UTF-16 offset map.
//   - A GreenNode is a node (a Syntax.xml node, its fields as slots, see
//     csharp_syntax_metadata.h for reading them by name), a list (kind List:
//     the items of a SyntaxList / SeparatedSyntaxList -- an empty list is
//     NULL and a one-item list is the item itself, as in Roslyn), a token
//     (text, leading and trailing trivia), or a trivia (text; structured
//     trivia -- directives, skipped tokens, doc comments -- are nodes sitting
//     in a token's trivia list).
//   - Nodes carry no positions: a node's position is the sum of the full
//     widths before it. SyntaxTree (csharp_parser.h) builds a red layer
//     (parents and positions) over the green tree.
//   - All nodes of a parse live in an Arena owned by its SyntaxTree; they
//     are immutable once built and may be shared.

#include "csharp_green_walk.h"
#include "csharp_syntax_arena.h"

#include "csharp_green_node.h"
#include "csharp_syntax_tables.h"
#include "csharp_syntax_text.h"
#include "csharp_syntax_metadata.h"
#include "csharp_syntax_constructors.h"
#include "base/str.h"

typedef uint16_t CsErrorCode;
enum {
    CS_ERROR_Void = 0,
    CS_ERROR_Unknown = 1,
#define CS_ERROR(name, number, severity, message) CS_ERROR_##name = number,
#include "csharp_errors.inc"
#undef CS_ERROR
};

typedef struct CsGreenLiteralValue {
    enum {
        CS_VALUE_None,
        CS_VALUE_Int32,
        CS_VALUE_UInt32,
        CS_VALUE_Int64,
        CS_VALUE_UInt64,
        CS_VALUE_Single,
        CS_VALUE_Double,
        CS_VALUE_Decimal,
        CS_VALUE_Char,
        CS_VALUE_Bool
    } type;
    uint64_t bits;
    double real;
} CsGreenLiteralValue;

#define CS_TEXT(s) ((CsGreenText){s, sizeof(s) / sizeof(char16_t) - 1})
static inline CsGreenNode *cs_node_slot(const CsGreenNode *n, int i) {
    return n && i >= 0 && i < n->slot_count ? n->slots[i] : NULL;
}
static inline CsGreenNode *cs_node_field(const CsGreenNode *n, CsSyntaxField f) {
    return n ? cs_node_slot(n, cs_factory_field_slot(n->kind, (unsigned)f)) : NULL;
}
static inline int cs_node_width(const CsGreenNode *n) {
    return n->full_width - cs_green_trivia_width(n, false) - cs_green_trivia_width(n, true);
}
static inline bool cs_node_directive(const CsGreenNode *n) {
    const CsSyntaxNodeInfo *info = n->type == CS_GREEN_NODE ? cs_factory_node_info(n->kind) : NULL;
    return info && info->directive;
}
static inline bool cs_node_structured(const CsGreenNode *n) {
    const CsSyntaxNodeInfo *info = n->type == CS_GREEN_NODE ? cs_factory_node_info(n->kind) : NULL;
    return info && info->structured;
}
static inline int cs_list_count(const CsGreenNode *n) {
    return !n ? 0 : n->type == CS_GREEN_LIST ? n->slot_count : 1;
}
static inline CsGreenNode *cs_list_at(CsGreenNode *n, int i) {
    return n && n->type == CS_GREEN_LIST ? n->slots[i] : n;
}
static inline CsGreenText cs_kind_text(CsSyntaxKind k) {
    CsFactText t = cs_fact_kind_text(k);
    return (CsGreenText){t.data, t.length};
}
static inline CsFactText cs_fact_text(CsGreenText t) {
    return (CsFactText){t.data, t.size};
}

CsGreenText cs_text_slice(CsGreenText text, size_t start, size_t count);
bool cs_text_equal(CsGreenText a, CsGreenText b);
Str cs_text_utf8(CsGreenText text);
CsGreenText cs_text_utf16(StrView text);
CsGreenText cs_text_copy(CsGreenText text);
CsGreenNode *cs_node_require(CsGreenNode *n);
void *cs_node_alloc(size_t size, size_t alignment);
CsGreenNode *cs_node_diagnostics(const CsGreenNode *n, const CsGreenDiagnostic *items, int count);
CsGreenNode *cs_node_diagnostic(const CsGreenNode *n, CsGreenDiagnostic extra);
CsGreenNode *cs_node_replace(const CsGreenNode *n, int slot, CsGreenNode *child);
CsSyntaxBuilder *cs_list_builder(void);
CsSyntaxBuilder *cs_list_acquire(CsSyntaxBuilderPool *pool);
CsSyntaxBuilder *cs_list_add(CsSyntaxBuilder *b, CsGreenNode *n);
CsGreenNode *cs_list_build(const CsSyntaxBuilder *b);
CsGreenNode *cs_list_release(CsSyntaxBuilderPool *pool, CsSyntaxBuilder *b);
#endif
