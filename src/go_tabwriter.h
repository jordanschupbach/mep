#ifndef MEP_GO_TABWRITER_H
#define MEP_GO_TABWRITER_H

// Port of Go's text/tabwriter (Go 1.26), used by go/printer.
// Copyright 2009 The Go Authors. All rights reserved.
// BSD-style license; the full notice is in go_parse.c.

#include "base/str.h"

enum {
    GO_TAB_FILTER_HTML = 1u << 0,
    GO_TAB_STRIP_ESCAPE = 1u << 1,
    GO_TAB_ALIGN_RIGHT = 1u << 2,
    GO_TAB_DISCARD_EMPTY_COLUMNS = 1u << 3,
    GO_TAB_INDENT = 1u << 4,
    GO_TAB_DEBUG = 1u << 5,
};

#define GO_TAB_ESCAPE '\xff'

typedef struct GoTabWriter GoTabWriter;

/** @brief Creates a writer that appends to the borrowed output string. */
GoTabWriter *go_tab_create(Str *out, int minwidth, int tabwidth, int padding, char padchar, unsigned flags);
/** @brief Frees the writer and any pending input. */
void go_tab_destroy(GoTabWriter *writer);
void go_tab_write(GoTabWriter *writer, StrView text);
/** @brief Emits pending text and resets the writer for reuse. */
void go_tab_flush(GoTabWriter *writer);

#endif  // MEP_GO_TABWRITER_H
