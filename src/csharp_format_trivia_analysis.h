#ifndef MEP_CSHARP_FORMAT_TRIVIA_ANALYSIS_H
#define MEP_CSHARP_FORMAT_TRIVIA_ANALYSIS_H

#include "csharp_syntax_kind_facts.h"
#include "csharp_format_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int line_breaks;
    int space;
    int tab;
    bool has_tab_after_space;
    bool has_unknown_whitespace;
    bool has_trailing_space;
    bool has_skipped_tokens;
    bool has_skipped_or_disabled_text;
    bool has_conflict_marker;
    bool has_comments;
    bool has_preprocessor;
} CsFormatTriviaAnalysis;

typedef enum {
    CS_FORMAT_TRIVIA_COMPLEX,
    CS_FORMAT_TRIVIA_SPACES,
    CS_FORMAT_TRIVIA_EXPAND_TABS,
    CS_FORMAT_TRIVIA_INDENT
} CsFormatWhitespaceKind;

typedef struct {
    CsFormatWhitespaceKind kind;
    int columns;
    bool as_is;
} CsFormatWhitespacePlan;

bool cs_format_comment_trivia(CsSyntaxKind kind);
void cs_format_analyze_trivia(CsFormatTriviaAnalysis* state, CsSyntaxKind kind, const char16_t* text, size_t length);
CsFormatWhitespacePlan cs_format_whitespace_plan(const CsFormatTriviaAnalysis* state, int tab_size, bool use_tabs);

typedef struct {
    CsSyntaxKind kind;
    const char16_t* text;
    size_t length;
    const void* trivia;
} CsFormatTriviaView;

typedef struct {
    CsFormatTriviaView (*view)(const void* context, size_t index);
    int (*base_indentation)(const void* context, const void* trivia);
    bool (*doc_needs_indent)(const void* context, const void* trivia, int indentation);
} CsFormatShapeOps;

bool cs_format_trivia_needs_format(const void* context, const CsFormatShapeOps* ops, size_t count,
                                  bool multiline, bool first_trivia_in_tree, int tab_size);

void cs_format_measure_trivia(const char16_t* text, size_t length, const char16_t* previous, size_t previous_length,
                              int initial, int tab_size, int* lines, int* spaces);
bool cs_format_doc_exterior_aligned(const char16_t* text, size_t length, int tab_size, int indentation);

typedef enum {
    CS_FORMAT_TRIVIA_ABSOLUTE,
    CS_FORMAT_TRIVIA_DEFAULT,
    CS_FORMAT_TRIVIA_GIVEN,
    CS_FORMAT_TRIVIA_FOLLOW,
    CS_FORMAT_TRIVIA_PRESERVE
} CsFormatTriviaIndent;

typedef struct {
    bool force_spaces;
    bool force_lines;
    CsFormatTriviaIndent indent;
    int lines;
    int spaces;
    int indentation;
} CsFormatTriviaRule;

CsFormatLineDelta cs_format_apply_trivia_rule(CsFormatLineColumn before, CsFormatLineColumn after_first,
                                             CsFormatLineDelta existing, CsFormatTriviaRule rule,
                                             bool missing_at_boundary, int given_indentation, int right_position,
                                             int (*base_indentation)(const void*, int), const void* context);

/* Returns true when the spacing operation should also be consulted. */
bool cs_format_trivia_overlay_lines(CsFormatTriviaRule* rule, const CsFormatLines* op, int existing_lines, bool same_line);
void cs_format_trivia_overlay_spaces(CsFormatTriviaRule* rule, const CsFormatSpaces* op);
void cs_format_emit_trivia_whitespace(int column, int lines, int spaces, bool use_tabs, int tab_size, void* context,
                                      void (*line)(void*), void (*indent)(void*, int, int));

typedef struct {
    CsSyntaxKind kind;
    int start;
    bool branching;
    bool branch_taken;
} CsFormatDirectiveTrivia;

typedef struct {
    bool (*has_newline_rule)(const void* context);
    bool (*find_directive_trivia)(const void* context, int position, CsFormatDirectiveTrivia* trivia);
    bool (*region_indentation)(const void* context, int* indentation);
} CsFormatTriviaRuleOps;

CsFormatTriviaRule cs_format_trivia_base_rule(CsSyntaxKind left, CsSyntaxKind right,
                                             bool file_boundary, bool has_left_token, int right_start,
                                             CsFormatLineDelta existing, bool implicit_line_break, int target_spaces,
                                             bool* succeeded, const CsFormatTriviaRuleOps* ops, const void* context);

typedef struct {
    CsFormatTriviaView (*view)(const void* context, size_t index);
    bool (*implicit_break)(const void* trivia);
    CsFormatLineColumn (*format_pair)(void* context, CsFormatLineColumn column, const void* left,
                                       CsFormatLineDelta existing, const void* right, bool implicit_break);
} CsFormatTriviaRewriteOps;

CsFormatLineColumn cs_format_rewrite_trivia(void* context, const CsFormatTriviaRewriteOps* ops, size_t count,
                                            CsFormatLineColumn initial, int tab_size);
CsFormatLineDelta cs_format_trivia_delta(const char16_t* text, size_t length, int initial_column, int tab_size);
bool cs_format_trivia_first_line_blank(const char16_t* text, size_t length);
int cs_format_trivia_indentation(const char16_t* text, size_t length, int initial_column, int tab_size, int spaces);

typedef struct {
    bool use_tabs;
    int tab_size;
    const char16_t* new_line;
    size_t new_line_length;
} CsFormatCommentOptions;

typedef void (*CsFormatCommentSink)(void*, const char16_t*, size_t);

void cs_format_reindent_comment(const char16_t* text, size_t length, int delta,
                                const CsFormatCommentOptions* options, CsFormatCommentSink append, void* output);
void cs_format_reindent_doc_exterior(const char16_t* text, size_t length, bool force, int indentation, int delta,
                                     const CsFormatCommentOptions* options, CsFormatCommentSink append, void* output);
bool cs_format_doc_has_multiple_lines(const char16_t* text, size_t length);

size_t cs_format_extra_line_position(bool first_line_blank, size_t count, const void* context,
                                     CsFormatTriviaView (*view)(const void*, size_t));

void cs_format_rewrite_doc_exteriors(const char16_t* text, size_t length, int start,
                                     CsTextSpan doc_span, const CsTextSpan* exteriors, size_t count,
                                     bool force, int indentation, int delta, const CsFormatCommentOptions* options,
                                     CsFormatCommentSink append, void* output);

typedef enum {
    CS_FORMAT_TRIVIA_KEEP,
    CS_FORMAT_TRIVIA_REUSE_ORIGINAL,
    CS_FORMAT_TRIVIA_REPLACE,
    CS_FORMAT_TRIVIA_REINDENT
} CsFormatTriviaChange;

CsFormatTriviaChange cs_format_whitespace_change(const CsFormatTriviaState* trivia, const CsFormatTriviaState* original,
                                                 int lines, int spaces, int original_lines);
CsFormatTriviaChange cs_format_complex_line_change(const CsFormatTriviaState* trivia, int lines);
bool cs_format_complex_reindent(const CsFormatTriviaState* trivia, int indentation);

#ifdef __cplusplus
}
#endif

#endif
