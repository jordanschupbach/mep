#include "regex_translate.h"

#include "regex_input.h"

typedef struct Flags {
    bool case_insensitive, dot_matches_new_line, swap_greed, unicode, crlf;
} Flags;

static const char unsupported_bytes[] = "(?-u) is not supported";

static void set_flags(Flags *flags, const TsRegexFlags *items) {
    bool enable = true;
    for (size_t i = 0; i < items->len; ++i) {
        switch (items->items[i]) {
            case TS_FLAG_NEGATION: enable = false; break;
            case TS_FLAG_CASE_INSENSITIVE: flags->case_insensitive = enable; break;
            case TS_FLAG_DOT_MATCHES_NEW_LINE: flags->dot_matches_new_line = enable; break;
            case TS_FLAG_SWAP_GREED: flags->swap_greed = enable; break;
            case TS_FLAG_UNICODE: flags->unicode = enable; break;
            case TS_FLAG_CRLF: flags->crlf = enable; break;
            case TS_FLAG_MULTI_LINE:
            case TS_FLAG_IGNORE_WHITESPACE:
                break;
        }
    }
}

static void fold_and_negate(TsRegexClass *cls, const Flags *flags, bool negated) {
    if (flags->case_insensitive) ts_regex_unicode_fold(cls);
    if (negated) ts_regex_class_negate(cls);
}

static const char *perl_class(TsRegexClass *cls, const Flags *flags, TsRegexPerlClass kind, bool negated) {
    if (!flags->unicode) return unsupported_bytes;
    ts_regex_unicode_perl(cls, kind);
    if (negated) ts_regex_class_negate(cls);
    return NULL;
}

static const char *unicode_class(TsRegexClass *cls, const Flags *flags, const TsRegexQuery *query) {
    if (!flags->unicode) return "Unicode not allowed here";
    const char *error = ts_regex_unicode_query(cls, str_cstr(&query->name), query->name.len,
                                               query->has_value ? str_cstr(&query->value) : NULL, query->value.len);
    // The != operator does not contribute to the negation applied by translate.rs.
    if (!error) fold_and_negate(cls, flags, query->negated);
    return error;
}

static const char *eval_set(TsRegexClass *cls, const Flags *flags, const TsRegexClassSet *set);
static const char *eval_item(TsRegexClass *cls, const Flags *flags, const TsRegexClassItem *item);

static const char *eval_union(TsRegexClass *cls, const Flags *flags, const TsRegexClassItems *items) {
    for (size_t i = 0; i < items->len; ++i) {
        TsRegexClass part = ARRAY_INIT;
        const char *error = eval_item(&part, flags, &items->items[i]);
        if (!error) ts_regex_class_union(cls, &part);
        ts_regex_class_free(&part);
        if (error) return error;
    }
    return NULL;
}

static const char *eval_item(TsRegexClass *cls, const Flags *flags, const TsRegexClassItem *item) {
    switch (item->kind) {
        case TS_ITEM_EMPTY:
            return NULL;
        case TS_ITEM_LITERAL:
            ts_regex_class_append(cls, item->c, item->c);
            return NULL;
        case TS_ITEM_RANGE:
            if (item->c <= item->end) ts_regex_class_append(cls, item->c, item->end);
            else ts_regex_class_append(cls, item->end, item->c);
            return NULL;
        case TS_ITEM_ASCII:
            ts_regex_class_load_ascii(cls, item->ascii);
            fold_and_negate(cls, flags, item->negated);
            return NULL;
        case TS_ITEM_UNICODE:
            return unicode_class(cls, flags, &item->unicode);
        case TS_ITEM_PERL:
            return perl_class(cls, flags, item->perl, item->negated);
        case TS_ITEM_BRACKETED: {
            const char *error = eval_set(cls, flags, item->bracketed);
            if (!error) fold_and_negate(cls, flags, item->negated);
            return error;
        }
        case TS_ITEM_UNION:
            return eval_union(cls, flags, &item->items);
    }
    return NULL;
}

static const char *eval_set(TsRegexClass *cls, const Flags *flags, const TsRegexClassSet *set) {
    if (!set->binary) return eval_item(cls, flags, &set->item);
    const char *error = eval_set(cls, flags, set->lhs);
    if (error) return error;
    TsRegexClass rhs = ARRAY_INIT;
    error = eval_set(&rhs, flags, set->rhs);
    if (!error) {
        if (flags->case_insensitive) {
            ts_regex_unicode_fold(&rhs);
            ts_regex_unicode_fold(cls);
        }
        switch (set->op) {
            case TS_CLASS_INTERSECTION: ts_regex_class_intersect(cls, &rhs); break;
            case TS_CLASS_DIFFERENCE: ts_regex_class_difference(cls, &rhs); break;
            case TS_CLASS_SYMMETRIC_DIFFERENCE: ts_regex_class_symmetric_difference(cls, &rhs); break;
        }
    }
    ts_regex_class_free(&rhs);
    return error;
}

static TsRegexHir literal(uint32_t c, const Flags *flags) {
    if (flags->case_insensitive && ts_regex_unicode_has_fold(c)) {
        TsRegexClass cls = ARRAY_INIT;
        ts_regex_class_append(&cls, c, c);
        ts_regex_unicode_fold(&cls);
        return ts_regex_hir_class(cls);
    }
    char bytes[4];
    const size_t len = ts_regex_utf8_encode(c, bytes);
    return ts_regex_hir_literal(sv_make(bytes, len));
}

static TsRegexHir dot(const Flags *flags) {
    TsRegexClass cls = ARRAY_INIT;
    if (flags->dot_matches_new_line) {
        ts_regex_class_append(&cls, 0, 0x10FFFF);
    } else if (flags->crlf) {
        ts_regex_class_append(&cls, 0, 0x09);
        ts_regex_class_append(&cls, 0x0B, 0x0C);
        ts_regex_class_append(&cls, 0x0E, 0x10FFFF);
    } else {
        ts_regex_class_append(&cls, '\n', '\n');
        ts_regex_class_negate(&cls);
    }
    return ts_regex_hir_class(cls);
}

static const char *translate(const TsRegexAst *ast, Flags *flags, TsRegexHir *out);

static const char *translate_children(const TsRegexAst *ast, Flags *flags, TsRegexHir *out) {
    const bool concat = ast->kind == TS_AST_CONCAT;
    TsRegexHirs children = ARRAY_INIT;
    for (size_t i = 0; i < ast->asts.len; ++i) {
        TsRegexHir child = {0};
        const char *error = translate(&ast->asts.items[i], flags, &child);
        if (error) {
            ts_regex_hirs_free(&children);
            return error;
        }
        if (concat && child.kind == TS_HIR_EMPTY) ts_regex_hir_free(&child);
        else ts_regex_hirs_push(&children, child);
    }
    *out = concat ? ts_regex_hir_concat(children) : ts_regex_hir_alternation(children);
    return NULL;
}

static const char *translate_class(const TsRegexAst *ast, const Flags *flags, TsRegexHir *out) {
    TsRegexClass cls = ARRAY_INIT;
    const char *error;
    if (ast->kind == TS_AST_CLASS_PERL) {
        error = perl_class(&cls, flags, ast->perl, ast->negated);
    } else if (ast->kind == TS_AST_CLASS_UNICODE) {
        error = unicode_class(&cls, flags, &ast->unicode);
    } else {
        error = eval_set(&cls, flags, ast->set);
        if (!error) fold_and_negate(&cls, flags, ast->negated);
    }
    if (error) ts_regex_class_free(&cls);
    else *out = ts_regex_hir_class(cls);
    return error;
}

static const char *translate(const TsRegexAst *ast, Flags *flags, TsRegexHir *out) {
    switch (ast->kind) {
        case TS_AST_FLAGS:
            set_flags(flags, &ast->flags);
            *out = ts_regex_hir_empty();
            return NULL;
        case TS_AST_EMPTY:
            *out = ts_regex_hir_empty();
            return NULL;
        case TS_AST_LITERAL:
            if (!flags->unicode) return unsupported_bytes;
            *out = literal(ast->c, flags);
            return NULL;
        case TS_AST_DOT:
            if (!flags->unicode) return unsupported_bytes;
            *out = dot(flags);
            return NULL;
        case TS_AST_ASSERTION:
            *out = ts_regex_hir_look();
            return NULL;
        case TS_AST_CLASS_PERL:
        case TS_AST_CLASS_UNICODE:
        case TS_AST_CLASS_BRACKETED:
            return translate_class(ast, flags, out);
        case TS_AST_REPETITION: {
            TsRegexHir sub = {0};
            const char *error = translate(&ast->asts.items[0], flags, &sub);
            if (!error) *out = ts_regex_hir_repetition(ast->min, ast->has_max, ast->max, flags->swap_greed != ast->greedy, sub);
            return error;
        }
        case TS_AST_GROUP: {
            Flags group = *flags;
            const bool non_capturing = ast->group_kind == TS_GROUP_NON_CAPTURING;
            if (non_capturing) set_flags(&group, &ast->flags);
            TsRegexHir sub = {0};
            const char *error = translate(&ast->asts.items[0], &group, &sub);
            if (error) return error;
            const StrView name = ast->group_kind == TS_GROUP_CAPTURE_NAME ? str_view(&ast->capture_name) : (StrView){0};
            *out = non_capturing ? sub : ts_regex_hir_capture(ast->capture_index, name, sub);
            return NULL;
        }
        case TS_AST_CONCAT:
        case TS_AST_ALTERNATION:
            return translate_children(ast, flags, out);
    }
    *out = ts_regex_hir_empty();
    return NULL;
}

const char *ts_regex_translate(const TsRegexAst *ast, bool case_insensitive, TsRegexHir *out) {
    Flags flags = {.case_insensitive = case_insensitive, .unicode = true};
    TsRegexHir result = {0};
    const char *error = translate(ast, &flags, &result);
    if (!error) {
        ts_regex_hir_free(out);
        *out = result;
    }
    return error;
}
