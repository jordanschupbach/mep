#ifndef MEP_DOC_EXPORT_H
#define MEP_DOC_EXPORT_H

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// HTML as a different document format. Each function parses `html` with
// html_doc.h's html_parse (a bare fragment or a full <html>/<body>-wrapped
// document, either tolerated the same way that parser always is) and
// walks the resulting DOM: HTML is the shared intermediate representation
// the org and mepml exporters already produce, so the LaTeX and ODT
// backends build on that one DOM walk. Deliberately raylib-free: pure
// CPU-side generation, no GL context needed.

#ifdef __cplusplus
extern "C" {
#endif

// `html`'s DOM as a complete LaTeX document (\documentclass through
// \end{document}). `title`/`author` may both be empty (\maketitle only
// when title is not). `base_dir` resolves a local <img src="relative">;
// an image that cannot be read is dropped with a comment in its place. A
// <math> node's raw LaTeX source is re-wrapped in $..$/\[..\]. Always
// succeeds; the caller owns the result.
//
// The PDF made from it is a tagged one (see LatexTagger in the .c): its
// structure, the text that stands for its figures and formulas (an <img>'s
// alt, a formula's aria-label), its tables' header cells, its title and its
// language -- `lang` (a BCP 47 tag, "en-GB"), or the page's own <html lang>
// -- are there for a screen reader.
Str doc_export_html_to_latex(StrView html, StrView title, StrView author, StrView base_dir, StrView lang);

// A Beamer deck (16:9) from HTML fragments, one frame each: a title frame
// from `title`/`subtitle`/`author`/`date` (when any is set), then a frame per
// entry, titled by its title_html (may be empty). Frames are [fragile], so
// code can go on them; inside, headings are bold lines, pictures are sized
// to fit the frame, tables are tabulars and callouts are blocks.
typedef struct DocBeamerFrame {
    StrView title_html;
    StrView body_html;
} DocBeamerFrame;
Str doc_export_html_slides_to_beamer(const DocBeamerFrame *frames, size_t frame_count, StrView title, StrView subtitle,
                                     StrView author, StrView date, StrView base_dir, StrView lang);

// The same DOM walk, written as a real .odt package (mimetype, manifest,
// meta.xml, styles.xml, content.xml and one Pictures/imgN.<ext> per local
// image) at `out_path`. Every style content.xml references is defined
// inline as an automatic style. A <math> node is shown as its raw LaTeX in
// monospace text. False with *error (initialized by the caller) only when
// the file cannot be written; an unreadable image becomes a placeholder.
bool doc_export_html_to_odt(StrView html, const char *out_path, StrView title, StrView author, StrView base_dir,
                            Str *error);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string>
#include <vector>

#include "base/cxx_shim.h"

inline std::string ExportHtmlToLatex(const std::string &html, const std::string &title, const std::string &author,
                                     const std::string &base_dir, const std::string &lang = "") {
    Str s = doc_export_html_to_latex(mepc::sv(html), mepc::sv(title), mepc::sv(author), mepc::sv(base_dir), mepc::sv(lang));
    return mepc::take_std(s);
}

struct BeamerFrame {
    std::string title_html;
    std::string body_html;
};

inline std::string ExportHtmlSlidesToBeamer(const std::vector<BeamerFrame> &frames, const std::string &title,
                                            const std::string &subtitle, const std::string &author, const std::string &date,
                                            const std::string &base_dir, const std::string &lang = "") {
    std::vector<DocBeamerFrame> c;
    c.reserve(frames.size());
    for (const BeamerFrame &f : frames) c.push_back(DocBeamerFrame{mepc::sv(f.title_html), mepc::sv(f.body_html)});
    Str s = doc_export_html_slides_to_beamer(c.data(), c.size(), mepc::sv(title), mepc::sv(subtitle), mepc::sv(author),
                                             mepc::sv(date), mepc::sv(base_dir), mepc::sv(lang));
    return mepc::take_std(s);
}

inline bool ExportHtmlToOdt(const std::string &html, const std::string &out_path, const std::string &title,
                            const std::string &author, const std::string &base_dir, std::string &error) {
    Str err = STR_INIT;
    const bool ok = doc_export_html_to_odt(mepc::sv(html), out_path.c_str(), mepc::sv(title), mepc::sv(author),
                                           mepc::sv(base_dir), &err);
    if (!ok) error = mepc::take_std(err);
    else str_free(&err);
    return ok;
}
#endif

#endif
