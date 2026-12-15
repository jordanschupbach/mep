#include "objc_lsp_completion.h"

#include <ctype.h>

#include "base/map.h"
#include "objc_lsp_doc.h"
#include "objc_lsp_stream.h"

static const char *const kKeywords[] = {
    "auto", "break", "case", "char", "const", "continue", "default", "do", "double", "else", "enum", "extern",
    "float", "for", "goto", "if", "inline", "int", "long", "register", "return", "short", "signed", "sizeof",
    "static", "struct", "switch", "typedef", "union", "unsigned", "void", "volatile", "while", "self", "super",
    "nil", "Nil", "YES", "NO", "NULL", "id", "instancetype", "Class", "SEL", "IMP", "BOOL", "in", "__block",
    "__weak", "__strong", "__kindof", "__auto_type", "nullable", "nonnull", "_Nullable", "_Nonnull", "typeof",
};

static const char *const kAtKeywords[] = {
    "interface", "implementation", "protocol", "end", "property", "synthesize", "dynamic", "class", "optional",
    "required", "public", "private", "protected", "package", "selector", "encode", "autoreleasepool", "try",
    "catch", "finally", "throw", "synchronized", "import", "available", "compatibility_alias",
};

enum {
    LSP_TEXT = 1, LSP_METHOD = 2, LSP_FUNCTION = 3, LSP_FIELD = 5, LSP_VARIABLE = 6,
    LSP_CLASS = 7, LSP_INTERFACE = 8, LSP_PROPERTY = 10, LSP_ENUM = 13, LSP_KEYWORD = 14,
    LSP_ENUM_MEMBER = 20, LSP_CONSTANT = 21, LSP_STRUCT = 22, LSP_TYPE_PARAMETER = 25,
};

static int completion_kind(ObjcCompletionDeclKind kind) {
    switch (kind) {
    case OBJC_COMPLETE_CLASS:
    case OBJC_COMPLETE_CATEGORY: return LSP_CLASS;
    case OBJC_COMPLETE_PROTOCOL: return LSP_INTERFACE;
    case OBJC_COMPLETE_METHOD: return LSP_METHOD;
    case OBJC_COMPLETE_PROPERTY: return LSP_PROPERTY;
    case OBJC_COMPLETE_IVAR:
    case OBJC_COMPLETE_FIELD: return LSP_FIELD;
    case OBJC_COMPLETE_FUNCTION: return LSP_FUNCTION;
    case OBJC_COMPLETE_STRUCT: return LSP_STRUCT;
    case OBJC_COMPLETE_ENUM: return LSP_ENUM;
    case OBJC_COMPLETE_ENUM_CONST: return LSP_ENUM_MEMBER;
    case OBJC_COMPLETE_TYPEDEF: return LSP_TYPE_PARAMETER;
    case OBJC_COMPLETE_MACRO: return LSP_CONSTANT;
    case OBJC_COMPLETE_VARIABLE: return LSP_VARIABLE;
    }
    return LSP_TEXT;
}

bool objc_is_completion_keyword(StrView word) {
    for (size_t i = 0; i < sizeof(kKeywords) / sizeof(*kKeywords); ++i) {
        if (sv_eq_cstr(word, kKeywords[i])) return true;
    }
    return false;
}

typedef struct Completion {
    StrMap seen;
    StrView prefix;
    int start, end;
    ObjcCompletionEmit emit;
    void *context;
} Completion;

static bool matches_prefix(StrView label, StrView prefix) {
    if (label.len < prefix.len) return false;
    for (size_t i = 0; i < prefix.len; ++i) {
        if (tolower((unsigned char)label.ptr[i]) != tolower((unsigned char)prefix.ptr[i])) return false;
    }
    return true;
}

static void add(Completion *out, StrView label, StrView insert, int kind, StrView detail, StrView doc) {
    if (!matches_prefix(label, out->prefix)) return;
    bool added;
    strmap_put(&out->seen, label, &added);
    if (!added) return;
    Str rendered = objc_doc_markdown(doc);
    out->emit((ObjcCompletionItem){label, insert, detail, str_view(&rendered), kind, out->start, out->end},
              out->context);
    str_free(&rendered);
}

static void add_decl(Completion *out, ObjcCompletionDecl decl, StrView insert) {
    add(out, decl.name, insert, completion_kind(decl.kind), decl.signature, decl.doc);
}

static void add_keyword(Completion *out, const char *keyword, StrView detail) {
    const StrView label = sv_from_cstr(keyword);
    add(out, label, label, LSP_KEYWORD, detail, SV_LIT(""));
}

static bool complete_directive(Completion *out, StrView before) {
    const StrView trimmed = objc_trim_whitespace(before);
    if (sv_eq_cstr(trimmed, "#")) {
        static const char *const directives[] = {
            "import", "include", "define", "undef", "if", "ifdef", "ifndef", "elif", "else",
            "endif", "pragma", "error", "warning",
        };
        for (size_t i = 0; i < sizeof(directives) / sizeof(*directives); ++i)
            add_keyword(out, directives[i], SV_LIT(""));
        return true;
    }
    if (sv_starts_with(trimmed, SV_LIT("#"))) return true;
    if (sv_ends_with(before, SV_LIT("@"))) {
        for (size_t i = 0; i < sizeof(kAtKeywords) / sizeof(*kAtKeywords); ++i) {
            Str detail = str_from_cstr("@");
            str_append_cstr(&detail, kAtKeywords[i]);
            add_keyword(out, kAtKeywords[i], str_view(&detail));
            str_free(&detail);
        }
        return true;
    }
    return false;
}

typedef struct MemberCompletion {
    Completion *out;
    bool arrow, class_side;
    ARRAY(ObjcCompletionDecl) getters;
} MemberCompletion;

static bool offer_member(ObjcCompletionDecl decl, void *context) {
    MemberCompletion *members = context;
    if (members->arrow ? decl.kind == OBJC_COMPLETE_IVAR :
        decl.kind == OBJC_COMPLETE_PROPERTY && decl.class_member == members->class_side) {
        add_decl(members->out, decl, decl.name);
    } else if (!members->arrow && decl.kind == OBJC_COMPLETE_METHOD && !decl.has_params &&
               decl.class_member == members->class_side && !sv_eq_cstr(objc_type_name(decl.type), "void")) {
        array_push(&members->getters, decl);
    }
    return true;
}

static bool offer_field(ObjcCompletionDecl decl, void *context) {
    if (decl.kind == OBJC_COMPLETE_FIELD) add_decl(context, decl, decl.name);
    return true;
}

static bool offer_unknown_property(ObjcCompletionDecl decl, void *context) {
    Completion *out = context;
    if (strmap_len(&out->seen) >= 200) return false;
    if (decl.kind == OBJC_COMPLETE_PROPERTY) add_decl(out, decl, decl.name);
    return true;
}

static bool complete_member(Completion *out, ObjcExpr expr, ObjcTypeLookup types, ObjcCompletionLookup lookup,
                            int before, size_t offset) {
    const bool arrow = objc_expr_token_is(expr, before - 1, "->");
    if (!arrow && !objc_expr_token_is(expr, before - 1, ".")) return false;
    const ObjcToken *token = &expr.lex->tokens.items[expr.lex->significant.items[before - 1]];
    if (token->end_off != offset) return false;
    ObjcType base = objc_type_of_end(expr, types, before - 2, 0);
    if (base.class_name.len) {
        const StrView name = str_view(&base.class_name);
        MemberCompletion members = {.out = out, .arrow = arrow, .class_side = base.is_class};
        lookup.members(lookup.context, name, offer_member, &members);
        for (size_t i = 0; i < members.getters.len; ++i)
            add_decl(out, members.getters.items[i], members.getters.items[i].name);
        array_free(&members.getters);
        lookup.fields(lookup.context, name, offer_field, out);
    } else if (!arrow && out->prefix.len) {
        lookup.all(lookup.context, offer_unknown_property, out);
    }
    objc_type_free(&base);
    return true;
}

typedef struct MessageCompletion {
    Completion *out;
    StrView typed;
    size_t parts;
    bool after_receiver, class_side, fallback, unknown;
} MessageCompletion;

static void offer_selector(MessageCompletion *message, ObjcCompletionDecl decl) {
    if (decl.kind != OBJC_COMPLETE_METHOD && !(decl.kind == OBJC_COMPLETE_PROPERTY && message->after_receiver))
        return;
    if (decl.kind == OBJC_COMPLETE_METHOD && !sv_starts_with(decl.name, message->typed)) return;
    const size_t colon = sv_find_char(decl.name, ':', 0);
    if (message->after_receiver) {
        add_decl(message->out, decl, colon == SV_NPOS ? decl.name : sv_sub(decl.name, 0, colon + 1));
        return;
    }
    StrView rest = decl.name, part;
    for (size_t i = 0; sv_split_next(&rest, ':', &part); ++i) {
        if (!rest.ptr && !part.len) break;  // the trailing colon is not another part
        if (i != message->parts) continue;
        Str word = str_from(part);
        str_push(&word, ':');
        const StrView label = str_view(&word);
        add(message->out, label, label, LSP_METHOD, decl.signature, decl.doc);
        str_free(&word);
        break;
    }
}

static bool offer_message(ObjcCompletionDecl decl, void *context) {
    MessageCompletion *message = context;
    if (message->unknown) {
        if (strmap_len(&message->out->seen) >= 300) return false;
        if (decl.kind != OBJC_COMPLETE_METHOD || (!message->out->prefix.len && !message->typed.len)) return true;
    } else if (decl.class_member != message->class_side || (message->fallback && decl.kind != OBJC_COMPLETE_METHOD)) {
        return true;
    }
    offer_selector(message, decl);
    return true;
}

static bool complete_message(Completion *out, ObjcExpr expr, ObjcTypeLookup types, ObjcCompletionLookup lookup,
                             int before) {
    const ObjcMessagePosition position = objc_message_position(expr, before);
    if (position.receiver_end < 0) return false;
    const bool after_receiver = before - 1 == position.receiver_end;
    ObjcSelectorParts parts = objc_selector_parts(expr, position.receiver_end, before);
    const ObjcTokenKind previous = expr.lex->tokens.items[expr.lex->significant.items[before - 1]].kind;
    const bool after_argument = parts.len &&
        (previous == OBJC_TOKEN_IDENT || previous == OBJC_TOKEN_NUMBER || previous == OBJC_TOKEN_STRING ||
         objc_expr_token_is(expr, before - 1, "]") || objc_expr_token_is(expr, before - 1, ")") ||
         objc_expr_token_is(expr, before - 1, "}"));
    if (!after_receiver && !after_argument) {
        array_free(&parts);
        return false;
    }

    Str typed = STR_INIT;
    for (size_t i = 0; i < parts.len; ++i) {
        const StrView word = objc_expr_token_text(expr, parts.items[i]);
        if (!sv_eq_cstr(word, ":")) str_append(&typed, word);
        str_push(&typed, ':');
    }
    ObjcType receiver = objc_type_of_end(expr, types, position.receiver_end, 0);
    MessageCompletion message = {.out = out, .typed = str_view(&typed), .parts = parts.len,
                                 .after_receiver = after_receiver, .class_side = receiver.is_class,
                                 .unknown = receiver.class_name.len == 0};
    if (message.unknown) {
        lookup.all(lookup.context, offer_message, &message);
    } else {
        lookup.members(lookup.context, str_view(&receiver.class_name), offer_message, &message);
        if (receiver.is_class) {
            message.class_side = false;
            message.fallback = true;
            lookup.members(lookup.context, SV_LIT("NSObject"), offer_message, &message);
        }
    }
    objc_type_free(&receiver);
    str_free(&typed);
    array_free(&parts);
    return true;
}

static bool offer_ivar(ObjcCompletionDecl decl, void *context) {
    if (decl.kind == OBJC_COMPLETE_IVAR) add_decl(context, decl, decl.name);
    return true;
}

static bool offer_global(ObjcCompletionDecl decl, void *context) {
    Completion *out = context;
    if (decl.kind == OBJC_COMPLETE_METHOD || decl.kind == OBJC_COMPLETE_PROPERTY || decl.kind == OBJC_COMPLETE_IVAR ||
        decl.kind == OBJC_COMPLETE_FIELD || decl.kind == OBJC_COMPLETE_CATEGORY) return true;
    if (strmap_len(&out->seen) >= 600) return false;
    add_decl(out, decl, decl.name);
    return true;
}

static void complete_scope(Completion *out, ObjcCompletionLookup lookup, const ObjcLocals *locals,
                           int before, int line, int col) {
    for (size_t i = 0; i < locals->len; ++i) {
        const ObjcLocal *local = &locals->items[i];
        if (local->decl_tok >= before || local->scope_end < before) continue;
        Str detail = str_from(str_view(&local->type));
        str_push(&detail, ' ');
        str_append(&detail, local->name);
        add(out, local->name, local->name, LSP_VARIABLE, objc_trim_whitespace(str_view(&detail)), SV_LIT(""));
        str_free(&detail);
    }
    const StrView enclosing = lookup.enclosing_class(lookup.context, line, col);
    if (enclosing.len) lookup.members(lookup.context, enclosing, offer_ivar, out);
    add_keyword(out, "self", SV_LIT(""));
    add_keyword(out, "super", SV_LIT(""));
    lookup.all(lookup.context, offer_global, out);
    for (size_t i = 0; i < sizeof(kKeywords) / sizeof(*kKeywords); ++i) add_keyword(out, kKeywords[i], SV_LIT(""));
}

void objc_complete(ObjcExpr expr, ObjcTypeLookup types, ObjcCompletionLookup lookup,
                   const ObjcLocals *locals, StrView line_text, size_t line_start, int line, int column,
                   ObjcCompletionEmit emit, void *context) {
    size_t col = column < 0 ? 0 : (size_t)column;
    if (col > line_text.len) col = line_text.len;
    size_t start = col;
    while (start && objc_ident_char((unsigned char)line_text.ptr[start - 1])) --start;
    const size_t offset = line_start + start;
    const int before = objc_tokens_before(expr.lex, offset);
    Completion out = {.prefix = sv_sub(line_text, start, col - start), .start = (int)start, .end = (int)col,
                      .emit = emit, .context = context};
    strmap_init(&out.seen, sizeof(bool));
    if (!complete_directive(&out, sv_sub(line_text, 0, start)) &&
        !complete_member(&out, expr, types, lookup, before, offset) &&
        !complete_message(&out, expr, types, lookup, before)) {
        complete_scope(&out, lookup, locals, before, line, (int)col);
    }
    strmap_free(&out.seen);
}
