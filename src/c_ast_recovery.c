#include "c_ast_recovery.h"

static CAstLexToken look(CAstPeekToken peek, void *context, size_t ahead) {
    CAstLexToken token;
    peek(context, ahead, &token);
    return token;
}

static bool punct(CAstLexToken token, const char *text) {
    return token.kind == C_AST_PUNCT && sv_eq_cstr(token.text, text);
}

void c_ast_sync_statement(size_t *cursor, CAstPeekToken peek, void *context) {
    int depth = 0;
    for (;;) {
        const CAstLexToken token = look(peek, context, 0);
        if (token.kind == C_AST_END) return;
        if (token.kind == C_AST_PUNCT && token.text.len == 1) {
            switch (token.text.ptr[0]) {
                case '{': case '(': case '[': depth++; break;
                case ')': case ']': depth--; break;
                case '}':
                    if (!depth) return;
                    depth--;
                    break;
                case ';':
                    if (depth <= 0) {
                        ++*cursor;
                        return;
                    }
                    break;
                default: break;
            }
        }
        ++*cursor;
    }
}

void c_ast_skip_balanced(size_t *cursor, CAstPeekToken peek, void *context) {
    const CAstLexToken first = look(peek, context, 0);
    if (first.kind == C_AST_END) return;
    const char *close = sv_eq_cstr(first.text, "(") ? ")" : sv_eq_cstr(first.text, "[") ? "]" :
                        sv_eq_cstr(first.text, "{") ? "}" : NULL;
    if (!close) {
        ++*cursor;
        return;
    }
    int depth = 0;
    for (;;) {
        const CAstLexToken token = look(peek, context, 0);
        if (token.kind == C_AST_END) return;
        ++*cursor;
        if (token.kind != C_AST_PUNCT) continue;
        if (sv_eq(token.text, first.text)) depth++;
        if (sv_eq_cstr(token.text, close) && --depth == 0) return;
    }
}

static bool matches(StrView text, const char *const *words, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (sv_eq_cstr(text, words[i])) return true;
    }
    return false;
}

static unsigned attribute_flags(CAstPeekToken peek, void *context, size_t ahead) {
    static const char *const suppress_unused[] = {
        "unused", "__unused__", "used", "__used__", "cleanup", "__cleanup__",
        "constructor", "__constructor__", "destructor", "__destructor__", "alias", "__alias__",
        "weak", "__weak__", "maybe_unused", "section", "__section__",
    };
    unsigned flags = 0;
    int depth = 0;
    for (;; ahead++) {
        const CAstLexToken token = look(peek, context, ahead);
        if (token.kind == C_AST_END) return flags;
        if (token.kind == C_AST_PUNCT) {
            if (sv_eq_cstr(token.text, "(") || sv_eq_cstr(token.text, "[")) depth++;
            if ((sv_eq_cstr(token.text, ")") || sv_eq_cstr(token.text, "]")) && --depth <= 0) return flags;
            continue;
        }
        if (token.kind != C_AST_IDENT && token.kind != C_AST_KEYWORD) continue;
        if (matches(token.text, suppress_unused, sizeof suppress_unused / sizeof suppress_unused[0])) {
            flags |= C_AST_FLAG_AttrUnused;
        }
        if (sv_eq_cstr(token.text, "fallthrough") || sv_eq_cstr(token.text, "__fallthrough__")) {
            flags |= C_AST_FLAG_AttrFallthrough;
        }
    }
}

unsigned c_ast_skip_attributes(size_t *cursor, CAstPeekToken peek, void *context) {
    static const char *const attribute_keywords[] = {"__attribute__", "__attribute", "__declspec"};
    static const char *const declaration_markers[] = {
        "__extension__", "__forceinline", "__cdecl", "__stdcall", "__fastcall", "__thiscall", "__vectorcall",
    };
    static const char *const asm_keywords[] = {"asm", "__asm", "__asm__"};
    unsigned flags = 0;

    for (;;) {
        const CAstLexToken token = look(peek, context, 0);
        if (token.kind == C_AST_KEYWORD &&
            matches(token.text, attribute_keywords, sizeof attribute_keywords / sizeof attribute_keywords[0])) {
            ++*cursor;
            if (punct(look(peek, context, 0), "(")) {
                flags |= attribute_flags(peek, context, 0);
                c_ast_skip_balanced(cursor, peek, context);
            }
        } else if (token.kind == C_AST_KEYWORD &&
                   matches(token.text, declaration_markers, sizeof declaration_markers / sizeof declaration_markers[0])) {
            ++*cursor;
        } else if (punct(token, "[") && punct(look(peek, context, 1), "[")) {
            flags |= attribute_flags(peek, context, 1);
            c_ast_skip_balanced(cursor, peek, context);
        } else if (token.kind == C_AST_KEYWORD &&
                   matches(token.text, asm_keywords, sizeof asm_keywords / sizeof asm_keywords[0]) &&
                   punct(look(peek, context, 1), "(")) {
            ++*cursor;
            c_ast_skip_balanced(cursor, peek, context);
            flags |= C_AST_FLAG_AttrUnused;
        } else {
            return flags;
        }
    }
}
