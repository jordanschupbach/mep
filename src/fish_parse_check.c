#include "fish_parse_check.h"

typedef struct FishChecker {
    const FishCheckOps *ops;
    void *ctx;
} FishChecker;

static FishCheckNode node(FishChecker c, int index) {
    return index >= 0 ? c.ops->node(c.ctx, index) : (FishCheckNode){.parent = -1};
}

static int field(FishChecker c, int index, FishCheckRole role) {
    return index >= 0 ? c.ops->field(c.ctx, index, role) : -1;
}

static FishCheckRange range(FishChecker c, int index) {
    FishCheckRange result = {0};
    c.ops->range(c.ctx, index, &result);
    return result;
}

static bool matches(FishCheckText text, const char32_t *word) {
    size_t i = 0;
    while (i < text.len && word[i] && word[i] == text.data[i]) i++;
    return i == text.len && !word[i];
}

static void report(FishChecker c, FishCheckRange r, const char *message) {
    c.ops->error(c.ctx, r.start, r.len, sv_from_cstr(message));
}

static void background_error(FishChecker c, FishCheckRange r, const char *word) {
    Str message = str_printf("The '%s' command can not be used immediately after a backgrounded job", word);
    c.ops->error(c.ctx, r.start, r.len, str_view(&message));
    str_free(&message);
}

static void bad_pipeline(FishChecker c, FishCheckRange r, FishCheckText command) {
    Str name = fish_validation_encode(command.data, command.len);
    Str message = str_from_cstr("The '");
    str_append(&message, str_view(&name));
    str_append_cstr(&message, "' command can not be used in a pipeline");
    c.ops->error(c.ctx, r.start, r.len, str_view(&message));
    str_free(&message);
    str_free(&name);
}

static void job_conjunction(FishChecker c, int index) {
    int job = field(c, index, FISH_ROLE_Job);
    FishCheckNode continuations = node(c, field(c, index, FISH_ROLE_Continuations));
    for (size_t i = 0; i < continuations.count; i++) {
        int next = continuations.children[i];
        if (field(c, job, FISH_ROLE_Bg) >= 0) {
            int op = field(c, next, FISH_ROLE_Conjunction);
            background_error(c, range(c, op), node(c, op).token == FISH_PTOK_AndAnd ? "&&" : "||");
            return;
        }
        job = field(c, next, FISH_ROLE_Job);
    }
}

static void backgrounded(FishChecker c, int job) {
    FishCheckRange source;
    if (!c.ops->range(c.ctx, job, &source)) return;
    int conjunction = node(c, job).parent;
    FishCheckNode jc = node(c, conjunction);
    if (jc.kind != FISH_KIND_JobConjunction) return;
    FishCheckNode host = node(c, jc.parent);
    if (host.kind == FISH_KIND_IfClause || host.kind == FISH_KIND_WhileHeader) {
        report(c, source, "Backgrounded commands can not be used as conditionals");
    } else if (host.kind == FISH_KIND_JobList) {
        for (size_t i = 0; i + 1 < host.count; i++) {
            if (host.children[i] != conjunction) continue;
            int decorator = field(c, host.children[i + 1], FISH_ROLE_Decorator);
            if (decorator >= 0) {
                background_error(c, range(c, decorator), node(c, decorator).keyword == FISH_KW_And ? "and" : "or");
            }
            break;
        }
    }
}

static int argument_child(FishChecker c, int item) {
    FishCheckNode wrapper = node(c, item);
    return wrapper.count && node(c, wrapper.children[0]).kind == FISH_KIND_Argument ? wrapper.children[0] : -1;
}

static bool help_argument(FishChecker c, int statement) {
    FishCheckNode args = node(c, field(c, statement, FISH_ROLE_ArgsOrRedirs));
    for (size_t i = 0; i < args.count; i++) {
        int child = argument_child(c, args.children[i]);
        if (child < 0) continue;
        FishCheckText text = c.ops->text(c.ctx, child);
        return matches(text, U"-h") || matches(text, U"--help");
    }
    return false;
}

static bool inside_loop(FishChecker c, int statement) {
    for (int ancestor = node(c, statement).parent; ancestor >= 0; ancestor = node(c, ancestor).parent) {
        if (node(c, ancestor).kind != FISH_KIND_BlockStatement) continue;
        FishCheckNode header = node(c, field(c, ancestor, FISH_ROLE_Header));
        if (!header.count) continue;
        FishCheckKind kind = node(c, header.children[0]).kind;
        if (kind == FISH_KIND_ForHeader || kind == FISH_KIND_WhileHeader) return true;
        if (kind == FISH_KIND_FunctionHeader) break;
    }
    return false;
}

static bool literal_builtin(FishCheckText command) {
    for (size_t i = 0; i < command.len; i++) {
        char32_t cp = command.data[i];
        if (cp == '$' || cp == '(' || cp == '*' || cp == '{') return false;
    }
    return true;
}

static void decorated(FishChecker c, int dst) {
    FishCheckRange r = range(c, dst);
    FishCheckKw decoration = node(c, field(c, dst, FISH_ROLE_OptDecoration)).keyword;
    int statement = node(c, dst).parent;
    int job = node(c, statement).parent;
    while (job >= 0 && node(c, job).kind != FISH_KIND_JobPipeline) job = node(c, job).parent;
    bool pipeline = job >= 0 && node(c, field(c, job, FISH_ROLE_Continuation)).count != 0;
    bool subsequent = pipeline && field(c, job, FISH_ROLE_Statement) != statement;
    bool errored = false;
    if (pipeline && decoration == FISH_KW_Exec) {
        report(c, r, "The 'exec' command can not be used in a pipeline");
        errored = true;
    }
    int command_index = field(c, dst, FISH_ROLE_Command);
    FishCheckText source = c.ops->text(c.ctx, command_index);
    if (subsequent && decoration == FISH_KW_None) {
        if (matches(source, U"and") || matches(source, U"or")) {
            bad_pipeline(c, r, source);
            errored = true;
        }
        if (matches(source, U"time")) {
            report(c, r, "The 'time' command may only be at the beginning of a pipeline");
            errored = true;
        }
    }
    if (matches(source, U"$status")) {
        report(c, r, "$status is not valid as a command. See `help language#conditions`");
        errored = true;
    }
    if (!source.len) return;
    FishCheckText command;
    if (c.ops->expand_command(c.ctx, source, range(c, command_index).start, &command)) errored = true;
    bool break_cmd = matches(command, U"break");
    bool continue_cmd = matches(command, U"continue");
    if (!errored && pipeline && (break_cmd || continue_cmd || matches(command, U"exec") ||
                                 matches(command, U"case") || matches(command, U"return"))) {
        bad_pipeline(c, r, command);
        errored = true;
    }
    if (!errored && (break_cmd || continue_cmd) && !help_argument(c, dst) && !inside_loop(c, dst)) {
        report(c, r, break_cmd ? "'break' while not inside of loop" : "'continue' while not inside of loop");
        errored = true;
    }
    if (!errored && decoration == FISH_KW_Builtin && literal_builtin(source) && !c.ops->builtin(source)) {
        Str name = fish_validation_encode(source.data, source.len);
        Str message = str_from_cstr("Unknown builtin '");
        str_append(&message, str_view(&name));
        str_push(&message, '\'');
        c.ops->error(c.ctx, r.start, r.len, str_view(&message));
        str_free(&message);
        str_free(&name);
    }
    c.ops->flush_command_errors(c.ctx);
}

static void redirection_list(FishChecker c, int index, FishCheckKind kind) {
    FishCheckNode list = node(c, field(c, index, FISH_ROLE_ArgsOrRedirs));
    for (size_t i = 0; i < list.count; i++) {
        int child = argument_child(c, list.children[i]);
        if (child >= 0) {
            report(c, range(c, child), kind == FISH_KIND_BraceStatement
                ? "'}' does not take arguments. Did you forget a ';'?"
                : "'end' does not take arguments. Did you forget a ';'?");
            return;
        }
    }
}

static void walk(FishChecker c, int index) {
    FishCheckNode current = node(c, index);
    switch (current.kind) {
        case FISH_KIND_JobConjunction: job_conjunction(c, index); break;
        case FISH_KIND_Argument: c.ops->argument(c.ctx, index); break;
        case FISH_KIND_JobPipeline:
            if (field(c, index, FISH_ROLE_Bg) >= 0) backgrounded(c, index);
            break;
        case FISH_KIND_DecoratedStatement: decorated(c, index); break;
        case FISH_KIND_BlockStatement: case FISH_KIND_BraceStatement: case FISH_KIND_IfStatement: case FISH_KIND_SwitchStatement:
            redirection_list(c, index, current.kind);
            break;
        default: break;
    }
    for (size_t i = 0; i < current.count; i++) walk(c, current.children[i]);
}

void fish_check_tree(const FishCheckOps *ops, void *ctx) {
    walk((FishChecker){ops, ctx}, 0);
}

static FishCheckText subtext(FishCheckText text, size_t start, size_t end) {
    return (FishCheckText){text.data + start, end - start};
}

static void check_argument_part(const FishExpandOps *ops, void *ctx, FishCheckText text, size_t start,
                                size_t first, size_t last, FishValidationError emit, void *error_ctx) {
    FishCheckText unescaped;
    if (ops->unescape(ctx, subtext(text, first, last), true, false, &unescaped)) {
        fish_validate_argument_variables(unescaped.data, unescaped.len, start, ops->valid, emit, error_ctx);
        return;
    }
    bool incomplete = false;
    if (text.len == 2 && text.data[0] == '\\') {
        char32_t c = text.data[1];
        incomplete = c == 'c' || c == 'u' || c == 'U' || c == 'x' || c == 'X';
    }
    Str bytes = fish_validation_encode(text.data, text.len);
    Str message = str_from_cstr(incomplete ? "Incomplete escape sequence '" : "Invalid token '");
    str_append(&message, str_view(&bytes));
    str_push(&message, '\'');
    emit(error_ctx, start + first, last - first, str_view(&message));
    str_free(&message);
    str_free(&bytes);
}

typedef struct NestedError {
    size_t offset;
    FishValidationError emit;
    void *ctx;
} NestedError;

static void offset_error(void *ctx, size_t start, size_t len, StrView message) {
    NestedError *nested = ctx;
    nested->emit(nested->ctx, start == SIZE_MAX ? start : start + nested->offset, len, message);
}

void fish_check_argument(const FishExpandOps *ops, void *ctx, FishCheckText text, size_t start,
                         FishValidationError emit, void *error_ctx) {
    size_t cursor = 0, checked = 0;
    bool quoted = false;
    for (;;) {
        bool dollar = false;
        FishCheckSubstitution sub;
        int found = ops->locate(text, &cursor, false, &quoted, &dollar, &sub);
        if (found < 0) {
            emit(error_ctx, start, 1, SV_LIT("Mismatched parenthesis"));
            return;
        }
        if (!found) break;
        check_argument_part(ops, ctx, text, start, checked, sub.start - (dollar ? 1 : 0), emit, error_ctx);
        NestedError nested = {start + sub.start + 1, emit, error_ctx};
        ops->nested(subtext(text, sub.command_start, sub.command_end), offset_error, &nested);
        checked = sub.end;
    }
    check_argument_part(ops, ctx, text, start, checked, text.len, emit, error_ctx);
}

bool fish_check_expand_command(const FishExpandOps *ops, void *ctx, FishCheckText text, size_t start,
                                FishValidationError emit, void *error_ctx, FishCheckText *command) {
    *command = (FishCheckText){U"", 0};
    if (fish_validation_clean_command(text.data, text.len)) {
        *command = text;
        return false;
    }
    size_t cursor = 0;
    FishCheckSubstitution sub;
    int found = ops->locate(text, &cursor, true, NULL, NULL, &sub);
    if (found < 0) return true;
    if (found > 0) {
        emit(error_ctx, start + sub.start, sub.end - sub.start,
             SV_LIT("command substitutions not allowed in command position. Try var=(your-cmd) $var ..."));
        return true;
    }
    FishCheckText expanded;
    if (!ops->unescape(ctx, text, true, true, &expanded)) expanded = (FishCheckText){U"", 0};
    bool any;
    if (fish_validate_command_variables(expanded.data, expanded.len, start, ops->valid, emit, error_ctx, &any)) return true;
    if (!any && !ops->unescape(ctx, text, false, true, command)) *command = (FishCheckText){U"", 0};
    return false;
}
