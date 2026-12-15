#include "fortran_parse_condition.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

static bool is_letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_name_char(char c) { return is_letter(c) || is_digit(c) || c == '_' || c == '$'; }
static bool is_blank(char c) { return c == ' ' || c == '\t' || c == '\f' || c == '\v' || c == '\r'; }

typedef struct Expr {
    StrView text;
    size_t i;
    bool *certain;
    int depth;
    FortranMacroLookup lookup;
    const void *context;
} Expr;

static long long conditional(Expr *expr);

static void skip_space(Expr *expr) {
    const StrView s = expr->text;
    while (expr->i < s.len && is_blank(s.ptr[expr->i])) expr->i++;
}
static bool eat(Expr *expr, const char *op) {
    const StrView s = expr->text;
    skip_space(expr);
    size_t n = strlen(op);
    if (sv_starts_with(sv_sub(s, expr->i, s.len - expr->i), sv_make(op, n))) {
        // don't split && / || / << / >> / == / <= ...
        if (n == 1 && expr->i + 1 < s.len) {
            char c = op[0], d = s.ptr[expr->i + 1];
            if ((c == '&' && d == '&') || (c == '|' && d == '|') || (c == '<' && (d == '<' || d == '=')) ||
                (c == '>' && (d == '>' || d == '=')) || (c == '!' && d == '=') || (c == '=' && d == '='))
                return false;
        }
        expr->i += n;
        return true;
    }
    return false;
}
static long long primary(Expr *expr) {
    const StrView s = expr->text;
    skip_space(expr);
    if (++expr->depth > 200) return 0;
    if (eat(expr, "(")) {
        long long v = conditional(expr);
        eat(expr, ")");
        expr->depth--;
        return v;
    }
    if (eat(expr, "!")) return !primary(expr);
    if (eat(expr, "~")) return ~primary(expr);
    if (eat(expr, "-")) return (long long)(0u - (unsigned long long)primary(expr));
    if (eat(expr, "+")) return primary(expr);
    if (expr->i < s.len && is_digit(s.ptr[expr->i])) {
        size_t b = expr->i;
        while (expr->i < s.len && (is_name_char(s.ptr[expr->i]))) expr->i++;
        Str number = str_from(sv_sub(s, b, expr->i - b));
        const long long value = strtoll(str_cstr(&number), NULL, 0);
        str_free(&number);
        return value;
    }
    if (expr->i < s.len && s.ptr[expr->i] == '\'') {
        expr->i++;
        long long v = expr->i < s.len ? s.ptr[expr->i] : 0;
        while (expr->i < s.len && s.ptr[expr->i] != '\'') expr->i++;
        if (expr->i < s.len) expr->i++;
        return v;
    }
    if (expr->i < s.len && (is_letter(s.ptr[expr->i]) || s.ptr[expr->i] == '_')) {
        size_t b = expr->i;
        while (expr->i < s.len && is_name_char(s.ptr[expr->i])) expr->i++;
        StrView id = sv_sub(s, b, expr->i - b);
        if (sv_eq(id, SV_LIT("defined"))) {
            skip_space(expr);
            bool paren = eat(expr, "(");
            skip_space(expr);
            size_t nb = expr->i;
            while (expr->i < s.len && is_name_char(s.ptr[expr->i])) expr->i++;
            StrView n = sv_sub(s, nb, expr->i - nb);
            if (paren) eat(expr, ")");
            const FortranMacroValue macro = expr->lookup(expr->context, n);
            if (!macro.defined && !macro.predefined) *expr->certain = false;
            return macro.defined;
        }
        const FortranMacroValue macro = expr->lookup(expr->context, id);
        if (!macro.defined) {
            *expr->certain = false;
            // A function-like use of an unknown name: skip its arguments.
            skip_space(expr);
            if (expr->i < s.len && s.ptr[expr->i] == '(') {
                int d = 0;
                for (; expr->i < s.len; expr->i++) {
                    if (s.ptr[expr->i] == '(') d++;
                    if (s.ptr[expr->i] == ')' && --d == 0) {
                        expr->i++;
                        break;
                    }
                }
            }
            return 0;
        }
        if (expr->depth > 100) return 0;
        Expr sub = *expr;
        sub.text = macro.body;
        sub.i = 0;
        ++sub.depth;
        return sub.text.len ? conditional(&sub) : 0;
    }
    return 0;
}

static long long multiply(Expr *expr) {
    long long v = primary(expr);
    for (;;) {
        if (eat(expr, "*")) v = (long long)((unsigned long long)v * (unsigned long long)primary(expr));
        else if (eat(expr, "/")) {
            long long r = primary(expr);
            v = !r ? 0 : v == LLONG_MIN && r == -1 ? LLONG_MIN : v / r;
        } else if (eat(expr, "%")) {
            long long r = primary(expr);
            v = !r || (v == LLONG_MIN && r == -1) ? 0 : v % r;
        } else return v;
    }
}
static long long add(Expr *expr) {
    long long v = multiply(expr);
    for (;;) {
        if (eat(expr, "+")) v = (long long)((unsigned long long)v + (unsigned long long)multiply(expr));
        else if (eat(expr, "-")) v = (long long)((unsigned long long)v - (unsigned long long)multiply(expr));
        else return v;
    }
}
static long long shift(Expr *expr) {
    long long v = add(expr);
    for (;;) {
        if (eat(expr, "<<")) v = (long long)((unsigned long long)v << (add(expr) & 63));
        else if (eat(expr, ">>")) v = v >> (add(expr) & 63);
        else return v;
    }
}
static long long relation(Expr *expr) {
    long long v = shift(expr);
    for (;;) {
        if (eat(expr, "<=")) v = v <= shift(expr);
        else if (eat(expr, ">=")) v = v >= shift(expr);
        else if (eat(expr, "<")) v = v < shift(expr);
        else if (eat(expr, ">")) v = v > shift(expr);
        else return v;
    }
}
static long long equality(Expr *expr) {
    long long v = relation(expr);
    for (;;) {
        if (eat(expr, "==")) v = v == relation(expr);
        else if (eat(expr, "!=")) v = v != relation(expr);
        else return v;
    }
}
static long long bit_and(Expr *expr) {
    long long v = equality(expr);
    while (eat(expr, "&")) v &= equality(expr);
    return v;
}
static long long bit_xor(Expr *expr) {
    long long v = bit_and(expr);
    while (eat(expr, "^")) v ^= bit_and(expr);
    return v;
}
static long long bit_or(Expr *expr) {
    long long v = bit_xor(expr);
    while (eat(expr, "|")) v |= bit_xor(expr);
    return v;
}
static long long logical_and(Expr *expr) {
    long long v = bit_or(expr);
    while (eat(expr, "&&")) {
        long long r = bit_or(expr);
        v = v && r;
    }
    return v;
}
static long long logical_or(Expr *expr) {
    long long v = logical_and(expr);
    while (eat(expr, "||")) {
        long long r = logical_and(expr);
        v = v || r;
    }
    return v;
}
static long long conditional(Expr *expr) {
    long long c = logical_or(expr);
    if (eat(expr, "?")) {
        long long a = conditional(expr);
        eat(expr, ":");
        long long b = conditional(expr);
        return c ? a : b;
    }
    return c;
}

bool fortran_parse_condition(StrView expression, FortranMacroLookup lookup,
                             const void *context, bool *certain) {
    Expr expr = {.text = expression, .certain = certain, .lookup = lookup, .context = context};
    return conditional(&expr) != 0;
}

bool fortran_conditions_active(const FortranConditions *conditions) {
    return !conditions->len || conditions->items[conditions->len - 1].active;
}

bool fortran_conditions_certain(const FortranConditions *conditions) {
    for (size_t i = 0; i < conditions->len; ++i) {
        if (!conditions->items[i].certain) return false;
    }
    return true;
}

static StrView first_name(StrView text) {
    size_t first = 0;
    while (first < text.len && !is_name_char(text.ptr[first])) ++first;
    size_t end = first;
    while (end < text.len && is_name_char(text.ptr[end])) ++end;
    return sv_sub(text, first, end - first);
}

bool fortran_conditions_directive(FortranConditions *conditions, StrView name, StrView argument,
                                  FortranMacroLookup lookup, const void *context, const char **error) {
    *error = NULL;
    const bool initial_expr = sv_eq(name, SV_LIT("if"));
    const bool initial_defined = sv_eq(name, SV_LIT("ifdef"));
    const bool initial_undefined = sv_eq(name, SV_LIT("ifndef"));
    if (initial_expr || initial_defined || initial_undefined) {
        FortranConditionFrame frame = {.parent_active = fortran_conditions_active(conditions), .certain = true};
        if (!frame.parent_active) {
            frame.taken = true;
        } else if (initial_expr) {
            frame.active = fortran_parse_condition(argument, lookup, context, &frame.certain);
            frame.taken = frame.active;
        } else {
            const FortranMacroValue macro = lookup(context, first_name(argument));
            frame.active = initial_defined ? macro.defined : !macro.defined;
            frame.taken = frame.active;
            frame.certain = macro.defined || macro.predefined;
        }
        array_push(conditions, frame);
        return true;
    }

    const bool elif_expr = sv_eq(name, SV_LIT("elif"));
    const bool elif_defined = sv_eq(name, SV_LIT("elifdef"));
    const bool elif_undefined = sv_eq(name, SV_LIT("elifndef"));
    const bool alternate = sv_eq(name, SV_LIT("else"));
    const bool end = sv_eq(name, SV_LIT("endif"));
    if (!(elif_expr || elif_defined || elif_undefined || alternate || end)) return false;
    if (!conditions->len) {
        *error = end ? "#endif without #if" : alternate ? "#else without #if" : "#elif without #if";
        return true;
    }
    FortranConditionFrame *frame = &conditions->items[conditions->len - 1];
    if (end) {
        --conditions->len;
    } else if (alternate) {
        frame->active = frame->parent_active && !frame->taken;
        frame->taken = true;
    } else if (!frame->parent_active || frame->taken) {
        frame->active = false;
    } else {
        bool certain = true;
        if (elif_expr) {
            frame->active = fortran_parse_condition(argument, lookup, context, &certain);
        } else {
            const bool defined = lookup(context, first_name(argument)).defined;
            frame->active = elif_defined ? defined : !defined;
        }
        frame->taken = frame->active;
        frame->certain = frame->certain && certain;
    }
    return true;
}

void fortran_macros_init(FortranMacros *macros) {
    *macros = (FortranMacros){0};
    strmap_init(&macros->entries, sizeof(FortranMacro));
}

static void free_macro_contents(FortranMacro *macro) {
    str_free(&macro->body);
    strlist_free(&macro->parameters);
    macro->function_like = false;
}

void fortran_macros_free(FortranMacros *macros) {
    for (size_t i = 0; i < strmap_len(&macros->entries); ++i) {
        free_macro_contents(strmap_value_at(&macros->entries, i));
    }
    strmap_free(&macros->entries);
}

void fortran_macros_seal_predefined(FortranMacros *macros) {
    for (size_t i = 0; i < strmap_len(&macros->entries); ++i) {
        FortranMacro *macro = strmap_value_at(&macros->entries, i);
        if (!macro->defined || macro->predefined) continue;
        macro->predefined = true;
        ++macros->predefined_count;
    }
}

static FortranMacro *define_macro(FortranMacros *macros, StrView name) {
    FortranMacro *macro = strmap_put(&macros->entries, name, NULL);
    if (!macro->defined) ++macros->defined_count;
    free_macro_contents(macro);
    macro->defined = true;
    return macro;
}

void fortran_macro_define(FortranMacros *macros, StrView name, StrView body) {
    FortranMacro *macro = define_macro(macros, name);
    macro->body = str_from(body);
}

void fortran_macro_define_directive(FortranMacros *macros, StrView argument) {
    size_t i = 0;
    while (i < argument.len && is_blank(argument.ptr[i])) ++i;
    const size_t first = i;
    while (i < argument.len && is_name_char(argument.ptr[i])) ++i;
    if (i == first) return;
    FortranMacro *macro = define_macro(macros, sv_sub(argument, first, i - first));
    if (i < argument.len && argument.ptr[i] == '(') {
        macro->function_like = true;
        ++i;
        Str parameter = STR_INIT;
        while (i < argument.len && argument.ptr[i] != ')') {
            const char ch = argument.ptr[i++];
            if (ch == ',') {
                strlist_push(&macro->parameters, str_view(&parameter));
                str_clear(&parameter);
            } else if (!is_blank(ch)) {
                str_push(&parameter, ch);
            }
        }
        if (parameter.len) strlist_push(&macro->parameters, str_view(&parameter));
        str_free(&parameter);
        if (i < argument.len) ++i;
    }
    while (i < argument.len && is_blank(argument.ptr[i])) ++i;
    size_t end = argument.len;
    while (end > i && is_blank(argument.ptr[end - 1])) --end;
    macro->body = str_from(sv_sub(argument, i, end - i));
}

void fortran_macro_undefine(FortranMacros *macros, StrView argument) {
    const StrView name = first_name(argument);
    FortranMacro *macro = strmap_get(&macros->entries, name);
    if (!macro || !macro->defined) return;
    --macros->defined_count;
    free_macro_contents(macro);
    if (macro->predefined) macro->defined = false;
    else strmap_remove(&macros->entries, name, NULL);
}

const FortranMacro *fortran_macro_find(const FortranMacros *macros, StrView name) {
    const FortranMacro *macro = strmap_get(&macros->entries, name);
    return macro && macro->defined ? macro : NULL;
}

FortranMacroValue fortran_macro_lookup(const void *context, StrView name) {
    const FortranMacros *macros = context;
    const FortranMacro *macro = strmap_get(&macros->entries, name);
    if (!macro) return (FortranMacroValue){0};
    return (FortranMacroValue){macro->defined, macro->predefined, str_view(&macro->body)};
}

static bool append_macro_argument(Str *out, const FortranMacro *macro,
                                  const StrList *arguments, StrView name) {
    for (size_t i = 0; i < macro->parameters.len; ++i) {
        const StrView param = str_view(&macro->parameters.items[i]);
        const bool variadic = sv_eq(param, SV_LIT("..."));
        if (!sv_eq(param, name) && !(variadic && sv_eq(name, SV_LIT("__VA_ARGS__")))) continue;
        if (variadic) {
            for (size_t j = i; j < arguments->len; ++j) {
                if (j > i) str_append(out, SV_LIT(", "));
                str_append(out, str_view(&arguments->items[j]));
            }
        } else if (i < arguments->len) {
            str_append(out, str_view(&arguments->items[i]));
        }
        return true;
    }
    return false;
}

Str fortran_macro_substitute(const FortranMacro *macro, const StrList *arguments) {
    Str out = STR_INIT;
    const StrView body = str_view(&macro->body);
    for (size_t i = 0; i < body.len;) {
        const char ch = body.ptr[i];
        if (is_letter(ch) || ch == '_') {
            const size_t first = i++;
            while (i < body.len && is_name_char(body.ptr[i])) ++i;
            const StrView name = sv_sub(body, first, i - first);
            if (!append_macro_argument(&out, macro, arguments, name)) str_append(&out, name);
        } else if (ch == '#' && i + 1 < body.len && body.ptr[i + 1] == '#') {
            while (out.len && is_blank(out.ptr[out.len - 1])) str_truncate(&out, out.len - 1);
            i += 2;
            while (i < body.len && is_blank(body.ptr[i])) ++i;
        } else {
            str_push(&out, ch);
            ++i;
        }
    }
    return out;
}

static bool has_line_macro(size_t count, const FortranExpansionOps *ops, const void *context) {
    for (size_t i = 0; i < count; ++i) {
        const FortranMacroToken token = ops->token(context, i);
        if (token.name && (sv_eq(token.text, SV_LIT("__LINE__")) ||
                           sv_eq(token.text, SV_LIT("__FILE__")))) return true;
    }
    return false;
}

static size_t collect_arguments(size_t first, size_t count, const FortranExpansionOps *ops,
                                const void *context, StrList *arguments) {
    if (first == count || !sv_eq(ops->token(context, first).text, SV_LIT("("))) return 0;
    strlist_push(arguments, SV_LIT(""));
    size_t depth = 0;
    for (size_t i = first + 1; i < count; ++i) {
        const StrView text = ops->token(context, i).text;
        if (sv_eq(text, SV_LIT("(")) || sv_eq(text, SV_LIT("(/")) || sv_eq(text, SV_LIT("["))) ++depth;
        if (sv_eq(text, SV_LIT(")")) || sv_eq(text, SV_LIT("/)")) || sv_eq(text, SV_LIT("]"))) {
            if (!depth) return i + 1;
            --depth;
        }
        if (!depth && sv_eq(text, SV_LIT(","))) {
            strlist_push(arguments, SV_LIT(""));
        } else {
            Str *current = &arguments->items[arguments->len - 1];
            if (current->len) str_push(current, ' ');
            str_append(current, text);
        }
    }
    return 0;
}

bool fortran_macros_expand(const FortranMacros *macros, size_t count, int depth,
                           const FortranExpansionOps *ops, void *context) {
    if (depth > 32 || (macros->defined_count <= macros->predefined_count &&
                       !has_line_macro(count, ops, context))) return false;
    for (size_t i = 0; i < count;) {
        const size_t index = i++;
        const FortranMacroToken token = ops->token(context, index);
        const FortranMacro *macro = token.name ? fortran_macro_find(macros, token.text) : NULL;
        if (!macro) {
            ops->copy(context, index);
            continue;
        }
        Str body = STR_INIT;
        if (macro->function_like) {
            StrList arguments = STRLIST_INIT;
            const size_t next = collect_arguments(i, count, ops, context, &arguments);
            if (next) body = fortran_macro_substitute(macro, &arguments);
            strlist_free(&arguments);
            if (!next) {
                ops->copy(context, index);
                continue;
            }
            i = next;
        } else if (sv_eq(token.text, SV_LIT("__LINE__"))) {
            str_appendf(&body, "%d", token.line + 1);
        }
        const StrView expansion = macro->function_like || sv_eq(token.text, SV_LIT("__LINE__"))
            ? str_view(&body) : str_view(&macro->body);
        ops->expand(context, index, expansion, depth + 1);
        str_free(&body);
    }
    return true;
}

StrView fortran_directive_parts(StrView text, Str *argument) {
    size_t i = text.len ? 1 : 0;
    while (i < text.len && is_blank(text.ptr[i])) ++i;
    const size_t first = i;
    while (i < text.len && is_name_char(text.ptr[i])) ++i;
    const StrView name = sv_sub(text, first, i - first);
    char quote = 0;
    while (i < text.len) {
        const char ch = text.ptr[i++];
        if (quote) {
            if (ch == quote) quote = 0;
        } else if (ch == '\'' || ch == '"') {
            quote = ch;
        } else if (ch == '/' && i < text.len) {
            if (text.ptr[i] == '/') break;
            if (text.ptr[i] == '*') {
                const size_t close = sv_find(text, SV_LIT("*/"), i + 1);
                str_push(argument, ' ');
                if (close == SV_NPOS) break;
                i = close + 2;
                continue;
            }
        }
        str_push(argument, ch);
    }
    return name;
}

void fortran_macros_add_gfortran_predefines(FortranMacros *macros) {
    fortran_macro_define(macros, SV_LIT("__GFORTRAN__"), SV_LIT("1"));
    fortran_macro_define(macros, SV_LIT("__GNUC__"), SV_LIT("15"));
    fortran_macro_define(macros, SV_LIT("__GNUC_MINOR__"), SV_LIT("3"));
    fortran_macro_define(macros, SV_LIT("__GNUC_PATCHLEVEL__"), SV_LIT("0"));
    fortran_macro_define(macros, SV_LIT("__linux__"), SV_LIT("1"));
    fortran_macro_define(macros, SV_LIT("__linux"), SV_LIT("1"));
    fortran_macro_define(macros, SV_LIT("__unix__"), SV_LIT("1"));
    fortran_macro_define(macros, SV_LIT("__unix"), SV_LIT("1"));
    fortran_macro_define(macros, SV_LIT("__x86_64__"), SV_LIT("1"));
    fortran_macro_define(macros, SV_LIT("__ELF__"), SV_LIT("1"));
    fortran_macro_define(macros, SV_LIT("__GFC_INT_16__"), SV_LIT("1"));
    fortran_macro_define(macros, SV_LIT("__GFC_REAL_10__"), SV_LIT("1"));
    fortran_macro_define(macros, SV_LIT("__GFC_REAL_16__"), SV_LIT("1"));
    fortran_macro_define(macros, SV_LIT("__LINE__"), SV_LIT("0"));
    fortran_macro_define(macros, SV_LIT("__FILE__"), SV_LIT("\"\""));
    fortran_macro_define(macros, SV_LIT("__DATE__"), SV_LIT("\"\""));
    fortran_macro_define(macros, SV_LIT("__TIME__"), SV_LIT("\"\""));
}

void fortran_preprocessor_init(FortranPreprocessor *state) {
    *state = (FortranPreprocessor){0};
    fortran_macros_init(&state->macros);
    fortran_macros_add_gfortran_predefines(&state->macros);
    fortran_macros_seal_predefined(&state->macros);
}

void fortran_preprocessor_free(FortranPreprocessor *state) {
    array_free(&state->conditions);
    fortran_macros_free(&state->macros);
}

bool fortran_preprocessor_active(const FortranPreprocessor *state) {
    return fortran_conditions_active(&state->conditions);
}

void fortran_preprocessor_directive(FortranPreprocessor *state, StrView text, int line, int end_line,
                                    const FortranPreprocessorOps *ops, void *ctx) {
    Str argument = STR_INIT;
    StrView name = fortran_directive_parts(text, &argument);
    StrView rest = str_view(&argument);
    ops->directive(ctx, line, name, text, fortran_preprocessor_active(state));
    const char *error = NULL;
    if (fortran_conditions_directive(&state->conditions, name, rest, fortran_macro_lookup, &state->macros, &error)) {
        if (error) ops->error(ctx, line, line, sv_from_cstr(error));
    } else if (fortran_preprocessor_active(state)) {
        if (sv_eq_cstr(name, "define")) {
            fortran_macro_define_directive(&state->macros, rest);
        } else if (sv_eq_cstr(name, "undef")) {
            fortran_macro_undefine(&state->macros, rest);
        } else if (sv_eq_cstr(name, "include")) {
            ops->include(ctx);
        } else if (sv_eq_cstr(name, "error") && fortran_conditions_certain(&state->conditions)) {
            size_t start = 0;
            while (start < rest.len && is_blank(rest.ptr[start])) start++;
            Str message = str_from_cstr("#error ");
            str_append(&message, sv_tail(rest, start));
            ops->error(ctx, line, end_line, str_view(&message));
            str_free(&message);
        }
    }
    str_free(&argument);
}

void fortran_preprocessor_finish(const FortranPreprocessor *state, int lines,
                                 const FortranPreprocessorOps *ops, void *ctx) {
    if (state->conditions.len) {
        int last = lines > 0 ? lines - 1 : 0;
        ops->error(ctx, last, last, SV_LIT("unterminated #if"));
    }
}

void fortran_preprocessor_user_macros(const FortranPreprocessor *state,
                                      void (*emit)(void *ctx, StrView name, StrView body), void *ctx) {
    const StrMap *entries = &state->macros.entries;
    for (size_t i = 0; i < strmap_len(entries); i++) {
        const FortranMacro *macro = strmap_value_at(entries, i);
        if (macro->defined && !macro->predefined) emit(ctx, strmap_key_at(entries, i), str_view(&macro->body));
    }
}
