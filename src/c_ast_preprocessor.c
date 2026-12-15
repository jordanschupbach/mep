#include "c_ast_preprocessor.h"

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "c_ast_condition.h"

typedef struct Arm {
    size_t directive, first, last;
    CAstTruth truth;
} Arm;

typedef struct Group {
    ARRAY(Arm) arms;
    bool has_else;
} Group;

typedef ARRAY(Group) Groups;

typedef struct TokenRange {
    size_t first, end;
} TokenRange;

static bool macro_lookup(void *context, StrView name, CAstMacroValue *out) {
    const CAstMacroValue *event = strmap_get(context, name);
    if (!event) return false;
    *out = *event;
    return true;
}

static CAstTruth arm_truth(const CAstPpDirective *directive, StrMap *macros) {
    const CAstDirectiveKind kind = directive->kind;
    if (kind != C_AST_PP_IFDEF && kind != C_AST_PP_IFNDEF &&
        !(kind == C_AST_PP_ELIFDEF && sv_eq_cstr(directive->keyword, "elifdef"))) {
        return c_ast_condition(directive->text, macro_lookup, macros);
    }
    Str condition = str_from(kind == C_AST_PP_IFNDEF ? SV_LIT("!defined(") : SV_LIT("defined("));
    str_append(&condition, directive->name);
    str_push(&condition, ')');
    const CAstTruth truth = c_ast_condition(str_view(&condition), macro_lookup, macros);
    str_free(&condition);
    return truth;
}

static bool balanced(const CAstPpToken *tokens, size_t first, size_t last) {
    int depth = 0;
    for (size_t i = first; i < last; i++) {
        if (!tokens[i].active || tokens[i].directive >= 0) continue;
        depth += tokens[i].bracket_delta;
        if (depth < 0) return false;
    }
    return depth == 0;
}

static size_t choose_arm(const Group *group, const CAstPpToken *tokens) {
    size_t first = 0;
    while (first < group->arms.len && group->arms.items[first].truth == C_AST_FALSE) first++;
    if (first == group->arms.len || group->has_else || group->arms.items[first].truth == C_AST_TRUE) return first;
    // Unknown groups without an explicit else can fall back to an empty
    // arm. Prefer an arm only if it leaves the surrounding brackets balanced.
    for (size_t i = first; i < group->arms.len; i++) {
        const Arm *arm = &group->arms.items[i];
        if (arm->truth != C_AST_FALSE && balanced(tokens, arm->first, arm->last)) return i;
    }
    return group->arms.len;
}

static size_t next_directive(const Group *group, size_t index, size_t close) {
    return index + 1 < group->arms.len ? group->arms.items[index + 1].directive : close;
}

static void close_group(Group *group, CAstPpToken *tokens, CAstPpDirective *directives,
                        const TokenRange *ranges, size_t close) {
    for (size_t i = 0; i < group->arms.len; i++) {
        Arm *arm = &group->arms.items[i];
        arm->first = ranges[arm->directive].end;
        arm->last = ranges[next_directive(group, i, close)].first;
    }
    const size_t chosen = choose_arm(group, tokens);
    const int start = (int)group->arms.items[0].directive;
    for (size_t i = 0; i < group->arms.len; i++) {
        const Arm *arm = &group->arms.items[i];
        CAstPpDirective *directive = &directives[arm->directive];
        directive->taken = i == chosen;
        directive->group_start = start;
        directive->matching_end = (int)close;
        if (directive->taken) continue;
        for (size_t t = arm->first; t < arm->last; t++) tokens[t].active = false;
        const size_t next = next_directive(group, i, close);
        for (size_t d = arm->directive + 1; d < next; d++) directives[d].active = false;
    }
    directives[close].group_start = start;
    directives[close].matching_end = (int)close;
    array_free(&group->arms);
}

static void issue(CAstPpError error, void *context, const CAstPpDirective *directive,
                  int width, const char *code, StrView message) {
    if (!error) return;
    const CPos end = {directive->start.line, directive->start.col + width};
    error(context, (CAstLexSpan){directive->start, end}, code, message);
}

static void directive_issue(CAstPpError error, void *context, const CAstPpDirective *directive,
                            const char *code, StrView suffix) {
    if (!error) return;
    Str note = str_from(SV_LIT("`#"));
    str_append(&note, directive->keyword);
    str_append(&note, suffix);
    issue(error, context, directive, 1 + (int)directive->keyword.len, code, str_view(&note));
    str_free(&note);
}

void c_ast_select_arms(CAstPpToken *tokens, size_t token_count, CAstPpDirective *directives,
                       size_t directive_count, CAstPpError error, void *context) {
    if (!directive_count) return;
    TokenRange *ranges = xcalloc(directive_count, sizeof *ranges);
    for (size_t i = 0; i < directive_count; i++) ranges[i].first = token_count;
    for (size_t i = 0; i < token_count; i++) {
        const int d = tokens[i].directive;
        if (d < 0 || (size_t)d >= directive_count) continue;
        if (ranges[d].first == token_count) ranges[d].first = i;
        ranges[d].end = i + 1;
    }

    StrMap macros;
    strmap_init(&macros, sizeof(CAstMacroValue));
    Groups stack = ARRAY_INIT;
    for (size_t i = 0; i < directive_count; i++) {
        const CAstPpDirective *d = &directives[i];
        // Use the latest earlier definition or undefinition regardless
        // of its arm. Arm activity itself depends on these lookups.
        switch (d->kind) {
            case C_AST_PP_DEFINE:
            case C_AST_PP_UNDEF:
                if (d->name.len) {
                    CAstMacroValue *slot = strmap_put(&macros, d->name, NULL);
                    *slot = (CAstMacroValue){d->kind == C_AST_PP_DEFINE, d->function_like, d->body};
                }
                break;
            case C_AST_PP_IF:
            case C_AST_PP_IFDEF:
            case C_AST_PP_IFNDEF: {
                Group group = {0};
                array_push(&group.arms, ((Arm){.directive = i, .truth = arm_truth(d, &macros)}));
                array_push(&stack, group);
                break;
            }
            case C_AST_PP_ELIF:
            case C_AST_PP_ELIFDEF:
                if (stack.len) {
                    Group *group = &array_last(&stack);
                    array_push(&group->arms, ((Arm){.directive = i, .truth = arm_truth(d, &macros)}));
                } else {
                    directive_issue(error, context, d, "pp-stray-elif", SV_LIT("` without a matching `#if`"));
                }
                break;
            case C_AST_PP_ELSE: {
                if (!stack.len) {
                    issue(error, context, d, 5, "pp-stray-else", SV_LIT("`#else` without a matching `#if`"));
                    break;
                }
                Group *group = &array_last(&stack);
                if (group->has_else) {
                    issue(error, context, d, 5, "pp-duplicate-else", SV_LIT("This conditional already has an `#else`"));
                }
                CAstTruth truth = C_AST_TRUE;
                for (size_t arm = 0; arm < group->arms.len; arm++) {
                    if (group->arms.items[arm].truth != C_AST_FALSE) {
                        truth = C_AST_UNKNOWN;
                        break;
                    }
                }
                array_push(&group->arms, ((Arm){.directive = i, .truth = truth}));
                group->has_else = true;
                break;
            }
            case C_AST_PP_ENDIF:
                if (stack.len) {
                    Group group = array_pop(&stack);
                    close_group(&group, tokens, directives, ranges, i);
                } else {
                    issue(error, context, d, 6, "pp-stray-endif", SV_LIT("`#endif` without a matching `#if`"));
                }
                break;
            default:
                break;
        }
    }

    // Leave unclosed groups active so incomplete buffers remain parseable.
    while (stack.len) {
        Group group = array_pop(&stack);
        const CAstPpDirective *open = &directives[group.arms.items[0].directive];
        directive_issue(error, context, open, "pp-unterminated-if", SV_LIT("` is never closed by an `#endif`"));
        array_free(&group.arms);
    }
    array_free(&stack);
    strmap_free(&macros);
    free(ranges);
}

int c_ast_bracket_delta(CAstTokenKind kind, StrView text) {
    if (kind != C_AST_PUNCT || text.len != 1) return 0;
    switch (text.ptr[0]) {
        case '{': case '(': case '[': return 1;
        case '}': case ')': case ']': return -1;
        default: return 0;
    }
}

void c_ast_bracket_depth(const CAstPpToken *tokens, size_t token_count, int *depth, size_t line_count) {
    size_t line = 0;
    int current = 0;
    for (size_t i = 0; i < token_count; i++) {
        const CAstPpToken *token = &tokens[i];
        while (line < line_count && token->line >= 0 && line <= (size_t)token->line) depth[line++] = current;
        if (!token->active || token->directive >= 0) continue;
        current += token->bracket_delta;
        if (current < 0) current = 0;
    }
    while (line < line_count) depth[line++] = current;
}

void c_ast_check_directive(const CAstPpDirective *directive, StrView header, CAstPpError error, void *context) {
    if (!error) return;
    switch (directive->kind) {
        case C_AST_PP_UNKNOWN: {
            Str message = str_from(SV_LIT("`"));
            str_append(&message, directive->keyword);
            str_append(&message, SV_LIT("` is not a preprocessor directive"));
            issue(error, context, directive, 1 + (int)directive->keyword.len, "unknown-directive", str_view(&message));
            str_free(&message);
            break;
        }
        case C_AST_PP_INCLUDE:
        case C_AST_PP_EMBED:
            if (!directive->text.len) {
                directive_issue(error, context, directive, "bad-include", SV_LIT("` needs a header name"));
            } else if (!header.len) {
                const char first = directive->text.ptr[0];
                if (first != '<' && first != '"') {
                    directive_issue(error, context, directive, "bad-include",
                                    SV_LIT("` needs `<header.h>` or `\"header.h\"`"));
                } else {
                    Str message = str_from(SV_LIT("This `#"));
                    str_append(&message, directive->keyword);
                    str_append(&message, SV_LIT("` target is never closed"));
                    issue(error, context, directive, 1 + (int)directive->keyword.len,
                          "bad-include", str_view(&message));
                    str_free(&message);
                }
            }
            break;
        case C_AST_PP_DEFINE:
        case C_AST_PP_UNDEF:
        case C_AST_PP_IFDEF:
        case C_AST_PP_IFNDEF:
            if (!directive->name.len) {
                directive_issue(error, context, directive, "directive-no-name", SV_LIT("` needs a macro name"));
            }
            break;
        case C_AST_PP_IF:
        case C_AST_PP_ELIF:
            if (!directive->text.len) {
                directive_issue(error, context, directive, "directive-no-condition", SV_LIT("` needs a condition"));
            }
            break;
        default:
            break;
    }
}
