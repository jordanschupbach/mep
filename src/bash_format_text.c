#include "bash_format_text.h"

#include "bash_parse_lex.h"

void bash_format_lines(StrView text, StrList *lines, BashFormatLineStarts *starts) {
    size_t start = 0;
    do {
        if (starts) array_push(starts, start);
        const size_t newline = sv_find_char(text, '\n', start);
        const size_t end = newline == SV_NPOS ? text.len : newline;
        strlist_push(lines, sv_sub(text, start, end - start));
        if (newline == SV_NPOS) break;
        start = newline + 1;
    } while (start < text.len);
}

size_t bash_format_offset(const BashFormatLineStarts *starts, size_t source_length, int line, int column) {
    if (line < 0) return 0;
    if ((size_t)line >= starts->len) return source_length;
    const size_t start = starts->items[line];
    const size_t offset = column > 0 ? (size_t)column : 0;
    return offset < source_length - start ? start + offset : source_length;
}

StrView bash_format_trim_right(StrView text) {
    while (text.len) {
        const char last = text.ptr[text.len - 1];
        if (last != ' ' && last != '\t' && last != '\r') break;
        --text.len;
    }
    return text;
}

int bash_format_indent_columns(StrView line) {
    int columns = 0;
    for (size_t i = 0; i < line.len; ++i) {
        if (line.ptr[i] == ' ') ++columns;
        else if (line.ptr[i] == '\t') columns += 8 - columns % 8;
        else break;
    }
    return columns;
}

Str bash_format_collapse(StrView text) {
    Str out = STR_INIT;
    bool space = false;
    for (size_t i = 0; i < text.len; ++i) {
        const char ch = text.ptr[i];
        if (ch == '\\' && i + 1 < text.len && text.ptr[i + 1] == '\n') {
            ++i;
            space = true;
        } else if (ch == ' ' || ch == '\t' || ch == '\n') {
            space = true;
        } else {
            if (space && out.len) str_push(&out, ' ');
            space = false;
            str_push(&out, ch);
        }
    }
    return out;
}

Str bash_format_unescape_backquote(StrView text) {
    Str out = STR_INIT;
    for (size_t i = 0; i < text.len; ++i) {
        if (text.ptr[i] == '\\' && i + 1 < text.len &&
            (text.ptr[i + 1] == '$' || text.ptr[i + 1] == '`' || text.ptr[i + 1] == '\\')) {
            ++i;
        }
        str_push(&out, text.ptr[i]);
    }
    return out;
}

typedef enum ArithTokenKind { ARITH_VALUE, ARITH_OP, ARITH_OPEN, ARITH_CLOSE, ARITH_COMMA } ArithTokenKind;
typedef struct ArithToken {
    ArithTokenKind kind;
    StrView text;
} ArithToken;
typedef ARRAY(ArithToken) ArithTokens;

// Skips a quoted or bracketed run starting at s.ptr[i] (the opener); returns
// the index after its closer, or npos.
static size_t skip_balanced(StrView s, size_t i, char open, char close) {
    int depth = 0;
    while (i < s.len) {
        const char c = s.ptr[i];
        if (c == '\\') {
            i += 2;
            continue;
        }
        if (c == '\'' && open != '\'') {
            const size_t q = sv_find_char(s, '\'', i + 1);
            if (q == SV_NPOS) return q;
            i = q + 1;
            continue;
        }
        if (c == '"' && open != '"') {
            const size_t q = skip_balanced(s, i, '"', '"');
            if (q == SV_NPOS) return q;
            i = q;
            continue;
        }
        if (open == close) {
            if (c == close && depth > 0) return i + 1;
            depth = 1;
            i++;
            continue;
        }
        if (c == open) depth++;
        if (c == close && --depth == 0) return i + 1;
        i++;
    }
    return SV_NPOS;
}

static bool arith_lex(StrView s, ArithTokens *out) {
    static const char *const ops[] = {"<<=", ">>=", "**", "++", "--", "<=", ">=", "==", "!=", "&&", "||", "+=", "-=",
                                      "*=",  "/=",  "%=", "&=", "^=", "|=", "<<", ">>", "+",  "-",  "*",  "/",  "%",
                                      "<",   ">",   "=",  "&",  "^",  "|",  "!",  "~",  "?",  ":"};
    size_t i = 0;
    while (i < s.len) {
        const char c = s.ptr[i];
        if (c == ' ' || c == '\t' || c == '\n') {
            i++;
            continue;
        }
        if (c == '\\' && i + 1 < s.len && s.ptr[i + 1] == '\n') {
            i += 2;
            continue;
        }
        if (c == '(') {
            array_push(out, ((ArithToken){ARITH_OPEN, SV_LIT("(")}));
            i++;
            continue;
        }
        if (c == ')') {
            array_push(out, ((ArithToken){ARITH_CLOSE, SV_LIT(")")}));
            i++;
            continue;
        }
        if (c == ',') {
            array_push(out, ((ArithToken){ARITH_COMMA, SV_LIT(",")}));
            i++;
            continue;
        }
        // An operand: a number, a name (with a subscript), an expansion, a
        // quoted string -- and what is glued to it (`$x[1]`, `${a}b`).
        const size_t a = i;
        bool any = false;
        for (;;) {
            if (i >= s.len) break;
            const char d = s.ptr[i];
            if (d == '$') {
                if (i + 1 < s.len && s.ptr[i + 1] == '{') {
                    i = skip_balanced(s, i + 1, '{', '}');
                } else if (i + 1 < s.len && s.ptr[i + 1] == '(') {
                    i = skip_balanced(s, i + 1, '(', ')');
                } else if (i + 1 < s.len && bash_lex_is_name_start(s.ptr[i + 1])) {
                    i++;
                    while (i < s.len && bash_lex_is_name_char(s.ptr[i])) i++;
                } else if (i + 1 < s.len && sv_find_char(SV_LIT("0123456789#?@*!$-_"), s.ptr[i + 1], 0) != SV_NPOS) {
                    i += 2;
                } else {
                    return false;
                }
                if (i == SV_NPOS) return false;
                any = true;
                continue;
            }
            if (d == '"') {
                i = skip_balanced(s, i, '"', '"');
                if (i == SV_NPOS) return false;
                any = true;
                continue;
            }
            if (d == '\'') {
                const size_t q = sv_find_char(s, '\'', i + 1);
                if (q == SV_NPOS) return false;
                i = q + 1;
                any = true;
                continue;
            }
            if (d == '`') {
                const size_t q = skip_balanced(s, i, '`', '`');
                if (q == SV_NPOS) return false;
                i = q;
                any = true;
                continue;
            }
            if (bash_lex_is_name_char(d) || d == '#' || d == '@' || d == '.') {
                i++;
                any = true;
                continue;
            }
            if (d == '[' && any) {
                i = skip_balanced(s, i, '[', ']');
                if (i == SV_NPOS) return false;
                continue;
            }
            break;
        }
        if (any) {
            array_push(out, ((ArithToken){ARITH_VALUE, sv_sub(s, a, i - a)}));
            continue;
        }
        bool matched = false;
        for (size_t k = 0; k < sizeof(ops) / sizeof(ops[0]); ++k) {
            const StrView op = sv_from_cstr(ops[k]);
            if (sv_starts_with(sv_sub(s, i, s.len - i), op)) {
                array_push(out, ((ArithToken){ARITH_OP, op}));
                i += op.len;
                matched = true;
                break;
            }
        }
        if (!matched) return false;
    }
    return true;
}


Str bash_format_arithmetic(StrView text, bool signature) {
    ArithTokens tokens = ARRAY_INIT;
    if (!arith_lex(text, &tokens)) {
        array_free(&tokens);
        Str collapsed = bash_format_collapse(text);
        if (signature) str_insert(&collapsed, 0, SV_LIT("?"));
        return collapsed;
    }
    Str out = STR_INIT;
    bool after_value = false;
    for (size_t i = 0; i < tokens.len; ++i) {
        const ArithToken *token = &tokens.items[i];
        if (signature) {
            str_append(&out, token->text);
            str_push(&out, '\x01');
            continue;
        }
        if (token->kind == ARITH_OP) {
            const bool increment = sv_eq_cstr(token->text, "++") || sv_eq_cstr(token->text, "--");
            const bool sign = sv_eq_cstr(token->text, "+") || sv_eq_cstr(token->text, "-");
            const bool unary = !after_value && (sign || sv_eq_cstr(token->text, "!") || sv_eq_cstr(token->text, "~"));
            if (increment || unary) {
                // Keep consecutive signs distinct, as in `- --x`.
                if (!after_value && (increment || sign) && out.len &&
                    (out.ptr[out.len - 1] == '+' || out.ptr[out.len - 1] == '-')) str_push(&out, ' ');
                str_append(&out, token->text);
                after_value = increment && after_value;
            } else {
                str_push(&out, ' ');
                str_append(&out, token->text);
                str_push(&out, ' ');
                after_value = false;
            }
        } else {
            str_append(&out, token->text);
            if (token->kind == ARITH_COMMA) str_push(&out, ' ');
            after_value = token->kind == ARITH_VALUE || token->kind == ARITH_CLOSE;
        }
    }
    array_free(&tokens);
    if (!signature) {
        str_truncate(&out, bash_format_trim_right(str_view(&out)).len);
        size_t first = 0;
        while (first < out.len && out.ptr[first] == ' ') ++first;
        str_erase(&out, 0, first);
    }
    return out;
}

static size_t comment_mark(BashFormatOutputLine line) {
    if (line.raw || sv_find_char(line.text, '\n', 0) != SV_NPOS) return SV_NPOS;
    return sv_find_char(line.text, '\x01', 0);
}

static size_t visible_width(StrView text) {
    size_t width = 0;
    for (size_t i = 0; i < text.len; ++i) {
        const unsigned char ch = (unsigned char)text.ptr[i];
        if (ch == '\t') width += 8 - width % 8;
        else if ((ch & 0xc0u) != 0x80u) ++width;
    }
    return width;
}

static void append_printed(Str *out, StrView text) {
    size_t start = 0;
    for (size_t i = 0; i < text.len; ++i) {
        if (text.ptr[i] != '\x01') continue;
        str_append(out, sv_sub(text, start, i - start));
        str_push(out, ' ');
        start = i + 1;
    }
    str_append(out, sv_sub(text, start, text.len - start));
}

Str bash_format_join_output(const BashFormatOutputLine *lines, size_t count) {
    Str out = STR_INIT;
    size_t i = 0;
    while (i < count) {
        if (comment_mark(lines[i]) == SV_NPOS) {
            if (lines[i].raw) str_append(&out, lines[i].text);
            else append_printed(&out, lines[i].text);
            str_push(&out, '\n');
            ++i;
            continue;
        }
        size_t end = i, width = 0;
        for (; end < count; ++end) {
            const size_t mark = comment_mark(lines[end]);
            if (mark == SV_NPOS) break;
            const size_t line_width = visible_width(sv_sub(lines[end].text, 0, mark));
            if (line_width > width) width = line_width;
        }
        for (; i < end; ++i) {
            const StrView line = lines[i].text;
            const size_t mark = comment_mark(lines[i]);
            const StrView code = sv_sub(line, 0, mark);
            append_printed(&out, code);
            size_t first = 0;
            while (first < code.len && bash_lex_is_blank(code.ptr[first])) ++first;
            if (first < code.len) {
                const size_t pad = width - visible_width(code) + 1;
                for (size_t space = 0; space < pad; ++space) str_push(&out, ' ');
            }
            append_printed(&out, sv_sub(line, mark + 1, line.len - mark - 1));
            str_push(&out, '\n');
        }
    }
    return out;
}

void bash_format_output_init(BashFormatOutput *output, StrView unit) {
    *output = (BashFormatOutput){.unit = unit, .next_indent = -1, .last_source_line = -1};
}

static void trim_rows(BashFormatOutput *output, size_t count) {
    while (output->lines.len > count) {
        str_free(&array_last(&output->lines).text);
        --output->lines.len;
    }
}

void bash_format_output_free(BashFormatOutput *output) {
    trim_rows(output, 0);
    array_free(&output->lines);
    array_free(&output->pending);
    str_free(&output->current);
}

void bash_format_output_emit(BashFormatOutput *output, StrView text) {
    if (!text.len) return;
    if (!output->current.len) {
        output->line_indent = bash_format_output_indent(output);
        output->next_indent = -1;
        for (int i = 0; i < output->line_indent; ++i) str_append(&output->current, output->unit);
    }
    str_append(&output->current, text);
}

void bash_format_output_comment(BashFormatOutput *output, StrView comment) {
    str_push(&output->current, '\x01');
    str_append(&output->current, bash_format_trim_right(comment));
}

int bash_format_output_indent(const BashFormatOutput *output) {
    if (output->current.len) return output->line_indent;
    return output->next_indent >= 0 ? output->next_indent : output->indent;
}

void bash_format_output_heredoc(BashFormatOutput *output, int first, int last, bool strip_tabs) {
    const BashFormatHeredoc heredoc = {first, last, strip_tabs, output->line_indent};
    array_push(&output->pending, heredoc);
}

static size_t leading_tabs(StrView line) {
    size_t i = 0;
    while (i < line.len && line.ptr[i] == '\t') ++i;
    return i;
}

void bash_format_output_newline(BashFormatOutput *output, size_t source_lines,
    StrView (*line_at)(const void *context, size_t line), const void *context) {
    array_push(&output->lines, ((BashFormatRow){.text = output->current}));
    output->current = (Str)STR_INIT;
    for (size_t i = 0; i < output->pending.len; ++i) {
        const BashFormatHeredoc *heredoc = &output->pending.items[i];
        const size_t first = heredoc->first < 0 ? 0 : (size_t)heredoc->first;
        const size_t last = heredoc->last < 0 ? 0 : (size_t)heredoc->last;
        const bool indent = heredoc->strip_tabs && sv_eq_cstr(output->unit, "\t");
        size_t common = SV_NPOS;
        if (indent) {
            for (size_t j = first; j < last && j < source_lines; ++j) {
                const StrView line = line_at(context, j);
                const size_t tabs = leading_tabs(line);
                if (tabs < line.len && tabs < common) common = tabs;
            }
            if (common == SV_NPOS) common = 0;
        }
        for (size_t j = first; heredoc->last >= 0 && j <= last && j < source_lines; ++j) {
            StrView line = line_at(context, j);
            Str text = STR_INIT;
            if (indent) {
                const size_t tabs = leading_tabs(line);
                const size_t trim = tabs == line.len || j == last || tabs < common ? tabs : common;
                line = sv_sub(line, trim, line.len - trim);
                if (line.len) {
                    const int level = heredoc->indent + (j < last ? 1 : 0);
                    for (int k = 0; k < level; ++k) str_push(&text, '\t');
                }
            }
            str_append(&text, line);
            array_push(&output->lines, ((BashFormatRow){.text = text, .raw = true}));
        }
        if (output->last_source_line < heredoc->last) output->last_source_line = heredoc->last;
    }
    array_clear(&output->pending);
}

void bash_format_output_gap(BashFormatOutput *output) {
    if (!output->lines.len) return;
    const BashFormatRow *last = &array_last(&output->lines);
    if (last->text.len || last->raw) array_push(&output->lines, ((BashFormatRow){0}));
}

BashFormatTrial bash_format_output_begin_trial(const BashFormatOutput *output) {
    BashFormatTrial trial = {
        .line_count = output->lines.len, .current = str_from(str_view(&output->current)), .indent = output->indent,
        .next_indent = output->next_indent, .line_indent = output->line_indent,
        .last_source_line = output->last_source_line,
    };
    for (size_t i = 0; i < output->pending.len; ++i) array_push(&trial.pending, output->pending.items[i]);
    return trial;
}

bool bash_format_output_finish_trial(BashFormatOutput *output, BashFormatTrial *trial) {
    if (output->lines.len == trial->line_count) {
        str_free(&trial->current);
        array_free(&trial->pending);
        return true;
    }
    trim_rows(output, trial->line_count);
    str_free(&output->current);
    array_free(&output->pending);
    output->current = trial->current;
    output->pending = trial->pending;
    output->indent = trial->indent;
    output->next_indent = trial->next_indent;
    output->line_indent = trial->line_indent;
    output->last_source_line = trial->last_source_line;
    *trial = (BashFormatTrial){0};
    return false;
}

Str bash_format_output_finish(BashFormatOutput *output) {
    while (output->lines.len) {
        const BashFormatRow *last = &array_last(&output->lines);
        if (last->text.len || last->raw) break;
        trim_rows(output, output->lines.len - 1);
    }
    ARRAY(BashFormatOutputLine) lines = ARRAY_INIT;
    for (size_t i = 0; i < output->lines.len; ++i) {
        const BashFormatRow *row = &output->lines.items[i];
        array_push(&lines, ((BashFormatOutputLine){str_view(&row->text), row->raw}));
    }
    Str result = bash_format_join_output(lines.items, lines.len);
    array_free(&lines);
    return result;
}

static size_t leading_blanks(StrView line) {
    for (size_t i = 0; i < line.len; ++i) {
        if (!bash_lex_is_blank(line.ptr[i])) return i;
    }
    return SV_NPOS;
}

bool bash_format_at_line_indent(StrView line, int column) {
    return column >= 0 && leading_blanks(line) == (size_t)column;
}

void bash_format_vote_indent(BashFormatIndentVotes *votes, StrView line, int column) {
    if (column <= 0 || column > 16 || !bash_format_at_line_indent(line, column)) return;
    if (line.ptr[0] == '\t') {
        if (column == 1) {
            ++votes->tabs;
            votes->has_votes = true;
        }
        return;
    }
    for (int i = 0; i < column; ++i) {
        if (line.ptr[i] != ' ') return;
    }
    ++votes->spaces[column - 1];
    votes->has_votes = true;
}

Str bash_format_choose_indent(const BashFormatIndentVotes *votes, StrView fallback) {
    // Match lexical ordering: a tab wins ties, then the shortest space unit.
    size_t best = votes->tabs;
    int spaces = 0;
    for (int i = 0; i < 16; ++i) {
        if (votes->spaces[i] > best) {
            best = votes->spaces[i];
            spaces = i + 1;
        }
    }
    if (!best) return str_from(fallback.len ? fallback : SV_LIT("\t"));
    if (!spaces) return str_from(SV_LIT("\t"));
    return str_from(sv_make("                ", (size_t)spaces));
}

void bash_format_vote_case(BashFormatCaseVotes *votes, StrView opener, StrView item, int column) {
    if (!bash_format_at_line_indent(item, column)) return;
    if (bash_format_indent_columns(item) > bash_format_indent_columns(opener)) ++votes->indented;
    else ++votes->flat;
}

typedef struct IndentScan {
    const BashFormatIndentOps *ops;
    const void *source;
    size_t lines;
    BashFormatIndentVotes votes;
} IndentScan;

static void vote_indent_at(IndentScan *scan, int line, int col) {
    if (line >= 0 && (size_t)line < scan->lines) {
        bash_format_vote_indent(&scan->votes, scan->ops->line(scan->source, (size_t)line), col);
    }
}

static void vote_body(IndentScan *scan, BashFormatIndentNode body) {
    for (size_t i = 0; i < body.statements; ++i) {
        BashRange range = scan->ops->child(body.node, BASH_INDENT_STATEMENT, i).range;
        vote_indent_at(scan, range.line, range.col);
    }
}

static void vote_command_bodies(IndentScan *scan, BashFormatIndentNode command) {
    for (size_t i = 0; i < command.bodies; ++i) {
        vote_body(scan, scan->ops->child(command.node, BASH_INDENT_BODY, i));
    }
}

static void vote_first_level(IndentScan *scan, BashFormatIndentNode command) {
    if (command.function) {
        for (size_t i = 0; i < command.commands; ++i) {
            vote_command_bodies(scan, scan->ops->child(command.node, BASH_INDENT_SUBCOMMAND, i));
        }
        return;
    }
    if (!command.case_command) {
        vote_command_bodies(scan, command);
        return;
    }
    for (size_t i = 0; i < command.case_items; ++i) {
        BashFormatIndentNode item = scan->ops->child(command.node, BASH_INDENT_CASE_ITEM, i);
        BashFormatIndentNode body = scan->ops->child(item.node, BASH_INDENT_CASE_BODY, 0);
        const BashRange range = item.range;
        if (range.line >= 0 && (size_t)range.line < scan->lines && range.col > 0 &&
            bash_format_at_line_indent(scan->ops->line(scan->source, (size_t)range.line), range.col)) {
            vote_indent_at(scan, range.line, range.col);
        } else if (body.statements && body.range.line > range.line) {
            vote_body(scan, body);
        } else if (item.terminator_width && range.end_line > range.line) {
            vote_indent_at(scan, range.end_line, range.end_col - (int)item.terminator_width);
        }
    }
}

Str bash_format_detect_indent(BashFormatIndentNode top, const BashFormatIndentOps *ops,
                              const void *source, size_t lines, StrView fallback) {
    IndentScan scan = {.ops = ops, .source = source, .lines = lines};
    BashFormatIndentVotes continuations = {0};
    for (size_t i = 0; i < top.statements; ++i) {
        BashFormatIndentNode statement = ops->child(top.node, BASH_INDENT_STATEMENT, i);
        if (statement.range.col) continue;
        int previous_end = statement.range.line;
        for (size_t j = 0; j < statement.pipelines; ++j) {
            BashFormatIndentNode pipeline = ops->child(statement.node, BASH_INDENT_PIPELINE, j);
            if (!scan.votes.has_votes && j && pipeline.range.line > previous_end &&
                pipeline.range.line >= 0 && (size_t)pipeline.range.line < lines) {
                bash_format_vote_indent(&continuations, ops->line(source, (size_t)pipeline.range.line),
                                        pipeline.range.col);
            }
            previous_end = pipeline.range.end_line;
            for (size_t k = 0; k < pipeline.commands; ++k) {
                BashFormatIndentNode command = ops->child(pipeline.node, BASH_INDENT_COMMAND, k);
                if (command.range.line == statement.range.line) vote_first_level(&scan, command);
                if (scan.votes.has_votes || j || k || !command.simple) continue;
                int previous_word_end = command.range.line;
                for (size_t w = 0; w < command.words; ++w) {
                    BashRange range = ops->child(command.node, BASH_INDENT_WORD, w).range;
                    if (range.line > previous_word_end && range.line >= 0 && (size_t)range.line < lines) {
                        bash_format_vote_indent(&continuations, ops->line(source, (size_t)range.line), range.col);
                    }
                    previous_word_end = range.end_line;
                }
            }
        }
    }
    return bash_format_choose_indent(scan.votes.has_votes ? &scan.votes : &continuations, fallback);
}

bool bash_format_inline_range(BashRange body, int open_line, int close_line) {
    return body.line == open_line && body.end_line == close_line;
}

bool bash_format_input_blank(StrView text) {
    for (size_t i = 0; i < text.len; ++i) {
        if (!bash_lex_is_blank(text.ptr[i]) && text.ptr[i] != '\n') return false;
    }
    return true;
}

bool bash_format_input_supported(StrView text) {
    return sv_find_char(text, '\x01', 0) == SV_NPOS && sv_find_char(text, '\r', 0) == SV_NPOS;
}

bool bash_format_same_script(BashFormatSignatureInput before, BashFormatSignatureInput after,
                             const BashFormatSignatureOps *ops, int *error_line) {
    *error_line = 0;
    if (before.statements != after.statements) return false;
    for (size_t i = 0; i < before.statements; ++i) {
        Str left = ops->statement(before.context, i);
        Str right = ops->statement(after.context, i);
        const bool same = sv_eq(str_view(&left), str_view(&right));
        str_free(&left);
        str_free(&right);
        if (!same) {
            *error_line = ops->line(before.context, i, false) + 1;
            return false;
        }
    }
    if (before.comments != after.comments) return false;
    for (size_t i = 0; i < before.comments; ++i) {
        const StrView left = bash_format_trim_right(ops->comment(before.context, i));
        const StrView right = bash_format_trim_right(ops->comment(after.context, i));
        if (!sv_eq(left, right)) {
            *error_line = ops->line(before.context, i, true) + 1;
            return false;
        }
    }
    return true;
}

static bool position_before(int line, int col, int other_line, int other_col) {
    return line < other_line || (line == other_line && col < other_col);
}

Str bash_format_span_signature(StrView source, const BashFormatLineStarts *starts, BashRange range,
                               size_t count, const BashFormatSpanOps *ops, void *context) {
    const size_t first = bash_format_offset(starts, source.len, range.line, range.col);
    const size_t end = bash_format_offset(starts, source.len, range.end_line, range.end_col);
    size_t cursor = first;
    int line = range.line, col = range.col;
    Str result = STR_INIT;
    for (size_t i = 0; i < count; ++i) {
        const BashRange part = ops->range(context, i);
        if (position_before(part.line, part.col, line, col) ||
            position_before(range.end_line, range.end_col, part.end_line, part.end_col)) {
            str_free(&result);
            return str_from(sv_sub(source, first, end > first ? end - first : 0));
        }
        const size_t start = bash_format_offset(starts, source.len, part.line, part.col);
        if (start > cursor) str_append(&result, sv_sub(source, cursor, start - cursor));
        Str signature = ops->signature(context, i);
        str_append(&result, str_view(&signature));
        str_free(&signature);
        line = part.end_line;
        col = part.end_col;
        cursor = bash_format_offset(starts, source.len, line, col);
    }
    if (end > cursor) str_append(&result, sv_sub(source, cursor, end - cursor));
    return result;
}

void bash_format_heredoc_signature(Str *out, StrView target, int first, int last, bool strip_tabs,
                                   size_t count, StrView (*line)(const void *, size_t), const void *context) {
    str_append(out, target);
    str_push(out, '\x02');
    if (first < 0) first = 0;
    for (int i = first; i <= last && (size_t)i < count; ++i) {
        StrView text = line(context, (size_t)i);
        if (strip_tabs) {
            const size_t tabs = leading_tabs(text);
            text = sv_sub(text, tabs, text.len - tabs);
        }
        str_append(out, text);
        str_push(out, '\n');
    }
}

void bash_format_signature_sequence(Str *out, StrView open, StrView close, size_t count,
                                    BashFormatSignatureChild child, BashFormatSignatureSeparator separator,
                                    void *context) {
    str_append(out, open);
    for (size_t i = 0; i < count; ++i) {
        if (i && separator) str_append(out, separator(context, i - 1));
        child(context, i, out);
    }
    str_append(out, close);
}

void bash_format_assignment_signature(Str *out, StrView name, const StrView *subscript, bool append,
                                      bool declaration, bool array, size_t count,
                                      BashFormatSignatureChild word, void *context) {
    str_append(out, SV_LIT("S{"));
    str_append(out, name);
    if (subscript) {
        str_push(out, '[');
        str_append(out, *subscript);
        str_push(out, ']');
    }
    str_append(out, append ? SV_LIT("+=") : SV_LIT("="));
    if (array) {
        str_push(out, '(');
        for (size_t i = 0; i < count; ++i) {
            word(context, i, out);
            str_push(out, '\x03');
        }
        str_push(out, ')');
    } else {
        word(context, 0, out);
    }
    str_append(out, declaration ? SV_LIT("d}") : SV_LIT("}"));
}

void bash_format_command_signature(Str *out, const BashFormatCommandSignature *command,
    void (*child)(void *, BashFormatCommandChild, size_t, Str *), void *context) {
    str_appendf(out, "C%d{", command->kind);
    for (BashFormatCommandChild group = BASH_SIG_ASSIGNMENT; group < BASH_SIG_CHILD_COUNT; ++group) {
        if (group == BASH_SIG_ITEM) {
            if (command->has_else) str_append(out, SV_LIT("else"));
            if (command->loop) {
                str_append(out, command->variable);
                str_append(out, command->has_in ? SV_LIT(" in ") : SV_LIT(" "));
            }
        }
        if (group == BASH_SIG_COMMAND && command->function_like) {
            str_append(out, command->name);
            if (command->function_keyword) str_push(out, '!');
        }
        for (size_t i = 0; i < command->counts[group]; ++i) {
            if (group == BASH_SIG_ARITH) str_push(out, '#');
            child(context, group, i, out);
            if (group == BASH_SIG_ITEM) str_push(out, '\x03');
        }
    }
    str_push(out, '}');
}

Str bash_format_substitution_signature(StrView text, bool process, bool backquoted, bool has_body,
    bool (*parse_body)(void *, StrView, Str *), Str (*body)(void *), void *context) {
    Str signature = STR_INIT;
    StrView prefix = SV_LIT("$(");
    if (backquoted && text.len >= 2 && sv_find_char(text, '\\', 0) != SV_NPOS) {
        Str inner = bash_format_unescape_backquote(sv_sub(text, 1, text.len - 2));
        const bool parsed = parse_body(context, str_view(&inner), &signature);
        str_free(&inner);
        if (!parsed) {
            str_free(&signature);
            return str_from(text);
        }
    } else if (has_body) {
        signature = body(context);
        if (process) prefix = sv_sub(text, 0, text.len < 2 ? text.len : 2);
    } else {
        return str_from(text);
    }
    Str out = str_from(prefix);
    str_append(&out, str_view(&signature));
    str_free(&signature);
    str_push(&out, ')');
    return out;
}

Str bash_format_arithmetic_signature(StrView text) {
    Str signature = bash_format_arithmetic(text, true);
    Str out = str_from(SV_LIT("$(("));
    str_append(&out, str_view(&signature));
    str_free(&signature);
    str_append(&out, SV_LIT("))"));
    return out;
}
