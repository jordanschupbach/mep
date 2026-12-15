#ifndef MEP_KOTLIN_PARSE_H
#define MEP_KOTLIN_PARSE_H

// Interface for a Kotlin PSI parser modeled on KotlinParsing,
// KotlinExpressionParsing, and IntelliJ's PsiBuilder. The lexer and PSI
// tree are available separately. The parser entry points have declarations
// here but do not have implementations yet.
//
// The intended parser normalizes CRLF and lone CR to LF before parsing.
// Offsets in KtTree.text then refer to the normalized text, and
// kt_tree_to_original maps them back to the input.
//
// At max_depth, the parser should emit a nesting error, cover the rest of
// the input with that error element, and set KtTree.depth_limited.
//
// Kotlin compiler sources (JetBrains, Apache License 2.0, version 2.4.10):
// KotlinParser.java, KotlinParsing.java, KotlinExpressionParsing.java,
// and Kotlin.flex.

#include "kotlin_psi.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__SANITIZE_ADDRESS__)
#define KT_PARSE_DEFAULT_MAX_DEPTH 1000
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define KT_PARSE_DEFAULT_MAX_DEPTH 1000
#endif
#endif

#ifndef KT_PARSE_DEFAULT_MAX_DEPTH
#define KT_PARSE_DEFAULT_MAX_DEPTH 3000
#endif

typedef enum KtFileKind {
    KT_FILE_KIND_FILE,    // .kt
    KT_FILE_KIND_SCRIPT,  // .kts (top-level statements inside SCRIPT > BLOCK)
} KtFileKind;

typedef struct KtParseOptions {
    KtFileKind kind;
    int max_depth;
} KtParseOptions;

#define KT_PARSE_OPTIONS_INIT {KT_FILE_KIND_FILE, KT_PARSE_DEFAULT_MAX_DEPTH}

/** @brief Fills an empty tree that stays at a fixed address. NULL options select defaults. */
void kt_parse(StrView source, const KtParseOptions *options, KtTree *tree);

/** @brief Returns the script kind for a path ending in .kts and the file kind otherwise. */
KtFileKind kt_kind_for_path(StrView path);

#ifdef __cplusplus
}
#endif

#endif
