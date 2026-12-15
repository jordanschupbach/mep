#include "fish_lsp_lint.h"

static const char *const read_only_vars[] = {"FISH_VERSION", "PWD", "SHLVL", "_", "fish_kill_signal", "fish_killring",
                                     "fish_pid", "history", "hostname", "pipestatus", "status",
                                     "status_generation", "version"};

static const char *const reserved_words[] = {"[", "_", "and", "argparse", "begin", "break", "builtin", "case", "command",
                                      "continue", "else", "end", "eval", "exec", "for", "function", "if", "not",
                                      "or", "read", "return", "set", "status", "string", "switch", "test", "time",
                                      "while"};

static const char *const string_subcommands[] = {"collect", "escape", "join", "join0", "length", "lower", "match", "pad",
                                   "repeat", "replace", "shorten", "split", "split0", "sub", "trim", "unescape",
                                   "upper"};
static const char *const path_subcommands[] = {"basename", "change-extension", "dirname", "extension", "filter", "is",
                                 "mtime", "normalize", "resolve", "sort"};
static const char *const status_subcommands[] = {
    "basename", "build-info", "buildinfo", "current-command", "current-commandline", "current-filename",
    "current-function", "current-line-number", "dirname", "features", "filename", "fish-path", "function",
    "get-file", "help-sections", "is-block", "is-breakpoint", "is-command-substitution", "is-full-job-control", "is-interactive",
    "is-interactive-job-control", "is-interactive-read", "is-login", "is-no-job-control", "job-control",
    "language", "line", "line-number", "list-files", "print-stack-trace", "stack-trace", "terminal", "terminal-os",
    "test-feature", "test-terminal-feature"};

#define COUNT_OF(a) (sizeof(a) / sizeof *(a))

static bool listed(StrView text, const char *const *items, size_t count) {
    for (size_t i = 0; i < count; i++) if (sv_eq_cstr(text, items[i])) return true;
    return false;
}

const char *const *fish_lsp_subcommands(StrView command, size_t *count) {
    if (sv_eq_cstr(command, "string")) {
        *count = COUNT_OF(string_subcommands);
        return string_subcommands;
    }
    if (sv_eq_cstr(command, "path")) {
        *count = COUNT_OF(path_subcommands);
        return path_subcommands;
    }
    if (sv_eq_cstr(command, "status")) {
        *count = COUNT_OF(status_subcommands);
        return status_subcommands;
    }
    *count = 0;
    return NULL;
}

bool fish_lsp_reserved_function_name(StrView name) {
    return listed(name, reserved_words, COUNT_OF(reserved_words));
}

void fish_lsp_lint_function(StrView name, FishCheckRange range, FishLintEmit emit, void *ctx) {
    if (!fish_lsp_reserved_function_name(name)) return;
    Str message = str_from_cstr("function: ");
    str_append(&message, name);
    str_append_cstr(&message, ": cannot use reserved keyword as function name");
    emit(ctx, range, 1, "reserved-function-name", str_view(&message), false);
    str_free(&message);
}

static void check_set(const FishLintArgument *args, size_t count, FishLintEmit emit, void *ctx) {
    static const char *const queries[] = {"-q", "--query", "-n", "--names", "-S", "--show"};
    for (size_t i = 0; i < count; i++) {
        const FishLintArgument *arg = &args[i];
        if (!arg->plain) break;
        StrView name = arg->text;
        if (name.len > 1 && name.ptr[0] == '-') {
            if (listed(name, queries, COUNT_OF(queries)) || memchr(name.ptr, 'q', name.len)) break;
            continue;
        }
        const char *slice = name.len ? memchr(name.ptr, '[', name.len) : NULL;
        if (slice) name.len = (size_t)(slice - name.ptr);
        if (listed(name, read_only_vars, COUNT_OF(read_only_vars))) {
            Str message = str_from_cstr("set: Tried to change the read-only variable '");
            str_append(&message, name);
            str_push(&message, '\'');
            emit(ctx, (FishCheckRange){arg->range.start, name.len}, 1, "read-only-variable", str_view(&message), false);
            str_free(&message);
        }
        break;
    }
}

void fish_lsp_lint_statement(StrView command, FishCheckRange range, const FishLintArgument *args,
                             size_t count, FishLintEmit emit, void *ctx) {
    if (!count) return;
    if (sv_eq_cstr(command, "set")) check_set(args, count, emit, ctx);
    size_t sub_count;
    const char *const *subs = fish_lsp_subcommands(command, &sub_count);
    StrView first = args[0].text;
    if (subs && args[0].plain && first.len && first.ptr[0] != '-' && !listed(first, subs, sub_count)) {
        Str message = str_from(command);
        str_push(&message, ' ');
        str_append(&message, first);
        str_append_cstr(&message, ": invalid subcommand");
        emit(ctx, args[0].range, 1, "unknown-subcommand", str_view(&message), false);
        str_free(&message);
    }
    if (sv_eq_cstr(command, "[") && args[count - 1].plain && !sv_eq_cstr(args[count - 1].text, "]") &&
        !(count == 1 && (sv_eq_cstr(first, "-h") || sv_eq_cstr(first, "--help"))))
        emit(ctx, range, 1, "unclosed-test", SV_LIT("[: the last argument must be ']'"), false);
}

static const FishParseNode *field(const FishParseTree *tree, int parent, FishCheckRole role) {
    if (parent < 0) return NULL;
    int index = fish_parse_tree_field(tree, parent, role);
    return index >= 0 ? &tree->nodes.items[index] : NULL;
}

static bool has_children(const FishParseNode *node) { return node && node->kids.len; }

static FishCheckText node_text(FishCheckText source, const FishParseNode *node) {
    if (node->start >= source.len) return (FishCheckText){U"", 0};
    size_t available = source.len - node->start;
    return (FishCheckText){source.data + node->start, node->len < available ? node->len : available};
}

static bool equals(FishCheckText text, const char32_t *word, size_t len) {
    return text.len == len && memcmp(text.data, word, len * sizeof *word) == 0;
}
#define WORD_IS(text, literal) equals((text), U##literal, sizeof(literal) - 1)

static FishCheckText early_exit_word(const FishParseTree *tree, FishCheckText source, int conjunction) {
    const FishCheckText none = {U"", 0};
    if (field(tree, conjunction, FISH_ROLE_Decorator) ||
        has_children(field(tree, conjunction, FISH_ROLE_Continuations))) return none;
    int job = fish_parse_tree_field(tree, conjunction, FISH_ROLE_Job);
    if (job < 0 || field(tree, job, FISH_ROLE_Bg) || field(tree, job, FISH_ROLE_Time) ||
        has_children(field(tree, job, FISH_ROLE_Continuation)) ||
        has_children(field(tree, job, FISH_ROLE_Variables))) return none;

    const FishParseNode *statement = field(tree, job, FISH_ROLE_Statement);
    if (!has_children(statement)) return none;
    int decorated = statement->kids.items[0];
    if (tree->nodes.items[decorated].kind != FISH_KIND_DecoratedStatement ||
        field(tree, decorated, FISH_ROLE_OptDecoration)) return none;
    const FishParseNode *command = field(tree, decorated, FISH_ROLE_Command);
    if (!command || !command->sourced) return none;
    FishCheckText word = node_text(source, command);
    if (!WORD_IS(word, "return") && !WORD_IS(word, "exit") &&
        !WORD_IS(word, "break") && !WORD_IS(word, "continue")) return none;

    const FishParseNode *args = field(tree, decorated, FISH_ROLE_ArgsOrRedirs);
    if (!args) return word;
    for (size_t i = 0; i < args->kids.len; i++) {
        const FishParseNode *item = &tree->nodes.items[args->kids.items[i]];
        if (!item->kids.len) continue;
        const FishParseNode *arg = &tree->nodes.items[item->kids.items[0]];
        if (arg->kind != FISH_KIND_Argument) continue;
        FishCheckText text = node_text(source, arg);
        if (WORD_IS(text, "-h") || WORD_IS(text, "--help")) return none;
        break;
    }
    return word;
}

void fish_lsp_lint_reachability(const FishParseTree *tree, FishCheckText source, FishLintEmit emit, void *ctx) {
    for (size_t n = 0; n < tree->nodes.len; n++) {
        const FishParseNode *list = &tree->nodes.items[n];
        if (list->kind != FISH_KIND_JobList || list->kids.len < 2) continue;
        for (size_t i = 0; i + 1 < list->kids.len; i++) {
            FishCheckText word = early_exit_word(tree, source, list->kids.items[i]);
            if (!word.len) continue;
            FishCheckRange first, last;
            if (!fish_parse_tree_range(tree, list->kids.items[i + 1], &first) ||
                !fish_parse_tree_range(tree, list->kids.items[list->kids.len - 1], &last) || !first.len)
                break;
            Str message = str_from_cstr("Unreachable code: nothing runs after '");
            Str name = fish_validation_encode(word.data, word.len);
            str_append(&message, str_view(&name));
            str_push(&message, '\'');
            emit(ctx, (FishCheckRange){first.start, last.start + last.len - first.start}, 4,
                 "unreachable-code", str_view(&message), true);
            str_free(&name);
            str_free(&message);
            break;
        }
    }
}
