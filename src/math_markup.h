#ifndef MEP_MATH_MARKUP_H
#define MEP_MATH_MARKUP_H

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// --- TeX maths as the office formats' own maths --------------------------------
//
// The document exporters' half of mep's maths: a TeX span (parsed by
// math_tex.h's tex_math_parse, the same tree the editor typesets) written as
// MathML (an OpenDocument formula object), as OMML (Word's and
// PowerPoint's equations), or -- where a format's text cannot hold an
// equation at all, as in an Impress text box -- as text runs: Unicode
// symbols, italic variables, and real superscripts and subscripts.
//
// Like the parser, these are pure functions of the source text. What the
// parser leaves out (a \sqrt's index, \newcommand) they cannot bring back.
// Every Str returned is the caller's to str_free.

#ifdef __cplusplus
extern "C" {
#endif

// A whole MathML document for `latex`: <math> in the MathML namespace, set
// in display style when `display`, with the TeX kept as an annotation.
Str tex_to_mathml(StrView latex, bool display);

// An <m:oMath> element for `latex` (the caller declares the `m:` prefix,
// and wraps display maths in <m:oMathPara>). `run_props` goes verbatim
// into every <m:r> after its <m:rPr> -- PowerPoint wants an <a:rPr> there,
// Word a <w:rPr> -- and may be empty.
Str tex_to_omml(StrView latex, StrView run_props);

// The expression's MathML without the <math> around it (one element), to
// set inside a larger formula.
Str tex_to_mathml_body(StrView latex, bool display);

// The expression in StarMath, LibreOffice Math's own language, set as
// inline (text-style) maths -- scripts beside a big operator, not over it
// -- or, with `display`, with a big operator's limits over and under it.
// LibreOffice lays a formula out from a StarMath annotation when there is
// one, and it is the only way to choose the face of a formula's text; it
// is also the only way to keep accents and braces, which LibreOffice's
// MathML import drops (\hat, \bar and \underbrace all come out bare).
Str tex_to_starmath(StrView latex, bool display);

// A whole <math> element for a LibreOffice formula object: the MathML,
// with the StarMath annotation LibreOffice actually lays it out from, and
// the TeX (what mep reads back).
Str tex_to_libreoffice_mathml(StrView latex, bool display);

// Whether the expression needs two dimensions -- a fraction, a root over
// more than one symbol, a sub- and a superscript on one base, a big
// operator's limits, a matrix, an accent -- rather than reading well as a
// line of text (tex_to_text_runs).
bool tex_needs_layout(StrView latex);

// One piece of the text-run spelling of an expression.
typedef struct TexTextRun {
    Str text;
    bool italic;
    bool bold;
    int script;  // +1 superscript, -1 subscript, 0 on the baseline
} TexTextRun;

typedef struct TexTextRunList {
    TexTextRun *items;
    size_t len, cap;
} TexTextRunList;

TexTextRunList tex_to_text_runs(StrView latex);
void tex_text_runs_free(TexTextRunList *runs);
// The runs' text run together: what a reader without styles would see.
Str tex_to_plain_text(StrView latex);

// A rough size for laying the expression out, in ems of its font size:
// its width, and its height (1 for one line of symbols; a fraction, a
// matrix or a big operator's limits add to it).
// `ascent_em`, when not NULL, is how much of the height is above the
// baseline text on the same line sits on. Any of the outputs may be NULL.
void tex_math_extent(StrView latex, bool display, double *width_em, double *height_em, double *ascent_em);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string>
#include <vector>

#include "base/cxx_shim.h"

inline std::string TexToMathMl(const std::string &latex, bool display) {
    Str s = tex_to_mathml(mepc::sv(latex), display);
    return mepc::take_std(s);
}

inline std::string TexToOmml(const std::string &latex, const std::string &run_props = std::string()) {
    Str s = tex_to_omml(mepc::sv(latex), mepc::sv(run_props));
    return mepc::take_std(s);
}

inline std::string TexToMathMlBody(const std::string &latex, bool display) {
    Str s = tex_to_mathml_body(mepc::sv(latex), display);
    return mepc::take_std(s);
}

inline std::string TexToStarMath(const std::string &latex, bool display = false) {
    Str s = tex_to_starmath(mepc::sv(latex), display);
    return mepc::take_std(s);
}

inline std::string TexToLibreOfficeMathMl(const std::string &latex, bool display) {
    Str s = tex_to_libreoffice_mathml(mepc::sv(latex), display);
    return mepc::take_std(s);
}

inline bool TexNeedsLayout(const std::string &latex) { return tex_needs_layout(mepc::sv(latex)); }

struct MathTextRun {
    std::string text;
    bool italic = false;
    bool bold = false;
    int script = 0;  // +1 superscript, -1 subscript, 0 on the baseline
};

inline std::vector<MathTextRun> TexToTextRuns(const std::string &latex) {
    TexTextRunList runs = tex_to_text_runs(mepc::sv(latex));
    std::vector<MathTextRun> out;
    out.reserve(runs.len);
    for (size_t k = 0; k < runs.len; k++) {
        MathTextRun r;
        r.text = mepc::to_std(runs.items[k].text);
        r.italic = runs.items[k].italic;
        r.bold = runs.items[k].bold;
        r.script = runs.items[k].script;
        out.push_back(std::move(r));
    }
    tex_text_runs_free(&runs);
    return out;
}

inline std::string TexToPlainText(const std::string &latex) {
    Str s = tex_to_plain_text(mepc::sv(latex));
    return mepc::take_std(s);
}

inline void TexMathExtent(const std::string &latex, bool display, double *width_em, double *height_em,
                          double *ascent_em = nullptr) {
    tex_math_extent(mepc::sv(latex), display, width_em, height_em, ascent_em);
}
#endif

#endif
