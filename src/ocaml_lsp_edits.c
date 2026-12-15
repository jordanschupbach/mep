#include "ocaml_lsp_edits.h"

#include <ctype.h>

#include "ocaml_format_core.h"
#include "ocaml_lsp_vocab.h"

typedef ARRAY(StrView) Lines;

static Str join_lines(const StrView *lines, size_t count) {
    Str text = STR_INIT;
    for (size_t i = 0; i < count; ++i) {
        if (i) str_push(&text, '\n');
        str_append(&text, lines[i]);
    }
    return text;
}

static void narrow_edit(OcamlEdits *out, const StrView *lines, size_t count, const Lines *formatted) {
    size_t first = 0;
    while (first < count && first < formatted->len && sv_eq(lines[first], formatted->items[first])) ++first;
    size_t before_end = count, after_end = formatted->len;
    while (before_end > first && after_end > first &&
           sv_eq(lines[before_end - 1], formatted->items[after_end - 1])) {
        --before_end;
        --after_end;
    }
    if (first == before_end && first == after_end) return;

    OcamlEdit edit = {.line = (int)first};
    if (before_end < count) {
        // An unchanged line follows the edit, so include the newline after each replacement line.
        edit.end_line = (int)before_end;
        for (size_t i = first; i < after_end; ++i) {
            str_append(&edit.text, formatted->items[i]);
            str_push(&edit.text, '\n');
        }
    } else {
        edit.end_line = (int)count - 1;
        edit.end_col = (int)lines[count - 1].len;
        if (first == count) {
            edit.line = edit.end_line;
            edit.col = edit.end_col;
            str_push(&edit.text, '\n');
        }
        for (size_t i = first; i < after_end; ++i) {
            if (i > first) str_push(&edit.text, '\n');
            str_append(&edit.text, formatted->items[i]);
        }
    }
    array_push(&out->edits, edit);
}

static void range_edits(OcamlEdits *out, const StrView *lines, size_t count, int first, int last,
                         const Lines *formatted) {
    if (count != formatted->len) {
        out->error = str_from_cstr("range formatting would change the number of lines");
        return;
    }
    if (first < 0) first = 0;
    if (last >= (int)count) last = (int)count - 1;
    for (int i = first; i <= last; ++i) {
        if (sv_eq(lines[i], formatted->items[i])) continue;
        OcamlEdit edit = {.line = i, .end_line = i, .end_col = (int)lines[i].len,
                                .text = str_from(formatted->items[i])};
        array_push(&out->edits, edit);
    }
}

static OcamlEdits format_edits(const StrView *lines, size_t count, int width, bool range, int first, int last) {
    OcamlEdits out = {0};
    Str source = join_lines(lines, count);
    OcamlFormatResult format = ocaml_format(str_view(&source), width > 0 ? width : OCAML_FORMAT_DEFAULT_WIDTH,
                                            OCAML_FORMAT_DEFAULT_INDENT, !range);
    if (!format.ok) {
        if (format.error_line > 0) str_appendf(&out.error, "line %d: ", format.error_line);
        str_append(&out.error, str_view(&format.error));
    } else if (range || !sv_eq(str_view(&source), str_view(&format.text))) {
        Lines formatted = {0};
        StrView rest = sv_make(str_cstr(&format.text), format.text.len), line;
        while (sv_split_next(&rest, '\n', &line)) array_push(&formatted, line);
        if (range) range_edits(&out, lines, count, first, last, &formatted);
        else narrow_edit(&out, lines, count, &formatted);
        array_free(&formatted);
    }
    ocaml_format_result_free(&format);
    str_free(&source);
    return out;
}

OcamlEdits ocaml_lsp_format_edits(const StrView *lines, size_t count, int width) {
    return format_edits(lines, count, width, false, 0, 0);
}

OcamlEdits ocaml_lsp_format_range_edits(const StrView *lines, size_t count, int first, int last, int width) {
    return format_edits(lines, count, width, true, first, last);
}

static bool valid_value_name(StrView name) {
    if (!name.len || (!islower((unsigned char)name.ptr[0]) && name.ptr[0] != '_') ||
        ocaml_lsp_is_keyword(name)) return false;
    for (size_t i = 1; i < name.len; ++i) {
        const unsigned char c = (unsigned char)name.ptr[i];
        if (!isalnum(c) && c != '_' && c != '\'') return false;
    }
    return true;
}

static OcamlEdit node_edit(TSNode node, Str text) {
    const TSPoint start = ts_node_start_point(node), end = ts_node_end_point(node);
    return (OcamlEdit){(int)start.row, (int)start.column, (int)end.row, (int)end.column, text};
}

OcamlEdits ocaml_lsp_rename_edits(const OcamlLocalAnalysis *analysis,
                                       const OcamlLocalBinding *binding, StrView name) {
    OcamlEdits out = {0};
    if (!binding) {
        out.error = str_from_cstr("only values bound in this file can be renamed");
        return out;
    }
    if (binding->label_pun) {
        out.error = str_from_cstr("renaming a labelled parameter would change the function's labels");
        return out;
    }
    if (!valid_value_name(name)) {
        out.error = str_from_cstr("`");
        str_append(&out.error, name);
        str_append_cstr(&out.error, "` is not a valid OCaml value name");
        return out;
    }
    array_push(&out.edits, node_edit(binding->node, str_from(name)));
    const int index = (int)(binding - analysis->bindings.items);
    for (size_t i = 0; i < analysis->refs.len; ++i) {
        const OcamlLocalReference *ref = &analysis->refs.items[i];
        if (ref->binding != index) continue;
        Str replacement = STR_INIT;
        if (ref->label_pun || ref->field_pun) {
            str_append(&replacement, ref->name);
            str_append_cstr(&replacement, ref->label_pun ? ":" : " = ");
        }
        str_append(&replacement, name);
        array_push(&out.edits, node_edit(ref->node, replacement));
    }
    return out;
}

void ocaml_lsp_edits_free(OcamlEdits *result) {
    for (size_t i = 0; i < result->edits.len; ++i) str_free(&result->edits.items[i].text);
    array_free(&result->edits);
    str_free(&result->error);
}
