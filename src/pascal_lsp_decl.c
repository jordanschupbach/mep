#include "pascal_lsp_decl.h"

static const PascalToken *code_token(const PascalTokens *tokens, const PascalTokenIndices *code, size_t position) {
    return &tokens->items[code->items[position]];
}

size_t pascal_lsp_skip_to(const PascalTokens *tokens, const PascalTokenIndices *code, size_t start, StrView target) {
    size_t depth = 0;
    for (size_t i = start; i < code->len; ++i) {
        const StrView text = code_token(tokens, code, i)->text;
        if (sv_eq_cstr(text, "(") || sv_eq_cstr(text, "[")) ++depth;
        if (depth && (sv_eq_cstr(text, ")") || sv_eq_cstr(text, "]"))) --depth;
        if (!depth && sv_eq(text, target)) return i;
    }
    return code->len;
}

static bool word_is(const PascalToken *token, StrView word) {
    return token->kind == PASCAL_IDENTIFIER && sv_eq_ignore_ascii_case(token->text, word);
}

size_t pascal_lsp_skip_block(const PascalTokens *tokens, const PascalTokenIndices *code, size_t start) {
    size_t depth = 0;
    for (size_t i = start; i < code->len; ++i) {
        const PascalToken *token = code_token(tokens, code, i);
        if (word_is(token, SV_LIT("object")) && i && word_is(code_token(tokens, code, i - 1), SV_LIT("of"))) {
            continue;
        }
        if (word_is(token, SV_LIT("begin")) || word_is(token, SV_LIT("try")) || word_is(token, SV_LIT("asm")) ||
            word_is(token, SV_LIT("record")) || word_is(token, SV_LIT("object")) || word_is(token, SV_LIT("case")) ||
            (word_is(token, SV_LIT("class")) && i && sv_eq_cstr(code_token(tokens, code, i - 1)->text, "="))) {
            ++depth;
        } else if (word_is(token, SV_LIT("end"))) {
            if (depth <= 1) return i;
            --depth;
        }
    }
    return code->len ? code->len - 1 : SV_NPOS;
}

static bool span_space(const PascalToken *previous, const PascalToken *token) {
    const StrView before = previous->text, text = token->text;
    if (sv_eq_cstr(before, ":") || sv_eq_cstr(before, ",") || sv_eq_cstr(before, ";")) return true;
    if (sv_eq_cstr(text, ",") || sv_eq_cstr(text, ";") || sv_eq_cstr(text, ")") || sv_eq_cstr(text, "]") ||
        sv_eq_cstr(text, ".") || sv_eq_cstr(before, "(") || sv_eq_cstr(before, "[") || sv_eq_cstr(before, ".") ||
        (sv_eq_cstr(text, ":") && previous->kind == PASCAL_IDENTIFIER)) return false;
    return previous->offset + before.len < token->offset;
}

Str pascal_lsp_decl_span(const PascalTokens *tokens, const PascalTokenIndices *code, size_t first, size_t last) {
    Str out = STR_INIT;
    if (first >= code->len || last < first) return out;
    if (last >= code->len) last = code->len - 1;
    const PascalToken *previous = NULL;
    for (size_t i = first; i <= last; ++i) {
        const PascalToken *token = code_token(tokens, code, i);
        if (previous && span_space(previous, token)) str_push(&out, ' ');
        str_append(&out, token->text);
        previous = token;
    }
    return out;
}

static bool is_comment(PascalTokenKind kind) {
    return kind == PASCAL_COMMENT || kind == PASCAL_DOC_COMMENT;
}

static StrView comment_body(StrView text) {
    if (sv_starts_with(text, SV_LIT("//"))) {
        text = sv_tail(text, sv_starts_with(text, SV_LIT("///")) ? 3 : 2);
        return text.len && text.ptr[0] == ' ' ? sv_tail(text, 1) : text;
    }
    if (sv_starts_with(text, SV_LIT("{"))) {
        text = sv_tail(text, 1);
        while (text.len && text.ptr[0] == '*') text = sv_tail(text, 1);
        if (text.len && text.ptr[text.len - 1] == '}') --text.len;
    } else if (sv_starts_with(text, SV_LIT("(*"))) {
        text = sv_tail(text, 2);
        while (text.len && text.ptr[0] == '*') text = sv_tail(text, 1);
        if (text.len >= 2) text.len -= 2;
    }
    return text;
}

Str pascal_lsp_decl_comment(const PascalTokens *tokens, const PascalTokenIndices *code, size_t position) {
    Str out = STR_INIT;
    if (position >= code->len) return out;
    const size_t end = code->items[position];
    size_t start = end;
    bool has_doc = false;
    int newlines = 0;
    while (start) {
        const PascalTokenKind kind = tokens->items[start - 1].kind;
        if (is_comment(kind) || kind == PASCAL_DIRECTIVE) {
            has_doc = has_doc || kind == PASCAL_DOC_COMMENT;
            newlines = 0;
        } else if (kind != PASCAL_NEWLINE || ++newlines > 1) {
            break;
        }
        --start;
    }
    for (size_t i = start; i < end; ++i) {
        const PascalToken *token = &tokens->items[i];
        if (!is_comment(token->kind) || (has_doc && token->kind != PASCAL_DOC_COMMENT)) continue;
        if (out.len) str_push(&out, '\n');
        str_append(&out, comment_body(token->text));
    }
    str_set(&out, sv_trim(str_view(&out)));
    return out;
}

static bool in_words(StrView word, const char *const *words, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (sv_eq_cstr(word, words[i])) return true;
    }
    return false;
}

bool pascal_lsp_routine_word(StrView word) {
    static const char *const words[] = {"procedure", "function", "constructor", "destructor", "operator"};
    return in_words(word, words, sizeof(words) / sizeof(words[0]));
}

bool pascal_lsp_section_word(StrView word) {
    static const char *const words[] = {"type", "var", "const", "label", "resourcestring", "threadvar"};
    return in_words(word, words, sizeof(words) / sizeof(words[0]));
}

bool pascal_lsp_visibility_word(StrView word) {
    static const char *const words[] = {"private", "protected", "public", "published", "strict", "automated"};
    return in_words(word, words, sizeof(words) / sizeof(words[0]));
}

bool pascal_lsp_directive_word(StrView word) {
    static const char *const words[] = {
        "overload", "virtual", "override", "abstract", "static", "cdecl", "stdcall", "safecall", "register",
        "pascal", "inline", "reintroduce", "dynamic", "external", "forward", "deprecated", "platform",
        "experimental", "unimplemented", "message", "dispid", "assembler", "noreturn", "varargs", "final",
        "export", "alias", "public", "far", "near", "local", "nostackframe", "interrupt", "iocheck", "cppdecl",
        "mwpascal", "hardfloat", "softfloat", "ms_abi_default", "ms_abi_cdecl", "sysv_abi_default",
        "sysv_abi_cdecl", "vectorcall", "winapi", "compilerproc", "internproc", "rtlproc", "weakexternal",
        "enumerator", "saveregisters", "inherited"
    };
    return in_words(word, words, sizeof(words) / sizeof(words[0]));
}

static StrView code_text(const PascalTokens *tokens, const PascalTokenIndices *code, size_t i) {
    return i < code->len ? code_token(tokens, code, i)->text : SV_LIT("");
}

static size_t param_group_end(const PascalTokens *tokens, const PascalTokenIndices *code, size_t i, size_t end) {
    int depth = 0;
    for (; i < end; ++i) {
        const StrView text = code_text(tokens, code, i);
        if (sv_eq_cstr(text, "(") || sv_eq_cstr(text, "[")) ++depth;
        if (sv_eq_cstr(text, ")") || sv_eq_cstr(text, "]")) --depth;
        if (!depth && sv_eq_cstr(text, ";")) break;
    }
    return i;
}

static StrView param_modifier(const PascalTokens *tokens, const PascalTokenIndices *code, size_t *at) {
    static const char *const modifiers[] = {"var", "const", "out", "constref"};
    if (*at >= code->len) return SV_LIT("");
    const PascalToken *token = code_token(tokens, code, *at);
    for (size_t i = 0; i < sizeof(modifiers) / sizeof(modifiers[0]); ++i) {
        const StrView modifier = sv_from_cstr(modifiers[i]);
        if (word_is(token, modifier)) {
            ++*at;
            return modifier;
        }
    }
    return SV_LIT("");
}

PascalDeclParams pascal_lsp_decl_params(const PascalTokens *tokens, const PascalTokenIndices *code,
                                       size_t first, size_t end) {
    PascalDeclParams out = {0};
    if (end > code->len) end = code->len;
    for (size_t at = first; at < end;) {
        const size_t group_end = param_group_end(tokens, code, at, end);
        const StrView modifier = param_modifier(tokens, code, &at);
        if (sv_eq_cstr(code_text(tokens, code, at), "[")) {
            at = pascal_lsp_skip_to(tokens, code, at, SV_LIT("]")) + 1;
        }
        const size_t first_param = out.len;
        while (at < group_end) {
            const PascalToken *token = code_token(tokens, code, at);
            if (token->kind != PASCAL_IDENTIFIER) break;
            StrView name = token->text;
            if (name.len && name.ptr[0] == '&') name = sv_tail(name, 1);
            const PascalDeclParam param = {.name = str_from(name), .modifier = str_from(modifier)};
            array_push(&out, param);
            ++at;
            if (!sv_eq_cstr(code_text(tokens, code, at), ",")) break;
            ++at;
        }
        if (first_param < out.len && sv_eq_cstr(code_text(tokens, code, at), ":")) {
            size_t split = at + 1;
            while (split < group_end && !sv_eq_cstr(code_text(tokens, code, split), "=")) ++split;
            Str type = pascal_lsp_decl_span(tokens, code, at + 1, split - 1);
            Str value = STR_INIT;
            if (split < group_end) value = pascal_lsp_decl_span(tokens, code, split + 1, group_end - 1);
            for (size_t i = first_param; i < out.len; ++i) {
                out.items[i].type = str_from(str_view(&type));
                out.items[i].default_value = str_from(str_view(&value));
            }
            str_free(&type);
            str_free(&value);
        }
        at = group_end + 1;
    }
    return out;
}

void pascal_lsp_decl_params_free(PascalDeclParams *params) {
    for (size_t i = 0; i < params->len; ++i) {
        PascalDeclParam *param = &params->items[i];
        str_free(&param->name);
        str_free(&param->type);
        str_free(&param->modifier);
        str_free(&param->default_value);
    }
    array_free(params);
}

bool pascal_decl_is_type(PascalDeclKind k) {
    return k == PASCAL_DECL_CLASS || k == PASCAL_DECL_RECORD || k == PASCAL_DECL_OBJECT || k == PASCAL_DECL_INTERFACE || k == PASCAL_DECL_HELPER ||
           k == PASCAL_DECL_ENUM || k == PASCAL_DECL_TYPE;
}
bool pascal_decl_is_nominal(PascalDeclKind k) {
    return k == PASCAL_DECL_CLASS || k == PASCAL_DECL_RECORD || k == PASCAL_DECL_OBJECT || k == PASCAL_DECL_INTERFACE || k == PASCAL_DECL_HELPER || k == PASCAL_DECL_ENUM;
}
bool pascal_decl_is_routine(PascalDeclKind k) {
    return k == PASCAL_DECL_FUNCTION || k == PASCAL_DECL_PROCEDURE || k == PASCAL_DECL_CONSTRUCTOR || k == PASCAL_DECL_DESTRUCTOR || k == PASCAL_DECL_OPERATOR;
}

const char *pascal_decl_kind_word(PascalDeclKind k) {
    switch (k) {
    case PASCAL_DECL_UNIT: return "unit";
    case PASCAL_DECL_PROGRAM: return "program";
    case PASCAL_DECL_CLASS: return "class";
    case PASCAL_DECL_RECORD: return "record";
    case PASCAL_DECL_OBJECT: return "object";
    case PASCAL_DECL_INTERFACE: return "interface";
    case PASCAL_DECL_HELPER: return "helper";
    case PASCAL_DECL_ENUM: return "enum";
    case PASCAL_DECL_TYPE: return "type";
    case PASCAL_DECL_FUNCTION: return "function";
    case PASCAL_DECL_PROCEDURE: return "procedure";
    case PASCAL_DECL_CONSTRUCTOR: return "constructor";
    case PASCAL_DECL_DESTRUCTOR: return "destructor";
    case PASCAL_DECL_OPERATOR: return "operator";
    case PASCAL_DECL_PROPERTY: return "property";
    case PASCAL_DECL_FIELD: return "field";
    case PASCAL_DECL_VAR: return "var";
    case PASCAL_DECL_CONST: return "const";
    case PASCAL_DECL_VALUE: return "value";
    }
    return "";
}

PascalCompletionKind pascal_decl_completion_kind(PascalDeclKind kind, bool member) {
    switch (kind) {
    case PASCAL_DECL_UNIT:
    case PASCAL_DECL_PROGRAM: return PASCAL_COMPLETION_MODULE;
    case PASCAL_DECL_CLASS:
    case PASCAL_DECL_OBJECT:
    case PASCAL_DECL_HELPER: return PASCAL_COMPLETION_CLASS;
    case PASCAL_DECL_RECORD: return PASCAL_COMPLETION_STRUCT;
    case PASCAL_DECL_INTERFACE: return PASCAL_COMPLETION_INTERFACE;
    case PASCAL_DECL_ENUM: return PASCAL_COMPLETION_ENUM;
    case PASCAL_DECL_TYPE: return PASCAL_COMPLETION_CLASS;
    case PASCAL_DECL_FUNCTION:
    case PASCAL_DECL_PROCEDURE:
    case PASCAL_DECL_OPERATOR: return !member ? PASCAL_COMPLETION_FUNCTION : PASCAL_COMPLETION_METHOD;
    case PASCAL_DECL_CONSTRUCTOR:
    case PASCAL_DECL_DESTRUCTOR: return PASCAL_COMPLETION_CONSTRUCTOR;
    case PASCAL_DECL_PROPERTY: return PASCAL_COMPLETION_PROPERTY;
    case PASCAL_DECL_FIELD: return PASCAL_COMPLETION_FIELD;
    case PASCAL_DECL_VAR: return PASCAL_COMPLETION_VARIABLE;
    case PASCAL_DECL_CONST: return PASCAL_COMPLETION_CONSTANT;
    case PASCAL_DECL_VALUE: return PASCAL_COMPLETION_ENUM_MEMBER;
    }
    return PASCAL_COMPLETION_TEXT;
}

PascalSymbolKind pascal_decl_symbol_kind(PascalDeclKind kind, bool member) {
    switch (kind) {
    case PASCAL_DECL_UNIT:
    case PASCAL_DECL_PROGRAM: return PASCAL_SYMBOL_MODULE;
    case PASCAL_DECL_CLASS:
    case PASCAL_DECL_OBJECT:
    case PASCAL_DECL_HELPER:
    case PASCAL_DECL_TYPE: return PASCAL_SYMBOL_CLASS;
    case PASCAL_DECL_RECORD: return PASCAL_SYMBOL_STRUCT;
    case PASCAL_DECL_INTERFACE: return PASCAL_SYMBOL_INTERFACE;
    case PASCAL_DECL_ENUM: return PASCAL_SYMBOL_ENUM;
    case PASCAL_DECL_FUNCTION:
    case PASCAL_DECL_PROCEDURE: return !member ? PASCAL_SYMBOL_FUNCTION : PASCAL_SYMBOL_METHOD;
    case PASCAL_DECL_OPERATOR: return PASCAL_SYMBOL_OPERATOR;
    case PASCAL_DECL_CONSTRUCTOR:
    case PASCAL_DECL_DESTRUCTOR: return PASCAL_SYMBOL_CONSTRUCTOR;
    case PASCAL_DECL_PROPERTY: return PASCAL_SYMBOL_PROPERTY;
    case PASCAL_DECL_FIELD: return PASCAL_SYMBOL_FIELD;
    case PASCAL_DECL_VAR: return PASCAL_SYMBOL_VARIABLE;
    case PASCAL_DECL_CONST: return PASCAL_SYMBOL_CONSTANT;
    case PASCAL_DECL_VALUE: return PASCAL_SYMBOL_ENUM_MEMBER;
    }
    return PASCAL_SYMBOL_VARIABLE;
}


Str pascal_decl_param_text(StrView name, StrView type, StrView modifier, StrView default_value) {
    Str text = STR_INIT;
    if (modifier.len) {
        str_append(&text, modifier);
        str_push(&text, ' ');
    }
    str_append(&text, name);
    if (type.len) {
        str_append_cstr(&text, ": ");
        str_append(&text, type);
    }
    if (default_value.len) {
        str_append_cstr(&text, " = ");
        str_append(&text, default_value);
    }
    return text;
}

Str pascal_decl_nominal_name(StrView type) {
    type = sv_trim(type);
    const StrView specialize = SV_LIT("specialize ");
    if (type.len >= specialize.len && sv_eq_ignore_ascii_case(sv_sub(type, 0, specialize.len), specialize)) {
        type = sv_trim(sv_tail(type, specialize.len));
    }
    type = sv_sub(type, 0, sv_find_any(type, "< ([;", 0));
    if (type.len && type.ptr[0] != '^') {
        const size_t dot = sv_rfind_char(type, '.');
        if (dot != SV_NPOS) type = sv_tail(type, dot + 1);
    }
    Str name = STR_INIT;
    pascal_lower(type, &name);
    return name;
}

PascalDeclFieldList pascal_decl_field_list(const PascalTokens *tokens, const PascalTokenIndices *code,
                                          size_t first, size_t limit) {
    PascalDeclFieldList out = {0};
    const size_t count = limit < code->len ? limit : code->len;
    size_t at = first;
    while (at < count && code_token(tokens, code, at)->kind == PASCAL_IDENTIFIER) {
        array_push(&out.names, at);
        ++at;
        if (!sv_eq_cstr(code_text(tokens, code, at), ",")) break;
        ++at;
    }
    out.next = at;
    if (!out.names.len || !sv_eq_cstr(code_text(tokens, code, at), ":")) {
        array_free(&out.names);
        return out;
    }
    const size_t type_start = ++at;
    size_t depth = 0;
    while (at < count) {
        const PascalToken *token = code_token(tokens, code, at);
        const StrView text = token->text;
        if (sv_eq_cstr(text, "(") || sv_eq_cstr(text, "[")) ++depth;
        if (sv_eq_cstr(text, ")") || sv_eq_cstr(text, "]")) {
            if (!depth) break;
            --depth;
        }
        if (!depth && (sv_eq_cstr(text, ";") || sv_eq_cstr(text, "=") || word_is(token, SV_LIT("end")))) break;
        if (word_is(token, SV_LIT("record"))) {
            at = pascal_lsp_skip_block(tokens, code, at) + 1;
        } else {
            ++at;
        }
    }
    out.type = pascal_lsp_decl_span(tokens, code, type_start, at - 1);
    out.doc = pascal_lsp_decl_comment(tokens, code, out.names.items[0]);
    if (sv_eq_cstr(code_text(tokens, code, at), "=")) {
        at = pascal_lsp_skip_to(tokens, code, at, SV_LIT(";"));
    }
    out.next = sv_eq_cstr(code_text(tokens, code, at), ";") ? at + 1 : at;
    return out;
}

void pascal_decl_field_list_free(PascalDeclFieldList *fields) {
    array_free(&fields->names);
    str_free(&fields->type);
    str_free(&fields->doc);
}

PascalDeclEnumValues pascal_decl_enum_values(const PascalTokens *tokens, const PascalTokenIndices *code,
                                            size_t open, size_t close) {
    PascalDeclEnumValues out = {0};
    if (open >= code->len) return out;
    if (close > code->len) close = code->len;
    for (size_t at = open + 1; at < close; ++at) {
        const StrView before = code_text(tokens, code, at - 1);
        if (code_token(tokens, code, at)->kind != PASCAL_IDENTIFIER ||
            (!sv_eq_cstr(before, "(") && !sv_eq_cstr(before, ","))) continue;
        size_t end = at + 1;
        while (end < close && !sv_eq_cstr(code_text(tokens, code, end), ",")) ++end;
        const PascalDeclEnumValue value = {
            .position = at,
            .signature = pascal_lsp_decl_span(tokens, code, at, end - 1),
            .doc = pascal_lsp_decl_comment(tokens, code, at),
        };
        array_push(&out, value);
    }
    return out;
}

void pascal_decl_enum_values_free(PascalDeclEnumValues *values) {
    for (size_t i = 0; i < values->len; ++i) {
        str_free(&values->items[i].signature);
        str_free(&values->items[i].doc);
    }
    array_free(values);
}

static bool code_word(const PascalTokens *tokens, const PascalTokenIndices *code, size_t at, StrView word) {
    return at < code->len && word_is(code_token(tokens, code, at), word);
}

static bool directive_at(const PascalTokens *tokens, const PascalTokenIndices *code, size_t at) {
    Str lower = STR_INIT;
    pascal_lower(code_text(tokens, code, at), &lower);
    const bool directive = pascal_lsp_directive_word(str_view(&lower));
    str_free(&lower);
    return directive;
}

PascalDeclHeader pascal_decl_property_header(const PascalTokens *tokens, const PascalTokenIndices *code, size_t start) {
    PascalDeclHeader out = {.kind = PASCAL_DECL_PROPERTY, .name = start + 1};
    size_t at = start + 2;
    if (sv_eq_cstr(code_text(tokens, code, at), "[")) {
        const size_t close = pascal_lsp_skip_to(tokens, code, at, SV_LIT("]"));
        out.params = pascal_lsp_decl_params(tokens, code, at + 1, close);
        out.has_params = true;
        at = close + 1;
    }
    const size_t end = pascal_lsp_skip_to(tokens, code, at, SV_LIT(";"));
    if (sv_eq_cstr(code_text(tokens, code, at), ":")) {
        static const char *const accessors[] = {
            "read", "write", "index", "default", "stored", "implements", "nodefault", "dispid", "readonly", "writeonly",
        };
        size_t type_end = at + 1;
        for (; type_end < end; ++type_end) {
            bool accessor = false;
            for (size_t i = 0; i < sizeof(accessors) / sizeof(accessors[0]); ++i) {
                if (code_word(tokens, code, type_end, sv_from_cstr(accessors[i]))) {
                    accessor = true;
                    break;
                }
            }
            if (accessor) break;
        }
        out.type = pascal_lsp_decl_span(tokens, code, at + 1, type_end - 1);
    }
    Str span = pascal_lsp_decl_span(tokens, code, start + 1, end - 1);
    out.signature = str_from_cstr("property ");
    str_append(&out.signature, str_view(&span));
    str_free(&span);
    const size_t doc = start && code_word(tokens, code, start - 1, SV_LIT("class")) ? start - 1 : start;
    out.doc = pascal_lsp_decl_comment(tokens, code, doc);
    out.next = end + 1;
    while (out.next < code->len &&
           (code_word(tokens, code, out.next, SV_LIT("default")) || directive_at(tokens, code, out.next)) &&
           sv_eq_cstr(code_text(tokens, code, out.next + 1), ";")) {
        out.next += 2;
    }
    return out;
}

static PascalDeclKind routine_kind(const PascalTokens *tokens, const PascalTokenIndices *code, size_t at) {
    if (code_word(tokens, code, at, SV_LIT("function"))) return PASCAL_DECL_FUNCTION;
    if (code_word(tokens, code, at, SV_LIT("procedure"))) return PASCAL_DECL_PROCEDURE;
    if (code_word(tokens, code, at, SV_LIT("constructor"))) return PASCAL_DECL_CONSTRUCTOR;
    if (code_word(tokens, code, at, SV_LIT("destructor"))) return PASCAL_DECL_DESTRUCTOR;
    return PASCAL_DECL_OPERATOR;
}

PascalDeclHeader pascal_decl_routine_header(const PascalTokens *tokens, const PascalTokenIndices *code, size_t start) {
    PascalDeclHeader out = {.name = SV_NPOS, .is_static = code_word(tokens, code, start, SV_LIT("class"))};
    const size_t keyword = start + (out.is_static ? 1u : 0u);
    out.kind = routine_kind(tokens, code, keyword);
    size_t at = keyword + 1;
    while (at < code->len) {
        const PascalToken *part = code_token(tokens, code, at);
        if (part->kind != PASCAL_IDENTIFIER &&
            (out.kind != PASCAL_DECL_OPERATOR || sv_eq_cstr(part->text, "("))) break;
        if (out.name != SV_NPOS) {
            if (out.owner.len) str_push(&out.owner, '.');
            str_append(&out.owner, code_text(tokens, code, out.name));
        }
        out.name = at++;
        if (sv_eq_cstr(code_text(tokens, code, at), "<")) {
            while (at < code->len && !sv_eq_cstr(code_text(tokens, code, at), ">")) ++at;
            ++at;
        }
        if (!sv_eq_cstr(code_text(tokens, code, at), ".") || at + 1 >= code->len) break;
        ++at;
    }
    if (out.name == SV_NPOS) {
        out.next = pascal_lsp_skip_to(tokens, code, keyword, SV_LIT(";")) + 1;
        return out;
    }
    if (sv_eq_cstr(code_text(tokens, code, at), "(")) {
        const size_t close = pascal_lsp_skip_to(tokens, code, at, SV_LIT(")"));
        out.params = pascal_lsp_decl_params(tokens, code, at + 1, close);
        out.has_params = true;
        at = close + 1;
    }
    if (sv_eq_cstr(code_text(tokens, code, at), ":")) {
        const size_t end = pascal_lsp_skip_to(tokens, code, at, SV_LIT(";"));
        out.type = pascal_lsp_decl_span(tokens, code, at + 1, end - 1);
        at = end;
    }
    const size_t end = pascal_lsp_skip_to(tokens, code, at, SV_LIT(";"));
    out.signature = pascal_lsp_decl_span(tokens, code, start, end - 1);
    out.signature_end = end;
    out.doc = pascal_lsp_decl_comment(tokens, code, start);
    out.next = end + 1;
    while (out.next < code->len) {
        size_t directive = out.next;
        if (sv_eq_cstr(code_text(tokens, code, directive), "[")) {
            directive = pascal_lsp_skip_to(tokens, code, directive, SV_LIT("]"));
            out.next = pascal_lsp_skip_to(tokens, code, directive, SV_LIT(";")) + 1;
            continue;
        }
        if (!directive_at(tokens, code, directive)) break;
        const StrView after = code_text(tokens, code, directive + 1);
        if (sv_eq_cstr(after, ":") || sv_eq_cstr(after, ",")) break;
        if (code_word(tokens, code, directive, SV_LIT("forward")) ||
            code_word(tokens, code, directive, SV_LIT("external"))) out.bodyless = true;
        const size_t semicolon = pascal_lsp_skip_to(tokens, code, directive, SV_LIT(";"));
        if (semicolon >= code->len) break;
        out.next = semicolon + 1;
    }
    return out;
}

void pascal_decl_header_free(PascalDeclHeader *header) {
    pascal_lsp_decl_params_free(&header->params);
    str_free(&header->owner);
    str_free(&header->type);
    str_free(&header->signature);
    str_free(&header->doc);
}

void pascal_decl_add_local(PascalLocals *locals, StrView name, StrView lname, StrView type,
                           size_t decl_tok, size_t scope_start, bool parameter) {
    const PascalLocal local = {
        .name = str_from(name),
        .lname = str_from(lname),
        .type = str_from(type),
        .param = parameter,
        .decl_tok = decl_tok,
        .scope_s = scope_start,
    };
    array_push(locals, local);
}

void pascal_decl_locals_free(PascalLocals *locals) {
    for (size_t i = 0; i < locals->len; ++i) {
        str_free(&locals->items[i].name);
        str_free(&locals->items[i].lname);
        str_free(&locals->items[i].type);
    }
    array_free(locals);
}

void pascal_decl_add_frame(PascalRoutineFrames *frames, PascalRoutineFrame frame) {
    array_push(frames, frame);
}

void pascal_decl_frames_free(PascalRoutineFrames *frames) {
    for (size_t i = 0; i < frames->len; ++i) {
        str_free(&frames->items[i].cls);
        str_free(&frames->items[i].result);
    }
    array_free(frames);
}

const PascalLocal *pascal_decl_local_at(const PascalLocals *locals, size_t token, StrView name) {
    const PascalLocal *best = NULL;
    for (size_t i = 0; i < locals->len; ++i) {
        const PascalLocal *local = &locals->items[i];
        if (token < local->scope_s || token > local->scope_e || !sv_eq(str_view(&local->lname), name)) continue;
        if (!best || local->scope_s >= best->scope_s) best = local;
    }
    return best;
}

const PascalRoutineFrame *pascal_decl_frame_at(const PascalRoutineFrames *frames, size_t token) {
    const PascalRoutineFrame *best = NULL;
    for (size_t i = 0; i < frames->len; ++i) {
        const PascalRoutineFrame *frame = &frames->items[i];
        if (token >= frame->s && token <= frame->e && (!best || frame->s >= best->s)) best = frame;
    }
    return best;
}

void pascal_decl_index_init(PascalDeclIndex *index) {
    strmap_init(&index->by_name, sizeof(PascalDeclMatches));
    strmap_init(&index->by_container, sizeof(PascalDeclMatches));
}

void pascal_decl_index_add(PascalDeclIndex *index, StrView name, StrView container, int id) {
    PascalDeclMatches *named = strmap_put(&index->by_name, name, NULL);
    array_push(named, id);
    PascalDeclMatches *members = strmap_put(&index->by_container, container, NULL);
    array_push(members, id);
}

static void free_index_map(StrMap *map) {
    for (size_t i = 0; i < strmap_len(map); ++i) {
        PascalDeclMatches *matches = strmap_value_at(map, i);
        array_free(matches);
    }
    strmap_free(map);
}

void pascal_decl_index_free(PascalDeclIndex *index) {
    free_index_map(&index->by_name);
    free_index_map(&index->by_container);
}

const PascalDeclMatches *pascal_decl_index_named(const PascalDeclIndex *index, StrView name) {
    return strmap_get(&index->by_name, name);
}

const PascalDeclMatches *pascal_decl_index_members(const PascalDeclIndex *index, StrView container) {
    return strmap_get(&index->by_container, container);
}

bool pascal_decl_type_start(const PascalTokens *tokens, const PascalTokenIndices *code, size_t start,
                            size_t *name, size_t *value) {
    if (sv_eq_cstr(code_text(tokens, code, start), "[")) {
        start = pascal_lsp_skip_to(tokens, code, start, SV_LIT("]")) + 1;
    }
    if (code_word(tokens, code, start, SV_LIT("generic"))) ++start;
    if (start >= code->len) return false;
    const PascalToken *token = code_token(tokens, code, start);
    if (token->kind != PASCAL_IDENTIFIER || pascal_is_reserved(token->text)) return false;
    Str lower = STR_INIT;
    pascal_lower(token->text, &lower);
    const bool section = pascal_lsp_section_word(str_view(&lower)) || pascal_lsp_visibility_word(str_view(&lower));
    str_free(&lower);
    if (section) return false;
    size_t after = start + 1;
    if (sv_eq_cstr(code_text(tokens, code, after), "<")) {
        while (after < code->len && !sv_eq_cstr(code_text(tokens, code, after), ">")) ++after;
        ++after;
    }
    if (!sv_eq_cstr(code_text(tokens, code, after), "=")) return false;
    *name = start;
    *value = after + 1;
    return true;
}

static PascalDeclKind nominal_kind(const PascalTokens *tokens, const PascalTokenIndices *code, size_t at) {
    if (code_word(tokens, code, at, SV_LIT("record"))) return PASCAL_DECL_RECORD;
    if (code_word(tokens, code, at, SV_LIT("object"))) return PASCAL_DECL_OBJECT;
    if (code_word(tokens, code, at, SV_LIT("objcclass"))) return PASCAL_DECL_CLASS;
    if (code_word(tokens, code, at, SV_LIT("class"))) {
        return code_word(tokens, code, at + 1, SV_LIT("of")) ? PASCAL_DECL_TYPE : PASCAL_DECL_CLASS;
    }
    if (code_word(tokens, code, at, SV_LIT("interface")) || code_word(tokens, code, at, SV_LIT("dispinterface")) ||
        code_word(tokens, code, at, SV_LIT("objcprotocol")) || code_word(tokens, code, at, SV_LIT("objccategory"))) {
        return PASCAL_DECL_INTERFACE;
    }
    return PASCAL_DECL_TYPE;
}

static void nominal_header(const PascalTokens *tokens, const PascalTokenIndices *code, size_t start,
                           PascalTypeHeader *out) {
    size_t at = start + 1;
    while (code_word(tokens, code, at, SV_LIT("abstract")) || code_word(tokens, code, at, SV_LIT("sealed"))) ++at;
    if (code_word(tokens, code, at, SV_LIT("helper"))) {
        out->kind = PASCAL_DECL_HELPER;
        ++at;
    }
    if (sv_eq_cstr(code_text(tokens, code, at), "(")) {
        const size_t close = pascal_lsp_skip_to(tokens, code, at, SV_LIT(")"));
        size_t begin = at + 1;
        for (size_t i = begin; i <= close && i < code->len; ++i) {
            if (i != close && !sv_eq_cstr(code_text(tokens, code, i), ",")) continue;
            if (i > begin) {
                Str parent = pascal_lsp_decl_span(tokens, code, begin, i - 1);
                array_push(&out->parents, parent);
            }
            begin = i + 1;
        }
        at = close + 1;
    }
    if (out->kind == PASCAL_DECL_HELPER && code_word(tokens, code, at, SV_LIT("for"))) {
        pascal_lower(code_text(tokens, code, at + 1), &out->helper_for);
        at += 2;
    }
    if (sv_eq_cstr(code_text(tokens, code, at), ";")) {
        out->emit = out->parents.len || out->kind == PASCAL_DECL_RECORD;
        out->next = at + 1;
    } else {
        if (out->kind == PASCAL_DECL_INTERFACE && sv_eq_cstr(code_text(tokens, code, at), "[")) {
            at = pascal_lsp_skip_to(tokens, code, at, SV_LIT("]")) + 1;
        }
        out->has_body = true;
        out->next = at;
    }
    if (out->emit) out->spelling = pascal_lsp_decl_span(tokens, code, start, at - 1);
}

PascalTypeHeader pascal_decl_type_header(const PascalTokens *tokens, const PascalTokenIndices *code,
                                         size_t name, size_t value) {
    PascalTypeHeader out = {.emit = true};
    size_t doc = name;
    if (doc && code_word(tokens, code, doc - 1, SV_LIT("generic"))) --doc;
    out.doc = pascal_lsp_decl_comment(tokens, code, doc);
    while (code_word(tokens, code, value, SV_LIT("type")) || code_word(tokens, code, value, SV_LIT("packed")) ||
           code_word(tokens, code, value, SV_LIT("bitpacked"))) ++value;
    out.kind = nominal_kind(tokens, code, value);
    if (out.kind != PASCAL_DECL_TYPE) {
        nominal_header(tokens, code, value, &out);
    } else if (sv_eq_cstr(code_text(tokens, code, value), "(")) {
        out.kind = PASCAL_DECL_ENUM;
        out.enum_open = value;
        out.enum_close = pascal_lsp_skip_to(tokens, code, value, SV_LIT(")"));
        out.spelling = out.enum_close - value > 12 ? str_from_cstr("(...)")
                                                   : pascal_lsp_decl_span(tokens, code, value, out.enum_close);
        out.next = pascal_lsp_skip_to(tokens, code, out.enum_close, SV_LIT(";")) + 1;
    } else {
        const size_t end = pascal_lsp_skip_to(tokens, code, value, SV_LIT(";"));
        size_t last = end;
        if (code_word(tokens, code, value, SV_LIT("function")) ||
            code_word(tokens, code, value, SV_LIT("procedure")) ||
            code_word(tokens, code, value, SV_LIT("reference"))) {
            while (last + 1 < code->len &&
                   (directive_at(tokens, code, last + 1) || code_word(tokens, code, last + 1, SV_LIT("is")))) {
                const size_t next = pascal_lsp_skip_to(tokens, code, last + 1, SV_LIT(";"));
                if (next >= code->len) break;
                last = next;
            }
        }
        out.next = last + 1;
        out.type = pascal_lsp_decl_span(tokens, code, value, end - 1);
        out.spelling = str_from(str_view(&out.type));
    }
    return out;
}

void pascal_decl_type_header_free(PascalTypeHeader *header) {
    str_free(&header->type);
    str_free(&header->spelling);
    str_free(&header->doc);
    str_free(&header->helper_for);
    strlist_free(&header->parents);
}

static bool var_name(const PascalTokens *tokens, const PascalTokenIndices *code, size_t at) {
    if (at >= code->len) return false;
    const PascalToken *token = code_token(tokens, code, at);
    if (token->kind != PASCAL_IDENTIFIER || pascal_is_reserved(token->text)) return false;
    Str lower = STR_INIT;
    pascal_lower(token->text, &lower);
    const StrView word = str_view(&lower);
    const bool allowed = !pascal_lsp_section_word(word) && !pascal_lsp_visibility_word(word) &&
                         !sv_eq_cstr(word, "property") && !sv_eq_cstr(word, "class");
    str_free(&lower);
    return allowed;
}

static bool var_directive(const PascalTokens *tokens, const PascalTokenIndices *code, size_t at) {
    static const char *const words[] = {
        "cvar", "external", "public", "export", "deprecated", "platform", "experimental",
    };
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i) {
        if (code_word(tokens, code, at, sv_from_cstr(words[i]))) return true;
    }
    return false;
}

static const char *constant_type(const PascalTokens *tokens, const PascalTokenIndices *code, size_t start, size_t end) {
    if (start >= code->len || start + 1 != end) return "";
    const PascalToken *token = code_token(tokens, code, start);
    if (token->kind == PASCAL_STRING || token->kind == PASCAL_CHAR) return "String";
    if (token->kind == PASCAL_NUMBER) return sv_find_char(token->text, '.', 0) == SV_NPOS ? "Integer" : "Double";
    if (word_is(token, SV_LIT("true")) || word_is(token, SV_LIT("false"))) return "Boolean";
    return "";
}

PascalVarDecl pascal_decl_var(const PascalTokens *tokens, const PascalTokenIndices *code, size_t start) {
    PascalVarDecl out = {0};
    out.fields.next = start;
    size_t at = start;
    if (sv_eq_cstr(code_text(tokens, code, at), "[")) {
        at = pascal_lsp_skip_to(tokens, code, at, SV_LIT("]")) + 1;
    }
    if (!var_name(tokens, code, at)) return out;
    out.fields.next = at;
    const StrView after = code_text(tokens, code, at + 1);
    if (sv_eq_cstr(after, ":") || sv_eq_cstr(after, ",")) {
        out.found = true;
        out.fields = pascal_decl_field_list(tokens, code, at, code->len);
        while (var_directive(tokens, code, out.fields.next)) {
            out.fields.next = pascal_lsp_skip_to(tokens, code, out.fields.next, SV_LIT(";")) + 1;
        }
    } else if (sv_eq_cstr(after, "=")) {
        const size_t end = pascal_lsp_skip_to(tokens, code, at, SV_LIT(";"));
        out.found = out.untyped_constant = true;
        out.fields.next = end + 1;
        array_push(&out.fields.names, at);
        out.fields.doc = pascal_lsp_decl_comment(tokens, code, at);
        out.fields.type = str_from_cstr(constant_type(tokens, code, at + 2, end));
        Str span = pascal_lsp_decl_span(tokens, code, at, end - 1);
        out.constant_signature = str_from_cstr("const ");
        str_append(&out.constant_signature, str_view(&span));
        str_free(&span);
    }
    return out;
}

void pascal_decl_var_free(PascalVarDecl *declaration) {
    pascal_decl_field_list_free(&declaration->fields);
    str_free(&declaration->constant_signature);
}

static bool routine_at(const PascalTokens *tokens, const PascalTokenIndices *code, size_t at) {
    return code_word(tokens, code, at, SV_LIT("procedure")) || code_word(tokens, code, at, SV_LIT("function")) ||
           code_word(tokens, code, at, SV_LIT("constructor")) || code_word(tokens, code, at, SV_LIT("destructor")) ||
           code_word(tokens, code, at, SV_LIT("operator"));
}

static bool visibility_at(const PascalTokens *tokens, const PascalTokenIndices *code, size_t at) {
    return code_word(tokens, code, at, SV_LIT("private")) || code_word(tokens, code, at, SV_LIT("protected")) ||
           code_word(tokens, code, at, SV_LIT("public")) || code_word(tokens, code, at, SV_LIT("published")) ||
           code_word(tokens, code, at, SV_LIT("strict")) || code_word(tokens, code, at, SV_LIT("automated"));
}

static bool member_var_at(const PascalTokens *tokens, const PascalTokenIndices *code, size_t at) {
    return code_word(tokens, code, at, SV_LIT("var")) || code_word(tokens, code, at, SV_LIT("threadvar"));
}

PascalMemberKind pascal_decl_member_kind(const PascalTokens *tokens, const PascalTokenIndices *code,
                                          size_t position, bool record, size_t *next) {
    *next = position + 1;
    if (position >= code->len || code_word(tokens, code, position, SV_LIT("end"))) return PASCAL_MEMBER_END;
    if (visibility_at(tokens, code, position)) return PASCAL_MEMBER_SKIP;
    const PascalToken *token = code_token(tokens, code, position);
    if (sv_eq_cstr(token->text, "[")) {
        *next = pascal_lsp_skip_to(tokens, code, position, SV_LIT("]")) + 1;
        return PASCAL_MEMBER_SKIP;
    }
    if (code_word(tokens, code, position, SV_LIT("class")) &&
        (routine_at(tokens, code, *next) || member_var_at(tokens, code, *next) ||
         code_word(tokens, code, *next, SV_LIT("property")))) return PASCAL_MEMBER_STATIC;
    if (member_var_at(tokens, code, position)) return PASCAL_MEMBER_VAR;
    if (code_word(tokens, code, position, SV_LIT("const"))) return PASCAL_MEMBER_CONST;
    if (code_word(tokens, code, position, SV_LIT("type"))) return PASCAL_MEMBER_TYPE;
    if (routine_at(tokens, code, position)) return PASCAL_MEMBER_ROUTINE;
    if (code_word(tokens, code, position, SV_LIT("property"))) return PASCAL_MEMBER_PROPERTY;
    if (record && code_word(tokens, code, position, SV_LIT("case"))) return PASCAL_MEMBER_VARIANT;
    const StrView after = code_text(tokens, code, *next);
    if (token->kind == PASCAL_IDENTIFIER && (sv_eq_cstr(after, ":") || sv_eq_cstr(after, ","))) {
        return PASCAL_MEMBER_FIELD;
    }
    return PASCAL_MEMBER_SKIP;
}

PascalRecordVariant pascal_decl_record_variant(const PascalTokens *tokens, const PascalTokenIndices *code,
                                               size_t start) {
    PascalRecordVariant out = {.tag = SV_NPOS};
    size_t at = start + 1;
    if (sv_eq_cstr(code_text(tokens, code, at + 1), ":")) {
        out.tag = at;
        const size_t type = at + 2;
        size_t end = type;
        while (end < code->len && !code_word(tokens, code, end, SV_LIT("of"))) ++end;
        out.tag_type = pascal_lsp_decl_span(tokens, code, type, end - 1);
    }
    while (at < code->len && !code_word(tokens, code, at, SV_LIT("of"))) ++at;
    ++at;
    while (at < code->len && !code_word(tokens, code, at, SV_LIT("end"))) {
        if (sv_eq_cstr(code_text(tokens, code, at), "(")) {
            const size_t close = pascal_lsp_skip_to(tokens, code, at, SV_LIT(")"));
            const PascalVariantFieldRange branch = {at + 1, close};
            array_push(&out.branches, branch);
            at = close + 1;
        } else {
            ++at;
        }
    }
    out.next = at;
    return out;
}

void pascal_decl_record_variant_free(PascalRecordVariant *variant) {
    str_free(&variant->tag_type);
    array_free(&variant->branches);
}

static bool unit_at(const PascalTokens *tokens, const PascalTokenIndices *code, size_t at) {
    return code_word(tokens, code, at, SV_LIT("unit")) || code_word(tokens, code, at, SV_LIT("package"));
}

PascalSection pascal_decl_section(const PascalTokens *tokens, const PascalTokenIndices *code,
                                  size_t start, bool routine) {
    PascalSection section = {.kind = PASCAL_SECTION_OTHER, .next = start + 1};
    if (!routine && start + 1 < code->len &&
        (unit_at(tokens, code, start) || code_word(tokens, code, start, SV_LIT("program")) ||
         code_word(tokens, code, start, SV_LIT("library")))) {
        section.kind = PASCAL_SECTION_UNIT;
    } else if (!routine && code_word(tokens, code, start, SV_LIT("interface")) &&
               (!start || !sv_eq_cstr(code_text(tokens, code, start - 1), "="))) {
        section.kind = PASCAL_SECTION_INTERFACE;
    } else if (!routine && code_word(tokens, code, start, SV_LIT("implementation"))) {
        section.kind = PASCAL_SECTION_IMPLEMENTATION;
    } else if (code_word(tokens, code, start, SV_LIT("label")) ||
               (!routine && code_word(tokens, code, start, SV_LIT("uses")))) {
        section.kind = PASCAL_SECTION_SKIP;
        section.next = pascal_lsp_skip_to(tokens, code, start, SV_LIT(";")) + 1;
    } else if (member_var_at(tokens, code, start)) {
        section.kind = PASCAL_SECTION_VAR;
    } else if (code_word(tokens, code, start, SV_LIT("const")) ||
               code_word(tokens, code, start, SV_LIT("resourcestring"))) {
        section.kind = PASCAL_SECTION_CONST;
    } else if (code_word(tokens, code, start, SV_LIT("type"))) {
        section.kind = PASCAL_SECTION_TYPE;
    } else if (routine_at(tokens, code, start) ||
               (code_word(tokens, code, start, SV_LIT("class")) && routine_at(tokens, code, start + 1))) {
        section.kind = PASCAL_SECTION_ROUTINE;
    } else if (code_word(tokens, code, start, SV_LIT("begin")) ||
               (routine && code_word(tokens, code, start, SV_LIT("asm")))) {
        section.kind = PASCAL_SECTION_BODY;
        section.end = pascal_lsp_skip_block(tokens, code, start);
        section.next = section.end + 1;
        if (routine && sv_eq_cstr(code_text(tokens, code, section.next), ";")) ++section.next;
    }
    return section;
}

PascalDeclHeader pascal_decl_unit_header(const PascalTokens *tokens, const PascalTokenIndices *code, size_t start) {
    PascalDeclHeader out = {
        .kind = unit_at(tokens, code, start) ? PASCAL_DECL_UNIT : PASCAL_DECL_PROGRAM,
        .name = start + 1,
    };
    size_t at = out.name;
    out.owner = str_from(code_text(tokens, code, at));
    while (at + 2 < code->len && sv_eq_cstr(code_text(tokens, code, at + 1), ".")) {
        at += 2;
        str_push(&out.owner, '.');
        str_append(&out.owner, code_text(tokens, code, at));
    }
    pascal_lower(code_text(tokens, code, start), &out.signature);
    str_push(&out.signature, ' ');
    str_append(&out.signature, str_view(&out.owner));
    out.next = pascal_lsp_skip_to(tokens, code, at, SV_LIT(";")) + 1;
    return out;
}

void pascal_decl_finish_scope(PascalLocals *locals, size_t first, size_t end) {
    for (size_t i = first; i < locals->len; ++i) {
        if (!locals->items[i].scope_e) locals->items[i].scope_e = end;
    }
}

void pascal_decl_locate_params(PascalLocals *locals, size_t first, const PascalTokens *tokens,
                               const PascalTokenIndices *code, size_t start, size_t end) {
    for (size_t i = first; i < locals->len; ++i) {
        PascalLocal *local = &locals->items[i];
        for (size_t k = start; k < end && k < code->len; ++k) {
            if (word_is(code_token(tokens, code, k), str_view(&local->lname))) {
                local->decl_tok = code->items[k];
                break;
            }
        }
    }
}
