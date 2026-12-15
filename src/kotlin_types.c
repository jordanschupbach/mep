#include "kotlin_types.h"

static const char *const names[KT_TYPE_COUNT] = {
    "<none>",
#define KT_X_TOKEN(e, s, k) s,
    KT_TOKEN_TYPES(KT_X_TOKEN)
#undef KT_X_TOKEN
#define KT_X_ELEMENT(e, s) s,
    KT_ELEMENT_TYPES(KT_X_ELEMENT)
#undef KT_X_ELEMENT
};

static const unsigned char kinds[KT_TYPE_COUNT] = {
    0,
#define KT_X_TOKEN(e, s, k) k,
    KT_TOKEN_TYPES(KT_X_TOKEN)
#undef KT_X_TOKEN
};

const char *kt_type_name(KtTypeId t) { return t < KT_TYPE_COUNT ? names[t] : "<bad>"; }

bool kt_type_is_comment(KtTypeId t) {
    return t == KT_TYPE_EOL_COMMENT || t == KT_TYPE_BLOCK_COMMENT || t == KT_TYPE_DOC_COMMENT ||
           t == KT_TYPE_SHEBANG_COMMENT;
}

bool kt_type_is_trivia(KtTypeId t) { return t == KT_TYPE_WHITE_SPACE || kt_type_is_comment(t); }

bool kt_type_is_keyword(KtTypeId t) { return kt_type_is_token(t) && (kinds[t] == 1 || kinds[t] == 2); }

bool kt_type_is_soft_keyword(KtTypeId t) { return kt_type_is_token(t) && kinds[t] == 2; }

bool kt_type_is_modifier(KtTypeId t) {
    switch (t) {
    case KT_TYPE_PUBLIC_KEYWORD: case KT_TYPE_PROTECTED_KEYWORD: case KT_TYPE_PRIVATE_KEYWORD:
    case KT_TYPE_INTERNAL_KEYWORD: case KT_TYPE_EXPECT_KEYWORD: case KT_TYPE_ACTUAL_KEYWORD:
    case KT_TYPE_FINAL_KEYWORD: case KT_TYPE_OPEN_KEYWORD: case KT_TYPE_ABSTRACT_KEYWORD:
    case KT_TYPE_SEALED_KEYWORD: case KT_TYPE_CONST_KEYWORD: case KT_TYPE_EXTERNAL_KEYWORD:
    case KT_TYPE_OVERRIDE_KEYWORD: case KT_TYPE_LATEINIT_KEYWORD: case KT_TYPE_TAILREC_KEYWORD:
    case KT_TYPE_VARARG_KEYWORD: case KT_TYPE_SUSPEND_KEYWORD: case KT_TYPE_INNER_KEYWORD:
    case KT_TYPE_ENUM_KEYWORD: case KT_TYPE_ANNOTATION_KEYWORD: case KT_TYPE_FUN_KEYWORD:
    case KT_TYPE_COMPANION_KEYWORD: case KT_TYPE_INLINE_KEYWORD: case KT_TYPE_VALUE_KEYWORD:
    case KT_TYPE_INFIX_KEYWORD: case KT_TYPE_OPERATOR_KEYWORD: case KT_TYPE_DATA_KEYWORD:
    case KT_TYPE_OUT_KEYWORD: case KT_TYPE_IN_KEYWORD: case KT_TYPE_REIFIED_KEYWORD:
    case KT_TYPE_NOINLINE_KEYWORD: case KT_TYPE_CROSSINLINE_KEYWORD:
        return true;
    default:
        return false;
    }
}

bool kt_type_is_token(KtTypeId t) { return t > KT_TYPE_NONE && t < KT_TYPE_KT_FILE; }
