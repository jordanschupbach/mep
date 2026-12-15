#ifndef MEP_GO_TABWRITER_H
#define MEP_GO_TABWRITER_H

// Port of Go's text/tabwriter (Go 1.26), used by go/printer.
// Copyright 2009 The Go Authors. All rights reserved.
// BSD-style license; the full notice is in go_parse.c.

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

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

#ifdef __cplusplus
}

// --- C++ shim
#include <string>
#include <string_view>

namespace gotab {

enum : unsigned {
    FilterHTML = GO_TAB_FILTER_HTML,
    StripEscape = GO_TAB_STRIP_ESCAPE,
    AlignRight = GO_TAB_ALIGN_RIGHT,
    DiscardEmptyColumns = GO_TAB_DISCARD_EMPTY_COLUMNS,
    TabIndent = GO_TAB_INDENT,
    Debug = GO_TAB_DEBUG,
};

constexpr char Escape = GO_TAB_ESCAPE;

class Writer {
public:
    Writer(std::string *out, int minwidth, int tabwidth, int padding, char padchar, unsigned flags)
        : out_(out), writer_(go_tab_create(&buffer_, minwidth, tabwidth, padding, padchar, flags)) {}
    ~Writer() {
        go_tab_destroy(writer_);
        str_free(&buffer_);
    }
    Writer(const Writer &) = delete;
    Writer &operator=(const Writer &) = delete;

    void Write(std::string_view text) {
        go_tab_write(writer_, sv_make(text.data(), text.size()));
        AppendOutput();
    }
    void Flush() {
        go_tab_flush(writer_);
        AppendOutput();
    }

private:
    void AppendOutput() {
        if (!buffer_.len) return;
        out_->append(buffer_.ptr, buffer_.len);
        str_clear(&buffer_);
    }

    std::string *out_;
    Str buffer_{};
    GoTabWriter *writer_;
};

}  // namespace gotab
#endif
#endif
