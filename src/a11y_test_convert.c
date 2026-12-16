#include "a11y_test_convert.h"
#include "base/mem.h"
#include "doc_export.h"
#include "mepml_export.h"
#include "mepml_import.h"
#include <stdlib.h>

static void parse(const char *const *lines, size_t count, MepmlDocument *doc) {
    StrView *views = xcalloc(count ? count : 1, sizeof *views);
    for (size_t i = 0; i < count; i++)
        views[i] = sv_from_cstr(lines[i]);
    mepml_document_init(doc);
    mepml_parse(views, count, false, doc);
    free(views);
}
void a11y_test_export_text(MepmlConvertFormat format, const char *const *lines, size_t count, const char *dir,
                           Str *out) {
    MepmlDocument doc;
    parse(lines, count, &doc);
    str_clear(out);
    switch (format) {
        case MEPML_CONVERT_LATEX: mepml_to_latex(&doc, sv_from_cstr(dir), out); break;
        case MEPML_CONVERT_MARKDOWN: mepml_to_markdown(&doc, out); break;
        case MEPML_CONVERT_ORG: mepml_to_org(&doc, out); break;
        default: abort();
    }
    mepml_document_free(&doc);
}
void a11y_test_import_text(MepmlConvertFormat format, StrView text, Str *out) {
    str_clear(out);
    switch (format) {
        case MEPML_CONVERT_HTML: mepml_from_html(text, out); break;
        case MEPML_CONVERT_MARKDOWN: mepml_from_markdown(text, out); break;
        case MEPML_CONVERT_ORG: mepml_from_org(text, out); break;
        default: abort();
    }
}
bool a11y_test_export_file(const char *const *lines, size_t count, const char *path, const char *dir, Str *error) {
    MepmlDocument doc;
    parse(lines, count, &doc);
    bool ok = mepml_export_file(&doc, sv_from_cstr(path), sv_from_cstr(dir), error, true, SV_LIT(""));
    mepml_document_free(&doc);
    return ok;
}
bool a11y_test_import_file(void *context, const char *path, const char *output_path, Str *text, Str *error) {
    (void)context;
    return mepml_import_file(path, sv_from_cstr(output_path), text, error);
}
void a11y_test_export_org_latex(StrView html, const char *dir, Str *out) {
    Str result = doc_export_html_to_latex(html, SV_LIT("Aus Org"), SV_LIT(""), sv_from_cstr(dir), SV_LIT(""));
    str_free(out);
    *out = result;
}
