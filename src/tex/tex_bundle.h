#ifndef MEP_TEX_BUNDLE_H
#define MEP_TEX_BUNDLE_H

// mep's own TeX tree: the part of TeX Live that LaTeX documents need
// (the LaTeX kernel, amsmath, graphics, xcolor, hyperref, geometry,
// beamer, tcolorbox/TikZ, standalone, Latin Modern and the CM/AMS fonts,
// English hyphenation), packed into one file by tools/tex_bundle.py and
// installed beside mep as share/mep/tex/tex-bundle.mtb. With it, mep-tex
// typesets without a TeX installation.
//
// The engine reads files by path, so the bundle is unpacked once into
// the cache (~/.cache/mep/tex/bundle-<hash>/, with an ls-R the resolver
// reads) and used as an ordinary TeX tree from then on.

#include <stdbool.h>
#include <stdint.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief The bundle file: $MEP_TEX_BUNDLE, else ../share/mep/tex/ beside
 * the running executable, else beside it (a build directory); "" if none.
 */
Str tex_find_bundle(void);

/**
 * @brief The bundle unpacked under `cache_dir` (unpacking it the first
 * time, saying so on stderr when `verbose`): the tree's root, or "" with
 * `*err` set.
 */
Str tex_unpack_bundle(StrView bundle, StrView cache_dir, bool verbose, Str *err);

/**
 * @brief The running executable's own path, or "" if the platform
 * cannot say (/proc/self/exe, _NSGetExecutablePath, GetModuleFileNameW).
 */
Str tex_self_exe_path(void);

/** @brief This process's id, for unique temporary names. */
long tex_process_id(void);

/**
 * @brief "path:size:time" for a file (or directory), something that changes
 * when it does -- or "path:?" if its time cannot be read. The numbers are
 * the ones std::filesystem gave (file_size, last_write_time's count), so
 * cache keys made from them stay the same.
 */
Str tex_file_stamp(StrView path);

/** @brief `path` made absolute against the working directory, as std::filesystem::absolute (not normalised). */
Str tex_absolute_path(StrView path);

/** @brief Lower-case hex of `n` bytes. */
Str tex_hex(const unsigned char *bytes, size_t n);

#ifdef __cplusplus
}
#endif

#endif
