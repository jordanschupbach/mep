#include "fish_lsp_navigation.h"

#include "fish_lsp_lint.h"
#include "fish_parse_lex.h"

static const char *const known_variables[] = {
    "argv", "status", "pipestatus", "fish_pid", "last_pid", "version", "FISH_VERSION", "hostname", "history",
    "PWD", "HOME", "USER", "PATH", "SHLVL", "CMD_DURATION", "COLUMNS", "LINES", "TERM", "LANG", "umask",
    "fish_function_path", "fish_complete_path", "fish_user_paths", "fish_greeting", "fish_key_bindings",
    "fish_bind_mode", "fish_color_normal", "fish_color_command", "fish_color_error", "fish_history",
    "fish_trace", "status_generation", "fish_kill_signal", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "__fish_config_dir",
    "__fish_data_dir", "fish_emoji_width", "fish_ambiguous_width", "fish_handle_reflow", "fish_prompt_pwd_dir_length",
};

const char *const *fish_lsp_known_variables(size_t *count) {
    *count = sizeof known_variables / sizeof *known_variables;
    return known_variables;
}

bool fish_lsp_known_variable(StrView name) {
    size_t count;
    const char *const *vars = fish_lsp_known_variables(&count);
    for (size_t i = 0; i < count; i++) if (sv_eq_cstr(name, vars[i])) return true;
    return false;
}

static bool contains(FishCheckRange range, size_t offset) {
    return offset >= range.start && offset - range.start <= range.len;
}

const FishLspIndexedVariable *fish_lsp_variable_at(const FishLspIndex *index, size_t offset) {
    for (size_t i = 0; i < index->variables.len; i++) {
        const FishLspIndexedVariable *var = &index->variables.items[i];
        if (contains(var->range, offset)) return var;
    }
    return NULL;
}

int fish_lsp_function_by_name(const FishLspIndex *index, StrView name) {
    for (size_t i = 0; i < index->functions.len; i++) {
        if (sv_eq(str_view(&index->functions.items[i].declaration.name), name)) return (int)i;
    }
    return -1;
}

FishLspNativeTarget fish_lsp_function_at(const FishLspIndex *index, size_t offset) {
    for (size_t i = 0; i < index->functions.len; i++) {
        const FishLspFunction *function = &index->functions.items[i].declaration;
        if (function->name.len && contains(function->name_range, offset))
            return (FishLspNativeTarget){str_view(&function->name), function->name_range, true, false};
    }
    for (size_t i = 0; i < index->statements.len; i++) {
        const FishLspStatement *stmt = &index->statements.items[i].statement;
        if (!stmt->plain || !contains(stmt->command_range, offset)) continue;
        StrView name = str_view(&stmt->command);
        if (fish_lsp_function_by_name(index, name) >= 0)
            return (FishLspNativeTarget){name, stmt->command_range, true, false};
    }
    return (FishLspNativeTarget){0};
}

static bool same_binding(const FishLspIndexedVariable *a, const FishLspIndexedVariable *b) {
    return a->scope == b->scope && sv_eq(str_view(&a->name), str_view(&b->name));
}

void fish_lsp_references(const FishLspIndex *index, size_t offset, bool definitions_only,
                         FishLspEmitReference emit, void *ctx) {
    const FishLspIndexedVariable *var = fish_lsp_variable_at(index, offset);
    if (var) {
        for (size_t i = 0; i < index->variables.len; i++) {
            const FishLspIndexedVariable *other = &index->variables.items[i];
            if ((!definitions_only || other->definition) && same_binding(var, other))
                emit(ctx, other->range, other->definition);
        }
        return;
    }
    FishLspNativeTarget target = fish_lsp_function_at(index, offset);
    if (!target.found) return;
    for (size_t i = 0; i < index->functions.len; i++) {
        const FishLspFunction *function = &index->functions.items[i].declaration;
        if (sv_eq(str_view(&function->name), target.name)) emit(ctx, function->name_range, true);
    }
    if (definitions_only) return;
    for (size_t i = 0; i < index->statements.len; i++) {
        const FishLspStatement *stmt = &index->statements.items[i].statement;
        if (stmt->plain && sv_eq(str_view(&stmt->command), target.name)) emit(ctx, stmt->command_range, false);
    }
}

FishLspNativeTarget fish_lsp_prepare_rename(const FishLspIndex *index, FishCheckText source, size_t offset) {
    const FishLspNativeTarget missing = {0};
    const FishLspIndexedVariable *var = fish_lsp_variable_at(index, offset);
    if (var) {
        StrView name = str_view(&var->name);
        if (fish_lsp_known_variable(name)) return missing;
        bool defined = false;
        for (size_t i = 0; i < index->variables.len; i++) {
            const FishLspIndexedVariable *other = &index->variables.items[i];
            if (!same_binding(var, other)) continue;
            if (!other->renamable) return missing;
            defined |= other->definition;
        }
        if (defined) return (FishLspNativeTarget){name, var->range, true, true};
        return missing;
    }
    FishLspNativeTarget target = fish_lsp_function_at(index, offset);
    if (!target.found) return target;
    for (size_t i = 0; i < index->functions.len; i++) {
        const FishLspFunction *function = &index->functions.items[i].declaration;
        if (!sv_eq(str_view(&function->name), target.name)) continue;
        FishCheckRange range = function->name_range;
        if (range.start >= source.len || range.len > source.len - range.start) return missing;
        Str spelling = fish_validation_encode(source.data + range.start, range.len);
        bool plain = sv_eq(str_view(&spelling), target.name);
        str_free(&spelling);
        if (!plain) return missing;
    }
    return target;
}

static void check_name_codepoint(void *ctx, char32_t codepoint, size_t byte) {
    (void)byte;
    bool *valid = ctx;
    *valid = *valid && fish_valid_var_name_char(codepoint);
}

static bool valid_name(StrView name, bool variable) {
    if (!name.len) return false;
    if (variable) {
        bool valid = true;
        fish_decode_utf8(name, check_name_codepoint, &valid);
        return valid;
    }
    if (name.ptr[0] == '-' || fish_lsp_reserved_function_name(name)) return false;
    static const char forbidden[] = "/ \t\n'\"$()[]{};|&<>*?\\#";
    for (size_t i = 0; i < name.len; i++) {
        if (memchr(forbidden, name.ptr[i], sizeof forbidden - 1)) return false;
    }
    return true;
}

Str fish_lsp_rename(const FishLspIndex *index, FishCheckText source, size_t offset, StrView new_name,
                    FishLspEmitReference emit, void *ctx) {
    FishLspNativeTarget target = fish_lsp_prepare_rename(index, source, offset);
    if (!target.found) return str_from_cstr("nothing to rename here");
    if (!valid_name(new_name, target.variable)) {
        Str error = str_from_cstr("'");
        str_append(&error, new_name);
        str_append_cstr(&error, target.variable ? "' is not a valid variable name" : "' is not a valid function name");
        return error;
    }
    fish_lsp_references(index, offset, false, emit, ctx);
    return (Str)STR_INIT;
}
