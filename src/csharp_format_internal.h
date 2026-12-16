#pragma once

// Internals of mep's C# formatter (csharp_format.h): a port of Roslyn's
// formatting engine -- Microsoft.CodeAnalysis.Formatting and its C# rules,
// src/Workspaces/SharedUtilitiesAndExtensions/Compiler/{Core,CSharp}/Formatting
// at the commit the .NET 10 SDK's dotnet-format was built from
// (5.6.0-2.26329.109, dotnet/dotnet 35b593be) -- over mep's port of Roslyn's
// parser (csharp_parser.h), whose trees are Roslyn's own.
//
// Roslyn is MIT-licensed: Copyright (c) .NET Foundation and Contributors
// (https://github.com/dotnet/roslyn/blob/main/License.txt). This header and
// csharp_format*.c are a derived work.
//
// How it is laid out (Roslyn's names, so the original reads alongside):
//   csharp_format_engine.c  AbstractFormatEngine and its OperationApplier,
//                             TokenStream, FormattingContext with its interval
//                             trees (ContextMutableIntervalTree over Roslyn's
//                             AVL MutableIntervalTree), FormattingResult;
//   csharp_format_trivia.c  TriviaDataFactory (whitespace, complex trivia,
//                             the analyzers), AbstractTriviaFormatter and
//                             CSharpTriviaFormatter (comments, doc comments,
//                             directives through CSharpStructuredTriviaFormatEngine);
//   csharp_format_rules.c   the C# formatting rules, FormattingHelpers and the
//                             syntax extension methods they call;
//   csharp_format.c         Format(): parse, run the engine, proof-read.
//
// What is left out, because it cannot happen when formatting parsed text with
// the default options (what `dotnet format whitespace` does without an
// .editorconfig): elastic trivia and annotations (ElasticTriviaFormattingRule
// is a no-op), selection formatting (InitialContextFinder,
// BottomUpBaseIndentationFinder), alignment operations (no C# rule adds any),
// and options other than the defaults beyond the line options (tabs, sizes,
// new line).

#include "csharp_parser.h"
#include "csharp_parser_internal.h"
#include "csharp_format_driver.h"
#include "csharp_format_index.h"
#include "csharp_format_context.h"
#include "csharp_format_rule_facts.h"

typedef struct {
    const CsParsedTree *syntax;
    CsPositionedChildren tokens;
    CsFormatIndex *index;
} CsFormatTree;
typedef struct {
    bool use_tabs;
    int tab_size, indentation_size;
    CsGreenText new_line;
} CsLineOptions;
typedef ARRAY(CsFormatAnchor) CsAnchors;
typedef ARRAY(CsFormatIndent) CsIndents;
typedef ARRAY(CsFormatSuppress) CsSuppressions;

static inline CsFormatToken fmt_parent(CsFormatToken n) {
    return n ? n->parent : NULL;
}
static inline bool fmt_is_kind(CsFormatToken n, CsSyntaxKind k) {
    return n && cs_kind(n) == k;
}
static inline bool fmt_is_parent_kind(CsFormatToken n, CsSyntaxKind k) {
    return n && fmt_is_kind(n->parent, k);
}
static inline bool fmt_is(CsFormatToken n, ClassBit bit) {
    return n && (cs_format_class_bits(cs_kind(n)) & bit) != 0;
}
static inline int fmt_span_start(CsFormatToken n) {
    return cs_span(n).start;
}
static inline int fmt_width(CsFormatToken n) {
    return n ? (int)n->green->text.size : 0;
}
static inline int fmt_full_width(CsFormatToken n) {
    return n ? n->green->full_width : 0;
}
static inline CsGreenText fmt_token_text(CsFormatToken n) {
    return n ? n->green->text : (CsGreenText){0};
}
static inline CsFormatToken fmt_first_token(CsFormatToken n, bool empty) {
    return n ? cs_tree_edge_token_with_width(&cs_tree_node_reader, n, false, empty) : NULL;
}
static inline CsFormatToken fmt_last_token(CsFormatToken n, bool empty) {
    return n ? cs_tree_edge_token_with_width(&cs_tree_node_reader, n, true, empty) : NULL;
}
static inline CsTextSpan fmt_from_bounds(int start, int end) {
    return (CsTextSpan){start, end};
}
static inline CsFormatLines fmt_lines(int line, int option) {
    return (CsFormatLines){true, line, option};
}
static inline CsFormatSpaces fmt_spaces(int space, int option) {
    return (CsFormatSpaces){true, space, option};
}
static inline CsGreenText fmt_trivia_text(const CsFormatTree *t, const CsPositionedTrivia *v) {
    return cs_text_slice(cs_source_text(t->syntax), (size_t)v->position, (size_t)v->green->full_width);
}
CsPositionedChildren fmt_items(CsFormatToken node, CsSyntaxField field);
CsFormatToken fmt_step(const CsFormatTree *t, CsFormatToken token, int direction, bool empty);
const CsPositionedTrivia *fmt_find_trivia(const CsFormatTree *t, int pos);
void fmt_add_suppress_operations(const CsFormatTree *t, CsSuppressions *list, CsFormatToken node);
void fmt_add_anchor_indentation_operations(CsAnchors *list, CsFormatToken node);
void fmt_add_indent_block_operations(const CsFormatTree *t, CsIndents *list, CsFormatToken node);
CsFormatLines fmt_get_adjust_new_lines_operation(const CsFormatTree *t, CsFormatToken prev, CsFormatToken cur);
CsFormatSpaces fmt_get_adjust_spaces_operation(CsFormatToken prev, CsFormatToken cur);
CsFormatToken fmt_condition_statement_for_header(const CsFormatTree *t, int position);
CsGreenText fmt_format_tree(const CsFormatTree *t, const CsLineOptions *options);

// One engine per document or structured trivia. All layout objects use
// the document's arena, including objects produced by nested engines.
typedef struct CsTriviaData {
    CsFormatTriviaState state;
    struct CsTriviaData *original;
    CsFormatToken left, right;
    CsGreenText text;
    bool changed;
} CsTriviaData;
typedef struct {
    const CsFormatTree *tree;
    const CsLineOptions *options;
    CsFormatToken root, first, last;
    bool structured;
    int initial_column, count;
    CsFormatToken *tokens;
    CsFormatIndex *index;
    CsFormatPairCache cache;
    CsFormatContext *context;
    CsTriviaData *spaces[10], *indents[5][20];
} CsLayout;
CsGreenText fmt_structured(CsLayout *parent, const CsPositionedTrivia *trivia, int initial, bool *changed);
CsGreenText fmt_between(const CsLayout *e, CsFormatToken a, CsFormatToken b);
int fmt_original_column(const void *data, CsFormatToken token);
int fmt_current_column(const void *data, CsFormatToken token);
int fmt_base_indent(const CsLayout *e, int position);
bool fmt_same_line(const CsLayout *e, CsFormatToken left, CsFormatToken right, bool original);
CsTriviaData *fmt_create_trivia(CsLayout *e, CsFormatToken a, CsFormatToken b);
CsTriviaData *fmt_adjust(CsLayout *e, CsTriviaData *data, CsFormatTriviaAction action, int lines, int spaces);
void fmt_finish_trivia(CsLayout *e, CsTriviaData *data, int pair);
