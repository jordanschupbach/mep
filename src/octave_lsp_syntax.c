#include "octave_lsp_syntax.h"

static size_t line_start(StrView source, int line) {
    size_t offset = 0;
    for (int current = 0; offset < source.len && current < line; ++offset) {
        if (source.ptr[offset] == '\n') ++current;
    }
    return offset;
}

static bool blank_line(Str *text, size_t offset) {
    bool changed = false;
    for (; offset < text->len && text->ptr[offset] != '\n'; ++offset) {
        char *c = &text->ptr[offset];
        if (*c != ' ' && *c != '\t' && *c != '\r') {
            *c = ' ';
            changed = true;
        }
    }
    return changed;
}

static int unclosed_bracket_line(const OctaveTokenBuffer *tokens) {
    ARRAY(int) stack = {0};
    for (size_t i = 0; i < tokens->len; ++i) {
        const OctaveLexToken *token = &tokens->items[i];
        if (token->kind != OCTAVE_TOKEN_Op || token->synthetic || token->text.len != 1) continue;
        const char op = token->text.ptr[0];
        if (op == '(' || op == '[' || op == '{') {
            array_push(&stack, token->line);
        } else if (stack.len && (op == ')' || op == ']' || op == '}')) {
            --stack.len;
        }
    }
    const int line = stack.len ? stack.items[stack.len - 1] : -1;
    array_free(&stack);
    return line;
}

static void repair(Str *text, const OctaveParseResult *parsed) {
    int line = parsed->error_line - 1;
    if (parsed->error_tok >= 0 && (size_t)parsed->error_tok < parsed->tokens.len) {
        const OctaveLexToken *token = &parsed->tokens.items[parsed->error_tok];
        if (token->kind == OCTAVE_TOKEN_Eof) {
            // Inside brackets, blank the opening line. Otherwise close the open block.
            line = unclosed_bracket_line(&parsed->tokens);
            if (line < 0) str_append(text, SV_LIT("\nend\n"));
            else blank_line(text, line_start(str_view(text), line));
            return;
        }
        if (!token->synthetic) line = token->line;
    }
    const size_t offset = line_start(str_view(text), line);
    if (!blank_line(text, offset)) str_append(text, SV_LIT("\nend\n"));
}

StrView octave_lsp_basename(StrView path) {
    size_t start = path.len;
    while (start && path.ptr[start - 1] != '/' && path.ptr[start - 1] != '\\') --start;
    if (start) path = sv_tail(path, start);
    if (path.len > 2 && sv_ends_with(path, SV_LIT(".m"))) path.len -= 2;
    return path;
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

void octave_lsp_uri_to_path(StrView uri, Str *path) {
    if (!sv_starts_with(uri, SV_LIT("file://"))) {
        str_set(path, uri);
        return;
    }
    str_clear(path);
    for (size_t i = 7; i < uri.len; ++i) {
        const char c = uri.ptr[i];
        if (c == '%' && uri.len - i > 2) {
            const int high = hex_digit(uri.ptr[i + 1]);
            const int low = hex_digit(uri.ptr[i + 2]);
            if (high >= 0 && low >= 0) {
                str_push(path, (char)(high * 16 + low));
                i += 2;
                continue;
            }
        }
        str_push(path, c);
    }
#if defined(_WIN32)
    if (path->len > 2 && path->ptr[0] == '/' && path->ptr[2] == ':') str_erase(path, 0, 1);
#endif
}

void octave_lsp_syntax_build(const StrView *lines, size_t count, StrView path, OctaveLspSyntax *syntax) {
    *syntax = (OctaveLspSyntax){0};
    for (size_t i = 0; i < count; ++i) {
        if (i) str_push(&syntax->text, '\n');
        array_push(&syntax->line_start, (int)syntax->text.len);
        str_append(&syntax->text, lines[i]);
    }
    if (!count) array_push(&syntax->line_start, 0);
    const StrView base = octave_lsp_basename(path);
    octave_parse(str_view(&syntax->text), base, &syntax->original);
    if (!syntax->original.error.len) return;

    str_set(&syntax->repaired_text, str_view(&syntax->text));
    const OctaveParseResult *previous = &syntax->original;
    for (int attempt = 0; attempt < 12; ++attempt) {
        repair(&syntax->repaired_text, previous);
        if (previous == &syntax->repaired) octave_parse_result_free(&syntax->repaired);
        octave_parse(str_view(&syntax->repaired_text), base, &syntax->repaired);
        if (!syntax->repaired.error.len) {
            syntax->has_repair = true;
            return;
        }
        previous = &syntax->repaired;
    }
    octave_parse_result_free(&syntax->repaired);
    str_free(&syntax->repaired_text);
}

void octave_lsp_syntax_free(OctaveLspSyntax *syntax) {
    octave_parse_result_free(&syntax->original);
    octave_parse_result_free(&syntax->repaired);
    array_free(&syntax->line_start);
    str_free(&syntax->repaired_text);
    str_free(&syntax->text);
}

void octave_lsp_octave_check(StrView source, StrView path, Str *message) {
    OctaveParseResult parse;
    octave_parse(source, octave_lsp_basename(path), &parse);
    if (parse.error.len) {
        str_set(message, str_view(&parse.error));
        str_appendf(message, " near line %d, column %d", parse.error_line, parse.error_col);
    } else {
        str_set(message, SV_LIT("ok"));
    }
    octave_parse_result_free(&parse);
}
