#ifndef MEP_FISH_PARSE_TREE_H
#define MEP_FISH_PARSE_TREE_H

#include "base/array.h"
#include "fish_parse_check.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FishParseNode {
    FishCheckKind kind;
    FishCheckRole role;
    int parent;
    ARRAY(int) kids;
    bool sourced;
    size_t start, len;
    FishCheckPTok tok;
    FishCheckKw kw, kw_allowed;
} FishParseNode;

typedef ARRAY(FishCheckRange) FishParseRanges;

typedef struct FishParseError {
    size_t start, len;
    Str text;
} FishParseError;

typedef struct FishParseTree {
    ARRAY(FishParseNode) nodes;
    FishParseRanges comments, semis, errors;
    ARRAY(FishParseError) parse_errors;
    bool any_error;
} FishParseTree;

typedef struct FishParseFlags {
    bool continue_after_error, include_comments, accept_incomplete_tokens;
    bool leave_unterminated, show_extra_semis;
} FishParseFlags;

/* Parse into a zero-initialized tree. Release it with fish_parse_tree_free. */
void fish_parse(const char32_t *text, size_t len, FishParseFlags flags, FishParseTree *tree);
void fish_detect_errors(const char32_t *text, size_t len, FishValidationError emit, void *ctx);
int fish_parse_tree_add_node(FishParseTree *tree, FishCheckKind kind, FishCheckRole role, int parent);
int fish_parse_tree_field(const FishParseTree *tree, int index, FishCheckRole role);
bool fish_parse_is_leaf(FishCheckKind kind);
bool fish_parse_tree_range(const FishParseTree *tree, int index, FishCheckRange *out);
bool fish_parse_is_builtin(const char32_t *text, size_t len);
void fish_parse_add_range(FishParseRanges *ranges, size_t start, size_t len);
void fish_parse_add_error(FishParseTree *tree, size_t start, size_t len, StrView text);
void fish_parse_tree_free(FishParseTree *tree);

#ifdef __cplusplus
}
#endif
#endif
