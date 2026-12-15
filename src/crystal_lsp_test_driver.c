#include "crystal_lsp_test_driver.h"

#include <stdio.h>
#include <string.h>

#include "base/fs.h"

static void write_tree(void* context, StrView dump) { str_append(context, dump); }

static void write_error(void* context, StrView message, int line, int column) {
    Str* output = context;
    const size_t newline = sv_find_char(message, '\n', 0);
    if (newline != SV_NPOS) message.len = newline;
    if (line == 0) str_append(output, SV_LIT("ERROR ?:? "));
    else str_appendf(output, "ERROR %d:%d ", line, column);
    str_append(output, message);
    str_push(output, '\n');
}

static void write_warning(void* context, StrView warning) {
    Str* output = context;
    const size_t separator = sv_find(warning, SV_LIT(": "), 0);
    str_append(output, SV_LIT("WARNING "));
    if (separator == SV_NPOS) {
        str_append(output, warning);
        str_push(output, ' ');
        if (warning.len) str_append_n(output, warning.ptr + 1, warning.len - 1);
    } else {
        str_append_n(output, warning.ptr, separator);
        str_push(output, ' ');
        str_append_n(output, warning.ptr + separator + 2, warning.len - separator - 2);
    }
    str_push(output, '\n');
}

static int parse_files(int argc, char** argv) {
    static const CrystalParserTestOutput ops = {write_tree, write_error, write_warning};
    int status = 0;
    for (int i = 2; i < argc; ++i) {
        Str source = {0};
        fs_read_file(argv[i], &source);
        Str output = str_printf("=== %s\n", argv[i]);
        if (!crystal_parser_test_parse(str_view(&source), argv[i], &ops, &output)) status = 1;
        fwrite(str_cstr(&output), 1, output.len, stdout);
        str_free(&output);
        str_free(&source);
    }
    return status;
}

int main(int argc, char** argv) {
    if (argc > 1 && strcmp(argv[1], "--parse") == 0) return parse_files(argc, argv);
    return crystal_lsp_test_fixtures();
}
