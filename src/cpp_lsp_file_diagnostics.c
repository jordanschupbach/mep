#include "cpp_lsp_file_diagnostics.h"

#include "base/sort.h"
#include "cpp_lsp_lookup.h"
#include "cpp_lsp_vocab.h"

CppDiagnosticSeverity cpp_lsp_parse_severity(StrView code) {
    if (sv_eq_cstr(code, "pp-macro-redefined") || sv_eq_cstr(code, "pp-warning") ||
        sv_eq_cstr(code, "pp-unknown-directive")) return CPP_DIAG_WARNING;
    return CPP_DIAG_ERROR;
}

void cpp_lsp_append_diagnostic(CppDiagnosticRecords *out, StrView code, StrView message, CppPos pos,
                               int length, CppDiagnosticSeverity severity) {
    const CppDiagnosticRecord record = {
        .pos = pos, .col_end = pos.col + (length > 0 ? length : 1), .severity = severity,
        .code = str_from(code), .message = str_from(message),
    };
    array_push(out, record);
}

bool cpp_lsp_append_parse_error(CppDiagnosticRecords *out, StrView code, StrView message, CppPos start, CppPos end) {
    const int length = start.line == end.line ? end.col - start.col : 1;
    const CppDiagnosticSeverity severity = cpp_lsp_parse_severity(code);
    cpp_lsp_append_diagnostic(out, code, message, start, length, severity);
    return severity == CPP_DIAG_WARNING || sv_eq_cstr(code, "pp-error");
}

static int compare_diagnostics(const void *left, const void *right, void *context) {
    (void)context;
    const CppDiagnosticRecord *a = left, *b = right;
    if (a->pos.line != b->pos.line) return a->pos.line < b->pos.line ? -1 : 1;
    return (a->pos.col > b->pos.col) - (a->pos.col < b->pos.col);
}

void cpp_lsp_sort_diagnostics(CppDiagnosticRecords *out) {
    sort_stable(out->items, out->len, sizeof *out->items, compare_diagnostics, NULL);
}

void cpp_lsp_free_diagnostics(CppDiagnosticRecords *out) {
    for (size_t i = 0; i < out->len; i++) {
        str_free(&out->items[i].code);
        str_free(&out->items[i].message);
    }
    array_free(out);
}

void cpp_lsp_count_symbol_names(StrMap *out, const void *symbols, size_t count, CppDiagnosticSymbolName read) {
    strmap_init(out, sizeof(size_t));
    for (size_t i = 0; i < count; i++) {
        size_t *tally = strmap_put(out, read(symbols, i), NULL);
        ++*tally;
    }
}

size_t cpp_lsp_symbol_name_count(const StrMap *counts, StrView name) {
    const size_t *count = strmap_get(counts, name);
    return count ? *count : 0;
}

void cpp_lsp_check_nullptr(const void *tokens, size_t count, CppDiagnosticToken read,
                            void *context, CppDiagnosticReport report) {
    size_t nullptr_count = 0;
    typedef ARRAY(CppPos) Positions;
    Positions nulls = {0};
    for (size_t i = 0; i < count; i++) {
        const CppPpExpandToken token = read(tokens, i);
        if (token.lex.kind == CPP_LEX_KEYWORD && sv_eq_cstr(token.lex.text, "nullptr")) nullptr_count++;
        if (token.lex.kind == CPP_LEX_IDENT && !token.from_macro && sv_eq_cstr(token.lex.text, "NULL")) {
            array_push(&nulls, token.lex.start);
        }
    }
    if (nulls.len <= nullptr_count) {
        for (size_t i = 0; i < nulls.len; i++) {
            report(context, "prefer-nullptr", SV_LIT("This file uses `nullptr` elsewhere; `NULL` is a macro for 0"),
                   nulls.items[i], 4, CPP_DIAG_HINT);
        }
    }
    array_free(&nulls);
}

void cpp_lsp_check_line_length(const StrView *lines, size_t count, int max_columns,
                                void *context, CppDiagnosticReport report) {
    if (max_columns <= 0) return;
    Str message = {0};
    for (size_t i = 0; i < count; i++) {
        const size_t length = lines[i].len;
        if ((int)length <= max_columns) continue;
        str_clear(&message);
        str_appendf(&message, "Line is %zu columns, over the %d this project asked for", length, max_columns);
        report(context, "line-too-long", str_view(&message), (CppPos){(int)i, max_columns},
               (int)length - max_columns, CPP_DIAG_HINT);
    }
    str_free(&message);
}

void cpp_lsp_check_includes(const void *includes, size_t count, CppDiagnosticInclude read, bool configured,
                             void *context, CppDiagnosticReport report) {
    // A resolved quoted include is evidence that the search paths fit this file.
    bool resolved = false;
    for (size_t i = 0; i < count; i++) {
        const CppIncludeDiagnosticView entry = read(includes, i);
        if (!entry.angled && entry.resolved) {
            resolved = true;
            break;
        }
    }
    if (!resolved) return;

    Str message = {0};
    for (size_t i = 0; i < count; i++) {
        const CppIncludeDiagnosticView entry = read(includes, i);
        if (entry.angled || entry.resolved) continue;
        str_clear(&message);
        str_append_cstr(&message, "Cannot find \"");
        str_append(&message, entry.header);
        str_append_cstr(&message, "\" next to this file");
        str_append_cstr(&message, configured ? " or in the configured include directories"
                                             : " (set `includeDirs` if it lives elsewhere)");
        const int length = entry.end > entry.start ? entry.end - entry.start : 1;
        report(context, "include-not-found", str_view(&message), (CppPos){entry.line, entry.start}, length,
               configured ? CPP_DIAG_WARNING : CPP_DIAG_HINT);
    }
    str_free(&message);
}

void cpp_lsp_check_include_guard(const void *directives, size_t count, CppDiagnosticDirective read,
                                  void *context, CppDiagnosticReport report) {
    for (size_t i = 0; i < count; i++) {
        const CppGuardDirectiveView directive = read(directives, i);
        if (directive.kind == CPP_PP_PRAGMA && sv_eq_cstr(directive.name, "once")) return;
        if (directive.kind != CPP_PP_IFNDEF || directive.depth != 0 || directive.end_directive_line < 0) continue;
        for (size_t j = 0; j < count; j++) {
            const CppGuardDirectiveView define = read(directives, j);
            if (define.kind == CPP_PP_DEFINE && sv_eq(define.name, directive.name)) return;
        }
    }
    report(context, "missing-include-guard",
           SV_LIT("This header has no include guard: add `#pragma once`, or an `#ifndef`/`#define` pair around it"),
           (CppPos){0}, 1, CPP_DIAG_HINT);
}

void cpp_lsp_report_header_using(StrView name, CppPos pos, void *context, CppDiagnosticReport report) {
    Str message = str_from(SV_LIT("`using namespace "));
    str_append(&message, name);
    str_append_cstr(&message, ";` at file scope in a header leaks into every file that includes it");
    report(context, "using-namespace-in-header", str_view(&message), pos, (int)name.len + 16, CPP_DIAG_WARNING);
    str_free(&message);
}

static const void *condition_of(const void *node, CppAstExprAccess access) {
    const CppAstExprView stmt = access.read(node);
    if (stmt.kind == CPP_NODE_If) return stmt.child_count > 1 ? access.child(node, 1) : NULL;
    if (stmt.kind == CPP_NODE_While || stmt.kind == CPP_NODE_DoWhile) {
        return stmt.child_count ? access.child(node, 0) : NULL;
    }
    return NULL;
}

void cpp_lsp_check_condition_assignment(const void *node, CppAstExprAccess access,
                                         void *context, CppDiagnosticReport report) {
    const void *condition = condition_of(node, access);
    if (!condition) return;
    const CppAstExprView expr = access.read(condition);
    if (expr.kind != CPP_NODE_Binary || !sv_eq_cstr(expr.name, "=")) return;
    const CppPos pos = expr.name_pos.line || expr.name_pos.col ? expr.name_pos : expr.start;
    report(context, "assignment-in-condition",
           SV_LIT("Assignment used as a condition: write `==` to compare, or wrap it in another pair of parentheses "
                  "to say the assignment is intended"),
           pos, 1, CPP_DIAG_WARNING);
}

void cpp_lsp_check_duplicate_conditions(const void *node, CppAstExprAccess access,
                                         void *context, CppDiagnosticReport report) {
    StrMap seen;
    strmap_init(&seen, sizeof(int));
    for (int guard = 0; node && guard < 200 && access.read(node).kind == CPP_NODE_If; guard++) {
        const void *condition = condition_of(node, access);
        Str spelled = cpp_ast_render_expression(condition, access);
        if (spelled.len && !cpp_ast_has_side_effect(condition, access)) {
            const CppPos pos = access.read(condition).start;
            bool added;
            int *first_line = strmap_put(&seen, str_view(&spelled), &added);
            if (!added) {
                Str message = {0};
                str_appendf(&message, "This condition is the same as the one on line %lld, so this branch never runs",
                            (long long)*first_line + 1);
                report(context, "duplicate-condition", str_view(&message), pos, 1, CPP_DIAG_WARNING);
                str_free(&message);
                str_free(&spelled);
                break;
            }
            *first_line = pos.line;
        }
        str_free(&spelled);
        node = access.else_branch(node);
    }
    strmap_free(&seen);
}

static bool pure_operator(StrView name) {
    static const char *const ops[] = {"==", "!=", "<", ">", "<=", ">=", "&&", "||",
                                     "+", "-", "*", "/", "%", "&", "|", "^"};
    for (size_t i = 0; i < sizeof ops / sizeof ops[0]; i++) {
        if (sv_eq_cstr(name, ops[i])) return true;
    }
    return false;
}

void cpp_lsp_check_expression_statement(const void *node, CppAstExprAccess access,
                                         void *context, CppDiagnosticReport report) {
    if (!access.read(node).child_count) return;
    const void *child = access.child(node, 0);
    if (!child) return;
    const CppAstExprView expr = access.read(child);
    if (expr.kind != CPP_NODE_Binary) return;

    if (sv_eq_cstr(expr.name, "=") && expr.child_count >= 2) {
        Str left = cpp_ast_render_expression(access.child(child, 0), access);
        Str right = cpp_ast_render_expression(access.child(child, 1), access);
        if (left.len && sv_eq(str_view(&left), str_view(&right))) {
            Str message = str_from(SV_LIT("'"));
            str_append(&message, str_view(&left));
            str_append_cstr(&message, "' is assigned to itself");
            report(context, "self-assignment", str_view(&message), expr.start, (int)left.len, CPP_DIAG_WARNING);
            str_free(&message);
        }
        str_free(&right);
        str_free(&left);
    } else if (pure_operator(expr.name) && !cpp_ast_has_side_effect(child, access)) {
        Str message = str_from(SV_LIT("This expression is computed and thrown away; did you mean `=` rather than `"));
        str_append(&message, expr.name);
        str_append_cstr(&message, "`?");
        report(context, "expression-has-no-effect", str_view(&message), expr.start, 1, CPP_DIAG_WARNING);
        str_free(&message);
    }
}

void cpp_lsp_check_empty_body(CppNodeKind kind, const void *body, CppAstExprAccess access,
                               void *context, CppDiagnosticReport report) {
    if (!body) return;
    const CppAstExprView stmt = access.read(body);
    if (stmt.kind != CPP_NODE_Empty) return;
    const char *what = kind == CPP_NODE_If ? "if" : "while";
    Str message = {0};
    str_appendf(&message, "This `%s` has an empty body: the `;` ends it, and the block below runs either way", what);
    report(context, "empty-body", str_view(&message), stmt.start, 1, CPP_DIAG_WARNING);
    str_free(&message);
}

static bool terminates_statement(const void *node, CppAstExprView stmt, CppAstExprAccess access) {
    switch (stmt.kind) {
        case CPP_NODE_Return:
        case CPP_NODE_CoReturn:
        case CPP_NODE_Break:
        case CPP_NODE_Continue:
        case CPP_NODE_Goto:
            return true;
        case CPP_NODE_ExprStmt: {
            const void *expr = stmt.child_count ? access.child(node, 0) : NULL;
            return expr && access.read(expr).kind == CPP_NODE_Throw;
        }
        default:
            return false;
    }
}

void cpp_lsp_check_unreachable(const void *body, size_t count, CppDiagnosticStatement statement,
                               CppAstExprAccess access, void *context, CppDiagnosticReport report) {
    for (size_t i = 0; i + 1 < count; i++) {
        const void *node = statement(body, i);
        if (!node) continue;
        const CppAstExprView stmt = access.read(node);
        if (!terminates_statement(node, stmt, access)) continue;
        const void *next = statement(body, i + 1);
        if (!next) continue;
        const CppAstExprView following = access.read(next);
        switch (following.kind) {
            // Labels can be reached from elsewhere. Keep declarations and empty statements quiet.
            case CPP_NODE_Label:
            case CPP_NODE_Case:
            case CPP_NODE_Default:
            case CPP_NODE_Empty:
            case CPP_NODE_Class:
            case CPP_NODE_Function:
            case CPP_NODE_DeclStmt:
                continue;
            default:
                break;
        }
        Str message = {0};
        str_appendf(&message, "This statement cannot be reached: the one on line %lld always leaves",
                    (long long)stmt.start.line + 1);
        report(context, "unreachable-code", str_view(&message), following.start, 1, CPP_DIAG_WARNING);
        str_free(&message);
        return;
    }
}

void cpp_lsp_check_destructor(StrView name, CppPos pos, const void *members, size_t count,
                               CppDiagnosticMethod read, void *context, CppDiagnosticReport report) {
    bool has_virtual = false;
    CppDiagnosticMethodView destructor = {0};
    for (size_t i = 0; i < count; i++) {
        const CppDiagnosticMethodView method = read(members, i);
        if (!method.function) continue;
        if (method.is_virtual || method.is_pure) has_virtual = true;
        if (sv_starts_with(method.name, SV_LIT("~"))) destructor = method;
    }
    if (!has_virtual || destructor.is_virtual || sv_eq_cstr(destructor.access, "private") ||
        sv_eq_cstr(destructor.access, "protected")) return;
    Str message = str_from(SV_LIT("'"));
    str_append(&message, name);
    str_append_cstr(&message, "' has virtual functions but ");
    str_append_cstr(&message, destructor.function ? "a public non-virtual destructor" : "no destructor");
    str_append_cstr(&message, ": deleting a derived object through a base pointer would be undefined");
    report(context, "non-virtual-destructor", str_view(&message), pos, name.len ? (int)name.len : 1, CPP_DIAG_WARNING);
    str_free(&message);
}

void cpp_lsp_check_init_order(const void *node, CppAstExprAccess access, const void *fields, size_t field_count,
                              CppDiagnosticFieldName read_field, void *context, CppDiagnosticReport report) {
    StrMap field_order;
    strmap_init(&field_order, sizeof(size_t));
    for (size_t i = 0; i < field_count; i++) {
        const StrView name = read_field(fields, i);
        if (name.ptr) *(size_t *)strmap_put(&field_order, name, NULL) = i;
    }
    const CppAstExprView constructor = access.read(node);
    size_t previous = 0;
    StrView previous_name = {0};
    for (size_t i = 1; i < constructor.child_count; i++) {
        const void *child = access.child(node, i);
        if (!child) continue;
        const CppAstExprView initializer = access.read(child);
        if (initializer.kind != CPP_NODE_MemberInit) continue;
        const size_t *rank = strmap_get(&field_order, initializer.name);
        if (!rank) continue;
        if (*rank < previous) {
            Str message = str_from(SV_LIT("'"));
            str_append(&message, initializer.name);
            str_append_cstr(&message, "' is initialized after '");
            str_append(&message, previous_name);
            str_append_cstr(&message, "' here, but declared before it: members are initialized in declaration order");
            report(context, "member-init-order", str_view(&message), initializer.name_pos,
                   (int)initializer.name.len, CPP_DIAG_WARNING);
            str_free(&message);
            break;
        }
        previous = *rank;
        previous_name = initializer.name;
    }
    strmap_free(&field_order);
}

void cpp_lsp_check_call_arity(StrView name, CppPos pos, size_t given, const void *params, size_t count,
                              CppDiagnosticReadParameter read, const void *index, int scope,
                              CppDiagnosticKnownType known_type, void *context, CppDiagnosticReport report) {
    size_t required = 0, accepted = 0;
    for (size_t i = 0; i < count; i++) {
        const CppDiagnosticParameter param = read(params, i);
        if (!param.present) continue;
        if (param.variadic) return;
        if (param.unnamed) {
            const StrView base = param.type.base.len ? param.type.base : param.type.spelling;
            // An unknown unnamed type may be the argument to a variable initializer.
            if (base.len && !cpp_lex_fundamental_type(base) && !known_type(index, scope, base)) return;
            if (count == 1 && !given) {
                Str type = cpp_ast_type_text(param.type);
                const bool empty_list = sv_eq_cstr(str_view(&type), "void");
                str_free(&type);
                if (empty_list) return;
            }
        }
        accepted++;
        if (!param.has_default) required++;
    }
    if (given >= required && given <= accepted) return;

    Str message = str_from(SV_LIT("'"));
    str_append(&message, name);
    str_appendf(&message, "' takes %zu", required);
    if (required != accepted) str_appendf(&message, " to %zu", accepted);
    str_appendf(&message, " argument%s, but %zu %s given", accepted == 1 ? "" : "s",
                given, given == 1 ? "was" : "were");
    report(context, "wrong-argument-count", str_view(&message), pos, (int)name.len, CPP_DIAG_WARNING);
    str_free(&message);
}

static void append_name_suggestion(Str *message, CppNameDiagnosticView input, int scope, StrView name) {
    Str suggestion = input.suggest(input.context, scope, name);
    if (suggestion.len) {
        str_append_cstr(message, "; did you mean '");
        str_append(message, str_view(&suggestion));
        str_append_cstr(message, "'?");
    }
    str_free(&suggestion);
}

void cpp_lsp_check_missing_members(CppNameDiagnosticView input, void *context, CppDiagnosticReport report) {
    Str message = {0};
    for (size_t i = 0; i < input.count; i++) {
        const CppNameOccurrence entry = input.read(input.context, i);
        if (!entry.member || entry.symbol >= 0 || entry.owner_type < 0) continue;
        const CppMemberOwnerView owner = input.owner(input.context, entry.owner_type);
        if (!owner.complete) continue;
        str_clear(&message);
        str_push(&message, '\'');
        str_append(&message, owner.name);
        str_append_cstr(&message, "' has no member '");
        str_append(&message, entry.name);
        str_push(&message, '\'');
        append_name_suggestion(&message, input, owner.child_scope, entry.name);
        report(context, "no-such-member", str_view(&message), entry.pos, entry.length, CPP_DIAG_WARNING);
    }
    str_free(&message);
}

void cpp_lsp_check_undefined_names(CppNameDiagnosticView input, void *context, CppDiagnosticReport report) {
    StrMap unknown;
    strmap_init(&unknown, sizeof(CppNameOccurrence));
    // Six distinct unresolved names usually indicate missing project context.
    for (size_t i = 0; i < input.count && strmap_len(&unknown) < 6; i++) {
        const CppNameOccurrence entry = input.read(input.context, i);
        if (entry.symbol >= 0 || entry.member || entry.declaration || !entry.name.len) continue;
        if (cpp_lex_keyword(entry.name) || cpp_lsp_is_known_name(entry.name) || input.is_macro(input.context, entry.name)) {
            continue;
        }
        bool added;
        CppNameOccurrence *first = strmap_put(&unknown, entry.name, &added);
        if (added) *first = entry;
    }

    const size_t count = strmap_len(&unknown);
    if (count && count < 6) {
        size_t *order = strmap_sorted_order(&unknown);
        Str message = {0};
        for (size_t i = 0; i < count; i++) {
            const CppNameOccurrence *entry = strmap_value_at(&unknown, order[i]);
            str_clear(&message);
            str_push(&message, '\'');
            str_append(&message, entry->name);
            str_append_cstr(&message, "' is not declared in this file");
            append_name_suggestion(&message, input, -1, entry->name);
            report(context, "undefined-name", str_view(&message), entry->pos, entry->length, CPP_DIAG_WARNING);
        }
        str_free(&message);
        free(order);
    }
    strmap_free(&unknown);
}

static bool scalar_binding(CppBindingDiagnosticInput input, CppBindingDiagnosticView binding) {
    if (binding.ptr_depth > 0) return true;
    const StrView type = binding.type_base;
    if (!type.len) return false;
    return cpp_lex_fundamental_type(type) || sv_eq_cstr(type, "size_t") || sv_eq_cstr(type, "ptrdiff_t") ||
           input.enum_type(input.context, binding.scope, type);
}

static bool inside_anonymous_namespace(CppBindingDiagnosticInput input, int scope) {
    for (int guard = 0; scope >= 0 && guard < 100; guard++) {
        const CppBindingScopeView here = input.scope(input.context, scope);
        if (here.anonymous_namespace) return true;
        scope = here.parent;
    }
    return false;
}

void cpp_lsp_check_unused_bindings(CppBindingDiagnosticInput input, void *context, CppDiagnosticReport report) {
    Str message = {0};
    for (size_t i = 0; i < input.count; i++) {
        const CppBindingDiagnosticView binding = input.binding(input.context, i);
        if (binding.external || binding.from_macro || binding.reads > 0 || binding.address_taken ||
            !binding.name.len || sv_eq_cstr(binding.name, "_") || binding.maybe_unused) continue;
        const char *code, *suffix;
        if (binding.variable && input.scope(input.context, binding.scope).local) {
            // Objects may do useful work in their destructors. Assigning through a reference also counts as use.
            if (binding.is_static || binding.is_extern || (binding.is_ref && binding.writes > 0) ||
                !scalar_binding(input, binding)) continue;
            code = "unused-variable";
            suffix = binding.writes > 0 ? "' is assigned and never read" : "' is declared and never read";
        } else if (binding.function && binding.definition && !input.header) {
            if (binding.is_template || sv_eq_cstr(binding.name, "main") ||
                sv_starts_with(binding.name, SV_LIT("operator")) || input.repeated(input.context, binding.name)) {
                continue;
            }
            if (!binding.is_static && !inside_anonymous_namespace(input, binding.scope)) continue;
            code = "unused-function";
            suffix = "' is defined here and never used in this file";
        } else {
            continue;
        }
        str_clear(&message);
        str_push(&message, '\'');
        str_append(&message, binding.name);
        str_append_cstr(&message, suffix);
        report(context, code, str_view(&message), binding.pos, (int)binding.name.len, CPP_DIAG_WARNING);
    }
    str_free(&message);
}

static bool shadowed_local(CppBindingDiagnosticInput input, int scope, CppBindingDiagnosticView binding, CppPos *pos) {
    for (int guard = 0; scope >= 0 && guard < 100; guard++) {
        const CppBindingScopeView here = input.scope(input.context, scope);
        if (!here.local) return false;
        for (size_t i = 0; i < here.symbol_count; i++) {
            const CppBindingDiagnosticView candidate = input.binding(input.context, (size_t)here.symbols[i]);
            if ((!candidate.variable && !candidate.parameter) || !sv_eq(candidate.name, binding.name) ||
                !cpp_lex_pos_less(candidate.pos, binding.pos)) continue;
            *pos = candidate.pos;
            return true;
        }
        scope = here.parent;
    }
    return false;
}

void cpp_lsp_check_shadowing(CppBindingDiagnosticInput input, void *context, CppDiagnosticReport report) {
    Str message = {0};
    for (size_t i = 0; i < input.count; i++) {
        const CppBindingDiagnosticView binding = input.binding(input.context, i);
        if ((!binding.variable && !binding.parameter) || binding.external ||
            !binding.name.len || sv_eq_cstr(binding.name, "_")) continue;
        const CppBindingScopeView scope = input.scope(input.context, binding.scope);
        if (!scope.local || scope.lambda) continue;
        CppPos previous;
        if (!shadowed_local(input, scope.parent, binding, &previous)) continue;
        str_clear(&message);
        str_push(&message, '\'');
        str_append(&message, binding.name);
        str_appendf(&message, "' shadows the one declared on line %lld", (long long)previous.line + 1);
        report(context, "shadowed-declaration", str_view(&message), binding.pos, (int)binding.name.len, CPP_DIAG_WARNING);
    }
    str_free(&message);
}

static void walk_declaration(const void *node, const CppDiagnosticWalk *walk);
static void walk_statement(const void *node, const CppDiagnosticWalk *walk);
static void walk_expression(const void *node, const CppDiagnosticWalk *walk);

static void walk_list(CppDiagnosticNodeList nodes, const CppDiagnosticWalk *walk,
                      void (*visit)(const void *, const CppDiagnosticWalk *)) {
    for (size_t i = 0; i < nodes.count; i++) visit(walk->statement(nodes.data, i), walk);
}

static void walk_children(const void *node, size_t count, const CppDiagnosticWalk *walk,
                          void (*visit)(const void *, const CppDiagnosticWalk *)) {
    for (size_t i = 0; i < count; i++) visit(walk->expr.child(node, i), walk);
}

static void walk_statements(CppDiagnosticNodeList body, const CppDiagnosticWalk *walk) {
    cpp_lsp_check_unreachable(body.data, body.count, walk->statement, walk->expr, walk->context, walk->report);
    walk_list(body, walk, walk_statement);
}

static void walk_declaration(const void *node, const CppDiagnosticWalk *walk) {
    if (!node) return;
    const CppAstExprView decl = walk->expr.read(node);
    switch (decl.kind) {
        case CPP_NODE_Class:
            walk->check_class(walk->context, node);
            walk_list(walk->list(node, CPP_DIAG_BODY), walk, walk_declaration);
            break;
        case CPP_NODE_Namespace:
        case CPP_NODE_LinkageSpec:
            walk_list(walk->list(node, CPP_DIAG_BODY), walk, walk_declaration);
            break;
        case CPP_NODE_Function:
            walk->check_constructor(walk->context, node);
            walk_statements(walk->list(node, CPP_DIAG_BODY), walk);
            walk_list(walk->list(node, CPP_DIAG_HANDLERS), walk, walk_statement);
            break;
        case CPP_NODE_Variable:
        case CPP_NODE_Field:
            walk_children(node, decl.child_count, walk, walk_expression);
            break;
        case CPP_NODE_Friend:
        case CPP_NODE_DeclStmt:
            walk_children(node, decl.child_count, walk, walk_declaration);
            break;
        default:
            break;
    }
}

static void walk_statement(const void *node, const CppDiagnosticWalk *walk) {
    if (!node) return;
    const CppAstExprView stmt = walk->expr.read(node);
    switch (stmt.kind) {
        case CPP_NODE_Compound:
            walk_statements(walk->list(node, CPP_DIAG_BODY), walk);
            break;
        case CPP_NODE_If:
        case CPP_NODE_While:
        case CPP_NODE_DoWhile: {
            const CppDiagnosticNodeList body = walk->list(node, CPP_DIAG_BODY);
            cpp_lsp_check_condition_assignment(node, walk->expr, walk->context, walk->report);
            if (body.count == 1) {
                cpp_lsp_check_empty_body(stmt.kind, walk->statement(body.data, 0), walk->expr,
                                         walk->context, walk->report);
            }
            if (stmt.kind == CPP_NODE_If) {
                cpp_lsp_check_duplicate_conditions(node, walk->expr, walk->context, walk->report);
            }
            walk_children(node, stmt.child_count, walk, walk_expression);
            walk_statements(body, walk);
            if (stmt.kind == CPP_NODE_If) walk_statements(walk->list(node, CPP_DIAG_ELSE), walk);
            break;
        }
        case CPP_NODE_For:
        case CPP_NODE_RangeFor:
        case CPP_NODE_Switch:
        case CPP_NODE_Case:
        case CPP_NODE_Default:
        case CPP_NODE_Try:
        case CPP_NODE_Catch:
        case CPP_NODE_Label:
            walk_children(node, stmt.child_count, walk, walk_expression);
            walk_statements(walk->list(node, CPP_DIAG_BODY), walk);
            walk_list(walk->list(node, CPP_DIAG_HANDLERS), walk, walk_statement);
            break;
        case CPP_NODE_ExprStmt:
            cpp_lsp_check_expression_statement(node, walk->expr, walk->context, walk->report);
            walk_children(node, stmt.child_count, walk, walk_expression);
            walk_statements(walk->list(node, CPP_DIAG_BODY), walk);
            break;
        case CPP_NODE_DeclStmt:
            walk_children(node, stmt.child_count, walk, walk_declaration);
            break;
        case CPP_NODE_Return:
        case CPP_NODE_CoReturn:
            walk_children(node, stmt.child_count, walk, walk_expression);
            break;
        default:
            break;
    }
}

static void walk_expression(const void *node, const CppDiagnosticWalk *walk) {
    if (!node) return;
    const CppAstExprView expr = walk->expr.read(node);
    if (expr.kind == CPP_NODE_Call) walk->check_call(walk->context, node);
    if (expr.kind == CPP_NODE_Lambda) walk_statements(walk->list(node, CPP_DIAG_BODY), walk);
    walk_children(node, expr.child_count, walk, walk_expression);
    if (expr.kind != CPP_NODE_Lambda) walk_list(walk->list(node, CPP_DIAG_BODY), walk, walk_statement);
}

void cpp_lsp_walk_diagnostics(const void *unit, const CppDiagnosticWalk *walk) {
    if (unit) walk_list(walk->list(unit, CPP_DIAG_BODY), walk, walk_declaration);
}

void cpp_lsp_run_diagnostics(const CppDiagnosticInput *input, CppDiagnosticRecords *out, bool *tree_is_sound) {
    *tree_is_sound = !input->truncated;
    for (size_t i = 0; i < input->parse_errors.count; i++) {
        const CppDiagnosticParseError error = input->read_error(input->parse_errors.data, i);
        if (!cpp_lsp_append_parse_error(out, error.code, error.message, error.start, error.end)) *tree_is_sound = false;
    }
    void *context = input->walk.context;
    const CppDiagnosticReport report = input->walk.report;
    if (input->check_includes) {
        cpp_lsp_check_includes(input->includes.data, input->includes.count, input->read_include,
                               input->configured_includes, context, report);
    }
    if (input->header && input->unit) {
        const CppDiagnosticNodeList body = input->walk.list(input->unit, CPP_DIAG_BODY);
        if (body.count) {
            cpp_lsp_check_include_guard(input->directives.data, input->directives.count, input->read_directive,
                                       context, report);
        }
        for (size_t i = 0; i < body.count; i++) {
            const void *decl = input->walk.statement(body.data, i);
            if (!decl) continue;
            const CppAstExprView node = input->walk.expr.read(decl);
            if (node.kind == CPP_NODE_UsingDirective) cpp_lsp_report_header_using(node.name, node.start, context, report);
        }
    }
    cpp_lsp_check_unused_bindings(input->bindings, context, report);
    cpp_lsp_check_shadowing(input->bindings, context, report);
    cpp_lsp_walk_diagnostics(input->unit, &input->walk);
    if (*tree_is_sound) {
        cpp_lsp_check_missing_members(input->names, context, report);
        if (!input->partial_context) cpp_lsp_check_undefined_names(input->names, context, report);
    }
    cpp_lsp_check_nullptr(input->tokens.data, input->tokens.count, input->read_token, context, report);
    cpp_lsp_check_line_length(input->lines, input->line_count, input->max_line_length, context, report);
    cpp_lsp_sort_diagnostics(out);
}

typedef struct FileDiagnosticCollector {
    const CppIndexData *index;
    CppDiagnosticRecords records;
    StrMap name_counts;
    bool tree_is_sound;
} FileDiagnosticCollector;

static const CppAstTreeNode *tree_item(const void *items, size_t i) {
    return (const void *)((CppNodeFields *const *)items)[i];
}

static StrView read_symbol_name(const void *symbols, size_t i) {
    return str_view(&((const CppSymbol *)symbols)[i].name);
}

static int compare_parse_errors(const void *left, const void *right, void *context) {
    (void)context;
    const CppPos a = (*(const CppLexError *const *)left)->start;
    const CppPos b = (*(const CppLexError *const *)right)->start;
    return cpp_lex_pos_less(a, b) ? -1 : cpp_lex_pos_less(b, a) ? 1 : 0;
}

typedef ARRAY(const CppLexError *) ParseErrorViews;

static void collect_parse_errors(ParseErrorViews *errors, const CppLexError *source, size_t count) {
    for (size_t i = 0; i < count; ++i) array_push(errors, &source[i]);
}

static CppDiagnosticParseError read_parse_error(const void *errors, size_t i) {
    const CppLexError *error = ((const CppLexError *const *)errors)[i];
    return (CppDiagnosticParseError){sv_from_cstr(error->code), str_view(&error->message), error->start, error->end};
}

static CppIncludeDiagnosticView read_frontend_include(const void *includes, size_t i) {
    const CppFrontendInclude *entry = &((const CppFrontendInclude *)includes)[i];
    return (CppIncludeDiagnosticView){entry->header, entry->line, entry->path_col, entry->path_end,
                                      entry->angled, entry->resolved.len != 0};
}

static CppGuardDirectiveView read_frontend_directive(const void *directives, size_t i) {
    const CppPpDirective *entry = &((const CppPpDirective *)directives)[i];
    return (CppGuardDirectiveView){entry->kind, entry->name, entry->depth, entry->end_directive_line};
}

static CppPpExpandToken read_frontend_token(const void *tokens, size_t i) {
    return ((const CppPpExpandToken *)tokens)[i];
}

static bool maybe_unused_attribute(const CppSymbol *symbol) {
    if (!symbol->node) return false;
    const CppParserNodes *decorators = &symbol->node->decorators;
    for (size_t i = 0; i < decorators->len; ++i) {
        const CppAstTreeNode *attribute = tree_item(decorators->items, i);
        if (attribute && sv_find(str_view(&attribute->name), SV_LIT("maybe_unused"), 0) != SV_NPOS) return true;
    }
    return false;
}

static CppBindingDiagnosticView read_index_binding(const void *context, size_t i) {
    const FileDiagnosticCollector *collector = context;
    const CppSymbol *symbol = &collector->index->symbols.items[i];
    return (CppBindingDiagnosticView){
        .name = str_view(&symbol->name), .type_base = str_view(&symbol->type_base),
        .pos = symbol->pos, .scope = symbol->scope, .reads = symbol->reads, .writes = symbol->writes,
        .ptr_depth = symbol->ptr_depth, .variable = symbol->kind == CPP_SYMBOL_Variable,
        .parameter = symbol->kind == CPP_SYMBOL_Parameter, .function = symbol->kind == CPP_SYMBOL_Function,
        .external = symbol->external, .from_macro = symbol->from_macro, .address_taken = symbol->address_taken,
        .maybe_unused = maybe_unused_attribute(symbol), .is_static = symbol->is_static, .is_extern = symbol->is_extern,
        .is_ref = symbol->is_ref, .definition = symbol->is_definition, .is_template = symbol->is_template,
    };
}

static CppBindingScopeView read_index_scope(const void *context, int id) {
    const FileDiagnosticCollector *collector = context;
    const CppScope *scope = &collector->index->scopes.items[id];
    return (CppBindingScopeView){scope->parent, scope->kind == CPP_SCOPE_BLOCK || scope->kind == CPP_SCOPE_FUNCTION,
                                 scope->kind == CPP_SCOPE_NAMESPACE && !scope->name.len,
                                 scope->lambda, scope->lists.symbols.items, scope->lists.symbols.len};
}

static bool index_enum_type(const void *context, int scope, StrView name) {
    const CppIndexData *index = ((const FileDiagnosticCollector *)context)->index;
    const int id = cpp_index_resolve_type(index, scope, name);
    return id >= 0 && index->symbols.items[id].kind == CPP_SYMBOL_Enum;
}

static bool index_repeated_name(const void *context, StrView name) {
    const FileDiagnosticCollector *collector = context;
    return cpp_lsp_symbol_name_count(&collector->name_counts, name) > 1;
}

static CppNameOccurrence read_index_occurrence(const void *context, size_t i) {
    const CppIndexData *index = context;
    const CppOccurrence *item = &index->occurrences.items[i];
    return (CppNameOccurrence){str_view(&item->name), item->pos, item->length, item->symbol,
                                item->owner_type, item->is_member, item->is_declaration};
}

static bool index_is_source_macro(const void *context, StrView name) {
    const CppIndexData *index = context;
    return cpp_index_source_macro(index, name) != NULL;
}

static Str index_suggest_name(const void *context, int scope, StrView name) {
    return str_from(cpp_index_nearest_name(context, scope, name));
}

static CppMemberOwnerView read_member_owner(const void *context, int id) {
    const CppIndexData *index = context;
    const CppSymbol *owner = &index->symbols.items[id];
    const bool complete = !owner->external && owner->child_scope >= 0 && owner->is_definition &&
                          !owner->is_template && !index->scopes.items[owner->child_scope].lists.unresolved_bases.len;
    return (CppMemberOwnerView){str_view(&owner->name), owner->child_scope, complete};
}

static CppDiagnosticNodeList read_diagnostic_branch(const void *raw, CppDiagnosticBranch branch) {
    const CppAstTreeNode *tree = raw;
    const CppParserNodes *list = branch == CPP_DIAG_BODY ? &tree->body :
                                 branch == CPP_DIAG_ELSE ? &tree->orelse : &tree->handlers;
    return (CppDiagnosticNodeList){list->items, list->len};
}

static const void *read_diagnostic_node(const void *nodes, size_t i) {
    return tree_item(nodes, i);
}

static void collect_file_diagnostic(void *context, const char *code, StrView message, CppPos pos, int length,
                                    CppDiagnosticSeverity severity) {
    FileDiagnosticCollector *collector = context;
    cpp_lsp_append_diagnostic(&collector->records, sv_from_cstr(code), message, pos, length, severity);
}

static CppDiagnosticMethodView read_diagnostic_method(const void *members, size_t i) {
    const CppAstTreeNode *method = tree_item(members, i);
    if (!method || method->fields.kind != CPP_NODE_Function) return (CppDiagnosticMethodView){0};
    return (CppDiagnosticMethodView){str_view(&method->name), str_view(&method->value), true,
                                     method->fields.is_virtual, method->fields.is_pure};
}

static void check_index_class(void *context, const void *raw) {
    const CppAstTreeNode *node = raw;
    // A derived class may inherit a virtual destructor from a base.
    if (!node->fields.is_definition || node->bases.len) return;
    cpp_lsp_check_destructor(str_view(&node->name), node->fields.name_pos, node->body.items, node->body.len,
                             read_diagnostic_method, context, collect_file_diagnostic);
}

typedef struct DiagnosticFields {
    const CppIndexData *index;
    const CppScopeIds *members;
} DiagnosticFields;

static StrView read_diagnostic_field(const void *context, size_t i) {
    const DiagnosticFields *fields = context;
    const CppSymbol *field = &fields->index->symbols.items[fields->members->items[i]];
    return field->kind == CPP_SYMBOL_Field && !field->is_static ? str_view(&field->name) : (StrView){0};
}

static void check_index_constructor(void *context, const void *raw) {
    const CppAstTreeNode *node = raw;
    const FileDiagnosticCollector *collector = context;
    const CppIndexData *index = collector->index;
    if (node->kids.len < 2) return;
    const int scope = cpp_index_initializer_scope(index, node->fields.name_pos);
    if (scope < 0) return;
    const DiagnosticFields fields = {index, &index->scopes.items[scope].lists.symbols};
    cpp_lsp_check_init_order(node, cpp_index_tree_expression_access, &fields, fields.members->len,
                             read_diagnostic_field, context, collect_file_diagnostic);
}

static CppDiagnosticParameter read_diagnostic_parameter(const void *params, size_t i) {
    const CppAstTreeNode *param = tree_item(params, i);
    if (!param) return (CppDiagnosticParameter){0};
    CppDiagnosticParameter result = {
        .present = true, .unnamed = !param->name.len, .variadic = param->fields.is_variadic,
        .has_default = param->kids.len >= 2,
    };
    const CppAstTreeNode *type = param->kids.len ? tree_item(param->kids.items, 0) : NULL;
    if (type) {
        result.type = (CppAstTypeView){str_view(&type->type_text), str_view(&type->type_base),
                                       type->fields.ptr_depth, type->fields.is_ref};
    }
    return result;
}

static bool index_known_type(const void *index, int owner, StrView base) {
    return cpp_index_resolve_type(index, owner, base) >= 0;
}

static void check_index_call(void *context, const void *raw) {
    const CppAstTreeNode *node = raw;
    const FileDiagnosticCollector *collector = context;
    const CppIndexData *index = collector->index;
    if (!collector->tree_is_sound || !node->kids.len) return;
    const CppAstTreeNode *callee = tree_item(node->kids.items, 0);
    if (!callee || callee->fields.kind != CPP_NODE_Id) return;
    const StrView name = str_view(&callee->name);
    if (!name.len || cpp_lsp_symbol_name_count(&collector->name_counts, name) != 1) return;
    const int id = cpp_index_call_diagnostic_target(index, node->fields.start, name);
    if (id < 0) return;
    const CppSymbol *symbol = &index->symbols.items[id];
    const CppParserNodes *params = &symbol->node->params;
    cpp_lsp_check_call_arity(name, callee->fields.name_pos, node->kids.len - 1, params->items,
                            params->len, read_diagnostic_parameter, index, symbol->scope, index_known_type,
                            context, collect_file_diagnostic);
}

CppDiagnosticRecords cpp_lsp_collect_index_diagnostics(const CppIndexData *index, const StrView *lines,
                                                       size_t count, int max_line_length, bool check_includes,
                                                       bool configured_includes) {
    const CppFrontendResult *front = &index->frontend;
    ParseErrorViews errors = {0};
    collect_parse_errors(&errors, front->lex.errors.items, front->lex.errors.len);
    collect_parse_errors(&errors, front->preprocessed.errors.items, front->preprocessed.errors.len);
    collect_parse_errors(&errors, front->parsed.errors.items, front->parsed.errors.len);
    sort_stable(errors.items, errors.len, sizeof *errors.items, compare_parse_errors, NULL);

    FileDiagnosticCollector collector = {.index = index, .tree_is_sound = true};
    cpp_lsp_count_symbol_names(&collector.name_counts, index->symbols.items, index->symbols.len, read_symbol_name);
    const CppDiagnosticInput input = {
        .parse_errors = {errors.items, errors.len}, .includes = {front->includes.items, front->includes.len},
        .directives = {front->preprocessed.directives.items, front->preprocessed.directives.len},
        .tokens = {front->preprocessed.tokens.items, front->preprocessed.tokens.len},
        .read_error = read_parse_error, .read_include = read_frontend_include,
        .read_directive = read_frontend_directive, .read_token = read_frontend_token,
        .bindings = {&collector, index->symbols.len, index->file_is_header, read_index_binding, read_index_scope,
                     index_enum_type, index_repeated_name},
        .names = {index, index->occurrences.len, read_index_occurrence, index_is_source_macro,
                  index_suggest_name, read_member_owner},
        .walk = {cpp_index_tree_expression_access, read_diagnostic_branch, read_diagnostic_node,
                 &collector, collect_file_diagnostic, check_index_class, check_index_constructor, check_index_call},
        .unit = front->parsed.unit, .lines = lines, .line_count = count, .max_line_length = max_line_length,
        .check_includes = check_includes, .configured_includes = configured_includes,
        .header = index->file_is_header, .truncated = index->truncated,
        .partial_context = index->has_unresolved_include || index->has_unknown_using_directive || index->imports_module,
    };
    cpp_lsp_run_diagnostics(&input, &collector.records, &collector.tree_is_sound);
    strmap_free(&collector.name_counts);
    array_free(&errors);
    return collector.records;
}
