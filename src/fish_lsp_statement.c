#include "fish_lsp_statement.h"

#include "fish_lsp_bindings.h"
#include "fish_lsp_source.h"

typedef struct BindingSink {
    FishLspEmitStatementBinding emit;
    void *ctx;
} BindingSink;

static bool option(StrView word) { return word.len > 1 && word.ptr[0] == '-'; }

static StrView before_any(StrView word, const char *delimiters) {
    size_t i = 0;
    while (i < word.len && !memchr(delimiters, word.ptr[i], strlen(delimiters))) i++;
    return sv_sub(word, 0, i);
}

static void name_word(BindingSink sink, const FishLspWord *word, FishLspStatementBindingKind kind,
                      bool definition, bool global, bool local) {
    size_t len = fish_lsp_variable_name_length(word->raw);
    if (!len) return;
    Str name = fish_validation_encode(word->raw.data, len);
    sink.emit(sink.ctx, (FishLspStatementBinding){
        str_view(&name), {word->start, len}, kind, definition, global, local, true,
    });
    str_free(&name);
}

static void set_bindings(const FishLspWords *words, BindingSink sink) {
    bool global = false, local = false, erase = false, query = false, list = false;
    size_t i = 0;
    for (; i < words->len; i++) {
        const FishLspWord *word = &words->items[i];
        StrView arg = str_view(&word->plain);
        if (!word->is_plain) break;
        if (sv_eq_cstr(arg, "--")) {
            i++;
            break;
        }
        if (!option(arg)) break;
        if (arg.ptr[1] == '-') {
            if (sv_eq_cstr(arg, "--global") || sv_eq_cstr(arg, "--universal")) global = true;
            else if (sv_eq_cstr(arg, "--local") || sv_eq_cstr(arg, "--function")) local = true;
            else if (sv_eq_cstr(arg, "--erase")) erase = true;
            else if (sv_eq_cstr(arg, "--query")) query = true;
            else if (sv_eq_cstr(arg, "--names") || sv_eq_cstr(arg, "--show") ||
                     sv_eq_cstr(arg, "--help") || sv_eq_cstr(arg, "--long")) list = true;
            continue;
        }
        for (size_t k = 1; k < arg.len; k++) {
            switch (arg.ptr[k]) {
            case 'g': case 'U': global = true; break;
            case 'l': case 'f': local = true; break;
            case 'e': erase = true; break;
            case 'q': query = true; break;
            case 'n': case 'S': case 'h': case 'L': list = true; break;
            default: break;
            }
        }
    }
    if (list || i >= words->len) return;
    if (erase || query) {
        for (; i < words->len; i++) name_word(sink, &words->items[i], FISH_STATEMENT_SET, false, global, local);
    } else {
        name_word(sink, &words->items[i], FISH_STATEMENT_SET, true, global, local);
    }
}

static void read_bindings(const FishLspWords *words, BindingSink sink) {
    bool global = false, local = false, skip_next = false, options_done = false;
    for (size_t i = 0; i < words->len; i++) {
        if (skip_next) {
            skip_next = false;
            continue;
        }
        const FishLspWord *word = &words->items[i];
        StrView arg = str_view(&word->plain);
        if (!options_done && word->is_plain && sv_eq_cstr(arg, "--")) {
            options_done = true;
            continue;
        }
        if (!options_done && word->is_plain && option(arg)) {
            if (arg.ptr[1] == '-') {
                StrView name = before_any(arg, "=");
                if (sv_eq_cstr(name, "--global") || sv_eq_cstr(name, "--universal")) global = true;
                if (sv_eq_cstr(name, "--local") || sv_eq_cstr(name, "--function")) local = true;
                if (name.len == arg.len &&
                    (sv_eq_cstr(name, "--prompt") || sv_eq_cstr(name, "--prompt-str") ||
                     sv_eq_cstr(name, "--right-prompt") || sv_eq_cstr(name, "--command") ||
                     sv_eq_cstr(name, "--nchars") || sv_eq_cstr(name, "--delimiter"))) skip_next = true;
                continue;
            }
            for (size_t k = 1; k < arg.len; k++) {
                char c = arg.ptr[k];
                if (c == 'g' || c == 'U') global = true;
                if (c == 'l' || c == 'f') local = true;
                if (strchr("pPRcnd", c)) {
                    if (k + 1 == arg.len) skip_next = true;
                    break;
                }
            }
            continue;
        }
        name_word(sink, word, FISH_STATEMENT_READ, true, global, local || !global);
    }
}

static void flag_binding(BindingSink sink, const FishLspWord *word, StrView spelling) {
    if (!spelling.len) return;
    Str name = str_from_cstr("_flag_");
    for (size_t i = 0; i < spelling.len; i++) str_push(&name, spelling.ptr[i] == '-' ? '_' : spelling.ptr[i]);
    sink.emit(sink.ctx, (FishLspStatementBinding){
        str_view(&name), {word->start, word->len}, FISH_STATEMENT_ARGPARSE, true, false, true, false,
    });
    str_free(&name);
}

static void argparse_bindings(const FishLspWords *words, BindingSink sink) {
    bool skip_next = false;
    for (size_t i = 0; i < words->len; i++) {
        const FishLspWord *word = &words->items[i];
        StrView arg = str_view(&word->plain);
        if (sv_eq_cstr(arg, "--")) break;
        if (skip_next) {
            skip_next = false;
            continue;
        }
        if (!word->is_plain) continue;
        if (option(arg)) {
            StrView name = before_any(arg, "=");
            if (name.len == arg.len &&
                (sv_eq_cstr(name, "-n") || sv_eq_cstr(name, "--name") || sv_eq_cstr(name, "-x") ||
                 sv_eq_cstr(name, "--exclusive") || sv_eq_cstr(name, "-N") || sv_eq_cstr(name, "--min-args") ||
                 sv_eq_cstr(name, "-X") || sv_eq_cstr(name, "--max-args"))) skip_next = true;
            continue;
        }

        StrView spec = before_any(arg, "=!");
        if (!spec.len || spec.ptr[0] == '#') continue;
        StrView short_name = before_any(spec, "/");
        if (short_name.len < spec.len) {
            flag_binding(sink, word, short_name);
            flag_binding(sink, word, sv_tail(spec, short_name.len + 1));
        } else if (spec.len > 2 && spec.ptr[1] == '-') {
            flag_binding(sink, word, sv_tail(spec, 2));
        } else {
            flag_binding(sink, word, spec);
        }
    }
}

FishLspStatement fish_lsp_statement(const FishParseTree *tree, FishCheckText source, int node, size_t base) {
    FishLspStatement stmt = {0};
    int cmd = fish_parse_tree_field(tree, node, FISH_ROLE_Command);
    if (cmd < 0) return stmt;
    const FishParseNode *command = &tree->nodes.items[cmd];
    if (!command->sourced || !command->len) return stmt;
    stmt.found = true;
    stmt.command_range = (FishCheckRange){base + command->start, command->len};
    if (stmt.command_range.start < source.len) {
        size_t available = source.len - stmt.command_range.start;
        size_t len = command->len < available ? command->len : available;
        stmt.command = fish_lsp_plain_word((FishCheckText){source.data + stmt.command_range.start, len}, &stmt.plain);
    }
    FishCheckRange range;
    fish_parse_tree_range(tree, node, &range);
    stmt.start = base + range.start;
    stmt.end = stmt.start + range.len;
    stmt.arguments = fish_lsp_argument_words(tree, source, fish_parse_tree_field(tree, node, FISH_ROLE_ArgsOrRedirs), base);
    return stmt;
}

void fish_lsp_statement_bindings(const FishLspStatement *statement, FishLspEmitStatementBinding emit, void *ctx) {
    if (!statement->plain) return;
    BindingSink sink = {emit, ctx};
    StrView command = str_view(&statement->command);
    if (sv_eq_cstr(command, "set")) set_bindings(&statement->arguments, sink);
    else if (sv_eq_cstr(command, "read")) read_bindings(&statement->arguments, sink);
    else if (sv_eq_cstr(command, "argparse")) argparse_bindings(&statement->arguments, sink);
}

void fish_lsp_statement_free(FishLspStatement *statement) {
    str_free(&statement->command);
    fish_lsp_words_free(&statement->arguments);
}
