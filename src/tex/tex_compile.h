#ifndef MEP_TEX_COMPILE_H
#define MEP_TEX_COMPILE_H

// `mep-tex compile`: a document typeset to PDF by mep's own engine, the
// way `pdflatex` (or latexmk) does it for TeX Live -- the format built
// once and cached, the passes repeated until cross-references settle.
//
// The TeX files (LaTeX, packages, fonts) come from TeX trees: the ones
// given, else mep's own bundle (tex/tex_bundle.h) and/or an installed TeX
// Live's ($MEP_TEX_TREES, kpsewhich, or the usual places), as `packages`
// says. Formats are kept under $XDG_CACHE_HOME/mep/tex/formats
// (~/.cache/...), one directory per engine build, format and set of
// trees, so a new mep-tex or an updated TeX Live gets a fresh one.

#include <stdbool.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TexCompileOptions {
    Str tex;                  // the document
    Str outdir;               // where the PDF, log and aux files go ("" = the document's directory)
    Str format;               // pdflatex, pdftex, or "" (from the document: %&name, \documentclass)
    StrList trees;            // TeX trees (empty = from `packages`)
    Str packages;             // bundle, bundle+system, system ("" = $MEP_TEX_PACKAGES, else bundle)
    StrList dirs;             // more directories searched for the document's own files (after its own)
    Str cache_dir;            // "" = $XDG_CACHE_HOME/mep/tex
    int max_passes;           // runs, at most, while labels and the like change (4 by default)
    bool rebuild_format;      // build the format even if a cached one exists
    bool verbose;             // say on stderr what is being done
} TexCompileOptions;

/** @brief The defaults: everything empty, max_passes 4. */
void tex_compile_options_init(TexCompileOptions *o);
void tex_compile_options_free(TexCompileOptions *o);

/** @brief TeX trees to read from when none are given: $MEP_TEX_TREES, else TeX Live's (appended to `trees`). */
void tex_discover_trees(StrList *trees);

/**
 * @brief The TeX trees for a package source: `bundle` (mep's own tree, or
 * the system's when no bundle is installed), `bundle+system` (the system's
 * trees, then the bundle), or `system`. Appended to `trees`; false (and
 * none added) with `*err` set if there are none.
 */
bool tex_trees_for(StrView packages, StrView cache_dir, bool verbose, StrList *trees, Str *err);

/** @brief The default cache directory: $XDG_CACHE_HOME/mep/tex, else ~/.cache/mep/tex. */
Str tex_default_cache_dir(void);

/** @brief The format a document wants: `%&name` on its first line, else pdflatex for LaTeX, else pdftex. */
Str tex_format_for_document(StrView text);

/**
 * @brief Builds (or finds in the cache) `format`'s .fmt for `trees` and
 * returns the directory holding it; "" with `*err` set if it cannot.
 */
Str tex_ensure_format(StrView format, const StrList *trees, StrView cache_dir, bool rebuild, bool verbose, Str *err);

/**
 * @brief Typesets opt->tex. The engine's terminal output goes to stdout (an
 * error shows there as TeX's `! ...` line). Returns 0 when the PDF was
 * written without errors, 1 otherwise (with `*err` set when the failure
 * was before TeX ran).
 */
int tex_compile_document(const TexCompileOptions *opt, Str *err);

#ifdef __cplusplus
}
#endif

#endif
