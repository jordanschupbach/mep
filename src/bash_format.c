#include "bash_format_text.h"

static bool keep_parse_error(BashFormatResult *result, const BashFormatAstOps *ops, BashFormatParseInfo parse) {
    for (size_t i = 0; i < parse.diagnostic_count; ++i) {
        const BashFormatDiagnosticView error = ops->diagnostic(parse.document, i);
        const bool fatal = parse.syntax_error ? !error.warning : sv_eq_cstr(error.code, "unterminated-heredoc");
        if (!fatal) continue;
        str_set(&result->error, error.message);
        result->error_line = error.line + 1;
        if (parse.syntax_error && !result->error.len) str_set(&result->error, SV_LIT("syntax error"));
        return true;
    }
    if (parse.syntax_error) str_set(&result->error, SV_LIT("syntax error"));
    return parse.syntax_error;
}

BashFormatResult bash_format_script(StrView input, const BashFormatOptions *options) {
    const BashFormatOptions defaults = {.default_indent = SV_LIT("\t"), .case_indent = -1};
    if (!options) options = &defaults;
    BashFormatResult result = {.text = str_from(input)};
    if (!bash_format_input_supported(input)) {
        str_set(&result.error, SV_LIT("the script has carriage returns or control characters; left as it is"));
        return result;
    }
    const BashFormatAstOps *ops = bash_format_ast_ops();
    const BashFormatParseInfo before = ops->parse(input);
    if (keep_parse_error(&result, ops, before)) {
        ops->free_document(before.document);
        return result;
    }
    Str formatted = ops->render(before.document, options);
    if (bash_format_input_blank(input)) str_set(&formatted, input);
    const BashFormatParseInfo after = ops->parse(str_view(&formatted));
    result.ok = !after.syntax_error && ops->same_script(before.document, after.document, &result.error_line);
    ops->free_document(after.document);
    ops->free_document(before.document);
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
