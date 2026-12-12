#ifndef MEP_BASE64_H
#define MEP_BASE64_H

// Standard base64 encoding.
//
// Header-only and in its own file because two unrelated subsystems need
// it and neither should have to link the other: model3d_doc.cpp writes
// glTF `data:` URIs with it, and the PDF pane hands a rendered page to a
// model as an image. It used to be a file-local copy in model3d_doc.cpp;
// putting it beside Base64Decode in image_doc.h instead would have made
// every glTF consumer link the image decoder for 25 lines of arithmetic.
//
// The inverse, Base64Decode, stays in image_doc.h where its own caller
// (the wasm read-binary bridge) already lives.

#include <stddef.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Appends the standard (padded, `+/`) base64 encoding of `len` bytes at `data` to `out`. */
void base64_encode(Str *out, const unsigned char *data, size_t len);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string>

#include "base/cxx_shim.h"

namespace base64 {
inline std::string Encode(const unsigned char *data, size_t len) {
    Str s = STR_INIT;
    base64_encode(&s, data, len);
    return mepc::take_std(s);
}
}  // namespace base64
#endif

#endif  // MEP_BASE64_H
