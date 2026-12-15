// mep's OCaml language server: the vocabulary. Keywords, and a compiled-in
// subset of the standard library's interfaces (as .mli text with odoc comments,
// read by the same indexer as installed files) for when OCaml itself is not
// installed. When it is, the installed stdlib .mli files are used instead
// (`ocamlfind ocamlc -where` / `ocamlc -where`, see ocaml_lsp_loadpath.c).

#include "ocaml_lsp_vocab.h"
#include "embed/lsp/ocaml/array.mli.h"
#include "embed/lsp/ocaml/hashtbl.mli.h"
#include "embed/lsp/ocaml/list.mli.h"
#include "embed/lsp/ocaml/option.mli.h"
#include "embed/lsp/ocaml/printf.mli.h"
#include "embed/lsp/ocaml/stdlib.mli.h"
#include "embed/lsp/ocaml/string.mli.h"

static const char *const keywords[] = {
    "and",     "as",       "assert", "begin",   "class",   "constraint", "do",      "done",   "downto",
    "else",    "end",      "exception", "external", "false", "for",      "fun",     "function", "functor",
    "if",      "in",       "include", "inherit", "initializer", "lazy",  "let",     "match",  "method",
    "module",  "mutable",  "new",    "nonrec",  "object",  "of",         "open",    "private", "rec",
    "sig",     "struct",   "then",   "to",      "true",    "try",        "type",    "val",    "virtual",
    "when",    "while",    "with",   "lor",     "lxor",    "mod",        "land",    "lsl",    "lsr",
    "asr",     "or",
};

const char *const *ocaml_lsp_keywords(size_t *count) {
    *count = sizeof keywords / sizeof *keywords;
    return keywords;
}

bool ocaml_lsp_is_keyword(StrView word) {
    for (size_t i = 0; i < sizeof keywords / sizeof *keywords; ++i) {
        if (sv_eq_cstr(word, keywords[i])) return true;
    }
    return false;
}

const char *ocaml_lsp_fallback_module(StrView name) {
    static const struct {
        const char *name, *source;
    } modules[] = {
        {"Stdlib", kEmbed_lsp_ocaml_stdlib_mli},
        {"List", kEmbed_lsp_ocaml_list_mli},
        {"String", kEmbed_lsp_ocaml_string_mli},
        {"Array", kEmbed_lsp_ocaml_array_mli},
        {"Printf", kEmbed_lsp_ocaml_printf_mli},
        {"Option", kEmbed_lsp_ocaml_option_mli},
        {"Hashtbl", kEmbed_lsp_ocaml_hashtbl_mli},
    };
    for (size_t i = 0; i < sizeof modules / sizeof *modules; ++i) {
        if (sv_eq_cstr(name, modules[i].name)) return modules[i].source;
    }
    return NULL;
}
