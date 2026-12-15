#include "cpp_format.h"

#include "cpp_format_comments.h"
#include "cpp_format_emit.h"

CppFormatResult cpp_format(StrView source, CppFormatOptions options) {
    CppFormatResult result = {0};
    StrView bom = {0};
    if (sv_starts_with(source, SV_LIT("\xef\xbb\xbf"))) {
        bom = sv_sub(source, 0, 3);
        source = sv_tail(source, 3);
    }
    CppFmtLexResult input = cpp_fmt_lex(source);
    if (!input.ok) {
        result.error = str_from_cstr(input.error);
        result.error_line = input.error_line;
        array_free(&input.tokens);
        return result;
    }
    if (!input.tokens.len) {
        result.ok = true;
        result.text = str_from(bom);
        array_free(&input.tokens);
        return result;
    }

    CppFmtAnnotatedTokens annotated = cpp_fmt_annotate(&input.tokens);
    const CppFmtLineOptions line_options = {options.indent_namespaces, options.indent_case_labels,
                                            options.max_empty_lines};
    CppFmtLines lines = cpp_fmt_build_lines(&annotated, source, line_options);
    CppFmtEmission output = cpp_fmt_emit(&annotated, &lines, &options);
    array_free(&lines);
    array_free(&annotated);
    if (options.align_trailing_comments) {
        cpp_fmt_align_comments(&output.text, &input.tokens, output.standalone.items, output.standalone.len,
                               options.column_limit, options.spaces_before_trailing_comment);
        // Measure the newly aligned columns again so the result is a fixed point.
        cpp_fmt_align_comments(&output.text, NULL, output.standalone.items, output.standalone.len,
                               options.column_limit, options.spaces_before_trailing_comment);
    }
    array_free(&output.standalone);
    if (options.verify) {
        CppFmtLexResult check = cpp_fmt_lex(str_view(&output.text));
        Str reason = STR_INIT;
        int line = 0;
        if (!check.ok) {
            result.error = str_printf("internal error: formatted output does not lex (%s)", check.error);
            result.error_line = check.error_line;
        } else if (!cpp_fmt_verify_tokens(&input.tokens, &check.tokens, &reason, &line)) {
            result.error = str_from_cstr("internal error: formatting would change this code (");
            str_append(&result.error, str_view(&reason));
            str_push(&result.error, ')');
            result.error_line = line;
        }
        str_free(&reason);
        array_free(&check.tokens);
    }
    array_free(&input.tokens);

    if (result.error.len) {
        str_free(&output.text);
    } else {
        if (bom.len) str_insert(&output.text, 0, bom);
        result.text = output.text;
        result.ok = true;
    }
    return result;
}
