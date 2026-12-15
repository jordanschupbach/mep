#include "fortran_parse_assembly.h"
#include <ctype.h>

static bool is_blank(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\f' || ch == '\v' || ch == '\r';
}

static void free_statement(FortranRawStatement *statement) {
    str_free(&statement->text);
    str_free(&statement->label);
    array_free(&statement->positions);
}

static void finish_statement(FortranAssemblyState *state, bool unterminated) {
    FortranRawStatement *statement = &state->current;
    while (statement->text.len && is_blank(statement->text.ptr[statement->text.len - 1])) {
        str_truncate(&statement->text, statement->text.len - 1);
        --statement->positions.len;
    }
    statement->unterminated_string = unterminated;
    if (statement->text.len || statement->label.len) array_push(&state->statements, *statement);
    else free_statement(statement);
    *statement = (FortranRawStatement){0};
}

static void add_character(FortranAssemblyState *state, char ch, int line, size_t col) {
    if (!state->current.text.len && is_blank(ch)) return;
    str_push(&state->current.text, ch);
    const FortranSourcePos position = {line, (int)col};
    array_push(&state->current.positions, position);
}

static void set_label(FortranAssemblyState *state, int line, size_t column, StrView label) {
    str_set(&state->current.label, label);
    state->current.label_pos = (FortranSourcePos){line, (int)column};
}

void fortran_assembly_end(FortranAssemblyState *state) {
    finish_statement(state, state->quote != 0);
    state->quote = 0;
}

void fortran_assembly_free(FortranAssemblyState *state) {
    free_statement(&state->current);
    for (size_t i = 0; i < state->statements.len; ++i) free_statement(&state->statements.items[i]);
    array_free(&state->statements);
}

static size_t skip_blanks(StrView text, size_t i) {
    while (i < text.len && is_blank(text.ptr[i])) ++i;
    return i;
}

static void emit_comment(StrView text, size_t start, int line, const FortranAssemblyOps *ops, void *context) {
    ops->comment(context, line, start, sv_sub(text, start, text.len - start));
}

static size_t read_label(FortranAssemblyState *state, StrView text, size_t start, int line,
                         const FortranAssemblyOps *ops, void *context) {
    size_t end = start;
    while (end < text.len && text.ptr[end] >= '0' && text.ptr[end] <= '9') ++end;
    if (end == start || (end < text.len && !is_blank(text.ptr[end]) &&
                        text.ptr[end] != ';' && text.ptr[end] != '!')) return start;
    size_t digits = start;
    while (digits + 1 < end && text.ptr[digits] == '0') ++digits;
    set_label(state, line, start, sv_sub(text, digits, end - digits));
    if (end - start > 5) ops->diagnostic(context, FORTRAN_LONG_LABEL, line, start, end);
    return end;
}

static void check_length(StrView text, int line, int limit, const FortranAssemblyOps *ops, void *context) {
    if (limit <= 0 || text.len <= (size_t)limit) return;
    char quote = 0;
    for (size_t i = 0; i < text.len; ++i) {
        const char ch = text.ptr[i];
        if (quote && ch == quote) quote = 0;
        else if (!quote && (ch == '\'' || ch == '"')) quote = ch;
        else if (!quote && ch == '!') return;
        if (i >= (size_t)limit && !is_blank(ch)) {
            ops->diagnostic(context, FORTRAN_TRUNCATED_LINE, line, (size_t)limit, text.len);
            return;
        }
    }
}

void fortran_assemble_free_line(FortranAssemblyState *state, StrView text, int line, int limit,
                                const FortranAssemblyOps *ops, void *context) {
    check_length(text, line, limit, ops, context);
    size_t i = skip_blanks(text, 0);
    if (i == text.len) return;
    if (text.ptr[i] == '!' && !state->quote) {
        emit_comment(text, i, line, ops, context);
        return;
    }

    if (state->continuing) {
        if (text.ptr[i] == '&') ++i;
        else if (state->quote) i = 0;
        else if (i) add_character(state, ' ', line, 0);
        state->continuing = false;
    } else {
        i = read_label(state, text, i, line, ops, context);
    }

    while (i < text.len) {
        const char ch = text.ptr[i];
        if (state->quote) {
            if (ch == state->quote) {
                if (i + 1 < text.len && text.ptr[i + 1] == ch) {
                    add_character(state, ch, line, i++);
                } else {
                    state->quote = 0;
                }
            } else if (ch == '&' && skip_blanks(text, i + 1) == text.len) {
                state->continuing = true;
                return;
            }
        } else if (ch == '!') {
            emit_comment(text, i, line, ops, context);
            break;
        } else if (ch == '\'' || ch == '"') {
            state->quote = ch;
            state->current.string_pos = (FortranSourcePos){line, (int)i};
        } else if (ch == ';') {
            finish_statement(state, false);
            i = skip_blanks(text, i + 1);
            continue;
        } else if (ch == '&') {
            const size_t after = skip_blanks(text, i + 1);
            if (after == text.len || text.ptr[after] == '!') {
                if (after < text.len) emit_comment(text, after, line, ops, context);
                state->continuing = true;
                return;
            }
        }
        add_character(state, ch, line, i++);
    }
    const bool unterminated = state->quote != 0;
    state->quote = 0;
    finish_statement(state, unterminated);
}

void fortran_assemble_fixed_line(FortranAssemblyState *state, StrView text, int line, int limit,
                                  const FortranAssemblyOps *ops, void *context) {
    if (!text.len) return;
    const char start = text.ptr[0];
    if (start == 'c' || start == 'C' || start == '*' || start == 'd' || start == 'D' || start == '!') {
        emit_comment(text, 0, line, ops, context);
        return;
    }
    const size_t first = skip_blanks(text, 0);
    if (first == text.len) return;
    if (text.ptr[first] == '!' && first != 5) {
        emit_comment(text, first, line, ops, context);
        return;
    }

    bool continuation = false;
    size_t body = 6;
    size_t label_start = 0, label_len = 0;
    char label[5];
    if (start == '\t') {
        continuation = text.len > 1 && text.ptr[1] >= '1' && text.ptr[1] <= '9';
        body = continuation ? 2 : 1;
    } else {
        for (size_t i = 0; i < 5 && i < text.len; ++i) {
            const char ch = text.ptr[i];
            if (ch == '\t') {
                body = i + 1;
                break;
            }
            if (ch >= '0' && ch <= '9') {
                if (!label_len) label_start = i;
                label[label_len++] = ch;
            } else if (!is_blank(ch)) {
                ops->diagnostic(context, FORTRAN_INVALID_LABEL, line, i, i + 1);
                break;
            }
        }
        if (body == 6 && text.len > 5) {
            const char marker = text.ptr[5];
            continuation = marker != ' ' && marker != '0' && marker != '\t';
        }
    }
    if (!continuation) {
        const bool unterminated = state->quote != 0;
        state->quote = 0;
        finish_statement(state, unterminated);
        if (label_len) {
            size_t first_digit = 0;
            while (first_digit + 1 < label_len && label[first_digit] == '0') ++first_digit;
            set_label(state, line, label_start,
                       sv_make(label + first_digit, label_len - first_digit));
        }
    }

    const size_t width = limit > 0 ? (size_t)limit : text.len;
    const size_t end = width < text.len ? width : text.len;
    for (size_t i = body; i < end; ++i) {
        const char ch = text.ptr[i];
        if (state->quote) {
            if (ch == state->quote) {
                if (i + 1 < end && text.ptr[i + 1] == ch) {
                    add_character(state, ch, line, i++);
                } else {
                    state->quote = 0;
                }
            }
        } else if (ch == '!') {
            emit_comment(text, i, line, ops, context);
            break;
        } else if (ch == '\'' || ch == '"') {
            state->quote = ch;
            state->current.string_pos = (FortranSourcePos){line, (int)i};
        } else if (ch == ';') {
            finish_statement(state, false);
            continue;
        }
        add_character(state, ch, line, i);
    }
    if (state->quote && limit > 0) {
        for (size_t i = end; i < width; ++i) add_character(state, ' ', line, i);
    }
}

static bool is_include_keyword(StrView line, size_t start) {
    static const char keyword[] = "include";
    if (line.len - start < sizeof(keyword) - 1) return false;
    for (size_t i = 0; i < sizeof(keyword) - 1; ++i) {
        const unsigned char ch = (unsigned char)line.ptr[start + i];
        if (tolower(ch) != keyword[i]) return false;
    }
    return true;
}

static size_t include_end(StrView line, size_t start, bool fixed) {
    if (!is_include_keyword(line, start)) return SV_NPOS;
    const char first = line.ptr[0];
    if (fixed && (first == 'c' || first == 'C' || first == '*' || first == 'd' || first == 'D')) return SV_NPOS;
    const size_t opening = skip_blanks(line, start + sizeof("include") - 1);
    if (opening == line.len || (line.ptr[opening] != '\'' && line.ptr[opening] != '"')) return SV_NPOS;
    const size_t closing = sv_find_char(line, line.ptr[opening], opening + 1);
    if (closing == SV_NPOS) return SV_NPOS;
    const size_t end = skip_blanks(line, closing + 1);
    return end == line.len || line.ptr[end] == '!' ? end : SV_NPOS;
}

void fortran_read_source_lines(size_t count, bool fixed, const FortranSourceReadOps *ops, void *context) {
    for (size_t i = 0; i < count; ++i) {
        const StrView line = ops->line(context, i);
        const size_t first = skip_blanks(line, 0);
        // A directive anywhere in the file enables preprocessing.
        if (first < line.len && line.ptr[first] == '#') {
            const size_t start = i;
            Str directive = str_from(sv_sub(line, first, line.len - first));
            while (directive.len && directive.ptr[directive.len - 1] == '\\' && i + 1 < count) {
                str_truncate(&directive, directive.len - 1);
                str_append(&directive, ops->line(context, ++i));
            }
            ops->directive(context, str_view(&directive), (int)start, (int)i);
            str_free(&directive);
            if (!ops->active(context)) {
                for (size_t j = start + 1; j <= i; ++j) ops->inactive_line(context, (int)j);
            }
            continue;
        }
        if (!ops->active(context)) {
            ops->inactive_line(context, (int)i);
            continue;
        }
        const size_t include = include_end(line, first, fixed);
        if (include != SV_NPOS) {
            ops->include(context, (int)i, include, sv_sub(line, include, line.len - include));
        } else {
            ops->statement_line(context, line, (int)i);
        }
    }
}

StrView fortran_label_significant(StrView label) {
    while (label.len > 1 && label.ptr[0] == '0') {
        label.ptr++;
        label.len--;
    }
    return label;
}
