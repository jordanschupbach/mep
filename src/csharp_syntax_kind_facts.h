#ifndef MEP_CSHARP_SYNTAX_KIND_FACTS_H
#define MEP_CSHARP_SYNTAX_KIND_FACTS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <uchar.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint16_t CsSyntaxKind;
enum {
#define CS_KIND(name, value) CS_SYNTAX_KIND_##name = value,
#include "csharp_syntax_kinds.inc"
#undef CS_KIND
};

bool cs_fact_is_keyword_kind(CsSyntaxKind kind);
bool cs_fact_is_reserved_keyword(CsSyntaxKind kind);
bool cs_fact_is_attribute_target_specifier(CsSyntaxKind kind);
bool cs_fact_is_accessibility_modifier(CsSyntaxKind kind);
bool cs_fact_is_preprocessor_keyword(CsSyntaxKind kind);
bool cs_fact_is_preprocessor_contextual_keyword(CsSyntaxKind kind);
bool cs_fact_is_punctuation(CsSyntaxKind kind);
bool cs_fact_is_language_punctuation(CsSyntaxKind kind);
bool cs_fact_is_preprocessor_punctuation(CsSyntaxKind kind);
bool cs_fact_is_debugger_special_punctuation(CsSyntaxKind kind);
bool cs_fact_is_punctuation_or_keyword(CsSyntaxKind kind);
bool cs_fact_is_literal(CsSyntaxKind kind);
bool cs_fact_is_any_token(CsSyntaxKind kind);
bool cs_fact_is_trivia(CsSyntaxKind kind);
bool cs_fact_is_preprocessor_directive(CsSyntaxKind kind);
bool cs_fact_is_name(CsSyntaxKind kind);
bool cs_fact_is_predefined_type(CsSyntaxKind kind);
bool cs_fact_is_type_syntax(CsSyntaxKind kind);
bool cs_fact_is_global_member_declaration(CsSyntaxKind kind);
bool cs_fact_is_type_declaration(CsSyntaxKind kind);
bool cs_fact_is_namespace_member_declaration(CsSyntaxKind kind);
bool cs_fact_is_any_unary_expression(CsSyntaxKind token);
bool cs_fact_is_prefix_unary_expression(CsSyntaxKind token);
bool cs_fact_is_prefix_unary_expression_operator_token(CsSyntaxKind token);
CsSyntaxKind cs_fact_get_prefix_unary_expression(CsSyntaxKind token);
bool cs_fact_is_postfix_unary_expression(CsSyntaxKind token);
bool cs_fact_is_postfix_unary_expression_token(CsSyntaxKind token);
CsSyntaxKind cs_fact_get_postfix_unary_expression(CsSyntaxKind token);
bool cs_fact_is_increment_or_decrement_operator(CsSyntaxKind token);
bool cs_fact_is_unary_operator_declaration_token(CsSyntaxKind token);
bool cs_fact_is_any_overloadable_operator(CsSyntaxKind kind);
bool cs_fact_is_overloadable_binary_operator(CsSyntaxKind kind);
bool cs_fact_is_overloadable_unary_operator(CsSyntaxKind kind);
bool cs_fact_is_overloadable_compound_assignment_operator(CsSyntaxKind kind);
bool cs_fact_is_primary_function(CsSyntaxKind keyword);
CsSyntaxKind cs_fact_get_primary_function(CsSyntaxKind keyword);
bool cs_fact_is_literal_expression(CsSyntaxKind token);
CsSyntaxKind cs_fact_get_literal_expression(CsSyntaxKind token);
bool cs_fact_is_instance_expression(CsSyntaxKind token);
CsSyntaxKind cs_fact_get_instance_expression(CsSyntaxKind token);
bool cs_fact_is_binary_expression(CsSyntaxKind token);
bool cs_fact_is_binary_expression_operator_token(CsSyntaxKind token);
CsSyntaxKind cs_fact_get_binary_expression(CsSyntaxKind token);
bool cs_fact_is_assignment_expression(CsSyntaxKind kind);
bool cs_fact_is_assignment_expression_operator_token(CsSyntaxKind token);
CsSyntaxKind cs_fact_get_assignment_expression(CsSyntaxKind token);
CsSyntaxKind cs_fact_get_check_statement(CsSyntaxKind keyword);
CsSyntaxKind cs_fact_get_accessor_declaration_kind(CsSyntaxKind keyword);
bool cs_fact_is_accessor_declaration(CsSyntaxKind kind);
bool cs_fact_is_accessor_declaration_keyword(CsSyntaxKind keyword);
CsSyntaxKind cs_fact_get_switch_label_kind(CsSyntaxKind keyword);
CsSyntaxKind cs_fact_get_base_type_declaration_kind(CsSyntaxKind kind);
CsSyntaxKind cs_fact_get_type_declaration_kind(CsSyntaxKind kind);
bool cs_fact_is_contextual_keyword(CsSyntaxKind kind);
bool cs_fact_is_query_contextual_keyword(CsSyntaxKind kind);
bool cs_fact_is_type_parameter_variance_keyword(CsSyntaxKind kind);
bool cs_fact_is_documentation_comment_trivia(CsSyntaxKind kind);

CsSyntaxKind cs_fact_keyword(const char16_t* text, size_t length);
CsSyntaxKind cs_fact_preprocessor_keyword(const char16_t* text, size_t length);
CsSyntaxKind cs_fact_contextual_keyword(const char16_t* text, size_t length);

typedef struct {
    const char16_t* data;
    size_t length;
} CsFactText;
CsFactText cs_fact_kind_text(CsSyntaxKind kind);

bool cs_fact_is_hex_digit(char16_t c);
bool cs_fact_is_binary_digit(char16_t c);
bool cs_fact_is_dec_digit(char16_t c);
int cs_fact_hex_value(char16_t c);
int cs_fact_binary_value(char16_t c);
int cs_fact_dec_value(char16_t c);
bool cs_fact_is_whitespace(char16_t ch);
bool cs_fact_is_new_line(char16_t ch);
bool cs_fact_is_new_line_pair(char16_t ch1, char16_t ch2);
bool cs_fact_is_identifier_start_character(char16_t ch);
bool cs_fact_is_identifier_part_character(char16_t ch);
bool cs_fact_is_valid_identifier(const char16_t* name, size_t length);
bool cs_fact_contains_dropped_identifier_characters(const char16_t* name, size_t length);
bool cs_fact_is_non_ascii_quotation_mark(char16_t ch);
bool cs_fact_is_letter_char(int cat);
bool cs_fact_is_combining_char(int cat);
bool cs_fact_is_decimal_digit_char(int cat);
bool cs_fact_is_connecting_char(int cat);
bool cs_fact_is_formatting_char(char16_t ch);
bool cs_fact_is_formatting_char_category(int cat);
int cs_fact_unicode_category(char16_t ch);

typedef void (*CsFactKindSink)(void* context, CsSyntaxKind kind);
void cs_fact_get_reserved_keyword_kinds(CsFactKindSink emit, void* context);
void cs_fact_get_keyword_kinds(CsFactKindSink emit, void* context);
void cs_fact_get_preprocessor_keyword_kinds(CsFactKindSink emit, void* context);
void cs_fact_get_punctuation_kinds(CsFactKindSink emit, void* context);
void cs_fact_get_contextual_keyword_kinds(CsFactKindSink emit, void* context);

bool cs_fact_is_identifier_var(CsSyntaxKind contextual_kind);
bool cs_fact_is_identifier_var_or_predefined_type(CsSyntaxKind contextual_kind, CsSyntaxKind kind);

#ifdef __cplusplus
}
#endif

#endif
