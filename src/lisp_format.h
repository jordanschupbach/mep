#ifndef MEP_LISP_FORMAT_H
#define MEP_LISP_FORMAT_H

// mep's own Common Lisp formatter: the builtin behind `gf` in a .lisp/
// .lsp/.cl/.asd buffer (mep.format_lisp) and behind mep-lisp-lsp's
// textDocument/formatting. No Emacs, no Lisp image.
//
// There is no cljfmt for Common Lisp; the layout every Lisp programmer's
// tools agree on is Emacs's -- `lisp-mode' with `lisp-indent-function'
// set to `common-lisp-indent-function' (what SLIME and Sly set up) and
// `indent-tabs-mode' off -- so that is the reference, measured against
// Emacs's own indent-region on a corpus (tools/cl_indent_oracle.el):
//
//   - indentation recomputed the way Emacs's `calculate-lisp-indent' and
//     cl-indent.el's `common-lisp-indent-function' compute it, rule for
//     rule: the indentation specs of `defun', `let', `flet', `case',
//     `destructuring-bind', `handler-case', `loop', `tagbody', `do'...,
//     a `def...' head treated like `defun' and a `with-...'/`do-...'
//     head like a body form, package prefixes ignored (`sb-c:defknown'),
//     a call's arguments under the first one, a quoted list's elements
//     under its first, a keyword under the keyword above it -- and the
//     same column caching indent-region does, so a run of lines at one
//     depth lines up with the first of them;
//   - no whitespace just inside parens -- `( foo )' is `(foo)' -- and a
//     close paren alone on its line joins the line before it, unless that
//     line ends in a `;' comment or the parens carry a comment of their
//     own (`  ) ; end of #+sbcl progn' stays);
//   - no trailing whitespace; at most two blank lines in a row; no blank
//     lines at the end of the file, and a final newline;
//   - indentation is spaces: a line kept where it is has its tabs turned
//     into the same columns of spaces.
//
// Never touched: the text of a string, a `|...|' symbol, a `;' comment
// or a `#|...|#' comment, a character literal such as `#\(' or `#\Space',
// and a `#+feature' expression. It never breaks or joins lines otherwise,
// and does not wrap, so it has no width.
//
// Deliberately unlike Emacs's indent-region:
//   - a line that starts inside a `#|...|#' comment keeps its
//     indentation, and so does the line a multi-line `#|' comment starts
//     on (Emacs re-indents a block comment's lines as if they were code);
//   - a line holding only a single-`;' comment keeps its column (Emacs
//     sends it to `comment-column', 40);
//   - a `defmethod's qualifiers are counted in the top-level form that
//     holds it; Emacs finds that form with `beginning-of-defun' from
//     below the line being indented, so in a file not yet indented it
//     can land on a body line still in column 0, then stops with a scan
//     error or indents the body as if it were the lambda list (and
//     differently the second time round);
//   - where Emacs's keyword alignment walks back into the paren
//     (`(@ x (y)' then a line starting `:z') it stops with a scan error
//     and indents nothing more; here that line gets the ordinary column;
//   - the whitespace rules above, which Emacs leaves to the author.
//
// It never returns text it has not checked: the result is read again and
// its tokens compared with the input's; a file that does not read (an
// unclosed paren or string), or a result that differs anywhere but in
// whitespace, is left alone.

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LispFormatRule {
    StrView name, spec;
} LispFormatRule;

typedef struct LispFormatResult {
    bool ok;
    Str text, error;
    int error_line;  // One-based, or zero if the error has no line.
} LispFormatResult;

/** @brief Formats source. On failure, text is a copy of the input. */
LispFormatResult lisp_format(StrView input, const LispFormatRule *rules, size_t rule_count);
void lisp_format_free(LispFormatResult *result);

/** @brief Reindents a buffer and returns owned text. */
Str lisp_format_reindent(StrView text, const LispFormatRule *rules, size_t rule_count);
/** @brief Returns the column for a zero-based line, or -1 inside a string or block comment. */
int lisp_format_indent_line(StrView text, int line, const LispFormatRule *rules, size_t rule_count);

#ifdef __cplusplus
}

// --- C++ shim
#include <map>

#include "base/cxx_shim.h"

namespace lispfmt {

struct Options {
    // Indentation specs to add or replace, keyed by lower-case operator
    // name without a package prefix: an integer ("1": that many
    // distinguished arguments, then a body), a cl-indent list
    // ("(4 &lambda &body)", "((&whole 4 &rest (&whole 1 1 2)) &body)"),
    // "defun", one of cl-indent's functions ("lisp-indent-tagbody",
    // "lisp-indent-do", "lisp-indent-defmethod"), or the name of another
    // operator to indent like ("let", "case"). An empty string removes an
    // operator's spec.
    std::map<std::string, std::string> indent;
};

struct Result {
    bool ok = false;
    std::string text;
    std::string error;
    int error_line = 0;  // 1-based; 0 when not tied to a line
};

namespace detail {
inline std::vector<LispFormatRule> rules(const Options &options) {
    std::vector<LispFormatRule> out;
    out.reserve(options.indent.size());
    for (const auto &[name, spec] : options.indent) out.push_back({mepc::sv(name), mepc::sv(spec)});
    return out;
}
}  // namespace detail

inline Result Format(std::string_view src, const Options &options = {}) {
    const auto rules = detail::rules(options);
    struct OwnedResult {
        LispFormatResult value;
        ~OwnedResult() { lisp_format_free(&value); }
    } result{lisp_format(mepc::sv(src), rules.data(), rules.size())};
    return {result.value.ok, mepc::to_std(result.value.text), mepc::to_std(result.value.error), result.value.error_line};
}

inline std::string Reindent(std::string_view text, const Options &options = {}) {
    const auto rules = detail::rules(options);
    mepc::OwnedStr result;
    *result.get() = lisp_format_reindent(mepc::sv(text), rules.data(), rules.size());
    return result.str();
}

inline int IndentLine(std::string_view text, int line, const Options &options = {}) {
    const auto rules = detail::rules(options);
    return lisp_format_indent_line(mepc::sv(text), line, rules.data(), rules.size());
}

}  // namespace lispfmt
#endif

#endif
