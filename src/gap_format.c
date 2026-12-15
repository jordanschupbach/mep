// GAP indentation follows the layout of GAP's function printer.
#include "gap_format.h"

#include "base/mem.h"
#include "gap_expression.h"

typedef struct Frame {
    char kind;
    int base;
    bool header, in_stmt;
} Frame;

typedef ARRAY(Frame) Frames;

typedef struct FormatLine {
    StrView text;
    uint32_t start;
    GapTokenKind first_kind;
    bool verbatim, keep_end;
} FormatLine;

static bool is_closer(GapTokenKind kind) {
    return kind == GAP_TOKEN_End || kind == GAP_TOKEN_Fi || kind == GAP_TOKEN_Od || kind == GAP_TOKEN_Until ||
           kind == GAP_TOKEN_Elif || kind == GAP_TOKEN_Else || kind == GAP_TOKEN_RParen ||
           kind == GAP_TOKEN_RBracket || kind == GAP_TOKEN_RBrace;
}

static size_t leading_space(StrView text, bool cr) {
    size_t offset = 0;
    while (offset < text.len) {
        char c = text.ptr[offset];
        if (c != ' ' && c != '\t' && c != '\f' && (!cr || c != '\r')) break;
        offset++;
    }
    return offset;
}

static GapTokenKind next_code(const FormatLine *lines, size_t count, size_t row) {
    for (size_t i = row + 1; i < count; i++) {
        if (lines[i].first_kind != GAP_TOKEN_Eof) return lines[i].first_kind;
        StrView text = lines[i].text;
        size_t start = leading_space(text, true);
        if (start < text.len && text.ptr[start] != '#') break;
    }
    return GAP_TOKEN_Eof;
}

static FormatLine *source_lines(const GapCursor *cursor) {
    const GapScanner *scanner = &cursor->scanner;
    size_t count = scanner->line_starts.len;
    FormatLine *lines = xcalloc(count, sizeof(*lines));
    for (size_t i = 0; i < count; i++) {
        size_t start = scanner->line_starts.items[i];
        size_t end = i + 1 < count ? scanner->line_starts.items[i + 1] - 1 : scanner->text.len;
        lines[i].start = (uint32_t)start;
        lines[i].text = sv_sub(scanner->text, start, end - start);
    }
    for (size_t i = 0; i < cursor->tokens.len; i++) {
        const GapScanToken *token = &cursor->tokens.items[i];
        if (token->kind == GAP_TOKEN_Eof || token->end <= token->begin) continue;
        int first = gap_scan_line(scanner, token->begin);
        int last = gap_scan_line(scanner, token->end - 1);
        for (int row = first; row < last; row++) lines[row].keep_end = true;
        for (int row = first + 1; row <= last; row++) lines[row].verbatim = true;
    }
    for (size_t i = 0; i < cursor->tokens.len; i++) {
        const GapScanToken *token = &cursor->tokens.items[i];
        if (token->kind == GAP_TOKEN_Eof) continue;
        FormatLine *line = &lines[gap_scan_line(scanner, token->begin)];
        if (line->first_kind != GAP_TOKEN_Eof || line->verbatim) continue;
        if (token->begin == line->start + leading_space(line->text, false)) line->first_kind = token->kind;
    }
    return lines;
}

static void start_statement(Frames *stack) {
    Frame *frame = &array_last(stack);
    if (!frame->header) frame->in_stmt = true;
}

static void pop_to(Frames *stack, char kind) {
    while (stack->len > 1 && array_last(stack).kind != kind) stack->len--;
    if (stack->len > 1) stack->len--;
}

static int frame_base(const Frames *stack, char kind) {
    for (size_t i = stack->len; i-- > 1;) {
        if (stack->items[i].kind == kind) return stack->items[i].base;
    }
    return stack->items[0].base;
}

static char closing_frame(GapTokenKind kind) {
    switch (kind) {
    case GAP_TOKEN_End: return 'F';
    case GAP_TOKEN_Fi: case GAP_TOKEN_Elif: case GAP_TOKEN_Else: return 'I';
    case GAP_TOKEN_Od: return 'L';
    case GAP_TOKEN_Until: return 'R';
    default: return 'B';
    }
}

static int indent_line(const FormatLine *lines, size_t count, size_t row, const Frames *stack, int unit,
                       bool first, GapTokenKind kind) {
    int indent;
    if (first && is_closer(kind)) {
        indent = frame_base(stack, closing_frame(kind));
    } else {
        GapTokenKind next = first ? GAP_TOKEN_Eof : next_code(lines, count, row);
        const Frame *top = &array_last(stack);
        indent = next == GAP_TOKEN_Elif || next == GAP_TOKEN_Else
                     ? frame_base(stack, 'I')
                     : top->base + unit + (top->kind != 'B' && top->in_stmt && !top->header ? unit : 0);
    }
    return indent > 0 ? indent : 0;
}

static Str format_lines(const GapCursor *cursor, int unit) {
    const GapScanner *scanner = &cursor->scanner;
    const GapScanToken *tokens = cursor->tokens.items;
    size_t token_count = cursor->tokens.len;
    size_t line_count = scanner->line_starts.len;
    FormatLine *lines = source_lines(cursor);
    Frames stack = ARRAY_INIT;
    Frame file = {.kind = '0', .base = -unit};
    array_push(&stack, file);
    Str out = {0};
    size_t ti = 0;
    int last_indent = 0;
    for (size_t row = 0; row < line_count; row++) {
        const FormatLine *line = &lines[row];
        while (ti < token_count && tokens[ti].kind != GAP_TOKEN_Eof &&
               gap_scan_line(scanner, tokens[ti].begin) < (int)row) ti++;
        int indent = last_indent;
        if (line->verbatim) {
            str_append(&out, line->text);
        } else {
            size_t start = leading_space(line->text, true);
            StrView body = sv_sub(line->text, start, line->text.len - start);
            if (!line->keep_end) {
                while (body.len) {
                    char c = body.ptr[body.len - 1];
                    if (c != ' ' && c != '\t' && c != '\r') break;
                    body.len--;
                }
            }
            if (body.len) {
                bool first = ti < token_count && tokens[ti].kind != GAP_TOKEN_Eof &&
                             gap_scan_line(scanner, tokens[ti].begin) == (int)row &&
                             tokens[ti].begin == line->start + start;
                indent = indent_line(lines, line_count, row, &stack, unit, first,
                                     first ? tokens[ti].kind : GAP_TOKEN_Eof);
                for (int i = 0; i < indent; i++) str_push(&out, ' ');
                str_append(&out, body);
                last_indent = indent;
            }
        }
        for (; ti < token_count && tokens[ti].kind != GAP_TOKEN_Eof &&
               gap_scan_line(scanner, tokens[ti].begin) == (int)row; ti++) {
            GapTokenKind k = tokens[ti].kind;
            Frame f = {.base = indent};
            switch (k) {
            case GAP_TOKEN_Function:
                start_statement(&stack);
                f.kind = 'F';
                f.header = true;
                array_push(&stack, f);
                break;
            case GAP_TOKEN_If:
                start_statement(&stack);
                f.kind = 'I';
                f.header = true;
                array_push(&stack, f);
                break;
            case GAP_TOKEN_For:
            case GAP_TOKEN_While:
                start_statement(&stack);
                f.kind = 'L';
                f.header = true;
                array_push(&stack, f);
                break;
            case GAP_TOKEN_Atomic:
                if (ti + 1 < token_count && tokens[ti + 1].kind == GAP_TOKEN_Function) break;
                start_statement(&stack);
                f.kind = 'L';
                f.header = true;
                array_push(&stack, f);
                break;
            case GAP_TOKEN_Repeat:
                start_statement(&stack);
                f.kind = 'R';
                array_push(&stack, f);
                break;
            case GAP_TOKEN_Then:
            case GAP_TOKEN_Do:
            case GAP_TOKEN_Else:
                array_last(&stack).header = false;
                array_last(&stack).in_stmt = false;
                break;
            case GAP_TOKEN_Elif:
                array_last(&stack).header = true;
                array_last(&stack).in_stmt = false;
                break;
            case GAP_TOKEN_Fi:
                pop_to(&stack, 'I');
                break;
            case GAP_TOKEN_Od:
                pop_to(&stack, 'L');
                break;
            case GAP_TOKEN_End:
                pop_to(&stack, 'F');
                break;
            case GAP_TOKEN_Until:
                pop_to(&stack, 'R');
                start_statement(&stack);
                break;
            case GAP_TOKEN_LParen:
            case GAP_TOKEN_LBracket:
            case GAP_TOKEN_LBrace:
            case GAP_TOKEN_BangBracket:
                start_statement(&stack);
                f.kind = 'B';
                array_push(&stack, f);
                break;
            case GAP_TOKEN_RParen:
            case GAP_TOKEN_RBracket:
            case GAP_TOKEN_RBrace:
                pop_to(&stack, 'B');
                if (k == GAP_TOKEN_RParen && array_last(&stack).kind == 'F' && array_last(&stack).header) {
                    array_last(&stack).header = false;  // the parameter list: the body starts
                    array_last(&stack).in_stmt = false;
                }
                break;
            case GAP_TOKEN_Semi:
            case GAP_TOKEN_DualSemi:
                array_last(&stack).in_stmt = false;
                break;
            default:
                start_statement(&stack);
                break;
            }
        }
        if (row + 1 < line_count) str_push(&out, '\n');
    }
    while (out.len && (out.ptr[out.len - 1] == '\n' || out.ptr[out.len - 1] == ' ')) out.len--;
    if (out.len) str_push(&out, '\n');
    else if (out.ptr) out.ptr[0] = '\0';
    free(lines);
    array_free(&stack);
    return out;
}

GapFormatResult gap_format(StrView source, int indent) {
    GapNativeParse parse;
    gap_parse_read(&parse, source, false);
    GapFormatResult result = {0};
    if (parse.cursor.errors.len) {
        const GapParseError *error = &parse.cursor.errors.items[0];
        result.text = str_from(source);
        result.error = str_from(SV_LIT("syntax error: "));
        str_append(&result.error, str_view(&error->message));
        result.error_line = error->line + 1;
    } else {
        int unit = indent < 1 ? 1 : indent > 16 ? 16 : indent;
        result.text = format_lines(&parse.cursor, unit);
        result.ok = true;
    }
    gap_parse_free(&parse);
    return result;
}

void gap_format_result_free(GapFormatResult *result) {
    str_free(&result->text);
    str_free(&result->error);
    *result = (GapFormatResult){0};
}
