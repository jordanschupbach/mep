#include "crystal_lsp_positions.h"

#include "crystal_lsp_stdlib_lookup.h"

#include <ctype.h>

#include "crystal_lex_text.h"

int crystal_lsp_byte_column(StrView line, int column) {
    if (column <= 1) return 0;
    const int target = column - 1;
    int chars = 0;
    size_t offset = 0;
    while (offset < line.len && chars < target) {
        const unsigned char byte = (unsigned char)line.ptr[offset];
        size_t width = 1;
        if ((byte & 0xe0u) == 0xc0u) width = 2;
        else if ((byte & 0xf0u) == 0xe0u) width = 3;
        else if ((byte & 0xf8u) == 0xf0u) width = 4;
        offset += width;
        ++chars;
    }
    if (chars < target) return (int)line.len + (target - chars);
    return (int)(offset < line.len ? offset : line.len);
}

bool crystal_lsp_position_before(int line, int column, int other_line, int other_column) {
    return line < other_line || (line == other_line && column < other_column);
}

bool crystal_lsp_range_contains(CrystalDiagRange range, int line, int column) {
    return !crystal_lsp_position_before(line, column, range.start_line, range.start_col) &&
           !crystal_lsp_position_before(range.end_line, range.end_col, line, column);
}

static int location_column(CrystalAstLocation location, size_t count, CrystalPositionLine line_at, const void* context) {
    const size_t index = (size_t)(location.line - 1);
    const StrView text = index < count ? line_at(context, index) : (StrView){0};
    return crystal_lsp_byte_column(text, location.column);
}

CrystalDiagRange crystal_lsp_location_range(CrystalAstLocation start, CrystalAstLocation end,
                                           size_t count, CrystalPositionLine line_at, const void* context) {
    if (start.line <= 0) return (CrystalDiagRange){0};
    const int line = start.line - 1;
    const int column = location_column(start, count, line_at, context);
    CrystalDiagRange range = {line, column, line, column};
    if (end.line > 0 && !crystal_lsp_position_before(end.line, end.column, start.line, start.column)) {
        ++end.column;
        range.end_line = end.line - 1;
        range.end_col = location_column(end, count, line_at, context);
    }
    return range;
}

static CrystalDiagRange character_range(StrView line, CrystalAstLocation start, int chars) {
    return (CrystalDiagRange){start.line - 1, crystal_lsp_byte_column(line, start.column),
                              start.line - 1, crystal_lsp_byte_column(line, start.column + chars)};
}

CrystalDiagRange crystal_lsp_range_at(CrystalAstLocation start, int chars,
                                     size_t count, CrystalPositionLine line_at, const void* context) {
    if (start.line <= 0) return (CrystalDiagRange){0};
    const size_t index = (size_t)(start.line - 1);
    return character_range(index < count ? line_at(context, index) : (StrView){0}, start, chars);
}

static bool argument_name_byte(unsigned char c) {
    return isalnum(c) || c == '_';
}

CrystalDiagRange crystal_lsp_argument_range(CrystalAstLocation start, StrView name, StrView external,
                                           size_t count, CrystalPositionLine line_at, const void* context) {
    if (start.line <= 0) return (CrystalDiagRange){0};
    const size_t index = (size_t)(start.line - 1);
    const StrView line = index < count ? line_at(context, index) : (StrView){0};
    if (name.len == 0 || sv_eq(name, external)) {
        return character_range(line, start, (int)crystal_utf8_length(name.ptr, name.len));
    }
    if (index >= count) return character_range(line, start, 0);
    size_t offset = (size_t)crystal_lsp_byte_column(line, start.column) + 1;
    while ((offset = sv_find(line, name, offset)) != SV_NPOS) {
        const size_t end = offset + name.len;
        const bool left_ok = offset == 0 || !argument_name_byte((unsigned char)line.ptr[offset - 1]);
        const bool right_ok = end == line.len || !argument_name_byte((unsigned char)line.ptr[end]);
        if (left_ok && right_ok) return (CrystalDiagRange){(int)index, (int)offset, (int)index, (int)end};
        ++offset;
    }
    return character_range(line, start, (int)crystal_utf8_length(external.ptr, external.len));
}

int crystal_lsp_scope_at(size_t count, CrystalPositionRange scope_at, const void* context, int line, int column) {
    /* Scopes are created outside-in, so the latest containing scope wins. */
    while (count > 1) {
        --count;
        if (crystal_lsp_range_contains(scope_at(context, count), line, column)) return (int)count;
    }
    return 0;
}

CrystalCursorTarget crystal_lsp_cursor_target(int line, int column, size_t local_count, size_t name_count,
                                              CrystalPositionRange local_at, CrystalPositionRange name_at,
                                              const void* context) {
    for (size_t i = 0; i < local_count; ++i) {
        const CrystalDiagRange range = local_at(context, i);
        if (crystal_lsp_range_contains(range, line, column)) {
            return (CrystalCursorTarget){CRYSTAL_TARGET_LOCAL, i, range};
        }
    }
    CrystalCursorTarget best = {0};
    for (size_t i = 0; i < name_count; ++i) {
        const CrystalDiagRange range = name_at(context, i);
        if (!crystal_lsp_range_contains(range, line, column)) continue;
        if (best.kind == CRYSTAL_TARGET_NONE ||
            crystal_lsp_position_before(best.range.start_line, best.range.start_col, range.start_line, range.start_col)) {
            best = (CrystalCursorTarget){CRYSTAL_TARGET_NAME, i, range};
        }
    }
    return best;
}

bool crystal_lsp_identifier_byte(unsigned char byte) {
    return isalnum(byte) || byte == '_' || byte >= 0x80u;
}

CrystalCursorWord crystal_lsp_cursor_word(StrView line, int column) {
    int cursor = column > 0 ? column : 0;
    if ((size_t)cursor > line.len) cursor = (int)line.len;
    int start = cursor;
    while (start > 0 && crystal_lsp_identifier_byte((unsigned char)line.ptr[start - 1])) --start;
    int end = cursor;
    while ((size_t)end < line.len && crystal_lsp_identifier_byte((unsigned char)line.ptr[end])) ++end;
    if ((size_t)end < line.len && (line.ptr[end] == '?' || line.ptr[end] == '!')) ++end;

    CrystalCursorWord word = {start, end, start, cursor, -1, 0};
    while (word.start > 0 && line.ptr[word.start - 1] == '@') {
        word.before = '@';
        --word.start;
    }
    if (word.before || start == 0) return word;
    if (line.ptr[start - 1] == '.') {
        word.before = '.';
        word.before_col = start - 1;
    } else if (start > 1 && line.ptr[start - 1] == ':' && line.ptr[start - 2] == ':') {
        word.before = ':';
        word.before_col = start - 2;
    }
    return word;
}

static bool closing_delimiter(char c) { return c == ')' || c == ']' || c == '}'; }
static bool opening_delimiter(char c) { return c == '(' || c == '[' || c == '{'; }

StrView crystal_lsp_signature_params(StrView signature) {
    size_t start = 0;
    while (start < signature.len && signature.ptr[start] != '(') ++start;
    if (start == signature.len) return (StrView){0};
    ++start;
    size_t depth = 1;
    size_t end = start;
    for (; end < signature.len; ++end) {
        const char c = signature.ptr[end];
        if (c == '(') ++depth;
        if (c == ')' && --depth == 0) break;
    }
    return sv_make(signature.ptr + start, end - start);
}

static StrView trim_spaces(StrView text) {
    while (text.len && text.ptr[0] == ' ') {
        ++text.ptr;
        --text.len;
    }
    while (text.len && text.ptr[text.len - 1] == ' ') --text.len;
    return text;
}

void crystal_lsp_split_nested_commas(StrView input, CrystalSignaturePart emit, void* context) {
    size_t start = 0;
    ptrdiff_t depth = 0;
    for (size_t i = 0; i < input.len; ++i) {
        const char c = input.ptr[i];
        if (opening_delimiter(c)) ++depth;
        if (closing_delimiter(c)) --depth;
        if (c == ',' && depth == 0) {
            emit(context, trim_spaces(sv_make(input.ptr + start, i - start)));
            start = i + 1;
        }
    }
    if (start < input.len) emit(context, trim_spaces(sv_make(input.ptr + start, input.len - start)));
}

typedef struct {
    CrystalSignaturePart emit;
    void* context;
    size_t count;
} SignatureParameters;

static void signature_parameter(void* data, StrView parameter) {
    SignatureParameters* parameters = data;
    ++parameters->count;
    parameters->emit(parameters->context, parameter);
}

int crystal_lsp_render_signatures(size_t count, int active_parameter, const CrystalSignatureOps* ops, void* context) {
    int active = -1;
    for (size_t i = 0; i < count && i < 12; ++i) {
        const CrystalSignatureRow row = ops->read(context, i);
        ops->begin(context, row.label, row.documentation);
        SignatureParameters parameters = {ops->parameter, context, 0};
        crystal_lsp_split_nested_commas(row.parameters, signature_parameter, &parameters);
        if (active < 0 && (active_parameter < 0 || parameters.count > (size_t)active_parameter)) active = (int)i;
    }
    return active < 0 ? 0 : active;
}

StrView crystal_lsp_receiver_text(StrView line, int end) {
    if (end <= 0 || (size_t)end > line.len) return (StrView){0};
    int start = end;
    int depth = 0;
    while (start > 0) {
        const char c = line.ptr[start - 1];
        if (closing_delimiter(c)) {
            ++depth;
        } else if (opening_delimiter(c)) {
            if (depth == 0) break;
            --depth;
        } else if (c == '"' && depth == 0) {
            int quote = start - 2;
            while (quote >= 0 && line.ptr[quote] != '"') --quote;
            start = quote < 0 ? 0 : quote;
            continue;
        } else if (depth == 0 &&
                   !(crystal_lsp_identifier_byte((unsigned char)c) || c == '.' || c == ':' ||
                     c == '@' || c == '?' || c == '!')) {
            break;
        }
        --start;
    }
    return sv_make(line.ptr + start, (size_t)(end - start));
}

bool crystal_lsp_signature_site(size_t count, CrystalPositionLine line_at, const void* context,
                                int line, int column, CrystalSignatureSite* site) {
    if (line < 0 || (size_t)line >= count) return false;
    StrView text = line_at(context, (size_t)line);
    int current = line;
    int cursor = column <= 0 ? -1 : ((size_t)column < text.len ? column : (int)text.len) - 1;
    int depth = 0;
    int commas = 0;
    for (int steps = 0; steps < 4000; ++steps) {
        if (cursor < 0) {
            --current;
            if (current < 0 || line - current > 20) return false;
            text = line_at(context, (size_t)current);
            cursor = (int)text.len - 1;
            continue;
        }
        const char c = text.ptr[cursor];
        if (closing_delimiter(c)) {
            ++depth;
        } else if (opening_delimiter(c)) {
            if (depth == 0) {
                if (c != '(' || cursor == 0) return false;
                int start = cursor;
                while (start > 0) {
                    const unsigned char byte = (unsigned char)text.ptr[start - 1];
                    if (!crystal_lsp_identifier_byte(byte) && byte != '?' && byte != '!') break;
                    --start;
                }
                if (start == cursor) return false;
                *site = (CrystalSignatureSite){
                    .line = current, .name_start = start, .commas = commas,
                    .name = sv_make(text.ptr + start, (size_t)(cursor - start)),
                    .has_receiver = start > 0 && text.ptr[start - 1] == '.',
                };
                if (site->has_receiver) site->receiver = crystal_lsp_receiver_text(text, start - 1);
                return true;
            }
            --depth;
        } else if (c == ',' && depth == 0) {
            ++commas;
        }
        --cursor;
    }
    return false;
}

void crystal_lsp_method_return(Str* output, StrView type, StrView name, bool class_side,
                               size_t count, CrystalMethodReturnRead read, const void* context) {
    const bool constructor = class_side && sv_eq_cstr(name, "new");
    for (size_t i = 0; i < count; ++i) {
        const CrystalMethodReturn method = read(context, i);
        if (!sv_eq(method.name, name)) continue;
        const bool nilable_self = sv_eq_cstr(method.type, "self?");
        if (nilable_self || sv_eq_cstr(method.type, "self")) {
            str_append(output, type);
            if (nilable_self) str_push(output, '?');
        } else if (constructor) {
            str_append(output, type);
        } else if (method.type.len != 1 || !isupper((unsigned char)method.type.ptr[0])) {
            str_append(output, method.type);
        }
        return;
    }
    if (constructor) str_append(output, type);
}

static StrView receiver_part(StrView text, size_t* offset) {
    const size_t start = *offset;
    size_t end = start;
    ptrdiff_t depth = 0;
    bool quoted = false;
    for (; end < text.len; ++end) {
        const char c = text.ptr[end];
        if (c == '"') quoted = !quoted;
        if (quoted) continue;
        if (opening_delimiter(c)) ++depth;
        if (closing_delimiter(c)) --depth;
        if (c == '.' && depth == 0) break;
    }
    *offset = end + 1;
    return sv_make(text.ptr + start, end - start);
}

static StrView receiver_name(StrView part) {
    const size_t args = sv_find_any(part, "( ", 0);
    if (args != SV_NPOS) part.len = args;
    return part;
}

bool crystal_lsp_resolve_receiver(Str* output, StrView text, const CrystalReceiverOps* ops, void* context) {
    if (!text.len) return false;
    size_t offset = 0;
    const StrView first = receiver_part(text, &offset);
    if (!first.len) return false;
    const unsigned char lead = (unsigned char)first.ptr[0];
    bool class_side = false;
    switch (lead) {
    case '"': str_append(output, SV_LIT("String")); break;
    case '[': str_append(output, SV_LIT("Array")); break;
    case '{': str_append(output, SV_LIT("Hash")); break;
    case ':': str_append(output, SV_LIT("Symbol")); break;
    case '\'': str_append(output, SV_LIT("Char")); break;
    default:
        if (isdigit(lead)) {
            str_append(output, sv_find_char(first, '.', 0) == SV_NPOS ? SV_LIT("Int32") : SV_LIT("Float64"));
        } else if (isupper(lead)) {
            str_append(output, receiver_name(first));
            class_side = true;
        } else {
            ops->initial_name(context, output, receiver_name(first), lead == '@');
        }
        break;
    }

    Str next = {0};
    while (offset <= text.len && output->len) {
        const StrView method = receiver_name(receiver_part(text, &offset));
        if (sv_eq_cstr(method, "class")) {
            class_side = true;
            continue;
        }
        str_clear(&next);
        ops->method_return(context, &next, crystal_lsp_base_type(str_view(output)), method, class_side);
        str_set(output, str_view(&next));
        class_side = false;
    }
    str_free(&next);
    return class_side;
}

bool crystal_lsp_rename_name(StrView name, CrystalRenameKind kind, size_t* add_sigils) {
    *add_sigils = 0;
    if (kind == CRYSTAL_RENAME_INSTANCE || kind == CRYSTAL_RENAME_CLASS) {
        const StrView sigil = kind == CRYSTAL_RENAME_INSTANCE ? SV_LIT("@") : SV_LIT("@@");
        if (sv_starts_with(name, sigil)) {
            name.ptr += sigil.len;
            name.len -= sigil.len;
        } else {
            *add_sigils = sigil.len;
        }
    }
    if (name.len == 0) return false;
    const unsigned char first = (unsigned char)name.ptr[0];
    const bool upper = kind == CRYSTAL_RENAME_PATH;
    if (upper ? !isupper(first) : !(islower(first) || first == '_')) return false;
    for (size_t i = 1; i < name.len; ++i) {
        const unsigned char byte = (unsigned char)name.ptr[i];
        if (crystal_lsp_identifier_byte(byte)) continue;
        if (upper || kind == CRYSTAL_RENAME_LOCAL || i + 1 != name.len ||
            (byte != '?' && byte != '!' && byte != '=')) return false;
    }
    return true;
}
