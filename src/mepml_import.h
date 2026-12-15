#ifndef MEP_MEPML_IMPORT_H
#define MEP_MEPML_IMPORT_H

// HTML, Markdown, Org, RTF, DOCX, ODT and plain text -> mepml text, in C
// (mepml_convert.h is their C++ face). Every reader turns its source into
// runs of text with a format and hands them to one writer
// (mepml_import_text.h), which knows mepml's rules. Each mepml_from_* call
// appends the document to `out` (initialized by the caller).

#include <stdbool.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

void mepml_from_html(StrView html, Str *out);
void mepml_from_markdown(StrView md, Str *out);
void mepml_from_org(StrView org, Str *out);
// DOCX / ODT read directly (styles, lists, links, footnotes, images):
// pictures are written into `media_dir` and named `media_rel/...` in the
// result. False with *error when the package has no readable body.
bool mepml_read_office_package(StrView bytes, bool odt, StrView media_dir, StrView media_rel, Str *out, Str *error);
// The same through the office-document model (office_doc.h): the fallback.
bool mepml_from_office(StrView bytes, bool odt, StrView media_dir, StrView media_rel, Str *out, Str *error);
// `in_path` read as the format its extension names; pictures go beside
// `out_path` (its stem + "_media"). *mepml is replaced on success; false
// with *error otherwise. (*error may be set by a reader whose fallback
// then succeeded, as before.)
bool mepml_import_file(const char *in_path, StrView out_path, Str *mepml, Str *error);

#ifdef __cplusplus
}
#endif

#endif
