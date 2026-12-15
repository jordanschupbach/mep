#include "csharp_format_text.h"

int cs_format_expand_tabs(const char16_t* text, int tab_size, int initial_column, int end_position) {
    int column = initial_column;
    for (int i = 0; i < end_position; ++i) {
        if (text[i] == u'\t') column += tab_size - column % tab_size;
        else ++column;
    }
    return column - initial_column;
}

size_t cs_format_last_line(const char16_t* text, size_t length) {
    while (length && text[length - 1] != u'\n') --length;
    return length;
}

bool cs_format_has_line_break(const char16_t* text, size_t length) {
    for (size_t i = 0; i < length; ++i) {
        if (text[i] == u'\n' || text[i] == u'\r') return true;
    }
    return false;
}

int cs_format_count_line_breaks(const char16_t* text, size_t length) {
    int lines = 0;
    for (size_t i = 0; i < length; ++i) {
        if (text[i] == u'\n' || (text[i] == u'\r' && (i + 1 == length || text[i + 1] != u'\n')))
            ++lines;
    }
    return lines;
}

int cs_format_text_column(const char16_t* text, size_t length, int tab_size, int initial_column) {
    const size_t line = cs_format_last_line(text, length);
    if (line) return cs_format_expand_tabs(text + line, tab_size, 0, (int)(length - line));
    return cs_format_expand_tabs(text, tab_size, initial_column, (int)length) + initial_column;
}

int cs_format_first_nonindent(const char16_t* text, size_t length) {
    for (size_t i = 0; i < length; ++i) {
        if (text[i] != u' ' && text[i] != u'\t') return (int)i;
    }
    return -1;
}

void cs_format_indentation(int desired, bool use_tabs, int tab_size, int* tabs, int* spaces) {
    const int count = use_tabs ? desired / tab_size : 0;
    *tabs = count > 0 ? count : 0;
    *spaces = (desired > 0 ? desired : 0) - count * tab_size;
}

bool cs_format_dotnet_whitespace(char16_t c) {
    return c == u' ' || (c >= 0x09 && c <= 0x0D) || c == 0x85 || c == 0xA0 ||
           c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 ||
           c == 0x202F || c == 0x205F || c == 0x3000;
}
