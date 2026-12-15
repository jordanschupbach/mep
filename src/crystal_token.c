#include "crystal_token.h"

#include <string.h>

const char *crystal_keyword_name(CrystalKeyword k) {
    switch (k) {
        case CRYSTAL_KW_None: return "";
        case CRYSTAL_KW_ABSTRACT: return "abstract";
        case CRYSTAL_KW_ALIAS: return "alias";
        case CRYSTAL_KW_ALIGNOF: return "alignof";
        case CRYSTAL_KW_ANNOTATION: return "annotation";
        case CRYSTAL_KW_AS: return "as";
        case CRYSTAL_KW_AS_QUESTION: return "as?";
        case CRYSTAL_KW_ASM: return "asm";
        case CRYSTAL_KW_BEGIN: return "begin";
        case CRYSTAL_KW_BREAK: return "break";
        case CRYSTAL_KW_CASE: return "case";
        case CRYSTAL_KW_CLASS: return "class";
        case CRYSTAL_KW_DEF: return "def";
        case CRYSTAL_KW_DO: return "do";
        case CRYSTAL_KW_ELSE: return "else";
        case CRYSTAL_KW_ELSIF: return "elsif";
        case CRYSTAL_KW_END: return "end";
        case CRYSTAL_KW_ENSURE: return "ensure";
        case CRYSTAL_KW_ENUM: return "enum";
        case CRYSTAL_KW_EXTEND: return "extend";
        case CRYSTAL_KW_FALSE: return "false";
        case CRYSTAL_KW_FOR: return "for";
        case CRYSTAL_KW_FUN: return "fun";
        case CRYSTAL_KW_IF: return "if";
        case CRYSTAL_KW_IN: return "in";
        case CRYSTAL_KW_INCLUDE: return "include";
        case CRYSTAL_KW_INSTANCE_ALIGNOF: return "instance_alignof";
        case CRYSTAL_KW_INSTANCE_SIZEOF: return "instance_sizeof";
        case CRYSTAL_KW_IS_A_QUESTION: return "is_a?";
        case CRYSTAL_KW_LIB: return "lib";
        case CRYSTAL_KW_MACRO: return "macro";
        case CRYSTAL_KW_MODULE: return "module";
        case CRYSTAL_KW_NEXT: return "next";
        case CRYSTAL_KW_NIL: return "nil";
        case CRYSTAL_KW_NIL_QUESTION: return "nil?";
        case CRYSTAL_KW_OF: return "of";
        case CRYSTAL_KW_OFFSETOF: return "offsetof";
        case CRYSTAL_KW_OUT: return "out";
        case CRYSTAL_KW_POINTEROF: return "pointerof";
        case CRYSTAL_KW_PRIVATE: return "private";
        case CRYSTAL_KW_PROTECTED: return "protected";
        case CRYSTAL_KW_REQUIRE: return "require";
        case CRYSTAL_KW_RESCUE: return "rescue";
        case CRYSTAL_KW_RESPONDS_TO_QUESTION: return "responds_to?";
        case CRYSTAL_KW_RETURN: return "return";
        case CRYSTAL_KW_SELECT: return "select";
        case CRYSTAL_KW_SELF: return "self";
        case CRYSTAL_KW_SIZEOF: return "sizeof";
        case CRYSTAL_KW_STRUCT: return "struct";
        case CRYSTAL_KW_SUPER: return "super";
        case CRYSTAL_KW_THEN: return "then";
        case CRYSTAL_KW_TRUE: return "true";
        case CRYSTAL_KW_TYPE: return "type";
        case CRYSTAL_KW_TYPEOF: return "typeof";
        case CRYSTAL_KW_UNINITIALIZED: return "uninitialized";
        case CRYSTAL_KW_UNION: return "union";
        case CRYSTAL_KW_UNLESS: return "unless";
        case CRYSTAL_KW_UNTIL: return "until";
        case CRYSTAL_KW_VERBATIM: return "verbatim";
        case CRYSTAL_KW_WHEN: return "when";
        case CRYSTAL_KW_WHILE: return "while";
        case CRYSTAL_KW_WITH: return "with";
        case CRYSTAL_KW_YIELD: return "yield";
    }
    return "";
}

const char *crystal_token_name(CrystalTokenKind t) {
    switch (t) {
        case CRYSTAL_TOK_EOF_: return "EOF";
        case CRYSTAL_TOK_SPACE: return "SPACE";
        case CRYSTAL_TOK_NEWLINE: return "NEWLINE";
        case CRYSTAL_TOK_IDENT: return "IDENT";
        case CRYSTAL_TOK_CONST: return "CONST";
        case CRYSTAL_TOK_INSTANCE_VAR: return "INSTANCE_VAR";
        case CRYSTAL_TOK_CLASS_VAR: return "CLASS_VAR";
        case CRYSTAL_TOK_CHAR: return "CHAR";
        case CRYSTAL_TOK_STRING: return "STRING";
        case CRYSTAL_TOK_SYMBOL: return "SYMBOL";
        case CRYSTAL_TOK_NUMBER: return "NUMBER";
        case CRYSTAL_TOK_UNDERSCORE: return "UNDERSCORE";
        case CRYSTAL_TOK_COMMENT: return "COMMENT";
        case CRYSTAL_TOK_DELIMITER_START: return "DELIMITER_START";
        case CRYSTAL_TOK_DELIMITER_END: return "DELIMITER_END";
        case CRYSTAL_TOK_STRING_ARRAY_START: return "STRING_ARRAY_START";
        case CRYSTAL_TOK_INTERPOLATION_START: return "INTERPOLATION_START";
        case CRYSTAL_TOK_SYMBOL_ARRAY_START: return "SYMBOL_ARRAY_START";
        case CRYSTAL_TOK_STRING_ARRAY_END: return "STRING_ARRAY_END";
        case CRYSTAL_TOK_GLOBAL: return "GLOBAL";
        case CRYSTAL_TOK_GLOBAL_MATCH_DATA_INDEX: return "GLOBAL_MATCH_DATA_INDEX";
        case CRYSTAL_TOK_MAGIC_DIR: return "__DIR__";
        case CRYSTAL_TOK_MAGIC_END_LINE: return "__END_LINE__";
        case CRYSTAL_TOK_MAGIC_FILE: return "__FILE__";
        case CRYSTAL_TOK_MAGIC_LINE: return "__LINE__";
        case CRYSTAL_TOK_MACRO_LITERAL: return "MACRO_LITERAL";
        case CRYSTAL_TOK_MACRO_EXPRESSION_START: return "MACRO_EXPRESSION_START";
        case CRYSTAL_TOK_MACRO_CONTROL_START: return "MACRO_CONTROL_START";
        case CRYSTAL_TOK_MACRO_VAR: return "MACRO_VAR";
        case CRYSTAL_TOK_MACRO_END: return "MACRO_END";
        case CRYSTAL_TOK_OP_BANG: return "!";
        case CRYSTAL_TOK_OP_BANG_EQ: return "!=";
        case CRYSTAL_TOK_OP_BANG_TILDE: return "!~";
        case CRYSTAL_TOK_OP_DOLLAR_QUESTION: return "$?";
        case CRYSTAL_TOK_OP_DOLLAR_TILDE: return "$~";
        case CRYSTAL_TOK_OP_PERCENT: return "%";
        case CRYSTAL_TOK_OP_PERCENT_EQ: return "%=";
        case CRYSTAL_TOK_OP_PERCENT_RCURLY: return "%}";
        case CRYSTAL_TOK_OP_AMP: return "&";
        case CRYSTAL_TOK_OP_AMP_AMP: return "&&";
        case CRYSTAL_TOK_OP_AMP_AMP_EQ: return "&&=";
        case CRYSTAL_TOK_OP_AMP_STAR: return "&*";
        case CRYSTAL_TOK_OP_AMP_STAR_STAR: return "&**";
        case CRYSTAL_TOK_OP_AMP_STAR_EQ: return "&*=";
        case CRYSTAL_TOK_OP_AMP_PLUS: return "&+";
        case CRYSTAL_TOK_OP_AMP_PLUS_EQ: return "&+=";
        case CRYSTAL_TOK_OP_AMP_MINUS: return "&-";
        case CRYSTAL_TOK_OP_AMP_MINUS_EQ: return "&-=";
        case CRYSTAL_TOK_OP_AMP_EQ: return "&=";
        case CRYSTAL_TOK_OP_LPAREN: return "(";
        case CRYSTAL_TOK_OP_RPAREN: return ")";
        case CRYSTAL_TOK_OP_STAR: return "*";
        case CRYSTAL_TOK_OP_STAR_STAR: return "**";
        case CRYSTAL_TOK_OP_STAR_STAR_EQ: return "**=";
        case CRYSTAL_TOK_OP_STAR_EQ: return "*=";
        case CRYSTAL_TOK_OP_PLUS: return "+";
        case CRYSTAL_TOK_OP_PLUS_EQ: return "+=";
        case CRYSTAL_TOK_OP_COMMA: return ",";
        case CRYSTAL_TOK_OP_MINUS: return "-";
        case CRYSTAL_TOK_OP_MINUS_EQ: return "-=";
        case CRYSTAL_TOK_OP_MINUS_GT: return "->";
        case CRYSTAL_TOK_OP_PERIOD: return ".";
        case CRYSTAL_TOK_OP_PERIOD_PERIOD: return "..";
        case CRYSTAL_TOK_OP_PERIOD_PERIOD_PERIOD: return "...";
        case CRYSTAL_TOK_OP_SLASH: return "/";
        case CRYSTAL_TOK_OP_SLASH_SLASH: return "//";
        case CRYSTAL_TOK_OP_SLASH_SLASH_EQ: return "//=";
        case CRYSTAL_TOK_OP_SLASH_EQ: return "/=";
        case CRYSTAL_TOK_OP_COLON: return ":";
        case CRYSTAL_TOK_OP_COLON_COLON: return "::";
        case CRYSTAL_TOK_OP_SEMICOLON: return ";";
        case CRYSTAL_TOK_OP_LT: return "<";
        case CRYSTAL_TOK_OP_LT_LT: return "<<";
        case CRYSTAL_TOK_OP_LT_LT_EQ: return "<<=";
        case CRYSTAL_TOK_OP_LT_EQ: return "<=";
        case CRYSTAL_TOK_OP_LT_EQ_GT: return "<=>";
        case CRYSTAL_TOK_OP_EQ: return "=";
        case CRYSTAL_TOK_OP_EQ_EQ: return "==";
        case CRYSTAL_TOK_OP_EQ_EQ_EQ: return "===";
        case CRYSTAL_TOK_OP_EQ_GT: return "=>";
        case CRYSTAL_TOK_OP_EQ_TILDE: return "=~";
        case CRYSTAL_TOK_OP_GT: return ">";
        case CRYSTAL_TOK_OP_GT_EQ: return ">=";
        case CRYSTAL_TOK_OP_GT_GT: return ">>";
        case CRYSTAL_TOK_OP_GT_GT_EQ: return ">>=";
        case CRYSTAL_TOK_OP_QUESTION: return "?";
        case CRYSTAL_TOK_OP_AT_LSQUARE: return "@[";
        case CRYSTAL_TOK_OP_LSQUARE: return "[";
        case CRYSTAL_TOK_OP_LSQUARE_RSQUARE: return "[]";
        case CRYSTAL_TOK_OP_LSQUARE_RSQUARE_EQ: return "[]=";
        case CRYSTAL_TOK_OP_LSQUARE_RSQUARE_QUESTION: return "[]?";
        case CRYSTAL_TOK_OP_RSQUARE: return "]";
        case CRYSTAL_TOK_OP_CARET: return "^";
        case CRYSTAL_TOK_OP_CARET_EQ: return "^=";
        case CRYSTAL_TOK_OP_GRAVE: return "`";
        case CRYSTAL_TOK_OP_LCURLY: return "{";
        case CRYSTAL_TOK_OP_LCURLY_PERCENT: return "{%";
        case CRYSTAL_TOK_OP_LCURLY_LCURLY: return "{{";
        case CRYSTAL_TOK_OP_BAR: return "|";
        case CRYSTAL_TOK_OP_BAR_EQ: return "|=";
        case CRYSTAL_TOK_OP_BAR_BAR: return "||";
        case CRYSTAL_TOK_OP_BAR_BAR_EQ: return "||=";
        case CRYSTAL_TOK_OP_RCURLY: return "}";
        case CRYSTAL_TOK_OP_TILDE: return "~";
    }
    return "";
}

bool crystal_token_is_operator(CrystalTokenKind t) { return t >= CRYSTAL_TOK_OP_BANG && t <= CRYSTAL_TOK_OP_TILDE; }

bool crystal_token_is_assignment(CrystalTokenKind t) {
    switch (t) {
        case CRYSTAL_TOK_OP_PLUS_EQ: case CRYSTAL_TOK_OP_MINUS_EQ: case CRYSTAL_TOK_OP_STAR_EQ: case CRYSTAL_TOK_OP_SLASH_EQ:
        case CRYSTAL_TOK_OP_SLASH_SLASH_EQ: case CRYSTAL_TOK_OP_PERCENT_EQ: case CRYSTAL_TOK_OP_BAR_EQ: case CRYSTAL_TOK_OP_AMP_EQ:
        case CRYSTAL_TOK_OP_CARET_EQ: case CRYSTAL_TOK_OP_STAR_STAR_EQ: case CRYSTAL_TOK_OP_LT_LT_EQ: case CRYSTAL_TOK_OP_GT_GT_EQ:
        case CRYSTAL_TOK_OP_BAR_BAR_EQ: case CRYSTAL_TOK_OP_AMP_AMP_EQ: case CRYSTAL_TOK_OP_AMP_PLUS_EQ: case CRYSTAL_TOK_OP_AMP_MINUS_EQ:
        case CRYSTAL_TOK_OP_AMP_STAR_EQ:
            return true;
        default:
            return false;
    }
}

bool crystal_token_is_unary(CrystalTokenKind t) {
    return t == CRYSTAL_TOK_OP_BANG || t == CRYSTAL_TOK_OP_PLUS || t == CRYSTAL_TOK_OP_MINUS || t == CRYSTAL_TOK_OP_TILDE ||
           t == CRYSTAL_TOK_OP_AMP_PLUS || t == CRYSTAL_TOK_OP_AMP_MINUS;
}

bool crystal_token_is_magic(CrystalTokenKind t) {
    return t == CRYSTAL_TOK_MAGIC_DIR || t == CRYSTAL_TOK_MAGIC_END_LINE || t == CRYSTAL_TOK_MAGIC_FILE || t == CRYSTAL_TOK_MAGIC_LINE;
}

const char *crystal_number_kind_name(CrystalNumberKind k) {
    switch (k) {
        case CRYSTAL_NUM_I8: return "i8";
        case CRYSTAL_NUM_I16: return "i16";
        case CRYSTAL_NUM_I32: return "i32";
        case CRYSTAL_NUM_I64: return "i64";
        case CRYSTAL_NUM_I128: return "i128";
        case CRYSTAL_NUM_U8: return "u8";
        case CRYSTAL_NUM_U16: return "u16";
        case CRYSTAL_NUM_U32: return "u32";
        case CRYSTAL_NUM_U64: return "u64";
        case CRYSTAL_NUM_U128: return "u128";
        case CRYSTAL_NUM_F32: return "f32";
        case CRYSTAL_NUM_F64: return "f64";
    }
    return "";
}

CrystalKeyword crystal_keyword_lookup(const char* text, size_t length) {
    static const struct {
        const char* spelling;
        CrystalKeyword kind;
    } keywords[] = {
        { "abstract", CRYSTAL_KW_ABSTRACT },
        { "alias", CRYSTAL_KW_ALIAS },
        { "alignof", CRYSTAL_KW_ALIGNOF },
        { "annotation", CRYSTAL_KW_ANNOTATION },
        { "as", CRYSTAL_KW_AS },
        { "asm", CRYSTAL_KW_ASM },
        { "begin", CRYSTAL_KW_BEGIN },
        { "break", CRYSTAL_KW_BREAK },
        { "case", CRYSTAL_KW_CASE },
        { "class", CRYSTAL_KW_CLASS },
        { "def", CRYSTAL_KW_DEF },
        { "do", CRYSTAL_KW_DO },
        { "else", CRYSTAL_KW_ELSE },
        { "elsif", CRYSTAL_KW_ELSIF },
        { "end", CRYSTAL_KW_END },
        { "ensure", CRYSTAL_KW_ENSURE },
        { "enum", CRYSTAL_KW_ENUM },
        { "extend", CRYSTAL_KW_EXTEND },
        { "false", CRYSTAL_KW_FALSE },
        { "for", CRYSTAL_KW_FOR },
        { "fun", CRYSTAL_KW_FUN },
        { "if", CRYSTAL_KW_IF },
        { "in", CRYSTAL_KW_IN },
        { "include", CRYSTAL_KW_INCLUDE },
        { "instance_alignof", CRYSTAL_KW_INSTANCE_ALIGNOF },
        { "instance_sizeof", CRYSTAL_KW_INSTANCE_SIZEOF },
        { "lib", CRYSTAL_KW_LIB },
        { "macro", CRYSTAL_KW_MACRO },
        { "module", CRYSTAL_KW_MODULE },
        { "next", CRYSTAL_KW_NEXT },
        { "nil", CRYSTAL_KW_NIL },
        { "of", CRYSTAL_KW_OF },
        { "offsetof", CRYSTAL_KW_OFFSETOF },
        { "out", CRYSTAL_KW_OUT },
        { "pointerof", CRYSTAL_KW_POINTEROF },
        { "private", CRYSTAL_KW_PRIVATE },
        { "protected", CRYSTAL_KW_PROTECTED },
        { "require", CRYSTAL_KW_REQUIRE },
        { "rescue", CRYSTAL_KW_RESCUE },
        { "return", CRYSTAL_KW_RETURN },
        { "select", CRYSTAL_KW_SELECT },
        { "self", CRYSTAL_KW_SELF },
        { "sizeof", CRYSTAL_KW_SIZEOF },
        { "struct", CRYSTAL_KW_STRUCT },
        { "super", CRYSTAL_KW_SUPER },
        { "then", CRYSTAL_KW_THEN },
        { "true", CRYSTAL_KW_TRUE },
        { "type", CRYSTAL_KW_TYPE },
        { "typeof", CRYSTAL_KW_TYPEOF },
        { "uninitialized", CRYSTAL_KW_UNINITIALIZED },
        { "union", CRYSTAL_KW_UNION },
        { "unless", CRYSTAL_KW_UNLESS },
        { "until", CRYSTAL_KW_UNTIL },
        { "verbatim", CRYSTAL_KW_VERBATIM },
        { "when", CRYSTAL_KW_WHEN },
        { "while", CRYSTAL_KW_WHILE },
        { "with", CRYSTAL_KW_WITH },
        { "yield", CRYSTAL_KW_YIELD },
    };
    size_t low = 0, high = sizeof(keywords) / sizeof(keywords[0]);
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        const char* spelling = keywords[middle].spelling;
        size_t count = strlen(spelling);
        size_t common = length < count ? length : count;
        int order = common ? memcmp(text, spelling, common) : 0;
        if (order == 0) {
            if (length == count) return keywords[middle].kind;
            order = length < count ? -1 : 1;
        }
        if (order < 0) high = middle;
        else low = middle + 1;
    }
    return CRYSTAL_KW_None;
}
