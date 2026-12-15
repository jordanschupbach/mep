#include "cpp_pp_macros.h"

// Macros a hosted GCC/Clang on this machine would already have defined.
// Shapes the `#if` decisions toward "what this file compiles to here",
// which is the reading the person editing it is looking at.
typedef struct PredefEntry {
    const char *name;
    const char *value;
} PredefEntry;

static const PredefEntry kPredefined[] = {
    {"__cplusplus", "202002L"}, {"__STDC_HOSTED__", "1"},   {"__GNUC__", "13"},
    {"__GNUC_MINOR__", "2"},    {"__linux__", "1"},         {"__unix__", "1"},
    {"__unix", "1"},            {"__linux", "1"},           {"__ELF__", "1"},
    {"__x86_64__", "1"},        {"__x86_64", "1"},          {"__amd64__", "1"},
    {"__LP64__", "1"},          {"_LP64", "1"},             {"__CHAR_BIT__", "8"},
    {"__SIZEOF_INT__", "4"},    {"__SIZEOF_LONG__", "8"},   {"__SIZEOF_POINTER__", "8"},
    {"__BYTE_ORDER__", "1234"}, {"__ORDER_LITTLE_ENDIAN__", "1234"},
    {"__ORDER_BIG_ENDIAN__", "4321"},
    {"__STDCPP_DEFAULT_NEW_ALIGNMENT__", "16"},
    {"__EXCEPTIONS", "1"},      {"__GXX_RTTI", "1"},
    // The language feature-test macros a C++20 front end defines. They
    // are what a standard header checks before deciding whether the
    // feature it wraps exists, so leaving them out sends several headers
    // down their "this compiler is too old" branch.
    {"__cpp_concepts", "202002L"},          {"__cpp_impl_coroutine", "201902L"},
    {"__cpp_constexpr", "201907L"},         {"__cpp_consteval", "201811L"},
    {"__cpp_constinit", "201907L"},         {"__cpp_deduction_guides", "201907L"},
    {"__cpp_if_constexpr", "201606L"},      {"__cpp_inline_variables", "201606L"},
    {"__cpp_structured_bindings", "201606L"}, {"__cpp_fold_expressions", "201603L"},
    {"__cpp_variadic_templates", "200704L"}, {"__cpp_rvalue_references", "200610L"},
    {"__cpp_range_based_for", "201603L"},   {"__cpp_alias_templates", "200704L"},
    {"__cpp_lambdas", "200907L"},           {"__cpp_generic_lambdas", "201707L"},
    {"__cpp_init_captures", "201803L"},     {"__cpp_noexcept_function_type", "201510L"},
    {"__cpp_nontype_template_parameter_auto", "201606L"},
    {"__cpp_designated_initializers", "201707L"},
    {"__cpp_char8_t", "201811L"},           {"__cpp_conditional_explicit", "201806L"},
    {"__cpp_aggregate_paren_init", "201902L"},
    {"__cpp_using_enum", "201907L"},        {"__cpp_modules", "201907L"},
    {"__cpp_three_way_comparison", "201907L"},
    {"__cpp_exceptions", "199711L"},        {"__cpp_rtti", "199711L"},
    {"__cpp_threadsafe_static_init", "200806L"},
    // The macros a compiler substitutes rather than defines. Their values
    // are placeholders -- nothing here evaluates them -- but their
    // *existence* matters: a file using `__FILE__` must not be told it
    // made the name up.
    {"__FILE__", "\"file\""},
    {"__LINE__", "1"},
    {"__DATE__", "\"date\""},
    {"__TIME__", "\"time\""},
    {"__COUNTER__", "0"},
    {"__BASE_FILE__", "\"file\""},
    {"__INCLUDE_LEVEL__", "0"},
};

static StrView copy_view(StrView text) {
    return sv_make(xstrndup(text.ptr, text.len), text.len);
}

static void free_macro(const CppPpMacro *macro) {
    for (size_t i = 0; i < macro->view.param_count; i++) free((void *)macro->view.params[i].ptr);
    for (size_t i = 0; i < macro->view.body_count; i++) free((void *)macro->view.body[i].lex.text.ptr);
    free((void *)macro->view.params);
    free((void *)macro->view.body);
}

void cpp_pp_macros_init(CppPpMacros *macros) {
    strmap_init(&macros->entries, sizeof(CppPpMacro));
}

static void clear_values(CppPpMacros *macros) {
    for (size_t i = 0; i < strmap_len(&macros->entries); i++) {
        free_macro(strmap_value_at(&macros->entries, i));
    }
}

void cpp_pp_macros_free(CppPpMacros *macros) {
    clear_values(macros);
    strmap_free(&macros->entries);
}

bool cpp_pp_macro_lookup(void *context, StrView name, Arena *scratch, CppPpMacroView *out) {
    (void)scratch;
    const CppPpMacros *macros = context;
    const CppPpMacro *macro = strmap_get(&macros->entries, name);
    if (!macro) return false;
    *out = macro->view;
    out->name = name;
    return true;
}

bool cpp_pp_macro_defined(void *context, StrView name) {
    const CppPpMacros *macros = context;
    return strmap_has(&macros->entries, name);
}

static Str replacement_spelling(CppPpMacroView view) {
    Str spelling = {0};
    for (size_t i = 0; i < view.body_count; i++) {
        str_append(&spelling, view.body[i].lex.text);
        str_append_cstr(&spelling, " ");
    }
    return spelling;
}

static bool replacement_equal(CppPpMacroView a, CppPpMacroView b) {
    if (a.param_count != b.param_count) return false;
    for (size_t i = 0; i < a.param_count; i++) {
        if (!sv_eq(a.params[i], b.params[i])) return false;
    }
    Str left = replacement_spelling(a);
    Str right = replacement_spelling(b);
    const bool equal = sv_eq(str_view(&left), str_view(&right));
    str_free(&left);
    str_free(&right);
    return equal;
}

int cpp_pp_macro_define(CppPpMacros *macros, CppPpMacro macro) {
    StrView name = macro.view.name;
    StrView *params = macro.view.param_count ? xmalloc(xmul(macro.view.param_count, sizeof *params)) : NULL;
    CppPpExpandToken *body = macro.view.body_count ? xmalloc(xmul(macro.view.body_count, sizeof *body)) : NULL;
    for (size_t i = 0; i < macro.view.param_count; i++) params[i] = copy_view(macro.view.params[i]);
    for (size_t i = 0; i < macro.view.body_count; i++) {
        body[i] = macro.view.body[i];
        body[i].lex.text = copy_view(body[i].lex.text);
    }
    macro.view.name = (StrView){0};
    macro.view.params = params;
    macro.view.body = body;

    bool added;
    CppPpMacro *slot = strmap_put(&macros->entries, name, &added);
    int changed_line = -1;
    if (!added) {
        if (!slot->predefined && !replacement_equal(slot->view, macro.view)) changed_line = slot->line;
        free_macro(slot);
    }
    *slot = macro;
    return changed_line;
}

void cpp_pp_macro_undef(CppPpMacros *macros, StrView name) {
    CppPpMacro removed;
    if (strmap_remove(&macros->entries, name, &removed)) free_macro(&removed);
}

static void define_predefined(CppPpMacros *macros, StrView name, StrView value) {
    if (!name.len) return;
    CppPpExpandToken token = {.lex = {.kind = CPP_LEX_IDENT, .text = value, .directive_line = -1}};
    if (value.len && value.ptr[0] >= '0' && value.ptr[0] <= '9') token.lex.kind = CPP_LEX_NUMBER;
    if (value.len && value.ptr[0] == '"') token.lex.kind = CPP_LEX_STRING;
    cpp_pp_macro_define(macros, (CppPpMacro){.view = {.name = name, .body = &token, .body_count = value.len != 0},
                                              .predefined = true});
}

void cpp_pp_macros_reset(CppPpMacros *macros, const StrView *defines, size_t count) {
    clear_values(macros);
    strmap_clear(&macros->entries);
    for (size_t i = 0; i < sizeof kPredefined / sizeof kPredefined[0]; i++) {
        define_predefined(macros, sv_from_cstr(kPredefined[i].name), sv_from_cstr(kPredefined[i].value));
    }
    for (size_t i = 0; i < count; i++) {
        const StrView def = defines[i];
        const size_t eq = sv_find_char(def, '=', 0);
        const StrView name = eq == SV_NPOS ? def : sv_make(def.ptr, eq);
        const StrView value = eq == SV_NPOS ? SV_LIT("1") : sv_make(def.ptr + eq + 1, def.len - eq - 1);
        define_predefined(macros, name, value);
    }
}

void cpp_pp_replay(CppPpExpansion *expansion, const CppPpExpandTokens *kept,
                   const CppPpMacroEvent *events, size_t event_count, void *context,
                   CppPpApplyEvent apply, CppPpEmitTokens emit) {
    size_t event = 0, token = 0;
    CppPpExpandTokens expanded = {0};
    while (token <= kept->len) {
        while (event < event_count && events[event].token_index == token) {
            apply(context, events[event++].directive_index);
        }
        if (token == kept->len) break;
        const size_t consumed = cpp_pp_try_expand(expansion, kept, token, &expanded);
        if (consumed) {
            emit(context, expanded.items, expanded.len);
            token += consumed;
        } else {
            emit(context, &kept->items[token++], 1);
        }
        expanded.len = 0;
        cpp_pp_expansion_clear(expansion);
    }
    array_free(&expanded);
}
