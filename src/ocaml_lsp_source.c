#include "ocaml_lsp_source.h"

#include <ctype.h>
#include <string.h>

const TSLanguage *tree_sitter_ocaml(void);
const TSLanguage *tree_sitter_ocaml_interface(void);

TSTree *ocaml_lsp_parse_tree(StrView source, bool interface) {
    TSParser *parser = ts_parser_new();
    ts_parser_set_language(parser, interface ? tree_sitter_ocaml_interface() : tree_sitter_ocaml());
    TSTree *tree = ts_parser_parse_string(parser, NULL, source.ptr, (uint32_t)source.len);
    ts_parser_delete(parser);
    return tree;
}

StrView ocaml_lsp_node_text(TSNode node, StrView source) {
    if (ts_node_is_null(node)) return (StrView){0};
    uint32_t start = ts_node_start_byte(node), end = ts_node_end_byte(node);
    if (end < start || end > source.len) return (StrView){0};
    return sv_sub(source, start, end - start);
}

TSNode ocaml_lsp_field(TSNode node, const char *name) {
    return ts_node_child_by_field_name(node, name, (uint32_t)strlen(name));
}

TSNode ocaml_lsp_child_of_type(TSNode node, const char *type) {
    uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode child = ts_node_named_child(node, i);
        if (strcmp(ts_node_type(child), type) == 0) return child;
    }
    return (TSNode){0};
}

bool ocaml_lsp_has_token(TSNode node, const char *token) {
    uint32_t count = ts_node_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode child = ts_node_child(node, i);
        if (!ts_node_is_named(child) && strcmp(ts_node_type(child), token) == 0) return true;
    }
    return false;
}

Str ocaml_lsp_collapse(StrView source) {
    Str result = STR_INIT;
    bool space = false;
    for (size_t i = 0; i < source.len; ++i) {
        char byte = source.ptr[i];
        if (byte == ' ' || byte == '\t' || byte == '\n' || byte == '\r') {
            space = true;
            continue;
        }
        if (space && result.len) str_push(&result, ' ');
        space = false;
        str_push(&result, byte);
    }
    return result;
}

StrList ocaml_lsp_split_path(StrView dotted) {
    StrList parts = STRLIST_INIT;
    Str part = STR_INIT;
    for (size_t i = 0; i < dotted.len; ++i) {
        char byte = dotted.ptr[i];
        if (byte == '.') {
            if (part.len) strlist_push(&parts, str_view(&part));
            str_clear(&part);
        } else if (byte != ' ' && byte != '\n' && byte != '\t') {
            str_push(&part, byte);
        }
    }
    if (part.len) strlist_push(&parts, str_view(&part));
    str_free(&part);
    return parts;
}

static StrView trim(StrView text) {
    while (text.len && isspace((unsigned char)text.ptr[0])) text = sv_tail(text, 1);
    while (text.len && isspace((unsigned char)text.ptr[text.len - 1])) --text.len;
    return text;
}

Str ocaml_lsp_raw_text(TSNode node, StrView source) {
    StrView rest = ocaml_lsp_node_text(node, source), line;
    const size_t column = ts_node_start_point(node).column;
    Str result = STR_INIT;
    bool first = true;
    while (sv_split_next(&rest, '\n', &line)) {
        if (!first) {
            size_t spaces = 0;
            while (spaces < line.len && spaces < column && line.ptr[spaces] == ' ') ++spaces;
            line = sv_tail(line, spaces);
            str_push(&result, '\n');
        }
        while (line.len && (line.ptr[line.len - 1] == ' ' || line.ptr[line.len - 1] == '\r')) --line.len;
        str_append(&result, line);
        first = false;
    }
    return result;
}

Str ocaml_lsp_strip_comments(StrView source) {
    Str text = STR_INIT;
    size_t depth = 0;
    bool in_string = false;
    for (size_t i = 0; i < source.len; ++i) {
        char byte = source.ptr[i];
        if (in_string) {
            str_push(&text, byte);
            if (byte == '\\' && i + 1 < source.len) str_push(&text, source.ptr[++i]);
            else if (byte == '"') in_string = false;
            continue;
        }
        StrView rest = sv_tail(source, i);
        if (sv_starts_with(rest, SV_LIT("(*")) && !sv_starts_with(rest, SV_LIT("(*)"))) {
            ++depth;
            ++i;
        } else if (depth && sv_starts_with(rest, SV_LIT("*)"))) {
            --depth;
            ++i;
        } else if (!depth) {
            if (byte == '"') in_string = true;
            str_push(&text, byte);
        }
    }

    Str result = STR_INIT;
    StrView rest = str_view(&text), line;
    while (sv_split_next(&rest, '\n', &line)) {
        while (line.len && line.ptr[line.len - 1] == ' ') --line.len;
        if (!trim(line).len) continue;
        if (result.len) str_push(&result, '\n');
        str_append(&result, line);
    }
    str_free(&text);
    return result;
}

static size_t indent(StrView line) {
    size_t count = 0;
    while (count < line.len && (line.ptr[count] == ' ' || line.ptr[count] == '\t')) ++count;
    return count;
}

Str ocaml_lsp_doc_comment(StrView source) {
    if (source.len < 5 || !sv_starts_with(source, SV_LIT("(**")) || !sv_ends_with(source, SV_LIT("*)")) ||
        source.ptr[3] == '*' || sv_starts_with(source, SV_LIT("(**/**)"))) return (Str){0};

    StrView inner = sv_sub(source, 3, source.len - 5), rest = inner, line;
    sv_split_next(&rest, '\n', &line);
    size_t common = SIZE_MAX;
    while (sv_split_next(&rest, '\n', &line)) {
        size_t spaces = indent(line);
        if (spaces < line.len && spaces < common) common = spaces;
    }
    if (common == SIZE_MAX) common = 0;

    Str text = STR_INIT;
    rest = inner;
    if (sv_split_next(&rest, '\n', &line)) str_append(&text, line);
    while (sv_split_next(&rest, '\n', &line)) {
        str_push(&text, '\n');
        str_append(&text, sv_tail(line, common < line.len ? common : line.len));
    }
    Str result = str_from(trim(str_view(&text)));
    str_free(&text);
    return result;
}
