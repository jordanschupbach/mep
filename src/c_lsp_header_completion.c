#include "c_lsp_header_completion.h"

#include "base/fs.h"
#include "c_lsp_std_names.h"

#include <ctype.h>
#include <stdint.h>

bool c_lsp_matches_prefix(StrView candidate, StrView prefix) {
    if (candidate.len < prefix.len) return false;
    for (size_t i = 0; i < prefix.len; ++i) {
        if (tolower((unsigned char)candidate.ptr[i]) != tolower((unsigned char)prefix.ptr[i])) return false;
    }
    return true;
}

static void complete_local(CLspHeaderCompletions *result, StrView directory, StrView prefix) {
    size_t slash = sv_rfind_char(prefix, '/');
    size_t sub_length = slash == SV_NPOS ? 0 : slash + 1;
    StrView sub = sv_sub(prefix, 0, sub_length);
    StrView leaf = sv_tail(prefix, sub_length);
    Str root = path_join(directory, sub);
    StrList names = {0};
    fs_list_dir_native_order(str_cstr(&root), &names, SIZE_MAX);
    for (size_t i = 0; i < names.len; ++i) {
        StrView name = str_view(&names.items[i]);
        if (!name.len || name.ptr[0] == '.' || !c_lsp_matches_prefix(name, leaf)) continue;

        Str path = path_join(str_view(&root), name);
        bool is_dir = fs_is_dir(str_cstr(&path));
        str_free(&path);
        if (!is_dir) {
            StrView ext = path_extension(name);
            if (!sv_eq_cstr(ext, "h") && !sv_eq_cstr(ext, "inc") && !sv_eq_cstr(ext, "c")) continue;
        }

        Str label = str_from(sub);
        str_append(&label, name);
        if (is_dir) str_push(&label, '/');
        const char *detail = is_dir ? "directory" : "header next to this file";
        array_push(&result->candidates, ((CLspHeaderCandidate){label, detail, is_dir}));
    }
    strlist_free(&names);
    str_free(&root);
}

CLspHeaderCompletions c_lsp_complete_header(StrView text, int col, bool angled, StrView directory) {
    CLspHeaderCompletions result = {0};
    if (col <= 0) return result;

    // Replace the entire typed header prefix, including any directory.
    size_t end = (size_t)col < text.len ? (size_t)col : text.len;
    size_t open = sv_rfind_char(sv_sub(text, 0, end), angled ? '<' : '"');
    if (open == SV_NPOS) return result;
    size_t start = open + 1;
    StrView prefix = sv_sub(text, start, end - start);
    result.start = (int)start;
    result.end = col;
    if (angled) {
        for (size_t i = 0; i < kCStdHeaderCount; ++i) {
            StrView name = sv_from_cstr(kCStdHeaders[i]);
            if (c_lsp_matches_prefix(name, prefix))
                array_push(&result.candidates, ((CLspHeaderCandidate){str_from(name), "standard header", false}));
        }
    } else if (directory.len) {
        complete_local(&result, directory, prefix);
    }
    return result;
}

void c_lsp_header_completions_free(CLspHeaderCompletions *result) {
    for (size_t i = 0; i < result->candidates.len; ++i) str_free(&result->candidates.items[i].label);
    array_free(&result->candidates);
}
