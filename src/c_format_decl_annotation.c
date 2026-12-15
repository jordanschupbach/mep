#include "c_format_decl_annotation.h"

#include "c_format_token_kind.h"
#include "c_format_token_traits.h"

static CFmtDeclToken describe(CFmtDeclDescribe get, const void *token)
{
    return token ? get(token) : (CFmtDeclToken){0};
}

static void *skip_comments(CFmtDeclDescribe get, void *token, bool forward)
{
    while (token) {
        CFmtDeclToken info = get(token);
        if (info.kind != CFMT_TOK_comment) break;
        token = forward ? info.next : info.previous;
    }
    return token;
}

static bool starts_pair(CFmtDeclDescribe get, CFmtDeclToken token, uint16_t first, uint16_t second)
{
    if (token.kind == CFMT_TOK_comment) token = describe(get, skip_comments(get, token.next, true));
    return token.kind == first && describe(get, skip_comments(get, token.next, true)).kind == second;
}

static bool ends_pair(CFmtDeclDescribe get, CFmtDeclToken token, uint16_t last, uint16_t previous)
{
    if (token.kind == CFMT_TOK_comment) token = describe(get, skip_comments(get, token.previous, false));
    return token.kind == last && describe(get, skip_comments(get, token.previous, false)).kind == previous;
}

bool cfmt_decl_is_if(CFmtDeclDescribe get, const void *at)
{
    CFmtDeclToken token = describe(get, at);
    return token.kind == CFMT_TOK_kw_if || ends_pair(get, token, CFMT_TOK_kw_constexpr, CFMT_TOK_kw_if) ||
           ends_pair(get, token, CFMT_TOK_identifier, CFMT_TOK_kw_if);
}

bool cfmt_decl_closes_scope_after_block(CFmtDeclDescribe get, const void *at)
{
    while (at) {
        CFmtDeclToken token = get(at);
        if (token.brace == CFMT_BRACE_BLOCK) return true;
        if (token.kind != CFMT_TOK_r_paren && token.kind != CFMT_TOK_r_brace &&
            token.kind != CFMT_TOK_r_square && token.type != CFMT_TT_TemplateCloser) return false;
        at = token.previous;
    }
    return false;
}

unsigned cfmt_decl_max_nesting(const CFmtDeclAnnotation *line)
{
    unsigned maximum = 0;
    for (void *at = line->first; at;) {
        CFmtDeclToken token = line->describe(at);
        if (token.nesting > maximum) maximum = token.nesting;
        at = token.next;
    }
    return maximum;
}

bool cfmt_decl_is_cpp_attribute(CFmtDeclDescribe get, const void *at)
{
    CFmtDeclToken token = get(at);
    if (!starts_pair(get, token, CFMT_TOK_l_square, CFMT_TOK_l_square) ||
        describe(get, token.previous).kind == CFMT_TOK_at) return false;
    void *entry = describe(get, token.next).next;
    if (describe(get, entry).kind != CFMT_TOK_identifier) return false;
    while (entry) {
        CFmtDeclToken attr = get(entry);
        if (starts_pair(get, attr, CFMT_TOK_r_square, CFMT_TOK_r_square)) return true;
        if (attr.kind == CFMT_TOK_colon || starts_pair(get, attr, CFMT_TOK_identifier, CFMT_TOK_identifier) ||
            starts_pair(get, attr, CFMT_TOK_r_paren, CFMT_TOK_identifier)) return false;
        if (attr.kind == CFMT_TOK_ellipsis) return true;
        entry = attr.next;
    }
    return false;
}

static void *find_function_start(const CFmtDeclAnnotation *line, void **opening)
{
    CFmtDeclDescribe get = line->describe;
    void *name = NULL;
    void *at = skip_comments(get, line->first, true);
    while (at) {
        CFmtDeclToken token = get(at);
        if (token.kind == CFMT_TOK_l_square && token.type == CFMT_TT_AttributeSquare) {
            if (!token.matching) break;
            at = skip_comments(get, get(token.matching).next, true);
            continue;
        }
        if (name) {
            if (token.kind != CFMT_TOK_l_paren || token.type != CFMT_TT_Unknown || !token.matching) return NULL;
            *opening = at;
            return name;
        }
        if (token.kind == CFMT_TOK_kw_inline || token.kind == CFMT_TOK_kw_constexpr) {
            at = skip_comments(get, token.next, true);
            continue;
        }
        if (token.kind == CFMT_TOK_coloncolon) {
            at = token.next;
            if (!at) break;
            token = get(at);
        }
        while (starts_pair(get, token, CFMT_TOK_identifier, CFMT_TOK_coloncolon)) {
            at = describe(get, token.next).next;
            if (!at) return NULL;
            token = get(at);
        }
        if (token.kind == CFMT_TOK_tilde) {
            at = token.next;
            if (!at) break;
            token = get(at);
        }
        if (token.kind != CFMT_TOK_identifier || token.type != CFMT_TT_Unknown) break;
        name = at;
        at = skip_comments(get, token.next, true);
    }
    return NULL;
}

static bool is_qualified_constructor(CFmtDeclDescribe get, CFmtDeclToken token)
{
    CFmtDeclToken prev = describe(get, token.previous);
    if (prev.kind == CFMT_TOK_tilde) prev = describe(get, prev.previous);
    return ends_pair(get, prev, CFMT_TOK_coloncolon, CFMT_TOK_identifier) &&
           sv_eq(describe(get, prev.previous).text, token.text);
}

void cfmt_decl_annotate_constructor(const CFmtDeclAnnotation *line, bool class_scope)
{
    void *opening = NULL;
    void *name = find_function_start(line, &opening);
    if (!name) return;
    CFmtDeclDescribe get = line->describe;
    void *last = skip_comments(get, line->last, false);
    if (class_scope || describe(get, last).type == CFMT_TT_FunctionLBrace ||
        is_qualified_constructor(get, get(name))) {
        line->set_type(name, CFMT_TT_CtorDtorDeclName, true);
        line->set_type(opening, CFMT_TT_FunctionDeclarationLParen, true);
    }
}

static bool is_function_name(const CFmtDeclAnnotation *line, CFmtDeclToken token, void **closing)
{
    CFmtDeclDescribe get = line->describe;
    if (token.type == CFMT_TT_FunctionDeclarationName) return true;
    if (token.kind != CFMT_TOK_identifier || token.type != CFMT_TT_StartOfName || token.nesting != 0) return false;
    void *at = token.next;
    while (at && starts_pair(get, get(at), CFMT_TOK_hashhash, CFMT_TOK_identifier))
        at = describe(get, get(at).next).next;
    for (; at; at = get(at).next) {
        CFmtDeclToken next = get(at);
        if (next.type == CFMT_TT_TemplateOpener && next.matching) {
            at = next.matching;
        } else if (next.kind == CFMT_TOK_coloncolon) {
            at = next.next;
            if (describe(get, at).kind != CFMT_TOK_identifier) return false;
        } else if (cfmt_decl_is_cpp_attribute(get, at)) {
            at = next.matching;
            if (!at) return false;
        } else if (next.kind == CFMT_TOK_l_paren) {
            break;
        } else {
            return false;
        }
    }
    CFmtDeclToken open = describe(get, at);
    if (open.kind != CFMT_TOK_l_paren || !open.matching) return false;
    *closing = open.matching;
    if (describe(get, line->last).kind == CFMT_TOK_l_brace || open.next == *closing) return true;
    if (describe(get, get(*closing).next).type == CFMT_TT_PointerOrReference) return true;
    if (describe(get, open.next).kind == CFMT_TOK_identifier &&
        describe(get, skip_comments(get, line->last, false)).kind != CFMT_TOK_semi) return true;
    for (void *arg = open.next; arg && arg != *closing; arg = get(arg).next) {
        CFmtDeclToken parameter = get(arg);
        if (parameter.type == CFMT_TT_TypeDeclarationParen) return true;
        if ((parameter.kind == CFMT_TOK_l_paren || parameter.type == CFMT_TT_TemplateOpener) && parameter.matching) {
            arg = parameter.matching;
            continue;
        }
        if (parameter.kind == CFMT_TOK_kw_const || cfmt_token_is_type_name(parameter.kind, parameter.text) ||
            parameter.type == CFMT_TT_PointerOrReference || parameter.type == CFMT_TT_StartOfName ||
            parameter.kind == CFMT_TOK_ellipsis) return true;
        if (parameter.kind == CFMT_TOK_l_brace || parameter.type == CFMT_TT_ObjCMethodExpr ||
            cfmt_token_is_literal(parameter.kind)) return false;
    }
    return false;
}

bool cfmt_decl_annotate_function_layout(const CFmtDeclAnnotation *line)
{
    CFmtDeclDescribe get = line->describe;
    CFmtDeclToken first = describe(get, skip_comments(get, line->first, true));
    bool seen_name = false;
    bool function = false;
    void *after_attribute = NULL;
    void *closing = NULL;
    for (void *at = first.next; at; at = get(at).next) {
        CFmtDeclToken token = get(at);
        if (token.brace == CFMT_BRACE_INITIALIZER) break;
        if (token.type == CFMT_TT_StartOfName) seen_name = true;
        if (describe(get, token.previous).ends_attribute) after_attribute = at;
        bool constructor = token.type == CFMT_TT_CtorDtorDeclName;
        if (!constructor && !is_function_name(line, token, &closing)) continue;
        if (!constructor) line->set_type(at, CFMT_TT_FunctionDeclarationName, true);
        function = true;
        seen_name = true;
        if (closing) {
            void *opening = get(closing).matching;
            if (opening && get(opening).type == CFMT_TT_Unknown)
                line->set_type(opening, CFMT_TT_FunctionDeclarationLParen, false);
        }
        break;
    }

    CFmtDeclToken last = describe(get, line->last);
    if ((function || first.type == CFMT_TT_CtorDtorDeclName) && ends_pair(get, last, CFMT_TOK_semi, CFMT_TOK_r_brace)) {
        for (void *at = last.previous; at; at = get(at).previous) {
            CFmtDeclToken close = get(at);
            if (close.kind != CFMT_TOK_r_brace) continue;
            if (close.matching && get(close.matching).type == CFMT_TT_Unknown) {
                line->mark_block(at);
                line->mark_block(close.matching);
                line->set_type(close.matching, CFMT_TT_FunctionLBrace, true);
            }
            break;
        }
    }
    bool wrapped = seen_name && after_attribute && get(after_attribute).newlines > 0;
    if (wrapped) line->force_break(after_attribute);
    if (function && closing) {
        for (void *at = get(closing).next; at; at = get(at).next) {
            CFmtDeclToken token = get(at);
            if (token.type == CFMT_TT_CtorInitializerColon) break;
            if (token.kind == CFMT_TOK_arrow) {
                line->set_type(at, CFMT_TT_TrailingReturnArrow, false);
                break;
            }
            if (token.type != CFMT_TT_TrailingAnnotation) continue;
            CFmtDeclToken next = describe(get, token.next);
            if (next.kind != CFMT_TOK_l_paren) continue;
            at = next.matching;
            if (!at) break;
        }
    }
    return wrapped && function;
}
