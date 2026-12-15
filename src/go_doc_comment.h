#ifndef MEP_GO_DOC_COMMENT_H
#define MEP_GO_DOC_COMMENT_H

// Default Go doc-comment parsing and printing, as used by gofmt.
// Copyright 2022 The Go Authors. All rights reserved. BSD-style license;
// the full notice is in go_parse.c.

#include "go_token.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Replaces out with the reformatted comment text. */
void go_doc_reformat(StrView text, Str *out);

#ifdef __cplusplus
}

// --- C++ shim
#include <string>
#include <string_view>

#include "base/cxx_shim.h"

namespace godoc {

inline std::string ReformatComment(std::string_view text) {
    mepc::OwnedStr out;
    go_doc_reformat(mepc::sv(text), out.get());
    return out.str();
}

inline std::string_view TrimSpace(std::string_view text) {
    if (text.empty()) return text;
    const StrView trimmed = go_unicode_trim_space(mepc::sv(text));
    return {trimmed.ptr, trimmed.len};
}

}  // namespace godoc
#endif

#endif
