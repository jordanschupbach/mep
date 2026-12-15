#include "a11y_test_convert.h"

#include "doc_export.h"
#include "mepml_convert.h"
#include <cstdlib>

static mepml::Document Parse(const char *const *lines, size_t count) {
    return mepml::Parse(std::vector<std::string>(lines, lines + count));
}

void a11y_test_export_text(MepmlConvertFormat format, const char *const *lines, size_t count, const char *dir, Str *out) {
    const auto doc = Parse(lines, count);
    switch (format) {
        case MEPML_CONVERT_LATEX: str_set(out, mepc::sv(mepml::ToLatex(doc, dir))); break;
        case MEPML_CONVERT_MARKDOWN: str_set(out, mepc::sv(mepml::ToMarkdown(doc))); break;
        case MEPML_CONVERT_ORG: str_set(out, mepc::sv(mepml::ToOrg(doc))); break;
        default: std::abort();
    }
}

void a11y_test_import_text(MepmlConvertFormat format, StrView text, Str *out) {
    const std::string source = mepc::to_std(text);
    switch (format) {
        case MEPML_CONVERT_HTML: str_set(out, mepc::sv(mepml::FromHtml(source))); break;
        case MEPML_CONVERT_MARKDOWN: str_set(out, mepc::sv(mepml::FromMarkdown(source))); break;
        case MEPML_CONVERT_ORG: str_set(out, mepc::sv(mepml::FromOrg(source))); break;
        default: std::abort();
    }
}

bool a11y_test_export_file(const char *const *lines, size_t count, const char *path, const char *dir, Str *error) {
    std::string message;
    const bool ok = mepml::ExportFile(Parse(lines, count), path, dir, &message);
    if (!ok) str_set(error, mepc::sv(message));
    return ok;
}

bool a11y_test_import_file(void *, const char *path, const char *output_path, Str *text, Str *error) {
    std::string result, message;
    const bool ok = mepml::ImportFile(path, output_path, &result, &message);
    if (ok) str_set(text, mepc::sv(result));
    else str_set(error, mepc::sv(message));
    return ok;
}

void a11y_test_export_org_latex(StrView html, const char *dir, Str *out) {
    str_set(out, mepc::sv(ExportHtmlToLatex(mepc::to_std(html), "Aus Org", "", dir)));
}
