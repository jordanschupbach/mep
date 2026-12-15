#include "c_ast_directive.h"

static bool horizontal_space(char c) { return c == ' ' || c == '\t'; }

static size_t skip_space(StrView line, size_t from) {
    while (from < line.len && horizontal_space(line.ptr[from])) from++;
    return from;
}

static StrView trim_right(StrView text) {
    while (text.len && horizontal_space(text.ptr[text.len - 1])) text.len--;
    return text;
}

static size_t ident_end(StrView line, size_t from) {
    while (from < line.len && c_ast_ident_char((unsigned char)line.ptr[from])) from++;
    return from;
}

static CAstDirectiveKind classify(StrView keyword, bool has_tail) {
    static const struct {
        const char *name;
        CAstDirectiveKind kind;
    } words[] = {
        {"include", C_AST_PP_INCLUDE}, {"include_next", C_AST_PP_INCLUDE}, {"import", C_AST_PP_INCLUDE},
        {"define", C_AST_PP_DEFINE}, {"undef", C_AST_PP_UNDEF}, {"if", C_AST_PP_IF}, {"ifdef", C_AST_PP_IFDEF},
        {"ifndef", C_AST_PP_IFNDEF}, {"elif", C_AST_PP_ELIF}, {"elifdef", C_AST_PP_ELIFDEF},
        {"elifndef", C_AST_PP_ELIFDEF}, {"else", C_AST_PP_ELSE}, {"endif", C_AST_PP_ENDIF}, {"line", C_AST_PP_LINE},
        {"error", C_AST_PP_ERROR}, {"warning", C_AST_PP_WARNING}, {"pragma", C_AST_PP_PRAGMA}, {"embed", C_AST_PP_EMBED},
    };
    if (!keyword.len) return has_tail ? C_AST_PP_UNKNOWN : C_AST_PP_NONE;
    // Preprocessed sources also use numeric line markers such as # 1 "file.h".
    if (keyword.ptr[0] >= '0' && keyword.ptr[0] <= '9') return C_AST_PP_LINE;
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++) {
        if (sv_eq_cstr(keyword, words[i].name)) return words[i].kind;
    }
    return C_AST_PP_UNKNOWN;
}

static void read_header(CAstDirective *directive, StrView line, size_t from, int base_col) {
    if (from >= line.len) return;
    const char open = line.ptr[from];
    if (open != '<' && open != '"') return;
    const size_t end = sv_find_char(line, open == '<' ? '>' : '"', from + 1);
    if (end == SV_NPOS) return;
    directive->angled = open == '<';
    directive->header = sv_sub(line, from + 1, end - from - 1);
    directive->header_col = base_col + (int)from;
    directive->header_end_col = base_col + (int)end + 1;
}

static size_t read_name(CAstDirective *directive, StrView line, size_t from, int base_col) {
    const size_t end = ident_end(line, from);
    directive->name = sv_sub(line, from, end - from);
    directive->name_col = base_col + (int)from;
    directive->name_end_col = base_col + (int)end;
    if (sv_eq_cstr(directive->keyword, "elifndef")) {
        directive->rewritten_text = str_from(SV_LIT("!defined("));
        str_append(&directive->rewritten_text, directive->name);
        str_push(&directive->rewritten_text, ')');
        directive->text = str_view(&directive->rewritten_text);
    }
    return end;
}

static size_t read_parameters(CAstDirective *directive, StrView line, size_t from) {
    Str parameter = {0};
    size_t pos = from;
    while (pos < line.len) {
        const char c = line.ptr[pos++];
        if (c == ')') break;
        if (c == ',') {
            if (parameter.len) strlist_push(&directive->params, str_view(&parameter));
            str_clear(&parameter);
        } else if (!horizontal_space(c)) {
            str_push(&parameter, c);
        }
    }
    if (parameter.len) strlist_push(&directive->params, str_view(&parameter));
    str_free(&parameter);
    if (directive->params.len) {
        directive->variadic = sv_eq_cstr(str_view(&directive->params.items[directive->params.len - 1]), "...");
    }
    return pos;
}

CAstDirective c_ast_directive_parse(StrView line, int base_col) {
    CAstDirective directive = {0};
    const size_t keyword_start = skip_space(line, line.len ? 1 : 0);
    const size_t keyword_end = ident_end(line, keyword_start);
    const size_t body = skip_space(line, keyword_end);
    directive.keyword = sv_sub(line, keyword_start, keyword_end - keyword_start);
    directive.kind = classify(directive.keyword, body < line.len);
    directive.text = trim_right(sv_tail(line, body));
    switch (directive.kind) {
        case C_AST_PP_INCLUDE:
        case C_AST_PP_EMBED:
            read_header(&directive, line, body, base_col);
            break;
        case C_AST_PP_DEFINE: {
            size_t pos = read_name(&directive, line, body, base_col);
            if (pos < line.len && line.ptr[pos] == '(') {
                directive.function_like = true;
                pos = read_parameters(&directive, line, pos + 1);
            }
            directive.body = trim_right(sv_tail(line, skip_space(line, pos)));
            break;
        }
        case C_AST_PP_UNDEF:
        case C_AST_PP_IFDEF:
        case C_AST_PP_IFNDEF:
        case C_AST_PP_ELIFDEF:
            read_name(&directive, line, body, base_col);
            break;
        default:
            break;
    }
    return directive;
}

void c_ast_directive_free(CAstDirective *directive) {
    strlist_free(&directive->params);
    str_free(&directive->rewritten_text);
    *directive = (CAstDirective){0};
}
