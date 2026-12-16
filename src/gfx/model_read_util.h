#ifndef MEP_GFX_MODEL_READ_UTIL_H
#define MEP_GFX_MODEL_READ_UTIL_H

// Shared by the model loaders under gfx/backend_native_model_*.cpp, which
// each used to carry their own identical copy of these -- harmless until
// BUILD_PERFORMANCE_PLAN.md Round 2 Phase C's unity build merges several
// .cpp files into one translation unit, where duplicate same-named
// anonymous-namespace helpers collide (`-Werror=unused-function`/
// redefinition on whichever copy loses name lookup). One definition
// here avoids that. (It was briefly a C++20 module;
// C_MIGRATION_PLAN.md Stage 0 made it a header again.)

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"

// Little-endian scalars out of `buf` at byte `offset` (unaligned reads).
uint32_t model_read_u32(const void *buf, size_t offset);
uint16_t model_read_u16(const void *buf, size_t offset);
float model_read_f32(const void *buf, size_t offset);

// Length of the directory portion of `path` (up to and including the
// last '/' or '\\'); 0 if `path` has no slash.
size_t model_dir_len(const char *path, size_t len);

// Replaces `*out` with the whole of `path`, read the way the C++ loaders'
// std::ifstream + istreambuf_iterator did: false only if the file can't be
// opened; a read error (e.g. `path` is a directory) just ends the data.
bool model_read_file(const char *path, Str *out);

#endif  // MEP_GFX_MODEL_READ_UTIL_H
