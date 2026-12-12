#ifndef MEP_TEX_RESOLVER_H
#define MEP_TEX_RESOLVER_H

#include "base/map.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// Where the engine finds the files it opens by name: \input files, font
// metrics, formats. The role kpathsea plays for TeX Live, kept to what the
// engine needs: a list of directories searched in order (the document's
// own, then any the caller adds), then trees indexed once, the way a
// TeX tree's ls-R database is (plans/TEX_ENGINE_PLAN.md, phase 5 -- the
// embedded bundle and the system texmf tree are both trees here).

typedef enum TexResolverKind {
    TEX_RESOLVE_TEX = 1,    // \input, \openin: tried with `.tex` appended first, then as given
    TEX_RESOLVE_TFM = 2,    // font metrics (TeX has already appended `.tfm`)
    TEX_RESOLVE_FMT = 3,    // formats
    TEX_RESOLVE_OTHER = 4,  // images, font files, maps, encodings: as given, from fonts/ or tex/
} TexResolverKind;

typedef struct TexResolver TexResolver;

struct TexResolver {
    StrList dirs;
    // basename -> StrList of paths, in priority order, one table per kind
    StrMap tex, tfm, fmt, other;
};

/** @brief A resolver with no directories and no trees. */
void tex_resolver_init(TexResolver *r);
void tex_resolver_free(TexResolver *r);
/** @brief Adds a directory searched (not recursively) before any tree. */
void tex_resolver_add_dir(TexResolver *r, StrView dir);
/**
 * @brief Indexes a TeX tree (a texmf root). Its files are found by name
 * from the subtrees that hold each kind: tex/ (LaTeX, then generic,
 * then plain, then the rest), fonts/tfm/, web2c/ for formats.
 */
void tex_resolver_add_tree(TexResolver *r, StrView root);
/**
 * @brief The path of the file TeX means by `name` as a file of `kind`, or ""
 * (an empty Str; the caller frees the result either way). A name found in
 * "." is returned as "./name", as kpathsea returns it, so the log shows it
 * the way TeX Live's does.
 */
Str tex_resolver_find(const TexResolver *r, StrView name, int kind);

#ifdef __cplusplus
}
#endif

#endif
