#include "ocaml_lsp_document.h"

#include <ctype.h>
#include <stddef.h>

#include "base/fs.h"
#include "ocaml_lsp_call.h"
#include "ocaml_lsp_cache.h"
#include "ocaml_lsp_loadpath.h"

static bool whitespace(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

static StrView next_word(StrView *rest) {
    size_t start = 0;
    while (start < rest->len && whitespace(rest->ptr[start])) ++start;
    size_t end = start;
    while (end < rest->len && !whitespace(rest->ptr[end])) ++end;
    const StrView word = sv_sub(*rest, start, end - start);
    *rest = sv_tail(*rest, end);
    return word;
}

static void include_dirs(OcamlDocument *doc) {
    for (size_t i = 0; i < doc->lines.len && i < 8; ++i) {
        const StrView line = doc->lines.items[i];
        const size_t marker = sv_find(line, SV_LIT("CMD:"), 0);
        if (marker == SV_NPOS) continue;
        StrView rest = sv_tail(line, marker + 4);
        for (StrView word = next_word(&rest); word.len; word = next_word(&rest)) {
            if (!sv_starts_with(word, SV_LIT("-I"))) continue;
            const StrView directory = word.len == 2 ? next_word(&rest) : sv_tail(word, 2);
            if (!directory.len) continue;
            Str path = path_join(str_view(&doc->directory), directory);
            path_lexically_normal(&path);
            strlist_push(&doc->include_dirs, str_view(&path));
            str_free(&path);
        }
    }
}

static Str with_interface_extension(StrView path) {
    const StrView base = path_basename(path);
    const size_t dot = sv_rfind_char(base, '.');
    if (dot != SV_NPOS && dot != 0 && !sv_eq_cstr(base, "..")) path.len -= base.len - dot;
    Str result = str_from(path);
    str_append_cstr(&result, ".mli");
    return result;
}

OcamlDocument ocaml_lsp_document(const StrView *lines, size_t count, StrView path) {
    OcamlDocument doc = {0};
    const StrView empty = SV_LIT("");
    if (!count) {
        lines = &empty;
        count = 1;
    }
    for (size_t i = 0; i < count; ++i) {
        if (i) str_push(&doc.source, '\n');
        str_append(&doc.source, lines[i]);
    }
    const StrView source = sv_make(str_cstr(&doc.source), doc.source.len);
    size_t offset = 0;
    array_reserve(&doc.lines, count);
    for (size_t i = 0; i < count; ++i) {
        array_push(&doc.lines, sv_sub(source, offset, lines[i].len));
        offset += lines[i].len + 1;
    }
    doc.interface = path.len > 4 && sv_ends_with(path, SV_LIT(".mli"));
    if (path.len) {
        doc.directory = str_from(ocaml_loadpath_parent(path));
        if (!doc.interface) {
            Str interface_path = with_interface_extension(path);
            doc.twin = ocaml_module_cache_file(str_view(&interface_path));
            ocaml_index_retain(doc.twin);
            str_free(&interface_path);
        }
    } else {
        fs_cwd(&doc.directory);
    }
    include_dirs(&doc);
    doc.tree = ocaml_lsp_parse_tree(source, doc.interface);
    const TSNode root = ts_tree_root_node(doc.tree);
    doc.module = ocaml_index_node(root, source, doc.interface);
    Str name = ocaml_loadpath_module_name(path);
    ocaml_index_set_file(doc.module, path, str_view(&name));
    str_free(&name);
    doc.locals = ocaml_lsp_local_analysis(root, source);
    return doc;
}

void ocaml_lsp_document_free(OcamlDocument *doc) {
    ocaml_lsp_local_analysis_free(&doc->locals);
    if (doc->tree) ts_tree_delete(doc->tree);
    array_free(&doc->lines);
    str_free(&doc->source);
    str_free(&doc->directory);
    ocaml_index_free(doc->module);
    ocaml_index_free(doc->twin);
    strlist_free(&doc->include_dirs);
    *doc = (OcamlDocument){0};
}

uint32_t ocaml_lsp_document_offset(const OcamlDocument *doc, int line, int column) {
    if (line < 0) return 0;
    if ((size_t)line >= doc->lines.len) return (uint32_t)doc->source.len;
    const StrView text = doc->lines.items[line];
    size_t col = column < 0 ? 0 : (size_t)column;
    if (col > text.len) col = text.len;
    return (uint32_t)((size_t)(text.ptr - str_cstr(&doc->source)) + col);
}

static bool identifier_char(char c) {
    return isalnum((unsigned char)c) || c == '_' || c == '\'';
}

OcamlCompletionPrefix ocaml_lsp_completion_prefix(const OcamlDocument *doc, int line, int column) {
    OcamlCompletionPrefix out = {0};
    if (line < 0 || (size_t)line >= doc->lines.len) return out;
    const StrView text = doc->lines.items[line];
    if (column < 0) column = 0;
    if ((size_t)column > text.len) column = (int)text.len;
    const uint32_t offset = ocaml_lsp_document_offset(doc, line, column);
    if (ocaml_lsp_comment_or_string(ts_tree_root_node(doc->tree), offset)) return out;
    out.valid = true;
    out.end = column;
    size_t start = (size_t)column;
    while (start && identifier_char(text.ptr[start - 1])) --start;
    out.start = (int)start;
    out.text = sv_sub(text, start, (size_t)column - start);
    out.upper = out.text.len && isupper((unsigned char)out.text.ptr[0]);
    size_t p = start;
    while (p && text.ptr[p - 1] == '.') {
        const size_t end = p - 1;
        size_t begin = end;
        while (begin && identifier_char(text.ptr[begin - 1])) --begin;
        if (begin == end || !isupper((unsigned char)text.ptr[begin])) break;
        strlist_push(&out.qualifier, sv_sub(text, begin, end - begin));
        p = begin;
    }
    for (size_t i = 0; i < out.qualifier.len / 2; ++i) {
        const size_t j = out.qualifier.len - i - 1;
        const Str part = out.qualifier.items[i];
        out.qualifier.items[i] = out.qualifier.items[j];
        out.qualifier.items[j] = part;
    }
    return out;
}

bool ocaml_lsp_completion_matches(StrView name, StrView prefix) {
    if (prefix.len > name.len) return false;
    for (size_t i = 0; i < prefix.len; ++i)
        if (tolower((unsigned char)name.ptr[i]) != tolower((unsigned char)prefix.ptr[i])) return false;
    return true;
}
