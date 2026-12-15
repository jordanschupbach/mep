#include "fish_parse_tree.h"

#include "fish_parse_lex.h"
#include "fish_unescape.h"

typedef struct FishDiagnosticContext {
    FishParseTree *tree;
    FishCheckText source;
    FishValidationError emit;
    void *error_ctx;
    ARRAY(FishParseError) command_errors;
    FishUnescaped command;
} FishDiagnosticContext;

static bool unescape(void *ctx, FishCheckText text, bool special, bool incomplete, FishCheckText *out) {
    FishUnescaped *buffer = ctx;
    bool ok = fish_unescape(text.data, text.len, special, incomplete, false, buffer);
    static const char32_t empty[] = {0};
    *out = (FishCheckText){buffer->items ? buffer->items : empty, buffer->len};
    return ok;
}

static int locate(FishCheckText text, size_t *cursor, bool incomplete, bool *quoted, bool *dollar,
                  FishCheckSubstitution *out) {
    FishCmdsub sub;
    int found = fish_locate_cmdsub(text.data, text.len, cursor, incomplete, quoted, dollar, &sub);
    if (found > 0) *out = (FishCheckSubstitution){sub.start, sub.end, sub.start + 1, sub.end - sub.num_closing};
    return found;
}

static void nested(FishCheckText text, FishValidationError emit, void *ctx) {
    fish_detect_errors(text.data, text.len, emit, ctx);
}

static const FishExpandOps expand_ops = {
    unescape, locate, nested, fish_valid_var_name_char,
};

static FishCheckNode get_node(void *ctx, int index) {
    const FishDiagnosticContext *data = ctx;
    const FishParseNode *node = &data->tree->nodes.items[index];
    return (FishCheckNode){node->kind, node->kw, node->tok, node->parent, node->kids.items, node->kids.len};
}

static int get_field(void *ctx, int index, FishCheckRole role) {
    const FishDiagnosticContext *data = ctx;
    return fish_parse_tree_field(data->tree, index, role);
}

static bool get_range(void *ctx, int index, FishCheckRange *out) {
    const FishDiagnosticContext *data = ctx;
    return fish_parse_tree_range(data->tree, index, out);
}

static FishCheckText source_text(FishCheckText source, size_t start, size_t len) {
    if (start >= source.len) return (FishCheckText){U"", 0};
    size_t available = source.len - start;
    return (FishCheckText){source.data + start, len < available ? len : available};
}

static FishCheckText get_text(void *ctx, int index) {
    const FishDiagnosticContext *data = ctx;
    FishCheckRange range;
    if (!get_range(ctx, index, &range)) return (FishCheckText){U"", 0};
    return source_text(data->source, range.start, range.len);
}

static void check_argument(void *ctx, int index) {
    FishDiagnosticContext *data = ctx;
    const FishParseNode *node = &data->tree->nodes.items[index];
    if (!node->sourced) return;
    FishCheckText text = source_text(data->source, node->start, node->len);
    fish_check_argument(&expand_ops, &data->command, text, node->start, data->emit, data->error_ctx);
}

static void queue_command_error(void *ctx, size_t start, size_t len, StrView message) {
    FishDiagnosticContext *data = ctx;
    FishParseError error = {start, len, str_from(message)};
    array_push(&data->command_errors, error);
}

static bool expand_command(void *ctx, FishCheckText text, size_t start, FishCheckText *command) {
    FishDiagnosticContext *data = ctx;
    return fish_check_expand_command(&expand_ops, &data->command, text, start, queue_command_error, ctx, command);
}

static void flush_command_errors(void *ctx) {
    FishDiagnosticContext *data = ctx;
    for (size_t i = 0; i < data->command_errors.len; i++) {
        FishParseError *error = &data->command_errors.items[i];
        data->emit(data->error_ctx, error->start, error->len, str_view(&error->text));
        str_free(&error->text);
    }
    array_clear(&data->command_errors);
}

static bool is_builtin(FishCheckText command) {
    return fish_parse_is_builtin(command.data, command.len);
}

static void emit_error(void *ctx, size_t start, size_t len, StrView message) {
    const FishDiagnosticContext *data = ctx;
    data->emit(data->error_ctx, start, len, message);
}

static const FishCheckOps check_ops = {
    get_node, get_field, get_range, get_text, check_argument, expand_command, flush_command_errors,
    is_builtin, emit_error,
};

void fish_detect_errors(const char32_t *text, size_t len, FishValidationError emit, void *ctx) {
    FishParseTree tree = {0};
    fish_parse(text, len, (FishParseFlags){0}, &tree);
    if (tree.any_error) {
        for (size_t i = 0; i < tree.parse_errors.len; i++) {
            const FishParseError *error = &tree.parse_errors.items[i];
            emit(ctx, error->start, error->len, str_view(&error->text));
        }
    } else {
        FishDiagnosticContext data = {.tree = &tree, .source = {text, len}, .emit = emit, .error_ctx = ctx};
        fish_check_tree(&check_ops, &data);
        for (size_t i = 0; i < data.command_errors.len; i++) str_free(&data.command_errors.items[i].text);
        array_free(&data.command_errors);
        fish_unescaped_free(&data.command);
    }
    fish_parse_tree_free(&tree);
}
