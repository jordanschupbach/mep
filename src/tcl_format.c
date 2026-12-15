#include "tcl_format_internal.h"

static void normalize(Str *out, StrView source) {
    str_reserve(out, source.len);
    for (size_t i = 0; i < source.len; ++i) {
        if (source.ptr[i] == '\r') {
            str_push(out, '\n');
            if (i + 1 < source.len && source.ptr[i + 1] == '\n') ++i;
        } else {
            str_push(out, source.ptr[i]);
        }
    }
}

static void parse_error(TclFormatResult *result, TclFormatParseStatus status, const Str *message,
                        int line, bool verification) {
    if (status == TCL_FORMAT_PARSE_DEPTH) {
        str_append_cstr(&result->error, "nested too deeply to format");
    } else if (status == TCL_FORMAT_PARSE_STOP) {
        str_append_cstr(&result->error, "formatter internal error");
    } else if (status == TCL_FORMAT_PARSE_SYNTAX) {
        str_append_cstr(&result->error, verification ? "formatter bug: the result does not parse (" : "syntax error: ");
        str_append(&result->error, str_view(message));
        if (verification) str_push(&result->error, ')');
        else result->error_line = line;
    }
}

TclFormatResult tcl_format_source(StrView source, const TclFormatOptions *options) {
    static const TclFormatOptions defaults = TCL_FORMAT_OPTIONS_INIT;
    if (!options) options = &defaults;
    TclFormatResult result = {0};
    Str input = STR_INIT, message = STR_INIT;
    TclFormatParserState original = {0}, formatted = {0};
    tcl_format_arena_init(&original.arena);
    tcl_format_arena_init(&formatted.arena);
    normalize(&input, source);

    if (!utf8_valid(str_view(&input))) {
        str_append_cstr(&result.error, "not valid UTF-8");
    } else {
        TclFormatNode *tree = NULL, *check = NULL;
        int line = 0;
        const TclFormatParseStatus status = tcl_format_parse_source(&original, str_view(&input), &tree, &message, &line);
        if (status != TCL_FORMAT_PARSE_OK) {
            parse_error(&result, status, &message, line, false);
        } else {
            tcl_format_print(options, str_view(&input), tree, &result.text);
            str_clear(&message);
            const TclFormatParseStatus verified = tcl_format_parse_source(&formatted, str_view(&result.text), &check, &message, &line);
            if (verified != TCL_FORMAT_PARSE_OK) parse_error(&result, verified, &message, line, true);
            else if (!tcl_format_same_tree(tree, check))
                str_append_cstr(&result.error, "formatter bug: the result parses differently");
            else result.ok = true;
        }
    }

    if (!result.ok) str_set(&result.text, source);
    str_free(&message);
    str_free(&input);
    tcl_format_arena_free(&formatted.arena);
    tcl_format_arena_free(&original.arena);
    return result;
}

void tcl_format_result_free(TclFormatResult *result) {
    str_free(&result->text);
    str_free(&result->error);
    result->ok = false;
    result->error_line = 0;
}
