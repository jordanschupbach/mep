#ifndef RUST_FORMAT_MACRO_CORE_H
#define RUST_FORMAT_MACRO_CORE_H

#include "rust_format_text.h"
#include "rust_format_comment_scan.h"
#include "rust_lex_keyword.h"
#include "rust_lex_token.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { RUST_MACRO_PAREN, RUST_MACRO_BRACE, RUST_MACRO_BRACKET, RUST_MACRO_INVISIBLE };
uint8_t rust_format_macro_delimiter(size_t paren, size_t bracket, size_t brace);
bool rust_format_macro_force_brackets(StrView name);
bool rust_format_macro_fallback_block(StrView source);
void rust_format_macro_verbatim(Str* out, StrView source, bool item);
bool rust_format_macro_empty(Str* out, StrView name, uint8_t delimiter, bool item);
StrView rust_format_macro_brace_body(StrView source);
void rust_format_macro_spell_brace(Str* out, StrView name, StrView body);

enum { RUST_MACRO_NT_EXPR, RUST_MACRO_NT_TYPE, RUST_MACRO_NT_PATTERN, RUST_MACRO_NT_ITEM };
typedef struct { uint8_t kind; RustLexKeyword keyword; bool raw; } RustFormatMacroToken;
bool rust_format_macro_reserved_ident(RustFormatMacroToken token, RustLexEdition edition);
bool rust_format_macro_nt_start(uint8_t kind, RustFormatMacroToken token, RustLexEdition edition);

typedef struct {
    uint8_t (*token)(const void* context);
    bool (*argument)(void* context, bool allow_keyword, bool* item);
    void (*bump)(void* context);
} RustFormatMacroArgOps;
typedef struct { bool vec_semicolon, trailing_comma; } RustFormatMacroArgs;
bool rust_format_macro_parse_args(uint8_t style, bool forced_bracket, const RustFormatMacroArgOps* ops,
                                  void* context, RustFormatMacroArgs* out);

typedef struct { uint32_t lo, hi; } RustFormatMacroSpan;
typedef struct {
    RustFormatMacroSpan span;
    uint32_t partner;
    uint8_t kind;
} RustFormatMacroDefToken;
typedef RustFormatMacroDefToken (*RustFormatMacroDefTokenAt)(const void* context, uint32_t index);
typedef struct {
    RustFormatMacroSpan span;
    uint8_t kind;
    bool delimited;
} RustFormatMacroTree;
typedef void (*RustFormatMacroTreeSink)(void* context, RustFormatMacroTree tree);
typedef struct {
    RustFormatMacroSpan span, args, body, whole_body;
    uint8_t delimiter;
} RustFormatMacroBranch;
typedef void (*RustFormatMacroBranchSink)(void* context, RustFormatMacroBranch branch);
void rust_format_macro_trees(uint32_t lo, uint32_t hi, size_t count, bool synthetic,
                             RustFormatMacroDefTokenAt at, RustFormatMacroTreeSink emit, void* context);
bool rust_format_macro_branches(const RustFormatMacroTree* trees, size_t count,
                                RustFormatMacroBranchSink emit, void* context);

enum { RUST_MACRO_MASK_REPEAT = 128 };
typedef void (*RustFormatMacroMask)(void* context, StrView original, StrView masked);
uint8_t rust_format_macro_mask(Str* out, StrView body, RustFormatMacroMask register_name, void* context);
bool rust_format_macro_unmask(Str* out, StrView body, StrView original, StrView masked);

uint8_t rust_format_macro_indent_body(Str* out, StrView text, StrView indent, const size_t* skipped,
                                      size_t skipped_count, bool format_strings, bool modern);
void rust_format_macro_spell_branch(Str* out, StrView args, StrView body, StrView indent,
                                    bool multiple, bool block_body);
void rust_format_macro_spell_definition(Str* out, StrView visibility, StrView name, StrView body,
                                        StrView inner, StrView outer, bool rules, bool empty, bool multiple);

#ifdef __cplusplus
}
#endif

#endif
