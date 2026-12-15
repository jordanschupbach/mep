#ifndef MEP_MEPML_EXPORT_H
#define MEP_MEPML_EXPORT_H

// mepml's exports, in C (mepml_convert.h is their C++ face): the writers
// for Markdown, Org, plain text and RTF (each appends the whole export to
// `out`, initialized by the caller), the Word and Writer packages, the
// LaTeX/Beamer and HTML glue over mepml_doc.h and doc_export.h, the build
// directory and the Post command, and the pictures an export carries along.

#include <stdbool.h>

#include "base/str.h"
#include "mepml_convert_format.h"
#include "mepml_doc.h"
#include "mepml_element.h"

#ifdef __cplusplus
extern "C" {
#endif


void mepml_to_markdown(const MepmlDocument *doc, Str *out);
void mepml_to_org(const MepmlDocument *doc, Str *out);
void mepml_to_plain_text(const MepmlDocument *doc, Str *out);
// RTF; pictures are read relative to `base_dir` (mepml_export_rtf.c).
void mepml_to_rtf(const MepmlDocument *doc, StrView base_dir, Str *out);
// A Word package at `path` (mepml_export_docx.c); false with *error when it
// cannot be written.
bool mepml_write_docx(const MepmlDocument *doc, const char *path, StrView base_dir, Str *error);
// A Writer package at `path` (mepml_export_odt.c), the same way.
bool mepml_write_odt(const MepmlDocument *doc, const char *path, StrView base_dir, Str *error);
// Org's own block names (`#+begin_src`, `example` ...): a mepml box of such
// a kind is written `box_<kind>` so the import can tell them apart.
bool mepml_is_org_block_name(StrView name);


// LaTeX: an article through the HTML export, or a Beamer deck for a
// presentation (mepml_export.c).
void mepml_to_latex(const MepmlDocument *doc, StrView base_dir, Str *out);
// The Beamer deck of the document's \slide blocks; false with *error when
// it has none.
bool mepml_to_beamer(const MepmlDocument *doc, StrView base_dir, Str *out, Str *error);
// The page (or the slideshow, for a presentation) the editor shows.
void mepml_to_html_for(const MepmlDocument *doc, Str *out);
// The same written to `path`: paths rewritten to resolve from its
// directory, and each block tagged with its source lines.
void mepml_to_html_for_path(const MepmlDocument *doc, StrView path, StrView base_dir, Str *out);
// The export of `doc` to `path`, in the format its extension names, with
// the generated-file notice unless `notice` is false (`source` names the
// .mepml in it); the pictures an HTML, Markdown or Org export names go
// along. False with *error (initialized; NULL for none) on failure.
bool mepml_export_file(const MepmlDocument *doc, StrView path, StrView base_dir, Str *error, bool notice, StrView source);
// `//? Build:` ("build" without one) and `//? Post:` ("" without one),
// replacing *out.
void mepml_build_dir(const MepmlDocument *doc, Str *out);
void mepml_post_command(const MepmlDocument *doc, Str *out);
// Where an export of `source` to `ext` goes: the build directory (beside
// the document unless absolute) / stem.ext, normalized. Replaces *out.
void mepml_export_path(const MepmlDocument *doc, StrView source, StrView ext, Str *out);
// Makes `path`'s directory; false with *error when it cannot be.
bool mepml_ensure_export_dir(StrView path, Str *error);
// The pictures the document names inside its own directory, once each, in
// order (appended to *out).
void mepml_document_pictures(const MepmlDocument *doc, StrList *out);
// Copies them from base_dir to out_dir where the copy is missing or older.
bool mepml_copy_pictures(const MepmlDocument *doc, StrView base_dir, StrView out_dir, Str *error);
// MEP_SOURCE, MEP_BUILD and MEP_OUT for the Post command (appended).
void mepml_post_environment(const MepmlDocument *doc, StrView source, const StrList *outs, MepmlAttrs *env);
// The Post command behind those variables, for a shell (appended; nothing
// without a command).
void mepml_post_shell_script(const MepmlDocument *doc, StrView source, const StrList *outs, Str *out);
// Runs it in the document's directory; true without one.
bool mepml_run_post_command(const MepmlDocument *doc, StrView source, const StrList *outs, Str *error);

#ifdef __cplusplus
}
#endif

#endif
