#ifndef MEP_MEPML_CONVERT_H
#define MEP_MEPML_CONVERT_H

#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"
#include "mepml_convert_format.h"
#include "mepml_doc.h"
#include "mepml_export.h"
#include "mepml_import.h"
#include "mepml_import_rtf.h"
#include "mepml_import_text.h"
#include "mepml_slides.h"

// Converting mepml documents to and from other formats.
//
// Export works from the parsed mepml::Document (src/mepml_export.c and its
// mepml_export_*.c writers; this header is their C++ face).
// Markdown, Org, RTF, plain text, DOCX and ODT are written directly; LaTeX
// goes through the document's HTML (mepml::ToHtml) and doc_export.h, and
// PDF is that LaTeX compiled by tectonic (the caller's job -- see
// kBuiltinMepml / mep-mepml). DOCX, ODT and RTF use named styles (Heading
// N, Title, Source Code, Quote, Caption, ...), and carry what they have no
// element for -- //? metadata, code block headers, bibliography fields --
// as custom document properties, with bookmarks marking where each code
// block starts. Markdown and Org carry the bibliography in a comment.
//
// Import produces mepml *text* (src/mepml_import.cpp): HTML through mep's
// DOM parser (html_doc.h); Markdown, Org and RTF through small readers of
// their own; DOCX and ODT read straight from their XML (styles, numbering,
// footnotes, fields, OMML/MathML maths as TeX), with mep's office document
// loaders (office_doc.h) as the fallback. Pictures inside DOCX/ODT/RTF are
// written out as files next to the result. Every importer goes through one
// writer that escapes exactly the characters that would otherwise read as
// mepml markup, so imported prose stays prose.
//
// Deliberately raylib-free like the rest of mepml; mep-mepml-convert-test
// round-trips test.mepml through every format.

namespace mepml {

namespace import_shim {
inline std::string Text(void (*fn)(StrView, Str *), const std::string &in) {
    Str out = STR_INIT;
    fn(mepc::sv(in), &out);
    return mepc::take_std(out);
}
}  // namespace import_shim

// --- C++ shim over mepml_export.h (C_MIGRATION_PLAN.md) --------------------
namespace export_shim {
inline std::string Text(void (*fn)(const MepmlDocument *, Str *), const Document &doc) {
    shim_detail::CDoc d(doc);
    Str out = STR_INIT;
    fn(&d.d, &out);
    return shim_detail::Take(out);
}
inline std::string TextIn(void (*fn)(const MepmlDocument *, StrView, Str *), const Document &doc, const std::string &base_dir) {
    shim_detail::CDoc d(doc);
    Str out = STR_INIT;
    fn(&d.d, mepc::sv(base_dir), &out);
    return shim_detail::Take(out);
}
// (The error is left as it was unless the writer says why.)
inline bool Package(bool (*fn)(const MepmlDocument *, const char *, StrView, Str *), const Document &doc, const std::string &path,
                    const std::string &base_dir, std::string *error) {
    shim_detail::CDoc d(doc);
    Str err = error ? str_from(mepc::sv(*error)) : Str{nullptr, 0, 0};
    const bool ok = fn(&d.d, path.c_str(), mepc::sv(base_dir), error ? &err : nullptr);
    if (error) *error = mepc::to_std(err);
    str_free(&err);
    return ok;
}
struct Strs {
    StrList l = STRLIST_INIT;
    explicit Strs(const std::vector<std::string> &v) {
        for (const std::string &s : v) strlist_push(&l, mepc::sv(s));
    }
    ~Strs() { strlist_free(&l); }
    Strs(const Strs &) = delete;
    Strs &operator=(const Strs &) = delete;
};
}  // namespace export_shim

enum class Format {
    Mepml = MEPML_CONVERT_MEPML,
    Html = MEPML_CONVERT_HTML,
    Markdown = MEPML_CONVERT_MARKDOWN,
    Org = MEPML_CONVERT_ORG,
    Rtf = MEPML_CONVERT_RTF,
    Docx = MEPML_CONVERT_DOCX,
    Odt = MEPML_CONVERT_ODT,
    Latex = MEPML_CONVERT_LATEX,
    Pdf = MEPML_CONVERT_PDF,
    Text = MEPML_CONVERT_TEXT,
    Pptx = MEPML_CONVERT_PPTX,
    Odp = MEPML_CONVERT_ODP,
    Unknown = MEPML_CONVERT_UNKNOWN,
};

// By file extension (.md/.markdown, .org, .htm/.html, .rtf, .docx, .odt,
// .tex, .pdf, .txt, .pptx, .odp, .mepml).
inline Format FormatFromPath(const std::string &path) {
    return static_cast<Format>(mepml_convert_format_from_path(mepc::sv(path)));
}
inline Format FormatFromName(const std::string &name) {
    return static_cast<Format>(mepml_convert_format_from_name(mepc::sv(name)));
}
inline std::string FormatExtension(Format f) {
    return mepml_convert_format_extension(static_cast<MepmlConvertFormat>(f));
}
inline bool CanExport(Format f) {
    return mepml_convert_can_export(static_cast<MepmlConvertFormat>(f));
}
inline bool CanImport(Format f) {
    return mepml_convert_can_import(static_cast<MepmlConvertFormat>(f));
}
// What an export of `doc` to `f` is called, for \when / \raw
// (FormatsMatch), most specific first: html {"html"} ({"html", "slides"}
// for a presentation's slideshow), tex {"tex", "latex"} (a Beamer deck
// {"beamer", "tex", "latex", "slides"}), pdf the same with "pdf" first, md
// {"md", "markdown"}, docx {"docx", "word", "office"}, pptx {"pptx",
// "powerpoint", "office", "slides"} ... `beamer` is the Beamer deck
// whatever the document's Type. Mepml itself has none.
inline std::vector<std::string> ExportTags(Format f, const Document &doc, bool beamer = false) {
    const MepmlExportTags tags = mepml_convert_export_tags(static_cast<MepmlConvertFormat>(f), !beamer && IsPresentation(doc), beamer);
    return {tags.items, tags.items + tags.count};
}

// --- Export -------------------------------------------------------------
// An export is a copy: the .mepml is the file to edit. The text exports say
// so in a comment at the top -- `# ...` in Org, `<!-- ... -->` in Markdown
// (after its front matter) and HTML (after the doctype), `% ...` in LaTeX --
// unless the options turn the notice off or the document does (`//? Notice:
// no`). Plain text and RTF have no comment to put it in, and the office
// packages carry their source in their document properties already.
struct ExportOptions {
    bool notice = true;
    std::string source;  // the .mepml's name, for the notice ("README.mepml"); "" names none
};
// `text`, an export to `f`, with the notice in front where the format has a
// place for it and the options and the document allow one.
inline std::string WithGeneratedNotice(Format f, const Document &doc, const ExportOptions &opts, const std::string &text) {
    if (!opts.notice) return text;
    shim_detail::CDoc native(doc, shim_detail::kHeader);
    Str output = STR_INIT;
    mepml_convert_append_notice(static_cast<MepmlConvertFormat>(f), &native.d, mepc::sv(opts.source), mepc::sv(text), &output);
    return shim_detail::Take(output);
}
// Whether `line` is such a notice in any of those formats (comment markers
// included), and `text` without one: the importers drop it, so a document
// exported and read back is the document, not one with a comment about
// itself.
inline bool IsGeneratedNotice(const std::string &line) { return mepml_convert_is_notice(mepc::sv(line)); }
inline std::string StripGeneratedNotice(const std::string &text) {
    Str output = STR_INIT;
    mepml_convert_strip_notice(mepc::sv(text), &output);
    return shim_detail::Take(output);
}

inline std::string ToMarkdown(const Document &doc) { return export_shim::Text(mepml_to_markdown, doc); }
inline std::string ToOrg(const Document &doc) { return export_shim::Text(mepml_to_org, doc); }
inline std::string ToPlainText(const Document &doc) { return export_shim::Text(mepml_to_plain_text, doc); }
// `base_dir` resolves relative image paths (RTF embeds the pictures).
inline std::string ToRtf(const Document &doc, const std::string &base_dir) { return export_shim::TextIn(mepml_to_rtf, doc, base_dir); }
// A presentation (`//? Type: presentation`, IsPresentation) is a Beamer
// deck, so its PDF is too; any other document is an article.
inline std::string ToLatex(const Document &doc, const std::string &base_dir) { return export_shim::TextIn(mepml_to_latex, doc, base_dir); }
// The Beamer deck whatever the document's Type: a title frame from the
// header, then a frame per \slide. "" with *error when there is no slide.
inline std::string ToBeamer(const Document &doc, const std::string &base_dir, std::string *error) {
    shim_detail::CDoc d(doc);
    Str out = STR_INIT, err = STR_INIT;
    if (!mepml_to_beamer(&d.d, mepc::sv(base_dir), &out, &err) && error) *error = mepc::to_std(err);
    str_free(&err);
    return shim_detail::Take(out);
}
// ToHtml, or for a presentation ToSlidesHtml. The second form is for a
// page written to a file: `path` and `base_dir` (the document's
// directory) let it name the document's pictures and file links from
// where it is written (HtmlOptions::out_dir).
inline std::string ToHtmlFor(const Document &doc) { return export_shim::Text(mepml_to_html_for, doc); }
inline std::string ToHtmlFor(const Document &doc, const std::string &path, const std::string &base_dir) {
    shim_detail::CDoc d(doc);
    Str out = STR_INIT;
    mepml_to_html_for_path(&d.d, mepc::sv(path), mepc::sv(base_dir), &out);
    return shim_detail::Take(out);
}
// Binary packages, written to `path`; false with *error on failure.
inline bool WriteDocx(const Document &doc, const std::string &path, const std::string &base_dir, std::string *error) { return export_shim::Package(mepml_write_docx, doc, path, base_dir, error); }
inline bool WriteOdt(const Document &doc, const std::string &path, const std::string &base_dir, std::string *error) { return export_shim::Package(mepml_write_odt, doc, path, base_dir, error); }
// The document's slides (src/mepml_slides.c) as PowerPoint and Impress
// decks: a title slide from the header, then one per \slide, each titled by
// its first heading. False with *error when there is no slide.
bool WritePptx(const Document &doc, const std::string &path, const std::string &base_dir, std::string *error);
bool WriteOdp(const Document &doc, const std::string &path, const std::string &base_dir, std::string *error);
// (Both are mepml_slides.c's, through the wrappers below.)
// A picture of a TeX equation: PNG bytes and the size it is set at, in
// points. A .pptx's display equations carry one for the readers that
// cannot show Office Math (LibreOffice Impress is one). The editor sets a
// renderer (its own typesetter); without one -- mep-mepml -- such a reader
// gets the equation as text instead.
struct MathPicture {
    std::string png;
    double width_pt = 0, height_pt = 0;
};
using MathPictureRenderer = std::function<bool(const std::string &tex, bool display, double pt, MathPicture *out)>;
void SetMathPictureRenderer(MathPictureRenderer renderer);

// --- mepml_slides.c's C++ callers' side (C_MIGRATION_PLAN.md): goes with
// the last of them. The renderer lives here and the C reaches it through a
// trampoline.
namespace slides_shim {
inline MathPictureRenderer &Renderer() {
    static MathPictureRenderer renderer;
    return renderer;
}
inline bool RendererTrampoline(void *, StrView tex, bool display, double pt, MepmlMathPicture *out) {
    MathPicture pic;
    const bool ok = Renderer()(mepc::to_std(tex), display, pt, &pic);
    str_set(&out->png, mepc::sv(pic.png));
    out->width_pt = pic.width_pt;
    out->height_pt = pic.height_pt;
    return ok;
}
inline bool Write(bool (*fn)(const MepmlDocument *, StrView, StrView, Str *), const Document &doc, const std::string &path,
                  const std::string &base_dir, std::string *error) {
    shim_detail::CDoc d(doc);
    Str err = STR_INIT;
    const bool ok = fn(&d.d, mepc::sv(path), mepc::sv(base_dir), &err);
    if (!ok && error) *error = mepc::to_std(err);
    str_free(&err);
    return ok;
}
}  // namespace slides_shim
inline void SetMathPictureRenderer(MathPictureRenderer renderer) {
    slides_shim::Renderer() = std::move(renderer);
    mepml_set_math_picture_renderer(slides_shim::Renderer() ? slides_shim::RendererTrampoline : nullptr, nullptr);
}
inline bool WritePptx(const Document &doc, const std::string &path, const std::string &base_dir, std::string *error) {
    return slides_shim::Write(mepml_write_pptx, doc, path, base_dir, error);
}
inline bool WriteOdp(const Document &doc, const std::string &path, const std::string &base_dir, std::string *error) {
    return slides_shim::Write(mepml_write_odp, doc, path, base_dir, error);
}
// Any exportable format except PDF, chosen by `path`'s extension, with
// the generated-file notice `opts` asks for.
inline bool ExportFile(const Document &doc, const std::string &path, const std::string &base_dir, std::string *error,
                       const ExportOptions &opts = {}) {
    shim_detail::CDoc d(doc);
    Str err = error ? str_from(mepc::sv(*error)) : Str{nullptr, 0, 0};  // (left as it was unless the export says why)
    const bool ok = mepml_export_file(&d.d, mepc::sv(path), mepc::sv(base_dir), error ? &err : nullptr, opts.notice, mepc::sv(opts.source));
    if (error) *error = mepc::to_std(err);
    str_free(&err);
    return ok;
}

// --- Where an export goes, and what runs after it ---------------------------
// Exports are built into a directory, `build` beside the document unless
// the header says otherwise: `//? Build: out` (relative to the document;
// `.` is the document's own directory). After an export the document's
// `//? Post:` command, if it has one, runs in the document's directory
// through the shell with MEP_SOURCE (the .mepml), MEP_BUILD (the build
// directory) and MEP_OUT (the file(s) just written, space-separated) in
// its environment -- `//? Post: cp ./build/README.org .` copies a build
// back beside the source. The pictures an export names by a relative
// path (in Org, Markdown and HTML) are written as the document names
// them, and ExportFile copies each one into the build directory at that
// same path (CopyPictures), so build/README.md finds build/assets/logo.png
// where it is written and README.md finds assets/logo.png once a Post
// command has copied it back beside the source.
inline std::string BuildDir(const Document &doc) {  // the header's value, "build" without one
    shim_detail::CDoc d(doc, shim_detail::kHeader);
    Str out = STR_INIT;
    mepml_build_dir(&d.d, &out);
    return shim_detail::Take(out);
}
inline std::string PostCommand(const Document &doc) {  // the header's value, "" without one
    shim_detail::CDoc d(doc, shim_detail::kHeader);
    Str out = STR_INIT;
    mepml_post_command(&d.d, &out);
    return shim_detail::Take(out);
}
// `<document dir>/<build dir>/<stem>.<ext>` for `source` (a .mepml path;
// "" is an untitled buffer, exported under `untitled` in the working
// directory's build dir). An absolute Build: is used as it is.
inline std::string ExportPath(const Document &doc, const std::string &source, const std::string &ext) {
    shim_detail::CDoc d(doc, shim_detail::kHeader);
    Str out = STR_INIT;
    mepml_export_path(&d.d, mepc::sv(source), mepc::sv(ext), &out);
    return shim_detail::Take(out);
}
// Creates `path`'s directory (and every missing parent) so the export can
// be written; false, with `*error`, when that fails.
inline bool EnsureExportDir(const std::string &path, std::string *error) {
    Str err = STR_INIT;
    const bool ok = mepml_ensure_export_dir(mepc::sv(path), &err);
    if (!ok && error) *error = mepc::to_std(err);
    str_free(&err);
    return ok;
}
// The pictures `doc` names by a relative path that stays inside its own
// directory -- \image blocks, the figures a code block produced, picture
// cells -- as written, each once, in document order. URLs, absolute paths
// and paths that climb out (`../x.png`) are left out: they are not copied,
// and the HTML export names them from where it is written instead.
inline std::vector<std::string> DocumentPictures(const Document &doc) {
    shim_detail::CDoc d(doc);
    StrList out = STRLIST_INIT;
    mepml_document_pictures(&d.d, &out);
    return shim_detail::TakeStrs(out);
}
// Copies each of those from base_dir (the document's directory) into
// out_dir at the same relative path, making directories as needed, so an
// export written into out_dir finds them. Nothing is done when the two
// are the same directory; a picture that does not exist is skipped (the
// export still names it); an existing copy is overwritten only when the
// source is newer. False, with `*error`, when a copy fails.
inline bool CopyPictures(const Document &doc, const std::string &base_dir, const std::string &out_dir, std::string *error) {
    shim_detail::CDoc d(doc);
    Str err = STR_INIT;
    const bool ok = mepml_copy_pictures(&d.d, mepc::sv(base_dir), mepc::sv(out_dir), &err);
    if (!ok && error) *error = mepc::to_std(err);
    str_free(&err);
    return ok;
}
// The Post command's environment for an export of `source` that wrote
// `outs`: MEP_SOURCE, MEP_BUILD, MEP_OUT (see above). Absolute paths.
inline std::vector<std::pair<std::string, std::string>> PostEnvironment(const Document &doc, const std::string &source,
                                                                        const std::vector<std::string> &outs) {
    shim_detail::CDoc d(doc, shim_detail::kHeader);
    export_shim::Strs o(outs);
    MepmlAttrs env = {nullptr, 0, 0};
    mepml_post_environment(&d.d, mepc::sv(source), &o.l, &env);
    std::vector<std::pair<std::string, std::string>> out;
    for (size_t i = 0; i < env.len; i++) out.push_back({mepc::to_std(env.items[i].name), mepc::to_std(env.items[i].value)});
    mepml_attrs_free(&env);
    return out;
}
// The Post command as a Bourne-shell script with that environment
// exported in front, for `sh -c`; "" when the document has no Post.
inline std::string PostShellScript(const Document &doc, const std::string &source, const std::vector<std::string> &outs) {
    shim_detail::CDoc d(doc, shim_detail::kHeader);
    export_shim::Strs o(outs);
    Str out = STR_INIT;
    mepml_post_shell_script(&d.d, mepc::sv(source), &o.l, &out);
    return shim_detail::Take(out);
}
// Runs the Post command (if any) in the document's directory, blocking;
// true when there is none or it exited 0, else false with `*error`.
inline bool RunPostCommand(const Document &doc, const std::string &source, const std::vector<std::string> &outs, std::string *error) {
    shim_detail::CDoc d(doc, shim_detail::kHeader);
    export_shim::Strs o(outs);
    Str err = STR_INIT;
    const bool ok = mepml_run_post_command(&d.d, mepc::sv(source), &o.l, &err);
    if (!ok && error) *error = mepc::to_std(err);
    str_free(&err);
    return ok;
}

// --- Import -------------------------------------------------------------
inline std::string FromMarkdown(const std::string &md) { return import_shim::Text(mepml_from_markdown, md); }
inline std::string FromOrg(const std::string &org) { return import_shim::Text(mepml_from_org, org); }
inline std::string FromHtml(const std::string &html) { return import_shim::Text(mepml_from_html, html); }
inline std::string FromRtf(const std::string &rtf) {
    Str out = STR_INIT;
    mepml_rtf_import(mepc::sv(rtf), {}, {}, &out);
    return mepc::take_std(out);
}
// DOCX/ODT bytes through mep's office document model -- ImportFile's
// fallback when its own readers cannot make sense of a package. Embedded
// images are written into `media_dir` (created on demand) and referenced as
// `media_rel`/imageN.ext from the result.
inline bool FromOffice(const std::string &bytes, bool odt, const std::string &media_dir, const std::string &media_rel,
                       std::string *mepml, std::string *error) {
    Str out = STR_INIT, err = error ? str_from(mepc::sv(*error)) : Str{nullptr, 0, 0};
    const bool ok = mepml_from_office(mepc::sv(bytes), odt, mepc::sv(media_dir), mepc::sv(media_rel), &out, error ? &err : nullptr);
    if (ok && mepml) *mepml = mepc::to_std(out);
    if (error) *error = mepc::to_std(err);
    str_free(&out);
    str_free(&err);
    return ok;
}
// Any importable file, by extension. Images from DOCX/ODT/RTF go to a
// "<stem>_media" directory beside `out_path` (the .mepml being written).
inline bool ImportFile(const std::string &in_path, const std::string &out_path, std::string *mepml, std::string *error) {
    Str m = str_from(mepc::sv(*mepml)), err = error ? str_from(mepc::sv(*error)) : Str{nullptr, 0, 0};
    const bool ok = mepml_import_file(in_path.c_str(), mepc::sv(out_path), &m, error ? &err : nullptr);
    *mepml = mepc::to_std(m);
    if (error) *error = mepc::to_std(err);
    str_free(&m);
    str_free(&err);
    return ok;
}

// --- Shared by the importers (exposed for tests) -------------------------
// `text` as mepml prose: characters that would start markup are escaped
// where they would, and only there.
inline std::string EscapeInline(const std::string &text) { return import_shim::Text(mepml_import_escape_inline, text); }
// One line of prose that must not be read as a block: a leading `>`, `//`,
// `- `, `|`, `@`, ``` ... is escaped too.
inline std::string EscapeLineStart(const std::string &line) { return import_shim::Text(mepml_import_escape_line_start, line); }
// Org's own block names (src, example, quote, verse, center, comment,
// export, abstract): `#+begin_example` is Org's literal example block, never
// mep's example box. A box whose kind is one of these is written
// `#+begin_box_<kind>` by the Org export and read back from it.
inline bool IsOrgBlockName(const std::string &name) { return mepml_is_org_block_name(mepc::sv(name)); }

}  // namespace mepml

#endif  // MEP_MEPML_CONVERT_H
