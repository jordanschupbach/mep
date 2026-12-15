#include "zig_format_driver.h"

#include "zig_ast_diagnostics.h"
#include "zig_format_text.h"
#include "zig_parse_expr.h"

static ZigParseState parse(StrView source, ZigParseTokens *tokens, bool zon) {
    ZigParseState parser = zig_parse_state(source, tokens->items, tokens->len);
    zig_parse_root(&parser, zon);
    return parser;
}

static void parse_error(ZigFormatResult *result, const ZigParseState *parser, bool output) {
    ZigRenderedErrors errors = zig_ast_render_errors(parser->source, zig_parse_ast_view(parser),
                                                     parser->errors.items, parser->errors.len);
    if (output) {
        result->error = str_from_cstr("formatter self-check failed: the output does not parse");
        if (errors.len) {
            str_append_cstr(&result->error, " (");
            str_append(&result->error, str_view(&errors.items[0].message));
            str_push(&result->error, ')');
        }
    } else if (errors.len) {
        result->error = str_from(str_view(&errors.items[0].message));
        result->error_line = (int)errors.items[0].line + 1;
    } else {
        result->error = str_from_cstr("syntax error");
    }
    zig_ast_rendered_errors_free(&errors);
}

static bool verify(ZigFormatResult *result, const ZigParseState *before, StrView text, bool zon) {
    ZigParseTokens tokens = zig_parse_collect_tokens(text);
    ZigParseState after = parse(text, &tokens, zon);
    bool same = false;
    if (after.errors.len) {
        parse_error(result, &after, true);
    } else {
        same = zig_format_same_tokens(before->source, zig_parse_ast_view(before), text, zig_parse_ast_view(&after));
        if (!same) result->error = str_from_cstr("formatter self-check failed: the output's tokens differ from the input's");
    }
    zig_parse_state_free(&after);
    array_free(&tokens);
    return same;
}

ZigFormatResult zig_format_source(StrView source, ZigFormatMode mode) {
    ZigFormatResult result = {.text = str_from(source)};
    if (sv_starts_with(source, SV_LIT("\xff\xfe")) || sv_starts_with(source, SV_LIT("\xfe\xff"))) {
        result.error = str_from_cstr("unsupported encoding (UTF-16/UTF-32 byte order mark)");
        return result;
    }

    StrView input = sv_make(str_cstr(&result.text), result.text.len);
    ZigParseTokens tokens = zig_parse_collect_tokens(input);
    bool zon = mode == ZIG_FORMAT_ZON;
    ZigParseState parser = parse(input, &tokens, zon);
    if (parser.errors.len && mode == ZIG_FORMAT_AUTO) {
        ZigParseState alternative = parse(input, &tokens, true);
        if (!alternative.errors.len) {
            zig_parse_state_free(&parser);
            parser = alternative;
            zon = true;
        } else {
            zig_parse_state_free(&alternative);
        }
    }

    Str output = {0};
    if (parser.errors.len) {
        parse_error(&result, &parser, false);
    } else if (!zig_format_render(&parser, zon, &output)) {
        result.error = str_from_cstr("internal error: write failed");
    } else {
        result.ok = verify(&result, &parser, sv_make(str_cstr(&output), output.len), zon);
    }
    zig_parse_state_free(&parser);
    array_free(&tokens);
    if (result.ok) {
        str_free(&result.text);
        result.text = output;
    } else {
        str_free(&output);
    }
    return result;
}

void zig_format_result_free(ZigFormatResult *result) {
    str_free(&result->text);
    str_free(&result->error);
}
