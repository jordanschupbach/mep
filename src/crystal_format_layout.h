#ifndef MEP_CRYSTAL_FORMAT_LAYOUT_H
#define MEP_CRYSTAL_FORMAT_LAYOUT_H

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"
#include "crystal_format_text.h"
#include "crystal_ast_storage.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int start_line, end_line;
} CrystalFormatDocRange;
typedef ARRAY(CrystalFormatDocRange) CrystalFormatDocArray;

typedef ARRAY(CrystalFormatAlignInfo) CrystalFormatAlignArray;
typedef ARRAY(CrystalFormatHeredocFix) CrystalFormatHeredocArray;
typedef ARRAY(int) CrystalFormatColumnArray;
typedef ARRAY(StrMap) CrystalFormatScopes;

typedef struct CrystalFormatHeredoc {
    struct CrystalFormatHeredoc* next;
    void* node;
    void* token;
    int line, column, indent, continuation;
} CrystalFormatHeredoc;

typedef struct {
    int inside_lib;
    int inside_enum;
    int inside_struct_or_union;
    int indent_;
    int subformat_nesting;
    int line_;
    int column_;
    bool wrote_newline_;
    bool wrote_double_newlines_;
    bool wrote_comment_;
    int inside_macro_;
    int inside_cond_;
    int implicit_exception_handler_indent_;
    bool exp_needs_indent_;
    int inside_def_;
    int paren_count_;
    bool shebang_;
    bool last_is_heredoc_;
    bool last_arg_is_skip_;
    int string_continuation_;
    int inside_call_or_assign_;
    bool passed_backslash_newline_;
    bool consuming_heredocs_;
    Str source_;
    Str output_;
    Str line_output_;
    Str last_write_;
    CrystalFormatAlignArray when_infos_, hash_infos_, assign_infos_;
    CrystalFormatHeredocArray heredoc_fixes_;
    CrystalFormatColumnArray comment_columns_;
    CrystalFormatColumnArray preserve_lines_;
    CrystalFormatDocArray doc_comments_;
    int doc_start_;
    bool doc_open_, doc_needs_format_;
    IntMap hash_same_line_;
    void* current_hash_;
    int assign_length_;
    bool has_assign_length_;
    CrystalFormatScopes scopes_;
    CrystalFormatHeredoc* heredoc_infos_;
} CrystalFormatState;
void crystal_format_add_align(CrystalFormatAlignArray* array, const CrystalFormatAlignInfo* info);
void crystal_format_drop_align(CrystalFormatAlignArray* array, uint64_t id);
void crystal_format_add_heredoc(CrystalFormatState* state, const CrystalFormatHeredocFix* fix);
void crystal_format_add_comment_column(CrystalFormatState* state, int column);

void crystal_format_record_fence(CrystalFormatState* state, bool bare, bool format);
void crystal_format_preserve_lines(CrystalFormatState* state, int start, int end);
void crystal_format_preserve_line(CrystalFormatState* state, int line);
void crystal_format_merge_preserved(CrystalFormatState* state, const CrystalFormatState* source, int offset);
bool crystal_format_line_preserved(const CrystalFormatState* state, int line);
void crystal_format_mark_hash(CrystalFormatState* state, uint64_t id);
void crystal_format_finish_hash(CrystalFormatState* state, uint64_t id);
bool crystal_format_assignment_gap(CrystalFormatState* state, int target, int* gap);
void crystal_format_push_scope(CrystalFormatState* state);
void crystal_format_pop_scope(CrystalFormatState* state);
void crystal_format_scope_add(CrystalFormatState* state, StrView name);
void crystal_format_state_init(CrystalFormatState* state, StrView source);
void crystal_format_state_free(CrystalFormatState* state, void (*destroy_token)(void*));
CrystalFormatHeredoc* crystal_format_queue_heredoc(CrystalFormatState* state, void* node, void* token);
int crystal_format_enter_indent(CrystalFormatState* state, int column);
void crystal_format_leave_indent(CrystalFormatState* state, int previous, bool clear_continuation);
void crystal_format_state_write(CrystalFormatState* state, const char* text, size_t size);
void crystal_format_state_line(CrystalFormatState* state);
void crystal_format_state_finish_line(CrystalFormatState* state);

typedef enum {
    CRYSTAL_ARGS_CONSUME_NEWLINES, CRYSTAL_ARGS_ADVANCE_LINE, CRYSTAL_ARGS_SKIP_NEWLINES,
    CRYSTAL_ARGS_WRITE_LINE, CRYSTAL_ARGS_WRITE_INDENT, CRYSTAL_ARGS_SKIP_SPACE,
    CRYSTAL_ARGS_WRITE_COMMA, CRYSTAL_ARGS_WRITE_SPACE
} CrystalFormatArgsAction;
typedef struct {
    CrystalTokenKind token;
    bool continuation, heredoc;
} CrystalFormatArgsState;
typedef struct {
    CrystalFormatArgsState (*state)(const void* context);
    void (*action)(void* context, CrystalFormatArgsAction action, int indent);
    void (*argument)(void* context, size_t index, bool new_line, int indent);
    bool (*comment)(void* context, int indent);
} CrystalFormatArgsOps;
typedef struct { bool newlines, comment; } CrystalFormatArgsResult;

CrystalFormatArgsResult crystal_format_positional_args(size_t count, int indent, bool consume,
                                                       const CrystalFormatArgsOps* ops, void* context);

typedef struct {
    bool newlines, comment;
    int indent;
} CrystalCallArgsResult;
typedef struct {
    CrystalCallArgsResult (*positional)(void* context, int indent, bool consume);
    CrystalCallArgsResult (*named)(void* context, int indent);
    bool (*block)(void* context, int indent);
} CrystalCallArgsOps;
CrystalCallArgsResult crystal_format_call_arguments(bool positional, bool named, bool block, int indent, bool consume,
                                                     const CrystalCallArgsOps* ops, void* context);

typedef enum {
    CRYSTAL_CLOSE_ADVANCE, CRYSTAL_CLOSE_COMMA, CRYSTAL_CLOSE_LINE, CRYSTAL_CLOSE_INDENT,
    CRYSTAL_CLOSE_CHECK, CRYSTAL_CLOSE_PAREN
} CrystalCloseArgsAction;
typedef struct {
    CrystalTokenKind (*token)(const void* context);
    bool (*wrote_newline)(const void* context);
    void (*action)(void* context, CrystalCloseArgsAction action, int column);
    bool (*skip)(void* context, int column, bool comma);
} CrystalCloseArgsOps;
void crystal_format_close_arguments(int column, bool multiline, bool final_newline, bool comment,
                                    const CrystalCloseArgsOps* ops, void* context);

typedef enum {
    CRYSTAL_ARG_TOKEN_COMMA, CRYSTAL_ARG_RAW_COMMA, CRYSTAL_ARG_TOKEN_AMP,
    CRYSTAL_ARG_LINE, CRYSTAL_ARG_INDENT, CRYSTAL_ARG_SPACE,
    CRYSTAL_ARG_SKIP_NEWLINES, CRYSTAL_ARG_ADVANCE_SPACE
} CrystalExtraArgAction;
typedef struct {
    CrystalFormatArgsState (*state)(const void* context);
    void (*action)(void* context, CrystalExtraArgAction action, int indent);
    bool (*skip)(void* context, int indent);
} CrystalExtraArgOps;
void crystal_format_named_separator(bool positional, int indent, const CrystalExtraArgOps* ops, void* context);
bool crystal_format_block_separator(int indent, const CrystalExtraArgOps* ops, void* context);

typedef struct { int indent; bool inside_call, inside_condition; } CrystalBinaryIndent;
typedef struct {
    CrystalTokenKind (*token)(const void* context);
    CrystalBinaryIndent (*indent)(const void* context);
    void (*left)(void* context);
    void (*skip)(void* context);
    void (*assignment)(void* context, CrystalTokenKind token);
    bool (*operator_token)(void* context, CrystalTokenKind token);
    void (*right)(void* context, bool multiline, int indent);
} CrystalBinaryLayoutOps;
void crystal_format_binary_layout(CrystalTokenKind token, CrystalTokenKind alternative, int column,
                                  const CrystalBinaryLayoutOps* ops,
                                  void* context);

typedef struct {
    CrystalTokenKind token;
    CrystalKeyword keyword;
    int column;
} CrystalAssignLayoutState;
typedef struct {
    CrystalAssignLayoutState (*state)(const void* context);
    void (*space)(void* context);
    void (*multiline)(void* context);
    void (*inline_value)(void* context, bool align_to_column);
    void (*align)(void* context, int column);
} CrystalAssignLayoutOps;
void crystal_format_assignment_value(CrystalNodeKind kind, bool after_equals, bool align,
                                     const CrystalAssignLayoutOps* ops, void* context);

typedef struct {
    CrystalTokenKind (*token)(const void* context);
    void (*open)(void* context);
    void (*space)(void* context);
    void (*skip)(void* context);
    int (*opening_braces)(void* context);
    bool (*tuple)(const void* expression, const void** first);
    void (*expression)(void* context, bool argument_list, bool parenthesized);
    void (*close)(void* context);
} CrystalControlLayoutOps;
void crystal_format_control_layout(const void* expression, const CrystalControlLayoutOps* ops, void* context);

typedef struct {
    void (*scope)(void* context);
    void (*keyword)(void* context);
    CrystalTokenKind (*token)(const void* context);
    void (*parenthesized)(void* context);
    void (*space)(void* context);
    void (*arguments)(void* context);
} CrystalYieldLayoutOps;
void crystal_format_yield_layout(bool scoped, bool arguments, const CrystalYieldLayoutOps* ops, void* context);

typedef struct {
    void (*value)(void* context, size_t index);
    CrystalTokenKind (*skip)(void* context);
    void (*comma)(void* context);
} CrystalMultiValueOps;
void crystal_format_multi_values(size_t count, const CrystalMultiValueOps* ops, void* context);

typedef struct {
    void (*condition)(void* context, size_t index, bool indent);
    CrystalTokenKind (*skip)(void* context);
    void (*comma)(void* context);
    bool (*comment)(void* context);
    CrystalTokenKind (*token)(const void* context);
    void (*line)(void* context);
    void (*space)(void* context);
} CrystalWhenConditionsOps;
void crystal_format_when_conditions(size_t count, const CrystalWhenConditionsOps* ops, void* context);
typedef bool (*CrystalNumericWhen)(const void* context, size_t index);
bool crystal_format_align_numeric_arms(size_t count, CrystalNumericWhen numeric, const void* context);

typedef struct {
    void (*begin)(void* context);
    bool (*condition)(void* context, size_t index);
    CrystalAssignLayoutState (*state)(const void* context);
    void (*advance)(void* context);
    void (*separator)(void* context, bool then_keyword);
    void (*line)(void* context);
    void (*skip)(void* context);
    void (*body)(void* context, size_t index, bool nested);
    void (*otherwise)(void* context);
    void (*end)(void* context);
} CrystalSelectLayoutOps;
void crystal_format_select_layout(size_t arms, bool otherwise, const CrystalSelectLayoutOps* ops, void* context);

typedef struct {
    CrystalTokenKind token;
    CrystalKeyword keyword;
    int line, column;
    bool wrote_newline;
} CrystalWhenBodyState;
typedef struct {
    CrystalWhenBodyState (*state)(const void* context);
    void (*advance)(void* context, bool semicolon);
    void (*separator)(void* context);
    void (*body)(void* context, bool nested);
    void (*align)(void* context, int end_column);
    bool (*comment)(void* context);
    void (*line)(void* context);
} CrystalWhenBodyOps;
void crystal_format_when_body(int start_line, const CrystalWhenBodyOps* ops, void* context);

typedef struct {
    void (*begin)(void* context);
    CrystalNumericWhen numeric;
    void (*arm)(void* context, size_t index, bool numeric);
    void (*after_arm)(void* context);
    void (*before_else)(void* context);
    bool (*else_header)(void* context);
    CrystalTokenKind (*token)(const void* context);
    void (*line)(void* context);
    void (*else_nested)(void* context);
    void (*else_inline)(void* context);
    void (*end)(void* context);
} CrystalCaseLayoutOps;
void crystal_format_case_layout(size_t arms, bool otherwise, const CrystalCaseLayoutOps* ops, void* context);

typedef struct {
    CrystalKeyword (*keyword)(const void* context);
    bool (*continuation)(const void* context);
    int (*body)(void* context, bool implicit, bool suffix);
    void (*suffix_begin)(void* context);
    void (*suffix_space)(void* context, bool continuation);
    void (*suffix_clause)(void* context, CrystalKeyword keyword);
    void (*suffix_end)(void* context);
    void (*rescue)(void* context, size_t index, int column);
    void (*clause)(void* context, CrystalKeyword keyword, int column);
    void (*end)(void* context, int column);
} CrystalExceptionLayoutOps;
void crystal_format_exception_layout(bool implicit, bool suffix, size_t rescues, bool otherwise, bool ensure,
                                     const CrystalExceptionLayoutOps* ops, void* context);

typedef struct {
    void (*name)(void* context);
    void (*type_prefix)(void* context, bool named);
    void (*type)(void* context, size_t index);
    CrystalTokenKind (*skip)(void* context);
    void (*union_bar)(void* context);
} CrystalRescueLayoutOps;
void crystal_format_rescue_layout(bool named, bool typed, size_t types, const CrystalRescueLayoutOps* ops, void* context);

typedef struct {
    CrystalTokenKind (*token)(const void* context);
    void (*write)(void* context, const char* text);
    void (*advance)(void* context, bool newline);
    void (*argument)(void* context, size_t index);
    void (*skip)(void* context);
    void (*check_close)(void* context);
} CrystalProcArgsOps;
void crystal_format_proc_args(size_t count, bool literal, const CrystalProcArgsOps* ops, void* context);

typedef struct {
    void (*return_type)(void* context);
    bool (*do_block)(const void* context);
    void (*open)(void* context, bool do_block, bool empty);
    CrystalTokenKind (*token)(const void* context);
    void (*skip_inline)(void* context);
    void (*body)(void* context, bool nested);
    void (*close)(void* context, bool do_block);
} CrystalProcBodyOps;
void crystal_format_proc_body(bool typed, bool empty, const CrystalProcBodyOps* ops, void* context);

typedef struct {
    void (*skip)(void* context, bool newline);
    void (*token)(void* context, CrystalTokenKind token);
    void (*name)(void* context, size_t index);
    CrystalTokenKind (*advance)(void* context);
    void (*separator)(void* context);
} CrystalTypeVarsOps;
void crystal_format_type_vars(size_t count, int splat_index, const CrystalTypeVarsOps* ops, void* context);

typedef struct {
    void (*skip)(void* context, bool semicolon);
    void (*check_end)(void* context);
    void (*line_indent)(void* context);
    void (*write)(void* context, const char* text);
} CrystalAnnotationEndOps;
void crystal_format_annotation_end(CrystalTokenKind token, const CrystalAnnotationEndOps* ops, void* context);

typedef struct {
    void (*check)(void* context, CrystalTokenKind token);
    void (*advance)(void* context);
    void (*write)(void* context, const char* text);
    void (*expression)(void* context, bool value);
    void (*skip_space)(void* context);
    void (*next)(void* context);
} CrystalTypeDeclarationOps;
void crystal_format_type_declaration(CrystalTokenKind token, bool has_value, bool* needs_indent, const CrystalTypeDeclarationOps* ops, void* context);

typedef struct {
    void (*keyword)(void* context, CrystalKeyword keyword);
    void (*name)(void* context, bool foreign);
    void (*type_vars)(void* context);
    void (*base)(void* context, CrystalTokenKind separator);
    void (*body)(void* context);
} CrystalDeclarationOps;
void crystal_format_declaration(CrystalKeyword keyword, bool is_abstract, bool special, bool has_base,
                                int* depth, const CrystalDeclarationOps* ops, void* context);

typedef enum {
    CRYSTAL_ASM_SKIP_SPACE, CRYSTAL_ASM_SKIP_LAYOUT, CRYSTAL_ASM_ADVANCE_SPACE,
    CRYSTAL_ASM_ADVANCE_LAYOUT, CRYSTAL_ASM_CONSUME_NEWLINES, CRYSTAL_ASM_LINE,
    CRYSTAL_ASM_INDENT, CRYSTAL_ASM_SPACE, CRYSTAL_ASM_COMMA
} CrystalAsmPartAction;
typedef struct {
    CrystalTokenKind (*token)(const void* context);
    int (*column)(const void* context);
    void (*part)(void* context, size_t index);
    void (*action)(void* context, CrystalAsmPartAction action, int column);
} CrystalAsmPartOps;
void crystal_format_asm_parts(size_t count, int colon_column, bool newline,
                              const CrystalAsmPartOps* ops, void* context);

typedef struct {
    CrystalTokenKind (*token)(const void* context);
    int (*column)(const void* context);
    bool (*wrote_newline)(const void* context);
    void (*write_token)(void* context, CrystalTokenKind token);
    void (*action)(void* context, CrystalAsmPartAction action, int column);
    void (*template_string)(void* context, bool multiline);
    void (*part)(void* context, int index, int colon_column);
} CrystalAsmLayoutOps;
bool crystal_format_asm_layout(bool outputs, bool inputs, bool clobbers, bool options,
                               int* indent, const CrystalAsmLayoutOps* ops, void* context);

typedef struct {
    void (*check_global)(void* context);
    CrystalTokenKind (*value)(void* context);
    void (*equals)(void* context);
    void (*type)(void* context);
} CrystalExternalVarOps;
void crystal_format_external_var(const CrystalExternalVarOps* ops, void* context);

typedef struct {
    void (*keyword)(void* context, CrystalKeyword keyword);
    void (*name)(void* context);
    void (*skip)(void* context, bool newline);
    void (*equals)(void* context);
    void (*type)(void* context);
} CrystalTypeBindingOps;
void crystal_format_type_binding(CrystalKeyword keyword, const CrystalTypeBindingOps* ops, void* context);

typedef struct {
    void (*token)(void* context, CrystalTokenKind token);
    void (*skip)(void* context, bool newline);
    void (*receiver)(void* context);
    CrystalTokenKind (*name)(void* context);
    void (*advance)(void* context);
    void (*arguments)(void* context);
} CrystalProcPointerOps;
void crystal_format_proc_pointer(bool global, bool receiver, const CrystalProcPointerOps* ops, void* context);

typedef struct {
    void (*expression)(void* context, bool constraint);
    void (*skip)(void* context);
    void (*token)(void* context, CrystalTokenKind token);
} CrystalAsmOperandOps;
void crystal_format_asm_operand(const CrystalAsmOperandOps* ops, void* context);

typedef struct {
    CrystalTokenKind (*token)(const void* context);
    bool (*is_do)(const void* context);
    void (*advance)(void* context);
    void (*skip)(void* context);
    void (*write)(void* context, const char* text);
    void (*do_block)(void* context, bool after_comment);
    bool (*brace_open)(void* context);
    void (*brace_body)(void* context, bool nested);
    void (*brace_close)(void* context);
    void (*short_block)(void* context);
    void (*indent)(void* context);
} CrystalBlockLayoutOps;
void crystal_format_block_layout(bool needs_space, int* indent, const CrystalBlockLayoutOps* ops, void* context);

typedef struct {
    CrystalTokenKind (*token)(const void* context);
    void (*write_token)(void* context, CrystalTokenKind token, bool leading_space);
    void (*write)(void* context, const char* text);
    void (*identifier)(void* context);
    void (*advance)(void* context, bool newline);
    void (*skip)(void* context, bool newline);
} CrystalBlockArgsOps;
bool crystal_format_block_args(size_t count, const CrystalBlockArgsOps* ops, void* context);

typedef struct {
    bool parenthesized, ended, ends_with_newline, newlines, comment;
} CrystalCallArgsLayout;
typedef struct {
    CrystalTokenKind (*token)(const void* context);
    void (*open)(void* context);
    void (*discard_empty)(void* context);
    void (*write)(void* context, const char* text);
    bool (*skip_space)(void* context);
    CrystalFormatArgsResult (*arguments)(void* context, bool parenthesized);
    void (*trailing_space)(void* context, bool newline);
} CrystalCallArgsLayoutOps;
CrystalCallArgsLayout crystal_format_call_args_layout(bool remove_empty, bool has_arguments, bool continuation,
                                                     const CrystalCallArgsLayoutOps* ops, void* context);

typedef struct {
    CrystalTokenKind (*token)(const void* context);
    bool (*wrote_newline)(const void* context);
    void (*advance)(void* context, bool newline);
    void (*skip)(void* context, bool newline);
    bool (*comma_comment)(void* context, int indent);
    void (*write)(void* context, const char* text);
    void (*line)(void* context);
    void (*indent)(void* context, int column);
    void (*block)(void* context, int column, bool needs_space);
} CrystalCallBlockOps;
bool crystal_format_call_block(CrystalCallArgsLayout* layout, bool has_args, int indent,
                               const CrystalCallBlockOps* ops, void* context);

typedef struct {
    CrystalTokenKind (*token)(const void* context);
    void (*token_write)(void* context, CrystalTokenKind token);
    void (*write)(void* context, const char* text);
    void (*skip)(void* context, bool newline);
    void (*advance)(void* context, bool skip_space, bool newline);
    void (*regex)(void* context);
    void (*arguments)(void* context, bool indexed);
    void (*value)(void* context);
} CrystalSetterOps;
void crystal_format_setter(CrystalTokenKind index, const CrystalSetterOps* ops, void* context);

typedef struct {
    CrystalTokenKind (*token)(const void* context);
    void (*write)(void* context, const char* text);
    void (*close)(void* context);
    bool (*skip)(void* context, bool newline);
    bool (*advance)(void* context, bool spaces, bool newline);
    void (*line)(void* context);
    void (*indent)(void* context);
    void (*block)(void* context, bool has_args);
    void (*assignment)(void* context);
} CrystalIndexCloseOps;
void crystal_format_index_close(bool newlines, bool block, bool has_args, bool optional, bool assignment,
                                const CrystalIndexCloseOps* ops, void* context);

typedef struct {
    void (*space)(void* context);
    bool (*operator_token)(void* context);
    bool (*line_break)(void* context);
    void (*right)(void* context, bool wrapped, int column);
} CrystalInfixCallOps;
void crystal_format_infix_call(bool needs_space, bool continuation, int column, const int* indent,
                               const int* in_call_or_assign, const CrystalInfixCallOps* ops, void* context);

typedef struct {
    bool (*newline)(const void* context);
    void (*consume)(void* context, int indent);
    void (*indent)(void* context, int indent);
    void (*operator_context)(void* context);
    void (*next_dot)(void* context);
    void (*skip)(void* context, bool newline);
    void (*dot)(void* context);
} CrystalReceiverOps;
int crystal_format_receiver(bool dot, int previous, const int* indent,
                            const CrystalReceiverOps* ops, void* context);
bool crystal_format_special_call(const char* name, size_t size);
bool crystal_format_operator_space(CrystalTokenKind token, const char* name, size_t size);

typedef enum {
    CRYSTAL_INDEX_NONE, CRYSTAL_INDEX_READ, CRYSTAL_INDEX_OPTIONAL, CRYSTAL_INDEX_ASSIGN
} CrystalIndexCall;
CrystalIndexCall crystal_format_index_call(const char* name, size_t size, CrystalTokenKind token);
bool crystal_format_implicit_receiver(bool special, bool nop, bool self, bool explicit_self);
bool crystal_format_unwrap_call_arg(size_t count, CrystalTokenKind token, bool named, bool block,
                                    bool single_parenthesized_expression, bool empty);

typedef struct {
    bool (*skip)(void* context);
    bool (*wrote_newline)(const void* context);
    void (*check)(void* context, CrystalTokenKind suffix);
    void (*indent)(void* context);
    void (*line)(void* context);
    void (*write)(void* context, const char* text);
    void (*close)(void* context, CrystalTokenKind suffix);
} CrystalCloseListOps;
void crystal_format_close_list(CrystalTokenKind token, CrystalTokenKind suffix, bool newlines, bool comment,
                               bool first_newline, bool space, const CrystalCloseListOps* ops, void* context);

typedef struct {
    CrystalTokenKind token;
    int indent, column;
    bool raw_percent, heredoc;
} CrystalListState;
typedef struct {
    CrystalListState (*state)(const void* context);
    void (*open)(void* context, CrystalTokenKind prefix);
    bool (*space)(void* context);
    void (*line)(void* context, int indent);
    void (*empty)(void* context, int indent, CrystalTokenKind suffix);
    void (*write)(void* context, const char* text);
    void (*element)(void* context, size_t index, int indent, bool line);
    bool (*comment)(void* context, int indent, bool comma);
    void (*advance)(void* context);
    void (*finish)(void* context, CrystalTokenKind suffix, bool newlines, bool comment, bool first_line, bool space);
} CrystalListOps;
void crystal_format_list(size_t count, CrystalTokenKind prefix, CrystalTokenKind suffix,
                         const CrystalListOps* ops, void* context);

typedef struct {
    bool (*newline)(void* context);
    void (*line)(void* context, bool closing);
    CrystalTokenKind (*advance)(void* context);
    void (*raw)(void* context, bool space);
    void (*finish)(void* context);
} CrystalPercentArrayOps;
bool crystal_format_percent_array(size_t count, const CrystalPercentArrayOps* ops, void* context);

typedef struct {
    int (*column)(const void* context);
    CrystalTokenKind (*token)(const void* context);
    void (*key)(void* context);
    void (*skip)(void* context);
    void (*separator)(void* context, CrystalTokenKind token, bool literal);
    bool (*alignment)(void* context, int middle);
    void (*value)(void* context);
    void (*same_line)(void* context);
} CrystalHashEntryOps;
void crystal_format_hash_entry(bool named, bool string_key, const CrystalHashEntryOps* ops, void* context);

typedef struct CrystalTypeTokenOps {
    CrystalTokenKind (*token)(const void* context);
    void (*write)(void* context, const char* text);
    void (*write_token)(void* context, CrystalTokenKind token);
    void (*advance)(void* context, bool space, bool newline);
    void (*skip)(void* context, bool newline);
    void (*constant)(void* context);
} CrystalTypeTokenOps;
bool crystal_format_type_open(int* depth, const CrystalTypeTokenOps* ops, void* context);
void crystal_format_type_close(int* depth, const CrystalTypeTokenOps* ops, void* context);
void crystal_format_type_path(size_t count, bool global, const CrystalTypeTokenOps* ops, void* context);
void crystal_format_type_stars(int count, const CrystalTypeTokenOps* ops, void* context);

typedef struct {
    bool (*skip)(void* context);
    void (*token)(void* context, CrystalTokenKind token);
    CrystalListState (*state)(const void* context);
    void (*element)(void* context, size_t index);
    void (*write)(void* context, const char* text);
    void (*advance)(void* context);
} CrystalTupleTypeOps;
void crystal_format_tuple_items(size_t count, const CrystalTupleTypeOps* ops, void* context);
void crystal_format_tuple_type(size_t count, bool named, const CrystalTupleTypeOps* ops, void* context);

typedef struct {
    const CrystalTypeTokenOps* tokens;
    void (*operand)(void* context, size_t index);
    void (*line)(void* context, int column);
} CrystalUnionTypeOps;
void crystal_format_union_type(size_t count, int column, int* depth, bool nilable_self,
                               const CrystalUnionTypeOps* ops, void* context, void* formatter);

typedef struct {
    void (*condition)(void* context);
    void (*body)(void* context, bool otherwise);
    void (*after_body)(void* context);
    CrystalKeyword (*keyword)(const void* context);
    void (*else_header)(void* context);
    void (*elsif)(void* context);
    void (*end)(void* context);
} CrystalIfOps;
void crystal_format_if(bool elsif, bool close, const CrystalIfOps* ops, void* context);

typedef struct {
    CrystalTokenKind (*skip)(void* context, int indent);
    void (*inline_end)(void* context);
    void (*advance)(void* context);
    void (*body)(void* context, int column, bool end_line);
    void (*end)(void* context, int column);
} CrystalNestedEndOps;
bool crystal_format_nested_end(bool empty, int column, bool end_line, const CrystalNestedEndOps* ops, void* context);

typedef struct {
    void (*regex)(void* context);
    void (*line)(void* context);
    void (*skip)(void* context);
    void (*body)(void* context, bool indent, int column);
} CrystalNestedBodyOps;
void crystal_format_nested_body(bool empty, bool end_line, bool indented, int column, int* indent,
                                bool* continuation, const CrystalNestedBodyOps* ops, void* context);

typedef struct {
    CrystalTokenKind (*token)(const void* context);
    void (*indent)(void* context);
    void (*argument)(void* context);
    void (*write)(void* context, const char* text);
    bool (*skip)(void* context, bool last);
    void (*newlines)(void* context);
    bool (*advance)(void* context);
} CrystalDefArgOps;
bool crystal_format_def_arg(bool newline, bool more, bool trailing_comma, const CrystalDefArgOps* ops, void* context);

typedef enum {
    CRYSTAL_PARAM_POSITIONAL, CRYSTAL_PARAM_SPLAT, CRYSTAL_PARAM_DOUBLE_SPLAT,
    CRYSTAL_PARAM_BLOCK, CRYSTAL_PARAM_YIELDS, CRYSTAL_PARAM_VARIADIC
} CrystalDefParam;
typedef struct {
    void (*empty)(void* context);
    bool (*open)(void* context);
    bool (*argument)(void* context, CrystalDefParam kind, size_t index, bool newline, bool more, bool trailing);
    void (*close)(void* context, bool first_newline, bool newline);
} CrystalDefParamsOps;
void crystal_format_def_params(size_t count, int splat, bool double_splat, bool block, bool yields, bool variadic,
                               const CrystalDefParamsOps* ops, void* context);

typedef struct {
    bool (*newline)(const void* context);
    void (*annotation)(void* context, size_t index);
    void (*skip)(void* context, bool newline);
    void (*separator)(void* context, bool newline);
} CrystalParameterAnnotationOps;
void crystal_format_parameter_annotations(size_t count, const CrystalParameterAnnotationOps* ops, void* context);

typedef struct {
    int (*parameters)(void* context);
    void (*return_type)(void* context);
    void (*skip)(void* context);
    void (*write)(void* context, const char* text);
    void (*advance)(void* context, bool newline);
    void (*name)(void* context, size_t index);
    CrystalTokenKind (*token)(const void* context);
    void (*body)(void* context, int skip, bool emit);
} CrystalDefTailOps;
void crystal_format_def_tail(bool typed, bool has_names, size_t names, bool is_abstract,
                             const CrystalDefTailOps* ops, void* context);

typedef struct {
    CrystalTokenKind (*token)(const void* context);
    void (*name)(void* context);
    void (*write)(void* context, const char* text);
    void (*advance)(void* context, bool newline);
    void (*line)(void* context);
    void (*indent)(void* context);
    void (*alias)(void* context, bool quoted);
    void (*parameters)(void* context);
    void (*return_type)(void* context);
    void (*body)(void* context);
} CrystalForeignDefOps;
void crystal_format_foreign_def(bool typed, bool has_body, const CrystalForeignDefOps* ops, void* context);

typedef struct {
    bool (*keyword_end)(const void* context);
    CrystalTokenKind (*token)(const void* context);
    void (*advance)(void* context);
    void (*body)(void* context);
    void (*end)(void* context, bool empty);
} CrystalMacroBodyOps;
void crystal_format_macro_body(bool empty, const CrystalMacroBodyOps* ops, void* context);

typedef struct {
    CrystalTokenKind (*token)(const void* context);
    int (*column)(const void* context);
    bool (*wrote_newline)(const void* context);
    void (*check)(void* context, CrystalTokenKind token);
    void (*write)(void* context, const char* text);
    void (*slashes)(void* context);
    void (*advance)(void* context);
    void (*skip)(void* context, bool newline);
    void (*line)(void* context);
    void (*indent)(void* context, int column);
    void (*expression)(void* context, bool multiline, int column);
    void (*macro_state)(void* context, bool save);
    void (*finish)(void* context);
} CrystalMacroExpressionOps;
void crystal_format_macro_expression(bool output, bool in_macro, int* indent,
                                     const CrystalMacroExpressionOps* ops, void* context);

typedef struct {
    void (*check)(void* context, CrystalTokenKind token);
    void (*write)(void* context, const char* text);
    void (*slashes)(void* context);
    void (*advance)(void* context);
    void (*header)(void* context);
    void (*skip)(void* context);
    void (*body)(void* context);
    void (*check_end)(void* context);
    void (*finish)(void* context);
} CrystalMacroForOps;
void crystal_format_macro_for(bool inside_macro, const CrystalMacroForOps* ops, void* context);

typedef struct {
    void (*skip)(void* context);
    void (*check)(void* context, CrystalTokenKind token);
    void (*write)(void* context, const char* text);
    void (*advance)(void* context);
    void (*slashes)(void* context);
    void (*body)(void* context, bool otherwise);
    bool (*is_elsif)(const void* context);
    void (*elsif)(void* context);
    void (*else_keyword)(void* context);
    void (*restore)(void* context);
    void (*end_keyword)(void* context);
    void (*finish)(void* context);
} CrystalMacroIfOps;
void crystal_format_macro_if(bool otherwise, bool close, const CrystalMacroIfOps* ops, void* context);

typedef struct {
    void (*check)(void* context, CrystalTokenKind token);
    void (*keyword)(void* context, CrystalKeyword keyword);
    void (*write)(void* context, const char* text);
    void (*advance)(void* context, bool newline);
    void (*body)(void* context);
    void (*finish)(void* context);
} CrystalMacroVerbatimOps;
void crystal_format_macro_verbatim(bool inside_macro, const CrystalMacroVerbatimOps* ops, void* context);

typedef struct {
    const CrystalTypeTokenOps* tokens;
    void (*input)(void* context, size_t index);
    void (*output)(void* context);
} CrystalProcTypeOps;
void crystal_format_proc_type(bool inputs, size_t count, bool output, int* depth,
                              const CrystalProcTypeOps* ops, void* context, void* formatter);

typedef struct {
    CrystalTokenKind (*token)(const void* context);
    void (*text)(void* context);
    void (*interpolation)(void* context);
    void (*advance)(void* context);
} CrystalStringPartsOps;
bool crystal_format_string_parts(const CrystalStringPartsOps* ops, void* context);

typedef struct {
    CrystalTokenKind (*token)(const void* context);
    bool (*literal)(const void* context, size_t index);
    void (*continuation)(void* context);
    void (*text)(void* context);
    void (*expression)(void* context, size_t index, bool literal);
} CrystalInterpolatedStringOps;
void crystal_format_interpolated_parts(size_t count, bool heredoc, const CrystalInterpolatedStringOps* ops,
                                       void* context);

typedef struct {
    bool paren, begin, newline;
} CrystalExpressionDelimiters;
typedef struct {
    CrystalTokenKind (*token)(const void* context);
    bool (*advance_space)(void* context);
    void (*advance)(void* context, bool newline);
    void (*write)(void* context, const char* text);
    void (*line)(void* context);
    void (*skip)(void* context);
    void (*indent)(void* context);
    void (*close_paren)(void* context);
    void (*check_end)(void* context);
} CrystalExpressionDelimOps;
CrystalExpressionDelimiters crystal_format_expression_open(bool paren, bool begin, bool empty, int* indent,
    const CrystalExpressionDelimOps* ops, void* context);
void crystal_format_expression_close(CrystalExpressionDelimiters delimiters, bool empty, bool comment, bool newline,
    const CrystalExpressionDelimOps* ops, void* context);

typedef enum {
    CRYSTAL_EXPR_SKIP_SPACE, CRYSTAL_EXPR_SKIP_SEMICOLON, CRYSTAL_EXPR_SKIP_SEMICOLON_LAYOUT,
    CRYSTAL_EXPR_SKIP_LAYOUT, CRYSTAL_EXPR_SKIP_LAST, CRYSTAL_EXPR_ADVANCE_SPACE,
    CRYSTAL_EXPR_LINE, CRYSTAL_EXPR_SEPARATOR, CRYSTAL_EXPR_CONSUME_LINES
} CrystalExpressionAction;
typedef struct {
    CrystalTokenKind (*token)(const void* context);
    bool (*action)(void* context, CrystalExpressionAction action);
} CrystalExpressionSeparatorOps;
typedef struct {
    bool indent_next, last_comment;
} CrystalExpressionSeparator;
CrystalExpressionSeparator crystal_format_expression_separator(bool last, bool blank_line, bool indent_next,
    bool* indent_expression, const bool* wrote_line, bool* wrote_double_line,
    const CrystalExpressionSeparatorOps* ops, void* context);

typedef struct {
    bool (*line)(const void* context, size_t index, int* line);
    int (*length)(void* context, size_t index);
} CrystalAssignmentGroupOps;
typedef struct {
    size_t last;
    int width;
} CrystalAssignmentGroup;
CrystalAssignmentGroup crystal_format_assignment_group(size_t first, size_t count,
    const CrystalAssignmentGroupOps* ops, void* context);
bool crystal_format_blank_between(CrystalNodeKind first, CrystalNodeKind first_unwrapped, bool first_abstract,
                                  CrystalNodeKind second_unwrapped, bool second_abstract);

typedef struct {
    CrystalExpressionDelimOps delimiters;
    void (*advance_space)(void* context);
    void (*expression)(void* context, bool indented);
    void (*skip_space)(void* context);
    void (*trailing_line)(void* context);
    void (*inner_indent)(void* context);
} CrystalSingleExpressionOps;
void crystal_format_single_expression(const CrystalSingleExpressionOps* ops, void* context);

typedef struct {
    CrystalTokenKind (*token)(const void* context);
    void (*check)(void* context, CrystalTokenKind token);
    void (*keyword)(void* context, CrystalKeyword keyword);
    void (*boolean)(void* context, bool value);
    void (*raw)(void* context);
    void (*name)(void* context);
    void (*magic)(void* context);
    void (*write)(void* context, const char* text);
    void (*advance)(void* context);
} CrystalSimpleNodeOps;
void crystal_format_simple_node(CrystalNodeKind kind, bool bool_value, const CrystalSimpleNodeOps* ops, void* context);

typedef enum {
    CRYSTAL_BUILTIN_RECEIVER, CRYSTAL_BUILTIN_RECEIVER_RIGHT, CRYSTAL_BUILTIN_SYMBOL,
    CRYSTAL_BUILTIN_EXPRESSIONS, CRYSTAL_BUILTIN_EXPRESSION, CRYSTAL_BUILTIN_PAIR
} CrystalBuiltinArguments;
typedef struct {
    const char* name;
    CrystalBuiltinArguments arguments;
} CrystalBuiltinCall;
CrystalBuiltinCall crystal_format_builtin_call(CrystalNodeKind kind, bool nil_check);

typedef struct {
    void (*expression)(void* context, size_t index);
    void (*skip)(void* context, bool newline);
    void (*token)(void* context, CrystalTokenKind token, bool spaces);
    void (*member)(void* context);
} CrystalJoinedExpressionOps;
void crystal_format_joined_expression(CrystalNodeKind kind, bool exclusive,
                                      const CrystalJoinedExpressionOps* ops, void* context);

CrystalKeyword crystal_format_node_keyword(CrystalNodeKind kind);
typedef struct {
    CrystalTokenKind token, assignment;
} CrystalNodeOperator;
CrystalNodeOperator crystal_format_node_operator(CrystalNodeKind kind);

typedef struct {
    CrystalTokenKind (*token)(const void* context);
    void (*skip)(void* context);
    void (*declare)(void* context);
    void (*external_name)(void* context, CrystalTokenKind token);
    void (*name)(void* context);
    void (*type)(void* context, bool bare);
    void (*value)(void* context);
    void (*semicolon)(void* context);
    void (*comment)(void* context);
    void (*write)(void* context, const char* text);
} CrystalParameterOps;
void crystal_format_parameter(bool foreign, bool named, bool external, bool typed, bool default_value,
                              bool* skip_argument, bool* needs_indent, const CrystalParameterOps* ops, void* context);

typedef struct {
    const CrystalTypeTokenOps* tokens;
    void (*argument)(void* context, size_t index);
    bool (*step_pointer)(void* context);
} CrystalTypeSuffixOps;
void crystal_format_type_suffix(CrystalTokenKind suffix, const CrystalTypeSuffixOps* ops,
                                void* context, void* formatter);

void crystal_format_type_global(bool global, const CrystalTypeTokenOps* ops, void* context);
typedef struct {
    const CrystalTypeTokenOps* tokens;
    bool (*arguments)(void* context, bool named);
    void (*line_indent)(void* context);
} CrystalGenericArgsOps;
void crystal_format_generic_args(bool named, int* depth, const CrystalGenericArgsOps* ops,
                                 void* context, void* formatter);

typedef enum {
    CRYSTAL_SKIP_SEMICOLONS, CRYSTAL_SKIP_SEMICOLONS_SPACE, CRYSTAL_SKIP_SEMICOLONS_LAYOUT,
    CRYSTAL_SKIP_AROUND_SEMICOLONS
} CrystalSemicolonMode;
typedef struct {
    CrystalTokenKind (*token)(const void* context);
    void (*advance)(void* context, bool skip_space);
    bool (*space)(void* context);
    void (*layout)(void* context, bool last, bool at_least_one);
    void (*line)(void* context);
} CrystalStatementSpaceOps;
bool crystal_format_skip_semicolons(CrystalSemicolonMode mode, const CrystalStatementSpaceOps* ops, void* context);
void crystal_format_consume_lines(CrystalFormatState* state, bool next_end, const CrystalStatementSpaceOps* ops,
                                  void* context);
bool crystal_format_space_line(CrystalFormatState* state, const CrystalStatementSpaceOps* ops, void* context);

typedef struct {
    const CrystalStatementSpaceOps* statement;
    bool (*token_continuation)(const void* context);
    void (*write)(void* context, const char* text);
    void (*indent)(void* context);
    void (*comment)(void* context, bool indent, bool consume_newline, bool next_end);
} CrystalWhitespaceOps;
bool crystal_format_skip_space(CrystalFormatState* state, bool comma, bool consume_newline,
                               const CrystalWhitespaceOps* ops, void* context);
bool crystal_format_skip_layout(CrystalFormatState* state, bool last, bool at_least_one,
                                const CrystalWhitespaceOps* ops, void* context);

typedef enum {
    CRYSTAL_FINISH_HEREDOCS, CRYSTAL_FINISH_WHENS, CRYSTAL_FINISH_HASHES,
    CRYSTAL_FINISH_ASSIGNMENTS, CRYSTAL_FINISH_COMMENTS, CRYSTAL_FINISH_DOCS
} CrystalFinishPass;
typedef struct {
    bool (*space)(void* context);
    void (*line)(void* context);
    void (*trailing)(void* context);
    void (*split)(void* context);
    void (*pass)(void* context, CrystalFinishPass pass);
    void (*join)(void* context);
    void (*shebang)(void* context);
} CrystalFinishOps;
bool crystal_format_finish(const CrystalFormatState* state, const CrystalFinishOps* ops, void* context);

#ifdef __cplusplus
}
#endif

#endif
