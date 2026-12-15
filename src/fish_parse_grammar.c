#include "fish_parse_tree.h"

#include "fish_parse_token.h"

#include <stdarg.h>

typedef struct FishParser {
    FishParseTree *tree;
    FishParseFlags flags;
    FishTokenizer tokenizer;
    FishParseToken lookahead[2], break_token;
    size_t lookahead_start, lookahead_count;
    int depth;
    bool unwinding, too_deep;
} FishParser;

static const char *describe_token(FishCheckPTok t) {
    switch (t) {
    case FISH_PTOK_String: return "a string";
    case FISH_PTOK_Pipe: return "a pipe";
    case FISH_PTOK_Redirection: return "a redirection";
    case FISH_PTOK_Background: return "a '&'";
    case FISH_PTOK_LeftBrace: return "a '{'";
    case FISH_PTOK_RightBrace: return "a '}'";
    case FISH_PTOK_AndAnd: return "'&&'";
    case FISH_PTOK_OrOr: return "'||'";
    case FISH_PTOK_End: return "end of the statement";
    case FISH_PTOK_Terminate: return "end of the input";
    case FISH_PTOK_TokenizerError: return "an incomplete token";
    case FISH_PTOK_Invalid: break;
    }
    return "a ParseTokenType::invalid";
}

static bool list_chomps_newlines(FishCheckKind k) {
    return k == FISH_KIND_JobList || k == FISH_KIND_CaseItemList ||
           k == FISH_KIND_AndorJobList || k == FISH_KIND_ElseifClauseList;
}

static bool list_chomps_semis(FishCheckKind k) {
    return k == FISH_KIND_JobList || k == FISH_KIND_CaseItemList || k == FISH_KIND_AndorJobList;
}

static bool has_token(const FishCheckPTok *allowed, size_t count, FishCheckPTok token) {
    for (size_t i = 0; i < count; i++) if (allowed[i] == token) return true;
    return false;
}

static bool has_keyword(const FishCheckKw *allowed, size_t count, FishCheckKw keyword) {
    for (size_t i = 0; i < count; i++) if (allowed[i] == keyword) return true;
    return false;
}

static Str describe_tokens(const FishCheckPTok *tokens, size_t count) {
    Str text = STR_INIT;
    for (size_t i = 0; i < count; i++) {
        if (i) str_append_cstr(&text, " or ");
        str_append_cstr(&text, describe_token(tokens[i]));
    }
    return text;
}

static Str describe_keywords(const FishCheckKw *keywords, size_t count) {
    Str text = str_from_cstr(count == 1 ? "keyword " : "keywords ");
    for (size_t i = 0; i < count; i++) {
        if (i) str_append_cstr(&text, " or ");
        str_appendf(&text, "'%s'", fish_keyword_name(keywords[i]));
    }
    return text;
}

static void record_error(FishParser *parser, size_t start, size_t len, StrView text) {
    parser->tree->any_error = true;
    if (parser->unwinding) return;
    parser->unwinding = true;
    if (start != SIZE_MAX) fish_parse_add_range(&parser->tree->errors, start, len);
    fish_parse_add_error(parser->tree, start, len, text);
}

static void format_error(FishParser *parser, size_t start, size_t len, const char *format, va_list args) MEP_PRINTF(4, 0);
static void format_error(FishParser *parser, size_t start, size_t len, const char *format, va_list args) {
    if (parser->unwinding) return;
    Str text = STR_INIT;
    str_vappendf(&text, format, args);
    record_error(parser, start, len, str_view(&text));
    str_free(&text);
}

static void parser_error(FishParser *parser, size_t start, size_t len, const char *format, ...) MEP_PRINTF(4, 5);
static void parser_error(FishParser *parser, size_t start, size_t len, const char *format, ...) {
    va_list args;
    va_start(args, format);
    format_error(parser, start, len, format, args);
    va_end(args);
}

static void parser_error_at(FishParser *parser, FishParseToken token, const char *format, ...) MEP_PRINTF(3, 4);
static void parser_error_at(FishParser *parser, FishParseToken token, const char *format, ...) {
    va_list args;
    va_start(args, format);
    format_error(parser, token.start, token.len, format, args);
    va_end(args);
}

static void expected(FishParser *parser, FishParseToken token, const char *description) {
    if (token.kw == FISH_KW_None) {
        parser_error_at(parser, token, "Expected %s, but found %s", description, describe_token(token.type));
    } else {
        parser_error_at(parser, token, "Expected %s, but found keyword: '%s'", description, fish_keyword_name(token.kw));
    }
}

static void visit_contents(FishParser *parser, FishCheckKind ck, int list);
static void visit_job_list(FishParser *parser, int parent, FishCheckRole role);
static void visit_job_conjunction(FishParser *parser, int parent, FishCheckRole role);
static void visit_job_pipeline(FishParser *parser, int parent, FishCheckRole role);
static void visit_job_continuation(FishParser *parser, int list);
static void visit_statement(FishParser *parser, int parent, FishCheckRole role);
static void statement(FishParser *parser, int st);
static void visit_if_clause(FishParser *parser, int parent);
static void missing_end(FishParser *parser, int n);

// --- token stream ---
static FishParseToken next_from_tok(FishParser *parser) {
    for (;;) {
        FishParseToken p = fish_parse_token_next(&parser->tokenizer);
        if (p.type == FISH_PTOK_Invalid) fish_parse_add_range(&parser->tree->comments, p.start, p.len);
        if (p.type == FISH_PTOK_Invalid) continue;  // a comment, recorded
        return p;
    }
}
static FishParseToken peek(FishParser *parser, size_t idx) {
    while (idx >= parser->lookahead_count) {
        parser->lookahead[(parser->lookahead_start + parser->lookahead_count) % 2] = next_from_tok(parser);
        parser->lookahead_count++;
    }
    return parser->lookahead[(parser->lookahead_start + idx) % 2];
}
static FishParseToken pop(FishParser *parser) {
    if (parser->lookahead_count == 0) return next_from_tok(parser);
    FishParseToken r = parser->lookahead[parser->lookahead_start];
    parser->lookahead_start = (parser->lookahead_start + 1) % 2;
    parser->lookahead_count--;
    return r;
}

// --- errors ---
static bool unsource_leaves(FishParser *parser) {
    if (parser->unwinding) return true;
    return parser->flags.leave_unterminated && peek(parser, 0).type == FISH_PTOK_Terminate;
}

// --- nodes ---
static int new_node(FishParser *parser, FishCheckKind k, FishCheckRole r, int parent) {
    return fish_parse_tree_add_node(parser->tree, k, r, parent);
}
static FishParseNode *node_at(FishParser *parser, int i) { return &parser->tree->nodes.items[i]; }
static int field(FishParser *parser, int i, FishCheckRole role) { return fish_parse_tree_field(parser->tree, i, role); }

static FishParseToken consume_any(FishParser *parser) { return pop(parser); }

// consume_token_type: always consumes; mismatches are errors.
static bool consume_type(FishParser *parser, FishCheckPTok type, size_t *start, size_t *len) {
    FishParseToken t = consume_any(parser);
    if (t.type != type) {
        expected(parser, t, describe_token(type));
        *start = 0;
        *len = 0;
        return false;
    }
    *start = t.start;
    *len = t.len;
    return true;
}

static void consume_excess(FishParser *parser) {
    FishParseToken t = consume_any(parser);
    switch (t.type) {
    case FISH_PTOK_String:
        if (t.kw == FISH_KW_Case) parser_error_at(parser, t, "'case' builtin not inside of switch block");
        else if (t.kw == FISH_KW_End) parser_error_at(parser, t, "'end' outside of a block");
        else if (t.kw == FISH_KW_Else) parser_error_at(parser, t, "'else' builtin not inside of if block");
        else parser_error_at(parser, t, "Expected a command");  // unreachable in fish
        break;
    case FISH_PTOK_Redirection:
        if (peek(parser, 0).type == FISH_PTOK_String) {
            FishParseToken next = pop(parser);
            const size_t s = next.start < t.start ? next.start : t.start;
            const size_t next_end = next.start + next.len, end = t.start + t.len;
            const size_t e = next_end > end ? next_end : end;
            parser_error(parser, s, e - s, "Expected a string, but found a redirection");
            break;
        }
        expected(parser, t, "a string");
        break;
    case FISH_PTOK_Pipe: case FISH_PTOK_RightBrace: case FISH_PTOK_Background: case FISH_PTOK_AndAnd: case FISH_PTOK_OrOr:
        expected(parser, t, "a string");
        break;
    case FISH_PTOK_TokenizerError:
        parser_error_at(parser, t, "%s", fish_token_error_message(t.error));
        break;
    default:
        parser_error_at(parser, t, "Unexpected token");
        break;
    }
}

static void chomp_extras(FishParser *parser, FishCheckKind k) {
    const bool semis = list_chomps_semis(k), nls = list_chomps_newlines(k);
    for (;;) {
        FishParseToken p = peek(parser, 0);
        if (nls && p.type == FISH_PTOK_End && p.newline) {
            pop(parser);
        } else if (semis && p.type == FISH_PTOK_End && !p.newline) {
            FishParseToken t = pop(parser);
            if (parser->flags.show_extra_semis) fish_parse_add_range(&parser->tree->semis, t.start, t.len);
        } else {
            break;
        }
    }
}

// --- leaves ---
static void visit_token(FishParser *parser, int parent, FishCheckRole role, const FishCheckPTok *allowed, size_t count) {
    const int n = new_node(parser, FISH_KIND_Token, role, parent);
    if (unsource_leaves(parser)) return;
    FishParseToken p = peek(parser, 0);
    if (!has_token(allowed, count, p.type)) {
        if (parser->flags.leave_unterminated &&
            (p.error == FISH_TOKERR_UnterminatedQuote || p.error == FISH_TOKERR_UnterminatedSubshell))
            return;
        Str description = describe_tokens(allowed, count);
        expected(parser, p, str_cstr(&description));
        str_free(&description);
        return;
    }
    FishParseToken t = consume_any(parser);
    node_at(parser, n)->tok = t.type;
    node_at(parser, n)->sourced = true;
    node_at(parser, n)->start = t.start;
    node_at(parser, n)->len = t.len;
}

// Returns true on a "break": a missing `end` (the caller reports it).
static bool visit_keyword(FishParser *parser, int parent, FishCheckRole role, const FishCheckKw *allowed, size_t count) {
    const int n = new_node(parser, FISH_KIND_Keyword, role, parent);
    node_at(parser, n)->kw_allowed = allowed[0];
    if (unsource_leaves(parser)) return false;
    FishParseToken p = peek(parser, 0);
    if (!has_keyword(allowed, count, p.kw)) {
        if (parser->flags.leave_unterminated &&
            (p.error == FISH_TOKERR_UnterminatedQuote || p.error == FISH_TOKERR_UnterminatedSubshell))
            return false;
        if (count == 1 && allowed[0] == FISH_KW_End) {
            parser->break_token = p;
            return true;
        }
        Str description = describe_keywords(allowed, count);
        expected(parser, p, str_cstr(&description));
        str_free(&description);
        return false;
    }
    FishParseToken t = consume_any(parser);
    node_at(parser, n)->kw = t.kw;
    node_at(parser, n)->sourced = true;
    node_at(parser, n)->start = t.start;
    node_at(parser, n)->len = t.len;
    return false;
}

static void visit_string_leaf(FishParser *parser, int n) {
    if (unsource_leaves(parser)) return;
    size_t s = 0, l = 0;
    consume_type(parser, FISH_PTOK_String, &s, &l);
    node_at(parser, n)->sourced = true;
    node_at(parser, n)->start = s;
    node_at(parser, n)->len = l;
}

static void visit_argument(FishParser *parser, int parent, FishCheckRole role) { visit_string_leaf(parser, new_node(parser, FISH_KIND_Argument, role, parent)); }

static void visit_maybe_newlines(FishParser *parser, int parent) {
    const int n = new_node(parser, FISH_KIND_MaybeNewlines, FISH_ROLE_Newlines, parent);
    if (unsource_leaves(parser)) return;
    size_t start = 0, len = 0;
    while (peek(parser, 0).newline) {
        size_t s = 0, l = 0;
        consume_type(parser, FISH_PTOK_End, &s, &l);
        if (len == 0) start = s, len = l;
        else len = s + l - start;
    }
    node_at(parser, n)->sourced = true;
    node_at(parser, n)->start = start;
    node_at(parser, n)->len = len;
}

// --- can_be_parsed ---
static bool can_parse(FishParser *parser, FishCheckKind k) {
    FishParseToken p0 = peek(parser, 0);
    switch (k) {
    case FISH_KIND_JobConjunction:
        return p0.type == FISH_PTOK_LeftBrace ||
               (p0.type == FISH_PTOK_String && p0.kw != FISH_KW_Case && p0.kw != FISH_KW_End && p0.kw != FISH_KW_Else);
    case FISH_KIND_VariableAssignment: {
        if (!p0.may_assign) return false;
        const FishCheckPTok t1 = peek(parser, 1).type;
        if (t1 == FISH_PTOK_String || t1 == FISH_PTOK_LeftBrace) return true;
        if (t1 == FISH_PTOK_Terminate) return parser->flags.leave_unterminated;
        return false;
    }
    case FISH_KIND_JobContinuation: return p0.type == FISH_PTOK_Pipe;
    case FISH_KIND_JobConjunctionContinuation: return p0.type == FISH_PTOK_AndAnd || p0.type == FISH_PTOK_OrOr;
    case FISH_KIND_ArgumentOrRedirection: return p0.type == FISH_PTOK_String || p0.type == FISH_PTOK_Redirection;
    case FISH_KIND_Argument: return p0.type == FISH_PTOK_String;
    case FISH_KIND_ElseifClause: return p0.kw == FISH_KW_Else && peek(parser, 1).kw == FISH_KW_If;
    case FISH_KIND_ElseClause: return p0.kw == FISH_KW_Else;
    case FISH_KIND_CaseItem: return p0.kw == FISH_KW_Case;
    case FISH_KIND_AndorJob: {
        if (p0.kw != FISH_KW_And && p0.kw != FISH_KW_Or) return false;
        FishParseToken p1 = peek(parser, 1);
        return (p1.type == FISH_PTOK_String || p1.type == FISH_PTOK_LeftBrace) && !p1.help;
    }
    default: return false;
    }
}
static bool can_parse_decorator(FishParser *parser) {
    const FishCheckKw k = peek(parser, 0).kw;
    if (k != FISH_KW_And && k != FISH_KW_Or) return false;
    return !peek(parser, 1).help;
}
static bool can_parse_statement_decorator(FishParser *parser) {
    const FishCheckKw k = peek(parser, 0).kw;
    if (k != FISH_KW_Command && k != FISH_KW_Builtin && k != FISH_KW_Exec) return false;
    FishParseToken p1 = peek(parser, 1);
    return p1.type == FISH_PTOK_String && !(p1.type == FISH_PTOK_String && p1.dash);
}
static bool can_parse_time(FishParser *parser) { return peek(parser, 0).kw == FISH_KW_Time && !(peek(parser, 1).type == FISH_PTOK_String && peek(parser, 1).dash); }

// --- lists ---
static FishCheckKind contents_of(FishCheckKind list) {
    switch (list) {
    case FISH_KIND_JobList: return FISH_KIND_JobConjunction;
    case FISH_KIND_VariableAssignmentList: return FISH_KIND_VariableAssignment;
    case FISH_KIND_ArgumentOrRedirectionList: return FISH_KIND_ArgumentOrRedirection;
    case FISH_KIND_ElseifClauseList: return FISH_KIND_ElseifClause;
    case FISH_KIND_JobContinuationList: return FISH_KIND_JobContinuation;
    case FISH_KIND_AndorJobList: return FISH_KIND_AndorJob;
    case FISH_KIND_JobConjunctionContinuationList: return FISH_KIND_JobConjunctionContinuation;
    case FISH_KIND_CaseItemList: return FISH_KIND_CaseItem;
    case FISH_KIND_ArgumentList: return FISH_KIND_Argument;
    default: return FISH_KIND_Argument;
    }
}

static void populate_list(FishParser *parser, int list, bool exhaust) {
    if (parser->unwinding) return;
    const FishCheckKind lk = node_at(parser, list)->kind;
    const FishCheckKind ck = contents_of(lk);
    for (;;) {
        if (parser->too_deep) break;
        if (parser->unwinding) {
            if (!(lk == FISH_KIND_JobList && parser->flags.continue_after_error)) break;
            for (;;) {
                const FishCheckPTok t = peek(parser, 0).type;
                if (t == FISH_PTOK_String || t == FISH_PTOK_Terminate || t == FISH_PTOK_End) break;
                FishParseToken tk = pop(parser);
                fish_parse_add_range(&parser->tree->errors, tk.start, tk.len);
            }
            parser->unwinding = false;
        }
        chomp_extras(parser, lk);
        if (can_parse(parser, ck)) {
            visit_contents(parser, ck, list);
        } else if (exhaust && peek(parser, 0).type != FISH_PTOK_Terminate) {
            consume_excess(parser);
        } else {
            break;
        }
    }
}

static void visit_contents(FishParser *parser, FishCheckKind ck, int list) {
    switch (ck) {
    case FISH_KIND_JobConjunction: visit_job_conjunction(parser, list, FISH_ROLE_Item); break;
    case FISH_KIND_VariableAssignment: {
        const int n = new_node(parser, FISH_KIND_VariableAssignment, FISH_ROLE_Item, list);
        visit_string_leaf(parser, n);
        break;
    }
    case FISH_KIND_ArgumentOrRedirection: {
        const int n = new_node(parser, FISH_KIND_ArgumentOrRedirection, FISH_ROLE_Item, list);
        if (peek(parser, 0).type == FISH_PTOK_String) {
            visit_argument(parser, n, FISH_ROLE_Embedded);
        } else {
            const int r = new_node(parser, FISH_KIND_Redirection, FISH_ROLE_Embedded, n);
            visit_token(parser, r, FISH_ROLE_Oper, (FishCheckPTok[]){FISH_PTOK_Redirection}, 1);
            visit_token(parser, r, FISH_ROLE_Target, (FishCheckPTok[]){FISH_PTOK_String}, 1);
        }
        break;
    }
    case FISH_KIND_ElseifClause: {
        const int n = new_node(parser, FISH_KIND_ElseifClause, FISH_ROLE_Item, list);
        visit_keyword(parser, n, FISH_ROLE_Kw, (FishCheckKw[]){FISH_KW_Else}, 1);
        visit_if_clause(parser, n);
        break;
    }
    case FISH_KIND_JobContinuation: visit_job_continuation(parser, list); break;
    case FISH_KIND_AndorJob: {
        const int n = new_node(parser, FISH_KIND_AndorJob, FISH_ROLE_Item, list);
        visit_job_conjunction(parser, n, FISH_ROLE_Job);
        break;
    }
    case FISH_KIND_JobConjunctionContinuation: {
        const int n = new_node(parser, FISH_KIND_JobConjunctionContinuation, FISH_ROLE_Item, list);
        visit_token(parser, n, FISH_ROLE_Conjunction, (FishCheckPTok[]){FISH_PTOK_AndAnd, FISH_PTOK_OrOr}, 2);
        visit_maybe_newlines(parser, n);
        visit_job_pipeline(parser, n, FISH_ROLE_Job);
        break;
    }
    case FISH_KIND_CaseItem: {
        const int n = new_node(parser, FISH_KIND_CaseItem, FISH_ROLE_Item, list);
        visit_keyword(parser, n, FISH_ROLE_Kw, (FishCheckKw[]){FISH_KW_Case}, 1);
        populate_list(parser, new_node(parser, FISH_KIND_ArgumentList, FISH_ROLE_Arguments, n), false);
        visit_token(parser, n, FISH_ROLE_SemiNl, (FishCheckPTok[]){FISH_PTOK_End}, 1);
        visit_job_list(parser, n, FISH_ROLE_Body);
        break;
    }
    case FISH_KIND_Argument: visit_argument(parser, list, FISH_ROLE_Item); break;
    default: break;
    }
}

static void visit_job_list(FishParser *parser, int parent, FishCheckRole role) { populate_list(parser, new_node(parser, FISH_KIND_JobList, role, parent), false); }

// --- branches ---
static void visit_job_conjunction(FishParser *parser, int parent, FishCheckRole role) {
    const int n = new_node(parser, FISH_KIND_JobConjunction, role, parent);
    if (++parser->depth > 2000) {
        parser->too_deep = true;
        parser->unwinding = true;
        return;
    }
    if (can_parse_decorator(parser)) visit_keyword(parser, n, FISH_ROLE_Decorator, (FishCheckKw[]){FISH_KW_And, FISH_KW_Or}, 2);
    visit_job_pipeline(parser, n, FISH_ROLE_Job);
    populate_list(parser, new_node(parser, FISH_KIND_JobConjunctionContinuationList, FISH_ROLE_Continuations, n), false);
    if (peek(parser, 0).type == FISH_PTOK_End) visit_token(parser, n, FISH_ROLE_SemiNl, (FishCheckPTok[]){FISH_PTOK_End}, 1);
    parser->depth--;
}

static void visit_job_pipeline(FishParser *parser, int parent, FishCheckRole role) {
    const int n = new_node(parser, FISH_KIND_JobPipeline, role, parent);
    if (can_parse_time(parser)) visit_keyword(parser, n, FISH_ROLE_Time, (FishCheckKw[]){FISH_KW_Time}, 1);
    populate_list(parser, new_node(parser, FISH_KIND_VariableAssignmentList, FISH_ROLE_Variables, n), false);
    visit_statement(parser, n, FISH_ROLE_Statement);
    populate_list(parser, new_node(parser, FISH_KIND_JobContinuationList, FISH_ROLE_Continuation, n), false);
    if (peek(parser, 0).type == FISH_PTOK_Background) visit_token(parser, n, FISH_ROLE_Bg, (FishCheckPTok[]){FISH_PTOK_Background}, 1);
}

static void visit_job_continuation(FishParser *parser, int list) {
    const FishCheckKw kw = peek(parser, 1).kw;
    if (kw == FISH_KW_And || kw == FISH_KW_Or)
        parser_error_at(parser, peek(parser, 1), "The '%s' command can not be used in a pipeline", fish_keyword_name(kw));
    const int n = new_node(parser, FISH_KIND_JobContinuation, FISH_ROLE_Item, list);
    visit_token(parser, n, FISH_ROLE_Pipe, (FishCheckPTok[]){FISH_PTOK_Pipe}, 1);
    visit_maybe_newlines(parser, n);
    populate_list(parser, new_node(parser, FISH_KIND_VariableAssignmentList, FISH_ROLE_Variables, n), false);
    visit_statement(parser, n, FISH_ROLE_Statement);
}

static void new_decorated(FishParser *parser, int st) {
    const int n = new_node(parser, FISH_KIND_DecoratedStatement, FISH_ROLE_Embedded, st);
    if (can_parse_statement_decorator(parser)) visit_keyword(parser, n, FISH_ROLE_OptDecoration, (FishCheckKw[]){FISH_KW_Command, FISH_KW_Builtin, FISH_KW_Exec}, 3);
    visit_token(parser, n, FISH_ROLE_Command, (FishCheckPTok[]){FISH_PTOK_String}, 1);
    populate_list(parser, new_node(parser, FISH_KIND_ArgumentOrRedirectionList, FISH_ROLE_ArgsOrRedirs, n), false);
    if (!parser->unwinding && peek(parser, 0).type == FISH_PTOK_LeftBrace)
        expected(parser, peek(parser, 0), "end of the statement");
}

static void visit_statement(FishParser *parser, int parent, FishCheckRole role) {
    const int st = new_node(parser, FISH_KIND_Statement, role, parent);
    if (++parser->depth > 2000) {
        parser->too_deep = true;
        parser->unwinding = true;
        return;
    }
    statement(parser, st);
    parser->depth--;
}

static void statement(FishParser *parser, int st) {
    const FishParseToken p0 = peek(parser, 0);
    if (p0.type == FISH_PTOK_Terminate && parser->flags.leave_unterminated) {
        new_decorated(parser, st);
        return;
    }
    if (p0.type == FISH_PTOK_LeftBrace) {
        const int n = new_node(parser, FISH_KIND_BraceStatement, FISH_ROLE_Embedded, st);
        visit_token(parser, n, FISH_ROLE_LeftBrace, (FishCheckPTok[]){FISH_PTOK_LeftBrace}, 1);
        visit_job_list(parser, n, FISH_ROLE_Jobs);
        visit_token(parser, n, FISH_ROLE_RightBrace, (FishCheckPTok[]){FISH_PTOK_RightBrace}, 1);
        populate_list(parser, new_node(parser, FISH_KIND_ArgumentOrRedirectionList, FISH_ROLE_ArgsOrRedirs, n), false);
        return;
    }
    if (p0.type != FISH_PTOK_String) {
        expected(parser, p0, "a command");
        new_decorated(parser, st);
        return;
    }
    if (p0.may_assign) {
        FishParseToken t = consume_any(parser);
        const char32_t *text = parser->tokenizer.text + t.start;
        size_t eq = fish_assignment_equals(text, t.len, fish_valid_var_name_char);
        Str name = fish_validation_encode(text, eq);
        Str value = fish_validation_encode(text + eq + 1, t.len - eq - 1);
        Str message = str_from_cstr("Unsupported use of '='. In fish, please use 'set ");
        str_append(&message, str_view(&name));
        str_push(&message, ' ');
        str_append(&message, str_view(&value));
        str_append_cstr(&message, "'.");
        record_error(parser, t.start, t.len, str_view(&message));
        str_free(&message);
        str_free(&name);
        str_free(&value);
        new_decorated(parser, st);
        return;
    }
    const FishParseToken p1 = peek(parser, 1);
    const bool help_only = p0.kw == FISH_KW_Begin || p0.kw == FISH_KW_Function || p0.kw == FISH_KW_If ||
                           p0.kw == FISH_KW_Switch || p0.kw == FISH_KW_While;
    if (help_only ? p1.help : (p1.type == FISH_PTOK_String && p1.dash)) {
        new_decorated(parser, st);
        return;
    }
    if (p0.kw != FISH_KW_Begin && p0.kw != FISH_KW_End && p1.type == FISH_PTOK_Terminate) {
        new_decorated(parser, st);
        return;
    }
    switch (p0.kw) {
    case FISH_KW_Not: case FISH_KW_Exclam: {
        const int n = new_node(parser, FISH_KIND_NotStatement, FISH_ROLE_Embedded, st);
        visit_keyword(parser, n, FISH_ROLE_Kw, (FishCheckKw[]){FISH_KW_Not, FISH_KW_Exclam}, 2);
        if (can_parse_time(parser)) visit_keyword(parser, n, FISH_ROLE_Time, (FishCheckKw[]){FISH_KW_Time}, 1);
        populate_list(parser, new_node(parser, FISH_KIND_VariableAssignmentList, FISH_ROLE_Variables, n), false);
        visit_statement(parser, n, FISH_ROLE_Contents);
        return;
    }
    case FISH_KW_For: case FISH_KW_While: case FISH_KW_Function: case FISH_KW_Begin: {
        const int n = new_node(parser, FISH_KIND_BlockStatement, FISH_ROLE_Embedded, st);
        const int hw = new_node(parser, FISH_KIND_BlockStatementHeader, FISH_ROLE_Header, n);
        if (p0.kw == FISH_KW_For) {
            const int h = new_node(parser, FISH_KIND_ForHeader, FISH_ROLE_Embedded, hw);
            visit_keyword(parser, h, FISH_ROLE_Kw, (FishCheckKw[]){FISH_KW_For}, 1);
            visit_token(parser, h, FISH_ROLE_VarName, (FishCheckPTok[]){FISH_PTOK_String}, 1);
            visit_keyword(parser, h, FISH_ROLE_KwIn, (FishCheckKw[]){FISH_KW_In}, 1);
            populate_list(parser, new_node(parser, FISH_KIND_ArgumentList, FISH_ROLE_Args, h), false);
            visit_token(parser, h, FISH_ROLE_SemiNl, (FishCheckPTok[]){FISH_PTOK_End}, 1);
        } else if (p0.kw == FISH_KW_While) {
            const int h = new_node(parser, FISH_KIND_WhileHeader, FISH_ROLE_Embedded, hw);
            visit_keyword(parser, h, FISH_ROLE_Kw, (FishCheckKw[]){FISH_KW_While}, 1);
            visit_job_conjunction(parser, h, FISH_ROLE_Condition);
            populate_list(parser, new_node(parser, FISH_KIND_AndorJobList, FISH_ROLE_AndorTail, h), false);
        } else if (p0.kw == FISH_KW_Function) {
            const int h = new_node(parser, FISH_KIND_FunctionHeader, FISH_ROLE_Embedded, hw);
            visit_keyword(parser, h, FISH_ROLE_Kw, (FishCheckKw[]){FISH_KW_Function}, 1);
            visit_argument(parser, h, FISH_ROLE_FirstArg);
            populate_list(parser, new_node(parser, FISH_KIND_ArgumentList, FISH_ROLE_Args, h), false);
            visit_token(parser, h, FISH_ROLE_SemiNl, (FishCheckPTok[]){FISH_PTOK_End}, 1);
        } else {
            const int h = new_node(parser, FISH_KIND_BeginHeader, FISH_ROLE_Embedded, hw);
            visit_keyword(parser, h, FISH_ROLE_Kw, (FishCheckKw[]){FISH_KW_Begin}, 1);
            if (peek(parser, 0).type == FISH_PTOK_End) visit_token(parser, h, FISH_ROLE_SemiNl, (FishCheckPTok[]){FISH_PTOK_End}, 1);
        }
        visit_job_list(parser, n, FISH_ROLE_Jobs);
        if (visit_keyword(parser, n, FISH_ROLE_End, (FishCheckKw[]){FISH_KW_End}, 1)) {
            missing_end(parser, n);
            return;
        }
        populate_list(parser, new_node(parser, FISH_KIND_ArgumentOrRedirectionList, FISH_ROLE_ArgsOrRedirs, n), false);
        return;
    }
    case FISH_KW_If: {
        const int n = new_node(parser, FISH_KIND_IfStatement, FISH_ROLE_Embedded, st);
        visit_if_clause(parser, n);
        populate_list(parser, new_node(parser, FISH_KIND_ElseifClauseList, FISH_ROLE_ElseifClauses, n), false);
        if (can_parse(parser, FISH_KIND_ElseClause)) {
            const int e = new_node(parser, FISH_KIND_ElseClause, FISH_ROLE_ElseClause, n);
            visit_keyword(parser, e, FISH_ROLE_Kw, (FishCheckKw[]){FISH_KW_Else}, 1);
            if (peek(parser, 0).type == FISH_PTOK_End) visit_token(parser, e, FISH_ROLE_SemiNl, (FishCheckPTok[]){FISH_PTOK_End}, 1);
            visit_job_list(parser, e, FISH_ROLE_Body);
        }
        if (visit_keyword(parser, n, FISH_ROLE_End, (FishCheckKw[]){FISH_KW_End}, 1)) {
            missing_end(parser, n);
            return;
        }
        populate_list(parser, new_node(parser, FISH_KIND_ArgumentOrRedirectionList, FISH_ROLE_ArgsOrRedirs, n), false);
        return;
    }
    case FISH_KW_Switch: {
        const int n = new_node(parser, FISH_KIND_SwitchStatement, FISH_ROLE_Embedded, st);
        visit_keyword(parser, n, FISH_ROLE_Kw, (FishCheckKw[]){FISH_KW_Switch}, 1);
        visit_argument(parser, n, FISH_ROLE_Argument);
        visit_token(parser, n, FISH_ROLE_SemiNl, (FishCheckPTok[]){FISH_PTOK_End}, 1);
        populate_list(parser, new_node(parser, FISH_KIND_CaseItemList, FISH_ROLE_Cases, n), false);
        if (visit_keyword(parser, n, FISH_ROLE_End, (FishCheckKw[]){FISH_KW_End}, 1)) {
            missing_end(parser, n);
            return;
        }
        populate_list(parser, new_node(parser, FISH_KIND_ArgumentOrRedirectionList, FISH_ROLE_ArgsOrRedirs, n), false);
        return;
    }
    case FISH_KW_End:
        expected(parser, p0, "a command");
        new_decorated(parser, st);
        return;
    default:
        new_decorated(parser, st);
        return;
    }
}

static void visit_if_clause(FishParser *parser, int parent) {
    const int n = new_node(parser, FISH_KIND_IfClause, FISH_ROLE_IfClause, parent);
    visit_keyword(parser, n, FISH_ROLE_Kw, (FishCheckKw[]){FISH_KW_If}, 1);
    visit_job_conjunction(parser, n, FISH_ROLE_Condition);
    populate_list(parser, new_node(parser, FISH_KIND_AndorJobList, FISH_ROLE_AndorTail, n), false);
    visit_job_list(parser, n, FISH_ROLE_Body);
}

// did_visit_fields_of after a missing `end`.
static void missing_end(FishParser *parser, int n) {
    // The unvisited fields still exist in fish's tree, unsourced.
    new_node(parser, FISH_KIND_ArgumentOrRedirectionList, FISH_ROLE_ArgsOrRedirs, n);
    if (parser->unwinding) return;
    const FishParseToken tok = parser->break_token;
    if (tok.type == FISH_PTOK_TokenizerError && tok.error == FISH_TOKERR_ClosingUnopenedBrace)
        parser_error_at(parser, tok, "%s", fish_token_error_message(tok.error));
    int kw = -1;
    const char *what = "";
    const FishParseNode *node = node_at(parser, n);
    if (node->kind == FISH_KIND_BlockStatement) {
        const int h = node_at(parser, field(parser, n, FISH_ROLE_Header))->kids.items[0];
        kw = field(parser, h, FISH_ROLE_Kw);
        switch (node_at(parser, h)->kind) {
        case FISH_KIND_ForHeader: what = "for loop"; break;
        case FISH_KIND_WhileHeader: what = "while loop"; break;
        case FISH_KIND_FunctionHeader: what = "function definition"; break;
        default: what = "begin"; break;
        }
    } else if (node->kind == FISH_KIND_IfStatement) {
        kw = field(parser, field(parser, n, FISH_ROLE_IfClause), FISH_ROLE_Kw);
        what = "if statement";
    } else {
        kw = field(parser, n, FISH_ROLE_Kw);
        what = "switch statement";
    }
    FishParseToken next = peek(parser, 0);
    if (next.type == FISH_PTOK_String && (next.kw == FISH_KW_Case || next.kw == FISH_KW_Else || next.kw == FISH_KW_End))
        consume_excess(parser);
    const FishParseNode *k = node_at(parser, kw);
    parser_error(parser, k->start, k->len, "Missing end to balance this %s", what);
}

void fish_parse(const char32_t *text, size_t len, FishParseFlags flags, FishParseTree *tree) {
    unsigned token_flags = 0;
    if (flags.include_comments) token_flags |= FISH_TOK_SHOW_COMMENTS;
    if (flags.accept_incomplete_tokens) token_flags |= FISH_TOK_ACCEPT_UNFINISHED;
    if (flags.continue_after_error) token_flags |= FISH_TOK_CONTINUE_AFTER_ERROR;

    FishParser parser = {.tree = tree, .flags = flags, .tokenizer = fish_tokenizer(text, len, token_flags)};
    int top = fish_parse_tree_add_node(tree, FISH_KIND_JobList, FISH_ROLE_None, -1);
    populate_list(&parser, top, true);
    if (parser.too_deep) {
        fish_parse_tree_free(tree);
        fish_parse_tree_add_node(tree, FISH_KIND_JobList, FISH_ROLE_None, -1);
        tree->any_error = true;
        fish_parse_add_error(tree, 0, 0, sv_from_cstr("The nesting is too deep to read"));
        return;
    }
    chomp_extras(&parser, FISH_KIND_JobList);
}
