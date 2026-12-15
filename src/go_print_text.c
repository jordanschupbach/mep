// Output helpers from Go's go/printer. Copyright 2009 The Go Authors.
// BSD-style license; the full notice is in go_parse.c.
#include "go_print_text.h"

#include "go_printer_internal.h"
#include "go_tabwriter.h"

bool go_print_may_combine(GoToken previous, char next) {
    switch (previous) {
        case GO_TOK_INT: return next == '.';
        case GO_TOK_ADD: return next == '+';
        case GO_TOK_SUB: return next == '-';
        case GO_TOK_QUO: return next == '*';
        case GO_TOK_LSS: return next == '-' || next == '<';
        case GO_TOK_AND: return next == '&' || next == '^';
        default: return false;
    }
}

bool go_print_normalize_number(GoToken kind, StrView value, Str *out) {
    if ((kind != GO_TOK_INT && kind != GO_TOK_FLOAT && kind != GO_TOK_IMAG) || value.len < 2) return false;

    const StrView prefix = sv_sub(value, 0, 2);
    const bool hex = sv_eq_cstr(prefix, "0X") || sv_eq_cstr(prefix, "0x");
    size_t exponent = SV_NPOS;
    if (hex) {
        exponent = sv_rfind_char(value, 'P');
        if (exponent == SV_NPOS && value.ptr[1] == 'x') return false;
    } else if (sv_eq_cstr(prefix, "0o") || sv_eq_cstr(prefix, "0b")) {
        return false;
    } else if (!sv_eq_cstr(prefix, "0O") && !sv_eq_cstr(prefix, "0B")) {
        exponent = sv_rfind_char(value, 'E');
        if (exponent == SV_NPOS && value.ptr[value.len - 1] == 'i' &&
            sv_find_any(value, ".e", 0) == SV_NPOS) {
            size_t start = 0;
            while (start < value.len && (value.ptr[start] == '0' || value.ptr[start] == '_')) ++start;
            value = sv_tail(value, start);
            if (sv_eq_cstr(value, "i")) value = SV_LIT("0i");
        }
    }

    str_set(out, value);
    if (hex) out->ptr[1] = 'x';
    else if (sv_eq_cstr(prefix, "0O")) out->ptr[1] = 'o';
    else if (sv_eq_cstr(prefix, "0B")) out->ptr[1] = 'b';
    if (exponent != SV_NPOS) out->ptr[exponent] = hex ? 'p' : 'e';
    return true;
}

static void trim_output(StrView data, Str *out) {
    enum { IN_SPACE, IN_ESCAPE, IN_TEXT } state = IN_SPACE;
    Str space = STR_INIT;
    str_clear(out);
    str_reserve(out, data.len);
    size_t start = 0;
    for (size_t n = 0; n < data.len; ++n) {
        const char ch = data.ptr[n] == '\v' ? '\t' : data.ptr[n];
        switch (state) {
            case IN_SPACE:
                switch (ch) {
                    case '\t': case ' ':
                        str_push(&space, ch);
                        break;
                    case '\n': case '\f':
                        str_clear(&space);
                        str_push(out, '\n');
                        break;
                    case GO_TAB_ESCAPE:
                        str_append(out, str_view(&space));
                        state = IN_ESCAPE;
                        start = n + 1;
                        break;
                    default:
                        str_append(out, str_view(&space));
                        state = IN_TEXT;
                        start = n;
                        break;
                }
                break;
            case IN_ESCAPE:
                if (ch == GO_TAB_ESCAPE) {
                    str_append(out, sv_sub(data, start, n - start));
                    state = IN_SPACE;
                    str_clear(&space);
                }
                break;
            case IN_TEXT:
                switch (ch) {
                    case '\t': case ' ':
                        str_append(out, sv_sub(data, start, n - start));
                        state = IN_SPACE;
                        str_clear(&space);
                        str_push(&space, ch);
                        break;
                    case '\n': case '\f':
                        str_append(out, sv_sub(data, start, n - start));
                        state = IN_SPACE;
                        str_clear(&space);
                        str_push(out, '\n');
                        break;
                    case GO_TAB_ESCAPE:
                        str_append(out, sv_sub(data, start, n - start));
                        state = IN_ESCAPE;
                        start = n + 1;
                        break;
                    default:
                        break;
                }
                break;
        }
    }
    if (state != IN_SPACE) str_append(out, sv_tail(data, start));
    str_free(&space);
}

void go_print_finish(StrView text, unsigned mode, int tab_width,
                     const int *go_build, size_t go_count, const int *plus_build, size_t plus_count,
                     Str *out) {
    Str fixed = STR_INIT;
    if (go_count || plus_count) {
        str_set(&fixed, text);
        go_fix_build_lines(&fixed, go_build, go_count, plus_build, plus_count);
        text = str_view(&fixed);
    }
    Str aligned = STR_INIT;
    if (!(mode & GO_PRINT_RAW)) {
        const bool indent = (mode & GO_PRINT_TAB_INDENT) != 0;
        const unsigned flags = GO_TAB_DISCARD_EMPTY_COLUMNS | (indent ? GO_TAB_INDENT : 0);
        const char pad = mode & GO_PRINT_USE_SPACES ? ' ' : '\t';
        GoTabWriter *writer = go_tab_create(&aligned, indent ? 0 : tab_width, tab_width, 1, pad, flags);
        go_tab_write(writer, text);
        go_tab_flush(writer);
        go_tab_destroy(writer);
        text = str_view(&aligned);
    }
    trim_output(text, out);
    str_free(&aligned);
    str_free(&fixed);
}
