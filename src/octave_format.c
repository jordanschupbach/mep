#include "octave_format.h"

#include "octave_format_layout.h"

#include <ctype.h>

// Universal newlines and tab stops, before lexing.
static void prepare(Str *buffer, StrView source, int tab) {
    str_reserve(buffer, source.len);
    size_t column = 0;
    for (size_t i = 0; i < source.len; ++i) {
        char c = source.ptr[i];
        if (c == '\r' || c == '\n') {
            if (c == '\r' && i + 1 < source.len && source.ptr[i + 1] == '\n') ++i;
            str_push(buffer, '\n');
            column = 0;
        } else if (c == '\t') {
            const size_t spaces = (size_t)tab - column % (size_t)tab;
            for (size_t j = 0; j < spaces; ++j) str_push(buffer, ' ');
            column += spaces;
        } else {
            str_push(buffer, c);
            ++column;
        }
    }
    if (column) str_push(buffer, '\n');
}

static void append_token(Str *line, const OctaveTokenBuffer *tokens, int token) {
    if (token < 0) return;
    str_push(line, ' ');
    str_append(line, str_view(&tokens->items[token].text));
}

// Keep shape entries distinct even when literals contain newlines or NULs.
static void append_shape(const OctaveParseResult *parsed, int index, int depth, Str *shape, Str *line) {
    if (index < 0 || depth > 2 * OCTAVE_MAX_DEPTH) return;
    const OctaveAstNode *node = &parsed->nodes.items[index];
    if (node->kind == OCTAVE_NODE_Row && !node->kids.len) return;
    if (node->kind != OCTAVE_NODE_Paren) {
        size_t children = node->kids.len;
        if (node->kind == OCTAVE_NODE_Matrix || node->kind == OCTAVE_NODE_Cell) {
            children = 0;
            for (size_t i = 0; i < node->kids.len; ++i) {
                const OctaveAstNode *child = &parsed->nodes.items[node->kids.items[i]];
                if (child->kids.len) ++children;
            }
        }
        str_clear(line);
        str_appendf(line, "%d", (int)node->kind);
        append_token(line, &parsed->tokens, node->tok);
        append_token(line, &parsed->tokens, node->op);
        if (node->name >= 0) str_append(line, SV_LIT(" n"));
        str_appendf(line, " %zu", children);
        str_append_n(shape, (const char *)&line->len, sizeof(line->len));
        str_append(shape, str_view(line));
    }
    append_shape(parsed, node->name, depth + 1, shape, line);
    for (size_t i = 0; i < node->kids.len; ++i) {
        append_shape(parsed, node->kids.items[i], depth + 1, shape, line);
    }
}

static bool same_shape(const OctaveParseResult *before, const OctaveParseResult *after) {
    Str a = {0}, b = {0}, line = {0};
    append_shape(before, before->root, 0, &a, &line);
    append_shape(after, after->root, 0, &b, &line);
    const bool equal = sv_eq(str_view(&a), str_view(&b));
    str_free(&line);
    str_free(&b);
    str_free(&a);
    return equal;
}

static bool is_blank(StrView source) {
    for (size_t i = 0; i < source.len; ++i) {
        if (!isspace((unsigned char)source.ptr[i])) return false;
    }
    return true;
}

static OctaveFormatResult format_once(StrView source, const OctaveFormatOptions *options) {
    OctaveFormatResult result = {0};
    if (is_blank(source)) {
        str_set(&result.text, source);
        result.ok = true;
        return result;
    }
    const int tab = options->indent < 2 ? 2 : options->indent;
    Str prepared = {0}, formatted = {0};
    OctaveParseResult before, after;
    prepare(&prepared, source, tab);
    octave_parse(str_view(&prepared), (StrView){0}, &before);
    if (before.error.len) {
        str_set(&result.error, str_view(&before.error));
        result.error_line = before.error_line;
    } else if (octave_format_layout(str_view(&prepared), &before, options->add_semicolons, tab, &formatted, &result.error)) {
        octave_parse(str_view(&formatted), (StrView){0}, &after);
        if (after.error.len) {
            str_appendf(&result.error, "internal error: the formatted text does not parse (%s near line %d)",
                        str_cstr(&after.error), after.error_line);
            result.error_line = after.error_line;
        } else if (!same_shape(&before, &after)) {
            str_set(&result.error, SV_LIT("internal error: formatting changed the program's tokens"));
        } else {
            result.ok = true;
        }
        octave_parse_result_free(&after);
    }
    octave_parse_result_free(&before);
    str_free(&prepared);
    if (result.ok) {
        result.text = formatted;
    } else {
        str_free(&formatted);
        str_set(&result.text, source);
    }
    return result;
}

void octave_format_options_init(OctaveFormatOptions *options) {
    *options = (OctaveFormatOptions){.width = 100, .indent = 4, .converge = true};
}

void octave_format(StrView source, const OctaveFormatOptions *options, OctaveFormatResult *result) {
    OctaveFormatOptions defaults;
    if (!options) {
        octave_format_options_init(&defaults);
        options = &defaults;
    }
    *result = format_once(source, options);
    // Spacing can move continuation columns on the next pass.
    for (int pass = 0; options->converge && result->ok && pass < 4; ++pass) {
        OctaveFormatResult again = format_once(str_view(&result->text), options);
        if (!again.ok || sv_eq(str_view(&again.text), str_view(&result->text))) {
            octave_format_result_free(&again);
            break;
        }
        octave_format_result_free(result);
        *result = again;
    }
}

void octave_format_result_free(OctaveFormatResult *result) {
    str_free(&result->text);
    str_free(&result->error);
}
