#pragma once
// Any document mep can read, as a screen reader meets it (a11y_doc.h),
// chosen by the file's extension: a .pdf from its tags (a11y_pdf.h), an
// .html page from its DOM (a11y_html.h), a .mepml document from its parse
// (mepml_a11y.h), and what mepml imports -- .docx, .odt, .rtf, .md, .org
// -- by way of that import, which keeps their pictures' descriptions and
// their tables' header rows.

#include "a11y_doc.h"
#include "mepml_convert_format.h"

#ifdef __cplusplus
extern "C" {
#endif

// Successful readers initialize out. On failure out is left untouched and
// the optional initialized error string receives a message.
// Converts an imported format to mepml source in the initialized text buffer.
typedef bool A11yImportFileFn(void *context, const char *path, const char *output_path,
                             Str *text, Str *error);
bool a11y_from_file(const char *path, A11yDocument *out, Str *error,
                    A11yImportFileFn *import_file, void *context);
bool a11y_from_pdf_bytes(const unsigned char *data, size_t len, A11yDocument *out, Str *error);
// The import mep's readers use (mepml_import.h): an A11yImportFileFn.
bool a11y_import_with_mepml(void *context, const char *path, const char *output_path, Str *text, Str *error);

#ifdef __cplusplus
}

#include <string>

namespace a11y {

namespace file_shim {
struct ReadResult {
    A11yDocument value{};
    Str error{};
    ~ReadResult() {
        a11y_document_free(&value);
        str_free(&error);
    }
    bool Finish(bool ok, Document *out, std::string *message) const {
        if (ok) *out = shim_detail::FromC(value);
        else if (message) *message = mepc::to_std(error);
        return ok;
    }
};
}  // namespace file_shim

// False with *error when the file cannot be read or is of no known kind.
inline bool FromFile(const std::string &path, Document *out, std::string *error) {
    file_shim::ReadResult read;
    return read.Finish(a11y_from_file(path.c_str(), &read.value, &read.error, a11y_import_with_mepml, nullptr), out, error);
}
// The same from bytes already in hand (a PDF open in the editor).
inline bool FromPdfBytes(const unsigned char *data, size_t len, Document *out, std::string *error) {
    file_shim::ReadResult read;
    return read.Finish(a11y_from_pdf_bytes(data, len, &read.value, &read.error), out, error);
}

}  // namespace a11y

#endif
