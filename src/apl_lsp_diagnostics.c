#include "apl_lsp_diagnostics.h"
#include <ctype.h>
#include "apl_lsp_vocab.h"

bool apl_lsp_diagnostic_fails(AplDiagnosticSeverity severity) {
    return severity == APL_DIAGNOSTIC_ERROR || severity == APL_DIAGNOSTIC_WARNING;
}

Str apl_lsp_format_diagnostic(StrView path, int line, int column, AplDiagnosticSeverity severity,
                              StrView message, StrView code) {
    const char *label = severity == APL_DIAGNOSTIC_ERROR ? "error" :
                        severity == APL_DIAGNOSTIC_WARNING ? "warning" :
                        severity == APL_DIAGNOSTIC_INFORMATION ? "info" : "hint";
    Str text = str_from(path);
    str_appendf(&text, ":%lld:%lld: %s: ", (long long)line + 1, (long long)column + 1, label);
    str_append(&text, message);
    str_append(&text, SV_LIT(" ["));
    str_append(&text, code);
    str_push(&text, ']');
    return text;
}

AplControlDiagnostic apl_lsp_check_control(StrView word, StrView spelling, const AplControlPair *top,
                                           StrView top_spelling, int top_line, bool end_in_scope, bool in_loop) {
    AplControlDiagnostic result = {0};
    const StrView opener = sv_from_cstr(top ? top->open : NULL);
    const char *suffix = NULL;
    if (apl_control_is_end(word)) {
        if (!top || !end_in_scope) {
            suffix = " without a matching opening word";
        } else {
            result.closes = true;
            if (!apl_control_matches_end(top, word)) {
                result.message = str_from(spelling);
                str_append(&result.message, SV_LIT(" does not match "));
                str_append(&result.message, top_spelling);
                str_appendf(&result.message, " on line %lld", (long long)top_line + 1);
            }
        }
    } else if (sv_eq(word, SV_LIT("UNTIL"))) {
        result.closes = top && apl_control_matches_until(top);
        if (!result.closes) result.message = str_from_cstr(":Until outside a :Repeat or :While");
    } else if (sv_eq(word, SV_LIT("ELSEIF")) || sv_eq(word, SV_LIT("ANDIF")) || sv_eq(word, SV_LIT("ORIF"))) {
        if (!sv_eq(opener, SV_LIT("IF")) && !sv_eq(opener, SV_LIT("WHILE")) && !sv_eq(opener, SV_LIT("UNTIL")))
            suffix = " outside an :If";
    } else if (sv_eq(word, SV_LIT("ELSE"))) {
        if (!sv_eq(opener, SV_LIT("IF")) && !sv_eq(opener, SV_LIT("SELECT")) && !sv_eq(opener, SV_LIT("TRAP")))
            result.message = str_from_cstr(":Else outside an :If, :Select or :Trap");
    } else if (sv_eq(word, SV_LIT("CASE")) || sv_eq(word, SV_LIT("CASELIST"))) {
        if (!sv_eq(opener, SV_LIT("SELECT")) && !sv_eq(opener, SV_LIT("TRAP")))
            suffix = " outside a :Select or :Trap";
    } else if (sv_eq(word, SV_LIT("IN")) || sv_eq(word, SV_LIT("INEACH"))) {
        suffix = " outside a :For";
    } else if (sv_eq(word, SV_LIT("LEAVE")) || sv_eq(word, SV_LIT("CONTINUE"))) {
        if (!in_loop) suffix = " outside a loop";
    }
    if (suffix) {
        result.message = str_from(spelling);
        str_append_cstr(&result.message, suffix);
    }
    return result;
}

Str apl_lsp_unclosed_control(const AplControlPair *pair, StrView spelling, StrView where) {
    Str closer = str_printf(":%s", pair->close);
    const AplControlWord *word = apl_find_control_word(str_view(&closer));
    str_free(&closer);
    Str message = str_from(spelling);
    str_append(&message, SV_LIT(" is not closed before "));
    str_append(&message, where);
    str_appendf(&message, " (missing %s)", word ? word->name : ":End");
    return message;
}

static void token_issue(AplTokenIssues *out, int end, AplDiagnosticSeverity severity, const char *code, Str message) {
    out->items[out->count++] = (AplTokenIssue){end, severity, code, message};
}

static void syntax_issue(AplTokenIssues *out, const AplToken *token, const char *message) {
    token_issue(out, token->end, APL_DIAGNOSTIC_ERROR, "syntax-error", str_from_cstr(message));
}

static Str surround(StrView token, const char *before, const char *after) {
    Str message = str_from_cstr(before);
    str_append(&message, token);
    str_append_cstr(&message, after);
    return message;
}

AplTokenIssues apl_lsp_token_issues(const AplToken *token, const AplToken *next,
                                  bool first_on_line, bool at_statement_start, bool in_dfn) {
    AplTokenIssues out = {0};
    switch (token->kind) {
    case APL_TOK_SYS_COMMAND:
        if (sv_starts_with(token->text, SV_LIT(")"))) {
            const size_t end = sv_find_any(token->text, " \t", 0);
            Str name = str_from(sv_sub(token->text, 0, end));
            for (size_t i = 0; i < name.len; i++) name.ptr[i] = (char)toupper((unsigned char)name.ptr[i]);
            if (!apl_find_system_command(str_view(&name))) {
                token_issue(&out, token->col + (int)name.len, APL_DIAGNOSTIC_WARNING, "unknown-command",
                            surround(str_view(&name), "unknown system command ", ""));
            }
            str_free(&name);
        }
        break;
    case APL_TOK_SYS_NAME:
        if (!sv_eq(token->text, SV_LIT("⎕")) && !apl_find_system_name(token->text))
            token_issue(&out, token->end, APL_DIAGNOSTIC_WARNING, "unknown-system-name",
                        surround(token->text, "unknown system name ", ""));
        break;
    case APL_TOK_SPECIAL:
        if (!in_dfn)
            token_issue(&out, token->end, APL_DIAGNOSTIC_WARNING, "outside-dfn",
                        surround(token->text, "", " is only defined inside a dfn"));
        break;
    case APL_TOK_COLON:
        if (!in_dfn) syntax_issue(&out, token, "':' outside a dfn guard or label");
        break;
    case APL_TOK_DOUBLE_COLON:
        if (!in_dfn) syntax_issue(&out, token, "'::' (error guard) outside a dfn");
        break;
    case APL_TOK_ASSIGN:
        if (!next || next->kind == APL_TOK_DIAMOND || next->kind == APL_TOK_RPAREN ||
            next->kind == APL_TOK_RBRACKET || next->kind == APL_TOK_RBRACE)
            syntax_issue(&out, token, "missing value after ←");
        if (first_on_line) syntax_issue(&out, token, "missing name before ←");
        break;
    case APL_TOK_DEL:
    case APL_TOK_DEL_DEL:
        if (!in_dfn && (!at_statement_start || token->kind == APL_TOK_DEL_DEL))
            token_issue(&out, token->end, APL_DIAGNOSTIC_ERROR, "syntax-error",
                        surround(token->text, "", " outside a dfn (a tradfn's ∇ must start its line)"));
        break;
    case APL_TOK_UNKNOWN:
        token_issue(&out, token->end, APL_DIAGNOSTIC_ERROR, "syntax-error",
                    surround(token->text, "unexpected character '", "'"));
        break;
    case APL_TOK_BAD_STRING:
        syntax_issue(&out, token, "unterminated string");
        break;
    default:
        break;
    }
    return out;
}

void apl_lsp_token_issues_free(AplTokenIssues *issues) {
    for (size_t i = 0; i < issues->count; i++) str_free(&issues->items[i].message);
    issues->count = 0;
}
