#ifndef MEP_GO_DOC_COMMENT_H
#define MEP_GO_DOC_COMMENT_H

// Default Go doc-comment parsing and printing, as used by gofmt.
// Copyright 2022 The Go Authors. All rights reserved. BSD-style license;
// the full notice is in go_parse.c.

#include "go_token.h"

/** @brief Replaces out with the reformatted comment text. */
void go_doc_reformat(StrView text, Str *out);

#endif  // MEP_GO_DOC_COMMENT_H
