// mep's OCaml language server: the vocabulary. Keywords, and a compiled-in
// subset of the standard library's interfaces (as .mli text with odoc comments,
// read by the same indexer as installed files) for when OCaml itself is not
// installed. When it is, the installed stdlib .mli files are used instead
// (`ocamlfind ocamlc -where` / `ocamlc -where`, see ocaml_lsp_index.cpp).

#include <algorithm>

#include "ocaml_lsp_internal.h"
#include "embed/lsp/ocaml/array.mli.h"
#include "embed/lsp/ocaml/hashtbl.mli.h"
#include "embed/lsp/ocaml/list.mli.h"
#include "embed/lsp/ocaml/option.mli.h"
#include "embed/lsp/ocaml/printf.mli.h"
#include "embed/lsp/ocaml/stdlib.mli.h"
#include "embed/lsp/ocaml/string.mli.h"

namespace mllsp {

const std::vector<std::string> &Keywords() {
    static const std::vector<std::string> k = {
        "and",     "as",       "assert", "begin",   "class",   "constraint", "do",      "done",   "downto",
        "else",    "end",      "exception", "external", "false", "for",      "fun",     "function", "functor",
        "if",      "in",       "include", "inherit", "initializer", "lazy",  "let",     "match",  "method",
        "module",  "mutable",  "new",    "nonrec",  "object",  "of",         "open",    "private", "rec",
        "sig",     "struct",   "then",   "to",      "true",    "try",        "type",    "val",    "virtual",
        "when",    "while",    "with",   "lor",     "lxor",    "mod",        "land",    "lsl",    "lsr",
        "asr",     "or",
    };
    return k;
}

bool IsKeyword(std::string_view w) {
    const auto &k = Keywords();
    return std::find(k.begin(), k.end(), w) != k.end();
}

namespace {

const char *const kStdlib = kEmbed_lsp_ocaml_stdlib_mli;

const char *const kList = kEmbed_lsp_ocaml_list_mli;

const char *const kString = kEmbed_lsp_ocaml_string_mli;

const char *const kArray = kEmbed_lsp_ocaml_array_mli;

const char *const kPrintf = kEmbed_lsp_ocaml_printf_mli;

const char *const kOption = kEmbed_lsp_ocaml_option_mli;

const char *const kHashtbl = kEmbed_lsp_ocaml_hashtbl_mli;

}  // namespace

const std::vector<std::pair<std::string, std::string>> &FallbackModules() {
    static const std::vector<std::pair<std::string, std::string>> m = {
        {"Stdlib", kStdlib}, {"List", kList},     {"String", kString},   {"Array", kArray},
        {"Printf", kPrintf}, {"Option", kOption}, {"Hashtbl", kHashtbl},
    };
    return m;
}

}  // namespace mllsp
