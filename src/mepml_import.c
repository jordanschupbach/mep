// mepml's importers: one file to mepml by its extension. See mepml_import.h.
#include "mepml_import.h"

#include <string.h>

#include "base/fs.h"
#include "mepml_convert_format.h"
#include "mepml_import_rtf.h"
#include "mepml_import_text.h"

static StrView sv_of(const Str *s) { return sv_make(s->ptr, s->len); }

// std::filesystem's stem() and (has_)parent_path() of the output path:
// where pictures go, beside the result.
static void media_names(StrView out_path, Str *dir, Str *rel) {
    StrView parent, name;
    path_split_parent(out_path, &parent, &name);
    StrView stem = name;
    if (!sv_eq_cstr(name, ".") && !sv_eq_cstr(name, "..")) {
        const size_t dot = sv_rfind_char(name, '.');
        if (dot != SV_NPOS && dot != 0) stem = sv_sub(name, 0, dot);
    }
    str_set(rel, stem);
    str_append_cstr(rel, "_media");
    str_set(dir, parent.len > 0 ? parent : sv_from_cstr("."));
    str_push(dir, '/');
    str_append(dir, sv_of(rel));
}

bool mepml_import_file(const char *in_path, StrView out_path, Str *mepml, Str *error) {
    Str input = STR_INIT;
    if (!fs_read_file(in_path, &input)) {
        str_free(&input);
        if (error) {
            str_set(error, sv_from_cstr("cannot read "));
            str_append_cstr(error, in_path);
        }
        return false;
    }
    const StrView bytes = sv_of(&input);
    bool ok = true;
    const MepmlConvertFormat f = mepml_convert_format_from_path(sv_from_cstr(in_path));
    Str result = STR_INIT;  // (*mepml is replaced only on success)
    Str *const out = &result;
    switch (f) {
        case MEPML_CONVERT_HTML: mepml_from_html(bytes, out); break;
        case MEPML_CONVERT_MARKDOWN: mepml_from_markdown(bytes, out); break;
        case MEPML_CONVERT_ORG: mepml_from_org(bytes, out); break;
        case MEPML_CONVERT_RTF: {
            // Pictures are written out beside the result, as for DOCX/ODT.
            Str dir = STR_INIT, rel = STR_INIT;
            media_names(out_path, &dir, &rel);
            mepml_rtf_import(bytes, sv_of(&dir), sv_of(&rel), out);
            str_free(&dir);
            str_free(&rel);
            break;
        }
        case MEPML_CONVERT_DOCX:
        case MEPML_CONVERT_ODT: {
            // mep's own readers, which understand styles, lists, links,
            // footnotes and images; the office-document model is the
            // fallback for a package they cannot make sense of.
            const bool odt = f == MEPML_CONVERT_ODT;
            Str dir = STR_INIT, rel = STR_INIT;
            media_names(out_path, &dir, &rel);
            if (!mepml_read_office_package(bytes, odt, sv_of(&dir), sv_of(&rel), out, error)) {
                str_clear(out);
                ok = mepml_from_office(bytes, odt, sv_of(&dir), sv_of(&rel), out, error);
            }
            str_free(&dir);
            str_free(&rel);
            break;
        }
        case MEPML_CONVERT_TEXT: mepml_import_plain_text(bytes, out); break;
        default:
            if (error) {
                str_set(error, sv_from_cstr("cannot import "));
                str_append_cstr(error, in_path);
            }
            ok = false;
    }
    if (ok) {
        str_free(mepml);
        *mepml = result;
    } else {
        str_free(&result);
    }
    str_free(&input);
    return ok;
}
