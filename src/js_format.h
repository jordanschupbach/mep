#ifndef MEP_JS_FORMAT_H
#define MEP_JS_FORMAT_H

// mep's JavaScript formatter: a C port of Prettier 3.6.2 (MIT, James Long
// and contributors) over mep's own acorn port (js_parse.h). Same comment
// attachment, same estree printer, same Wadler-style doc printer, so the
// output is meant to be byte-identical to `prettier --parser acorn` (and
// `prettier --stdin-filepath x.js`, which uses babel and almost always
// agrees) -- `just format-compare javascript` measures it over a corpus.
//
// TypeScript (JsFormatOptions.typescript, with jsx for .tsx): js_parse's
// TypeScript dialect gives typescript-estree's trees, and the printer has
// Prettier's TypeScript printers (print/typescript.js, type-annotation.js,
// interface, enum, mapped types, casts, decorators), so the output matches
// `prettier --parser typescript` -- `just format-compare typescript` / `tsx`.
//
// What is not ported: embedded languages in template literals (CSS in
// styled-components, GraphQL, HTML, Markdown are left as written, where
// Prettier would reformat them) and Flow syntax.
//
// Safety: after printing, the output is parsed again and its AST compared
// with the input's (ignoring positions and what Prettier legitimately
// changes: parentheses, quotes, number spelling, JSX whitespace), and every
// comment must survive; on any mismatch the input is returned with
// ok=false. Nesting deeper than JsFormatOptions.max_depth and inputs that
// exhaust the work budget are refused the same way, never crashed on.

#include <stdbool.h>

#include "base/defaults.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// Prettier's defaults (js_format_options_init; `jsfmt::Options o;` in C++).
typedef struct JsFormatOptions {
    int width MEP_DEFAULT(80);                  // printWidth
    int indent MEP_DEFAULT(2);                  // tabWidth
    bool use_tabs MEP_DEFAULT(false);           // useTabs
    bool semi MEP_DEFAULT(true);                // semi
    bool single_quote MEP_DEFAULT(false);       // singleQuote
    bool jsx_single_quote MEP_DEFAULT(false);
    bool bracket_spacing MEP_DEFAULT(true);
    bool bracket_same_line MEP_DEFAULT(false);
    bool arrow_parens_always MEP_DEFAULT(true);  // arrowParens "always" ("avoid" otherwise)
    bool trailing_comma_all MEP_DEFAULT(true);   // trailingComma "all" ("es5" otherwise)
    bool jsx MEP_DEFAULT(true);                  // parse JSX (with typescript: a .tsx file)
    bool typescript MEP_DEFAULT(false);          // the TypeScript dialect (prettier --parser typescript)
    bool dts MEP_DEFAULT(false);                 // with typescript: a declaration file (.d.ts)
    bool verify MEP_DEFAULT(true);               // re-parse and compare (refuse on mismatch)
    int max_depth MEP_DEFAULT(500);              // AST nesting refused beyond this
} JsFormatOptions;

void js_format_options_init(JsFormatOptions *o);

typedef struct JsFormatResult {
    bool ok;
    Str text;        // the formatted text, or the input unchanged when !ok
    Str error;
    int error_line;  // 1-based; 0 when not tied to a line
} JsFormatResult;

void js_format_result_free(JsFormatResult *r);

/** @brief Sets typescript/jsx/dts from a file name: .ts .mts .cts (.d.ts: dts) are TypeScript, .tsx is
 *  TypeScript + JSX, anything else (.js .jsx .mjs .cjs) is JavaScript + JSX. */
void js_format_set_dialect_for_path(JsFormatOptions *opts, StrView path);

/** @brief Formats JavaScript/JSX (or, with typescript, TypeScript/TSX) source the way Prettier 3.6.2 does; on
 *  failure `ok` is false and `text` is the input. `out` is initialised here; free it with js_format_result_free.
 *  `opts` NULL: the defaults. */
void js_format(JsFormatResult *out, StrView src, const JsFormatOptions *opts);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string>
#include <string_view>

#include "base/cxx_shim.h"

namespace jsfmt {

using Options = ::JsFormatOptions;

struct Result {
    bool ok = false;
    std::string text;  // the formatted text, or the input unchanged when !ok
    std::string error;
    int error_line = 0;  // 1-based; 0 when not tied to a line
};

inline void SetDialectForPath(Options &opts, std::string_view path) {
    js_format_set_dialect_for_path(&opts, mepc::sv(path));
}

inline Result Format(std::string_view src, const Options &opts = {}) {
    JsFormatResult c;
    js_format(&c, mepc::sv(src), &opts);
    Result r;
    r.ok = c.ok;
    r.text = mepc::to_std(c.text);
    r.error = mepc::to_std(c.error);
    r.error_line = c.error_line;
    js_format_result_free(&c);
    return r;
}

}  // namespace jsfmt
#endif

#endif  // MEP_JS_FORMAT_H
