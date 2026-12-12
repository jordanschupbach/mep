// Writes the generated halves of Part K's documentation.
//
// A TINY SEPARATE BINARY rather than a mode of `mep`, because `just
// cad-fem-docs` has to run in CI where there is no display and because
// this must not depend on anything that could fail for an unrelated
// reason. It links the method table and nothing else.

#include <stdio.h>
#include <string.h>

#include "base/fs.h"
#include "base/str.h"
#include "cad_fem_methods.h"

// The first occurrence of `needle` in `text`, or SV_NPOS.
static size_t find(StrView text, const char *needle) { return sv_find(text, sv_from_cstr(needle), 0); }

// Replaces the region between two markers, leaving everything else
// alone. The markers are comments in the target's own syntax, so the
// generated block is visible as generated to anyone reading the file and
// a hand edit inside it is obviously going to be lost.
static bool replace_between(const char *path, const char *begin, const char *end, const Str *body) {
    Str text = STR_INIT;
    // A directory opens and reads as nothing, as an ifstream did.
    if (!fs_is_dir(path) && !fs_read_file(path, &text)) {
        fprintf(stderr, "cannot read %s\n", path);
        str_free(&text);
        return false;
    }
    const size_t from = find(str_view(&text), begin);
    const size_t to = find(str_view(&text), end);
    if (from == SV_NPOS || to == SV_NPOS || to < from) {
        fprintf(stderr, "%s has no %s ... %s block\n", path, begin, end);
        str_free(&text);
        return false;
    }
    Str out = STR_INIT;
    str_append_n(&out, text.ptr, from + strlen(begin));
    str_append_cstr(&out, "\n\n");
    str_append(&out, str_view(body));
    str_append_cstr(&out, "\n");
    str_append_n(&out, text.ptr + to, text.len - to);
    str_free(&text);
    const bool ok = fs_write_file(path, str_view(&out));
    if (!ok) fprintf(stderr, "cannot write %s\n", path);
    str_free(&out);
    return ok;
}

int main(int argc, char **argv) {
    const char *root = argc > 1 ? argv[1] : ".";
    Str path = STR_INIT, body = STR_INIT;

    str_appendf(&path, "%s/MEP_AGENT_API.md", root);
    cad_fem_markdown_reference(&body);
    bool ok = replace_between(str_cstr(&path), "<!-- BEGIN GENERATED cad-fem -->", "<!-- END GENERATED cad-fem -->", &body);

    str_clear(&path);
    str_appendf(&path, "%s/help/cad-fem.org", root);
    str_clear(&body);
    cad_fem_org_reference(&body);
    ok = replace_between(str_cstr(&path), "# BEGIN GENERATED cad-fem", "# END GENERATED cad-fem", &body) && ok;

    str_free(&path);
    str_free(&body);
    if (!ok) return 1;
    size_t count = 0;
    cad_fem_methods(&count);
    printf("wrote the reference for %d methods\n", (int)count);
    return 0;
}
