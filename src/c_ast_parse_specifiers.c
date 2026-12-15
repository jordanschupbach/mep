#include "c_ast_parse_specifiers.h"

#include "c_ast_parse_tag.h"
#include "c_ast_parse_declarator.h"

static CAstLexToken look(const CAstParserCursor *cursor, size_t ahead) {
    CAstLexToken token;
    c_ast_cursor_peek((void *)cursor, ahead, &token);
    return token;
}

static bool punct(CAstLexToken token, const char *text) {
    return token.kind == C_AST_PUNCT && sv_eq_cstr(token.text, text);
}

static bool qualifier(CAstLexToken token) {
    return token.kind == C_AST_KEYWORD && c_ast_qualifier(token.text);
}

static bool type_keyword(CAstLexToken token) {
    return token.kind == C_AST_KEYWORD && c_ast_type_keyword(token.text);
}

bool c_ast_macro_type_ends_at(const CAstParserCursor *cursor, size_t ahead) {
    int depth = 0;
    bool plain_identifier_list = true;
    for (;; ahead++) {
        const CAstLexToken token = look(cursor, ahead);
        if (token.kind == C_AST_END) return false;
        if (token.kind != C_AST_PUNCT) {
            if (depth == 1 && token.kind != C_AST_IDENT) plain_identifier_list = false;
            continue;
        }
        if (punct(token, "(")) {
            if (++depth > 1) plain_identifier_list = false;
            continue;
        }
        if (depth == 1 && !punct(token, ")") && !punct(token, ",")) plain_identifier_list = false;
        if (punct(token, ")") && --depth == 0) {
            const CAstLexToken after = look(cursor, ahead + 1);
            if (after.kind == C_AST_IDENT) return true;
            if (after.kind == C_AST_KEYWORD) {
                // A K&R identifier list followed by a type is not a macro type.
                return !plain_identifier_list && (type_keyword(after) || qualifier(after));
            }
            return punct(after, "*");
        }
    }
}

static unsigned flags_for(StrView word) {
    static const struct { const char *word; unsigned flag; } entries[] = {
        {"typedef", C_AST_FLAG_Typedef}, {"static", C_AST_FLAG_Static}, {"extern", C_AST_FLAG_Extern},
        {"register", C_AST_FLAG_Register}, {"inline", C_AST_FLAG_Inline}, {"__inline", C_AST_FLAG_Inline},
        {"__inline__", C_AST_FLAG_Inline}, {"_Noreturn", C_AST_FLAG_Noreturn},
        {"_Thread_local", C_AST_FLAG_ThreadLocal}, {"__thread", C_AST_FLAG_ThreadLocal},
        {"const", C_AST_FLAG_Const}, {"__const", C_AST_FLAG_Const}, {"__const__", C_AST_FLAG_Const},
        {"volatile", C_AST_FLAG_Volatile}, {"__volatile", C_AST_FLAG_Volatile}, {"__volatile__", C_AST_FLAG_Volatile},
    };
    for (size_t i = 0; i < sizeof entries / sizeof entries[0]; i++) {
        if (sv_eq_cstr(word, entries[i].word)) return entries[i].flag;
    }
    return 0;
}

static void add_word(Str *text, StrView word) {
    if (text->len) str_push(text, ' ');
    str_append(text, word);
}

static void skip_group(CAstParserCursor *cursor) {
    c_ast_skip_balanced(&cursor->position, c_ast_cursor_peek, cursor);
}

static bool typeof_word(StrView word) {
    return sv_eq_cstr(word, "typeof") || sv_eq_cstr(word, "__typeof") ||
           sv_eq_cstr(word, "__typeof__") || sv_eq_cstr(word, "__typeof_unqual");
}

static void read_tag(CAstExpressionParser *parser, CAstDeclSpec *out, bool enumeration) {
    CNode *tag = enumeration ? c_ast_parse_enum(parser) : c_ast_parse_record(parser);
    str_set(&out->type.base, enumeration ? SV_LIT("enum") : str_view(&tag->str_value));
    if (tag->name.len) add_word(&out->type.base, str_view(&tag->name));
    out->type.fields.is_struct = true;
    add_word(&out->type.spelling, str_view(&out->type.base));
    if (enumeration || tag->body.len || !tag->name.len) {
        c_ast_node_free(out->tag);
        out->tag = tag;
    } else {
        c_ast_node_free(tag);
    }
}

void c_ast_parse_specifiers(CAstExpressionParser *parser, CAstDeclSpec *out) {
    CAstParserCursor *cursor = parser->cursor;
    *out = (CAstDeclSpec){.empty = true, .start = look(cursor, 0).span.start};
    bool saw_type = false;
    for (;;) {
        const unsigned flags = c_ast_skip_attributes(&cursor->position, c_ast_cursor_peek, cursor);
        if (flags) {
            out->flags |= flags;
            out->empty = false;
            continue;
        }
        const CAstLexToken token = look(cursor, 0);
        const StrView word = token.text;
        if (token.kind == C_AST_KEYWORD) {
            out->flags |= flags_for(word);
            if (sv_eq_cstr(word, "_Alignas")) {
                cursor->position++;
                if (punct(look(cursor, 0), "(")) skip_group(cursor);
            } else if (sv_eq_cstr(word, "struct") || sv_eq_cstr(word, "union") || sv_eq_cstr(word, "enum")) {
                if (saw_type) break;
                read_tag(parser, out, sv_eq_cstr(word, "enum"));
                saw_type = true;
            } else if (typeof_word(word)) {
                if (saw_type) break;
                cursor->position++;
                if (punct(look(cursor, 0), "(")) skip_group(cursor);
                add_word(&out->type.spelling, SV_LIT("typeof"));
                saw_type = true;
            } else if (sv_eq_cstr(word, "_Atomic") && punct(look(cursor, 1), "(")) {
                cursor->position++;
                skip_group(cursor);
                add_word(&out->type.spelling, SV_LIT("_Atomic"));
                saw_type = true;
            } else if (type_keyword(token) || qualifier(token)) {
                if (type_keyword(token)) {
                    add_word(&out->type.base, word);
                    saw_type = true;
                }
                add_word(&out->type.spelling, word);
                cursor->position++;
            } else {
                break;
            }
        } else if (token.kind == C_AST_IDENT) {
            const CAstLexToken next = look(cursor, 1);
            if (!saw_type && punct(next, "(") && c_ast_macro_type_ends_at(cursor, 1)) {
                str_set(&out->type.base, word);
                add_word(&out->type.spelling, word);
                cursor->position++;
                skip_group(cursor);
            } else {
                const bool extends = next.kind == C_AST_IDENT || punct(next, "*") ||
                                     (qualifier(next) && !type_keyword(next));
                if (!extends && (saw_type || (!c_ast_typedefs_has(parser->typedefs, word) &&
                                              !type_keyword(next) && !qualifier(next)))) break;
                add_word(&out->type.base, word);
                add_word(&out->type.spelling, word);
                cursor->position++;
            }
            saw_type = true;
        } else {
            break;
        }
        out->empty = false;
    }
    out->saw_type = saw_type;
    out->type.fields.is_const = (out->flags & C_AST_FLAG_Const) != 0;
    out->type.fields.is_volatile = (out->flags & C_AST_FLAG_Volatile) != 0;
    c_ast_cursor_previous_end(cursor, &out->end);
}

static bool starts_type_name(CAstExpressionParser *parser) {
    const CAstLexToken first = look(parser->cursor, 1);
    if (first.kind == C_AST_KEYWORD) return type_keyword(first) || qualifier(first);
    if (first.kind != C_AST_IDENT || !c_ast_typedefs_has(parser->typedefs, first.text)) return false;
    const CAstLexToken next = look(parser->cursor, 2);
    return punct(next, ")") || punct(next, "*") || punct(next, "[") || punct(next, "(") || qualifier(next);
}

bool c_ast_looks_like_type(CAstExpressionParser *parser) {
    if (starts_type_name(parser)) return true;
    // A header may have declared the name in a cast. Require the
    // surrounding tokens to distinguish it from a parenthesized expression.
    const CAstParserCursor *cursor = parser->cursor;
    if (look(cursor, 1).kind != C_AST_IDENT) return false;
    size_t ahead = 2;
    while (qualifier(look(cursor, ahead))) ahead++;
    bool pointers = false;
    while (punct(look(cursor, ahead), "*")) {
        pointers = true;
        ahead++;
        while (qualifier(look(cursor, ahead))) ahead++;
    }
    bool brackets = false;
    while (punct(look(cursor, ahead), "[")) {
        brackets = true;
        size_t depth = 0;
        do {
            const CAstLexToken token = look(cursor, ahead++);
            if (token.kind == C_AST_END) return false;
            if (punct(token, "[")) depth++;
            if (punct(token, "]")) depth--;
        } while (depth);
    }
    if (!punct(look(cursor, ahead), ")")) return false;
    if (pointers) return true;
    const CAstLexToken next = look(cursor, ahead + 1);
    if (brackets) return punct(next, "{");
    if (next.kind == C_AST_NUMBER || next.kind == C_AST_STRING || next.kind == C_AST_CHAR ||
        next.kind == C_AST_IDENT) return true;
    return punct(next, "(") || punct(next, "{") || punct(next, "~") || punct(next, "!");
}

CNode *c_ast_parse_type_name(CAstExpressionParser *parser) {
    const CPos start = look(parser->cursor, 0).span.start;
    CNode *node = c_ast_parser_make(C_AST_NODE_TypeName, &start);
    CAstDeclSpec spec;
    c_ast_parse_specifiers(parser, &spec);
    if (spec.tag) array_push(&node->kids, spec.tag);
    CAstDeclarator info;
    c_ast_parse_declarator(parser, &spec.type, true, &info);
    str_set(&node->name, str_view(&info.type.spelling));
    node->type = info.type;
    info.type = (CType){0};
    c_ast_declarator_clear(&info);
    c_ast_type_clear(&spec.type);
    c_ast_cursor_previous_end(parser->cursor, &node->end);
    return node;
}

static bool extends_type_words(CAstLexToken token) {
    return token.kind == C_AST_IDENT || punct(token, "*") || type_keyword(token) || qualifier(token);
}

bool c_ast_looks_like_declaration(const CAstParserCursor *cursor, const CAstTypedefs *typedefs) {
    const CAstLexToken first = look(cursor, 0);
    if (type_keyword(first) || qualifier(first) ||
        (first.kind == C_AST_KEYWORD && sv_eq_cstr(first.text, "_Static_assert"))) return true;
    const CAstLexToken next = look(cursor, 1);
    if (punct(first, "[") && punct(next, "[")) return true;
    if (first.kind != C_AST_IDENT) return false;
    if (punct(next, "(") && c_ast_macro_type_ends_at(cursor, 1)) return true;
    if (c_ast_typedefs_has(typedefs, first.text)) {
        // A local variable can shadow a known typedef.
        return !punct(next, ";") && !punct(next, "(") && !punct(next, "=") && !punct(next, ".") &&
               !punct(next, "->") && !punct(next, "[") && !punct(next, ",");
    }

    size_t ahead = 0;
    for (;;) {
        const CAstLexToken word = look(cursor, ahead);
        if (!qualifier(word) && !(word.kind == C_AST_IDENT && extends_type_words(look(cursor, ahead + 1)))) break;
        ahead++;
    }
    if (!ahead) ahead = 1;
    bool stars = false;
    while (punct(look(cursor, ahead), "*")) {
        stars = true;
        ahead++;
        while (qualifier(look(cursor, ahead))) ahead++;
    }
    if (look(cursor, ahead).kind != C_AST_IDENT) return false;
    const CAstLexToken after = look(cursor, ahead + 1);
    if (after.kind == C_AST_KEYWORD) {
        return qualifier(after) || sv_eq_cstr(after.text, "__attribute__") || sv_eq_cstr(after.text, "__attribute") ||
               sv_eq_cstr(after.text, "__asm__");
    }
    return punct(after, ";") || punct(after, ",") || punct(after, "=") || punct(after, "[") ||
           (!stars && punct(after, "("));
}
