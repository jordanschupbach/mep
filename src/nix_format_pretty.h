#ifndef MEP_NIX_FORMAT_PRETTY_H
#define MEP_NIX_FORMAT_PRETTY_H

#include "nix_format_layout.h"
#include "nix_format_syntax.h"

#ifdef __cplusplus
extern "C" {
#endif

// The document is stored in arena and may borrow text from whole's tree.
NixLayoutDoc nixfmt_pretty_file(Arena *arena, const NixFmtWhole *whole);

#ifdef __cplusplus
}
#endif
#endif
