#include "bash_format_internal.h"
#include "base/sort.h"

static int compare_comments(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const BashComment *x = a, *y = b;
    return x->range.line != y->range.line ? x->range.line - y->range.line : x->range.col - y->range.col;
}

BashFormatSource bash_source_parse(StrView text) {
    BashFormatSource s = {.text = text};
    bash_format_lines(text, &s.lines, &s.starts);
    if (sv_ends_with(text, SV_LIT("\n"))) text.len--;
    s.parse = bash_parse(text);
    BashComments *cs = &s.parse.comments;
    sort_like_std(cs->items, cs->len, sizeof(*cs->items), compare_comments, NULL);
    size_t n = 0;
    for (size_t i = 0; i < cs->len; i++) {
        if (n && !compare_comments(&cs->items[n - 1], &cs->items[i], NULL)) continue;
        cs->items[n++] = cs->items[i];
    }
    cs->len = n;
    return s;
}

void bash_source_free(BashFormatSource *s) {
    bash_parse_free(&s->parse);
    strlist_free(&s->lines);
    array_free(&s->starts);
}

typedef struct {
    const BashFormatSource *source;
    BashFormatCaseVotes votes;
} CaseCounter;

static bool count_case(void *data, const BashCommand *c, const BashCommand *function) {
    (void)function;
    CaseCounter *counter = data;
    if (c->kind != BASH_CMD_CASE || !c->keywords.len) return true;
    StrView opener = bash_source_line(counter->source, (size_t)c->keywords.items[0].line);
    for (size_t i = 0; i < c->case_items.len; i++) {
        BashRange r = c->case_items.items[i].range;
        bash_format_vote_case(&counter->votes, opener, bash_source_line(counter->source, (size_t)r.line), r.col);
    }
    return true;
}
static BashFormatIndentNode indent_list(const BashList *list) {
    BashFormatIndentNode view = {0};
    if (list) {
        view.node = list;
        view.range = list->range;
        view.statements = list->items.len;
    }
    return view;
}

static BashFormatIndentNode indent_child(const void *parent, BashFormatIndentChild kind, size_t i) {
    BashFormatIndentNode view = {0};
    switch (kind) {
        case BASH_INDENT_STATEMENT: {
            const BashAndOr *statement = &((const BashList *)parent)->items.items[i];
            view.node = statement;
            view.range = statement->range;
            view.pipelines = statement->pipelines.len;
            break;
        }
        case BASH_INDENT_PIPELINE: {
            const BashPipeline *pipeline = &((const BashAndOr *)parent)->pipelines.items[i];
            view.node = pipeline;
            view.range = pipeline->range;
            view.commands = pipeline->commands.len;
            break;
        }
        case BASH_INDENT_COMMAND:
        case BASH_INDENT_SUBCOMMAND: {
            const BashCommand *command = kind == BASH_INDENT_COMMAND
                                             ? &((const BashPipeline *)parent)->commands.items[i]
                                             : &((const BashCommand *)parent)->sub.items[i];
            view.node = command;
            view.range = command->range;
            view.commands = command->sub.len;
            view.bodies = command->bodies.len;
            view.case_items = command->case_items.len;
            view.words = command->words.len;
            view.function = command->kind == BASH_CMD_FUNCTION;
            view.case_command = command->kind == BASH_CMD_CASE;
            view.simple = command->kind == BASH_CMD_SIMPLE;
            break;
        }
        case BASH_INDENT_BODY: return indent_list(((const BashCommand *)parent)->bodies.items[i]);
        case BASH_INDENT_CASE_BODY: return indent_list(((const BashCaseItem *)parent)->body);
        case BASH_INDENT_CASE_ITEM: {
            const BashCaseItem *item = &((const BashCommand *)parent)->case_items.items[i];
            view.node = item;
            view.range = item->range;
            view.terminator_width = item->terminator.len;
            break;
        }
        case BASH_INDENT_WORD: view.range = ((const BashCommand *)parent)->words.items[i].range; break;
    }
    return view;
}

static Str render(const BashFormatSource *s, const BashFormatOptions *options) {
    static const BashFormatIndentOps ops = {indent_child, bash_source_line};
    Str detected = {0};
    if (!options->indent.len)
        detected =
            bash_format_detect_indent(indent_list(&s->parse.program), &ops, s, s->lines.len, options->default_indent);
    bool case_indent = options->case_indent == 1;
    if (options->case_indent < 0) {
        CaseCounter counter = {.source = s};
        bash_walk(&s->parse.program, (BashVisitor){.context = &counter, .command = count_case});
        case_indent = counter.votes.indented > counter.votes.flat;
    }
    Str out = bash_print_script(s, options->indent.len ? options->indent : str_view(&detected), case_indent);
    str_free(&detected);
    return out;
}
static bool keep_parse_error(BashFormatResult *result, const BashParseResult *parse) {
    for (size_t i = 0; i < parse->errors.len; ++i) {
        const BashParseError error = parse->errors.items[i];
        const bool fatal = parse->has_syntax_error ? !error.warning : sv_eq_cstr(error.code, "unterminated-heredoc");
        if (!fatal) continue;
        str_set(&result->error, error.message);
        result->error_line = error.range.line + 1;
        if (parse->has_syntax_error && !result->error.len) str_set(&result->error, SV_LIT("syntax error"));
        return true;
    }
    if (parse->has_syntax_error) str_set(&result->error, SV_LIT("syntax error"));
    return parse->has_syntax_error;
}

BashFormatResult bash_format_script(StrView input, const BashFormatOptions *options) {
    const BashFormatOptions defaults = {.default_indent = SV_LIT("\t"), .case_indent = -1};
    if (!options) options = &defaults;
    BashFormatResult result = {.text = str_from(input)};
    if (!bash_format_input_supported(input)) {
        str_set(&result.error, SV_LIT("the script has carriage returns or control characters; left as it is"));
        return result;
    }
    BashFormatSource before = bash_source_parse(input);
    if (keep_parse_error(&result, &before.parse)) {
        bash_source_free(&before);
        return result;
    }
    Str formatted = render(&before, options);
    if (bash_format_input_blank(input)) str_set(&formatted, input);
    BashFormatSource after = bash_source_parse(str_view(&formatted));
    result.ok = !after.parse.has_syntax_error && bash_verify_format(&before, &after, &result.error_line);
    bash_source_free(&after);
    bash_source_free(&before);
    if (!result.ok) {
        str_set(&result.error, SV_LIT("could not lay this script out without changing what it does; left as it is"));
    }
    if (result.ok || options->unchecked) {
        str_free(&result.text);
        result.text = formatted;
    } else {
        str_free(&formatted);
    }
    return result;
}

void bash_format_result_free(BashFormatResult *result) {
    str_free(&result->text);
    str_free(&result->error);
    *result = (BashFormatResult){0};
}
