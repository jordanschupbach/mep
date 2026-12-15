#include "perl_lsp_type.h"

#include <ctype.h>
#include <string.h>

typedef ARRAY(StrView) Chain;

static bool ident_start(unsigned char c) { return isalpha(c) || c == '_' || c >= 0x80; }
static bool ident_char(unsigned char c) { return isalnum(c) || c == '_' || c >= 0x80; }

bool perl_lsp_known_package(const PerlLspFile *const *files, size_t count, StrView package) {
    for (size_t i = 0; i < count; ++i) {
        if (perl_lsp_declaration_lookup(&files[i]->symbols, PERL_DECL_BY_PACKAGE, package)) return true;
    }
    return false;
}

static Str return_type(const PerlLspTypeContext *ctx, const PerlDecl *decl, StrView receiver) {
    const StrView type = str_view(&decl->returns);
    if (type.len && (sv_find(type, SV_LIT("::"), 0) != SV_NPOS ||
                     perl_lsp_known_package(ctx->files, ctx->file_count, type))) {
        return str_from(type);
    }
    if (decl->returns_self) return str_from(receiver.len ? receiver : str_view(&decl->container));
    return (Str)STR_INIT;
}

static Chain split_chain(StrView text) {
    Chain chain = ARRAY_INIT;
    int depth = 0;
    char quote = 0;
    size_t start = 0;
    for (size_t i = 0; i < text.len; ++i) {
        const char ch = text.ptr[i];
        if (quote) {
            if (ch == '\\' && i + 1 < text.len) ++i;
            else if (ch == quote) quote = 0;
            continue;
        }
        if (ch == '"' || ch == '\'') {
            quote = ch;
            continue;
        }
        if (ch == '(' || ch == '[' || ch == '{') ++depth;
        if (ch == ')' || ch == ']' || ch == '}') --depth;
        if (depth == 0 && ch == '-' && i + 1 < text.len && text.ptr[i + 1] == '>') {
            array_push(&chain, sv_trim(sv_sub(text, start, i - start)));
            start = ++i + 1;
        }
    }
    array_push(&chain, sv_trim(sv_tail(text, start)));
    return chain;
}

static size_t word_end(StrView text, size_t i) {
    while (i < text.len && (ident_char((unsigned char)text.ptr[i]) || text.ptr[i] == ':')) ++i;
    return i;
}

static const PerlDecl *ref_decl(PerlLspDeclRef ref) {
    return &ref.file->symbols.declarations.items[ref.index];
}

static Str function_type(const PerlLspTypeContext *ctx, StrView name) {
    PerlLspDeclRefs refs = perl_lsp_functions(ctx->files, ctx->file_count, ctx->document, ctx->package, name);
    Str type = STR_INIT;
    for (size_t i = 0; i < refs.len; ++i) {
        const PerlDecl *decl = ref_decl(refs.items[i]);
        if (decl->kind != PERL_DECL_SUB) continue;
        type = return_type(ctx, decl, SV_LIT(""));
        if (type.len) break;
        str_free(&type);
    }
    array_free(&refs);
    return type;
}

static Str member_type(const PerlLspTypeContext *ctx, StrView receiver, StrView member) {
    StrView package = receiver;
    StrList bases = {0};
    if (sv_starts_with(member, SV_LIT("SUPER::"))) {
        member = sv_tail(member, 7);
        bases = perl_lsp_bases(ctx->files, ctx->file_count, receiver);
        if (!bases.len) {
            strlist_free(&bases);
            return (Str)STR_INIT;
        }
        package = str_view(&bases.items[0]);
    }
    PerlLspDeclRefs refs = perl_lsp_members(ctx->files, ctx->file_count, package, &member);
    Str type = refs.len ? return_type(ctx, ref_decl(refs.items[0]), receiver) : (Str)STR_INIT;
    array_free(&refs);
    strlist_free(&bases);
    return type;
}

static Str expression_type(const PerlLspTypeContext *ctx, StrView text, int line, int depth);

static Str variable_type(const PerlLspTypeContext *ctx, StrView variable, int line, int column, int depth) {
    if (depth > 10 || !ctx->document) return (Str)STR_INIT;
    const PerlLspAssignment *assignment = perl_lsp_assignment_at(ctx->assignments, variable, line, column);
    if (!assignment) return (Str)STR_INIT;
    const PerlDecl *package = perl_lsp_declaration_at(&ctx->document->symbols, PERL_DECL_PACKAGE, assignment->line);
    PerlLspTypeContext at = *ctx;
    at.package = package ? str_view(&package->name) : SV_LIT("main");
    if (sv_eq_cstr(assignment->rhs, "@_")) {
        return assignment->list_index == 0 && !sv_eq_cstr(at.package, "main") ?
               str_from(at.package) : (Str)STR_INIT;
    }
    return expression_type(&at, assignment->rhs, assignment->line, depth + 1);
}

static bool call_arguments(StrView rest) {
    if (!rest.len) return true;
    const char c = rest.ptr[0];
    return (c && strchr("($\"'[{", c)) || ident_start((unsigned char)c);
}

static Str first_type(const PerlLspTypeContext *ctx, StrView first, bool chained, int line, int depth) {
    if (sv_eq_cstr(first, "__PACKAGE__") || sv_eq_cstr(first, "shift") || sv_eq_cstr(first, "shift()") ||
        sv_eq_cstr(first, "shift(@_)") || sv_eq_cstr(first, "$_[0]") || sv_starts_with(first, SV_LIT("bless"))) {
        return sv_eq_cstr(ctx->package, "main") ? (Str)STR_INIT : str_from(ctx->package);
    }
    if (!chained && first.len > 1 && first.ptr[0] == '(' && first.ptr[first.len - 1] == ')') {
        return expression_type(ctx, sv_sub(first, 1, first.len - 2), line, depth + 1);
    }
    if (first.len > 1 && first.ptr[0] == '$' && ident_start((unsigned char)first.ptr[1])) {
        if (word_end(first, 1) != first.len) return (Str)STR_INIT;
        return variable_type(ctx, first, line, 1 << 20, depth + 1);
    }
    if (!first.len || !ident_start((unsigned char)first.ptr[0])) return (Str)STR_INIT;
    const size_t end = word_end(first, 0);
    const StrView word = sv_sub(first, 0, end);
    if (sv_eq_cstr(word, "my") || sv_eq_cstr(word, "our") || sv_eq_cstr(word, "local") ||
        sv_eq_cstr(word, "state")) return (Str)STR_INIT;
    const StrView rest = sv_trim(sv_tail(first, end));
    if (!rest.len && chained) return str_from(word);
    return call_arguments(rest) ? function_type(ctx, word) : (Str)STR_INIT;
}

static Str expression_type(const PerlLspTypeContext *ctx, StrView text, int line, int depth) {
    if (depth > 10) return (Str)STR_INIT;
    text = sv_trim(text);
    while (text.len && (text.ptr[text.len - 1] == ';' || text.ptr[text.len - 1] == ',')) {
        text = sv_trim_right(sv_sub(text, 0, text.len - 1));
    }
    if (!text.len) return (Str)STR_INIT;

    Chain chain = split_chain(text);
    Str type = first_type(ctx, chain.items[0], chain.len > 1, line, depth);
    for (size_t i = 1; i < chain.len && type.len; ++i) {
        const StrView segment = chain.items[i];
        Str next = STR_INIT;
        if (segment.len && ident_start((unsigned char)segment.ptr[0])) {
            next = member_type(ctx, str_view(&type), sv_sub(segment, 0, word_end(segment, 0)));
        }
        str_free(&type);
        type = next;
    }
    array_free(&chain);
    return type;
}

Str perl_lsp_expression_type(const PerlLspTypeContext *ctx, StrView text, int line) {
    return expression_type(ctx, text, line, 0);
}

Str perl_lsp_variable_type(const PerlLspTypeContext *ctx, StrView variable, int line, int column) {
    return variable_type(ctx, variable, line, column, 0);
}

static size_t match_open(StrView text, size_t end, char close) {
    const char open = close == ')' ? '(' : close == ']' ? '[' : '{';
    int depth = 0;
    for (size_t i = end; i-- > 0;) {
        if (text.ptr[i] == close) ++depth;
        else if (text.ptr[i] == open && --depth == 0) return i;
    }
    return end;
}

static size_t skip_space_left(StrView text, size_t end) {
    while (end && (text.ptr[end - 1] == ' ' || text.ptr[end - 1] == '\t')) --end;
    return end;
}

static size_t expression_start(StrView text, size_t end) {
    size_t i = end;
    while (i) {
        const char c = text.ptr[i - 1];
        if (c == ')' || c == ']' || c == '}') {
            const size_t open = match_open(text, i, c);
            if (open == i) break;
            i = open;
        } else if (ident_char((unsigned char)c) || c == '$' || c == ':') {
            --i;
        } else if (c == '>' && i >= 2 && text.ptr[i - 2] == '-') {
            i = skip_space_left(text, i - 2);
        } else if ((c == ' ' || c == '\t') && sv_starts_with(sv_tail(text, i), SV_LIT("->"))) {
            const size_t next = skip_space_left(text, i);
            if (!next) break;
            i = next;
        } else {
            break;
        }
    }
    return i;
}

Str perl_lsp_receiver_type(const PerlLspTypeContext *ctx, StrView text, size_t arrow, int line, bool *class_name) {
    *class_name = false;
    const size_t end = skip_space_left(text, arrow);
    const size_t start = expression_start(text, end);
    const StrView receiver = sv_trim(sv_sub(text, start, end - start));
    if (!receiver.len) return (Str)STR_INIT;
    if (perl_lsp_package_name(receiver) && !sv_eq_cstr(receiver, "shift") && !sv_eq_cstr(receiver, "__PACKAGE__")) {
        *class_name = true;
        return str_from(receiver);
    }
    return expression_type(ctx, receiver, line, 0);
}
