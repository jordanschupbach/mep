#pragma once
// Any document mep can read, as a screen reader meets it (a11y_doc.h),
// chosen by the file's extension: a .pdf from its tags (a11y_pdf.h), an
// .html page from its DOM (a11y_html.h), a .mepml document from its parse
// (mepml_a11y.h), and what mepml imports -- .docx, .odt, .rtf, .md, .org
// -- by way of that import, which keeps their pictures' descriptions and
// their tables' header rows.

#include "a11y_doc.h"
#include "mepml_convert_format.h"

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

