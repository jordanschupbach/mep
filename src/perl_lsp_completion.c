#include "perl_lsp_completion.h"

#include <ctype.h>
#include <string.h>

#include "perl_lsp_docs.h"
#include "perl_lsp_pod.h"
#include "perl_lsp_target.h"
#include "tree_sitter/api.h"

static const PerlLspBuiltin builtins[] = {
    {"abs", "abs VALUE", "The absolute value."},
    {"bless", "bless REF, CLASSNAME", "Makes REF an object of CLASSNAME and returns it."},
    {"chomp", "chomp VARIABLE", "Removes a trailing newline (the input record separator)."},
    {"chop", "chop VARIABLE", "Removes the last character."},
    {"close", "close FILEHANDLE", "Closes a file, pipe or socket."},
    {"defined", "defined EXPR", "Whether EXPR has a value other than undef."},
    {"delete", "delete EXPR", "Removes a hash element (or array element) and returns it."},
    {"die", "die LIST", "Raises an exception with LIST (or an object) as its message."},
    {"each", "each HASH", "The next key/value pair of HASH."},
    {"eval", "eval BLOCK", "Runs BLOCK, catching exceptions into $@."},
    {"exists", "exists EXPR", "Whether a hash key (or array element) exists."},
    {"exit", "exit EXPR", "Ends the program with status EXPR."},
    {"exp", "exp EXPR", "e to the power of EXPR."},
    {"grep", "grep BLOCK LIST", "The elements of LIST for which BLOCK is true ($_ is each one)."},
    {"hex", "hex EXPR", "A hexadecimal string's value."},
    {"index", "index STR, SUBSTR, POSITION", "The position of SUBSTR in STR, or -1."},
    {"int", "int EXPR", "The integer part of EXPR."},
    {"join", "join EXPR, LIST", "The strings of LIST joined with EXPR between them."},
    {"keys", "keys HASH", "The keys of HASH (or the indices of an array)."},
    {"lc", "lc EXPR", "EXPR in lower case."},
    {"length", "length EXPR", "The number of characters of EXPR."},
    {"log", "log EXPR", "The natural logarithm of EXPR."},
    {"map", "map BLOCK LIST", "BLOCK's values for each element of LIST ($_ is each one)."},
    {"oct", "oct EXPR", "An octal (or 0x/0b) string's value."},
    {"open", "open FILEHANDLE, MODE, EXPR", "Opens a file (or a pipe); returns false and sets $! on failure."},
    {"ord", "ord EXPR", "The code point of EXPR's first character."},
    {"pop", "pop ARRAY", "Removes and returns the last element of ARRAY."},
    {"print", "print FILEHANDLE LIST", "Prints LIST (to STDOUT, or the filehandle)."},
    {"printf", "printf FILEHANDLE FORMAT, LIST", "Prints LIST formatted by FORMAT."},
    {"push", "push ARRAY, LIST", "Appends LIST to ARRAY; returns the new length."},
    {"ref", "ref EXPR", "The kind of reference EXPR is (HASH, ARRAY, CODE, ...) or its class; '' when not a reference."},
    {"require", "require EXPR", "Loads a module (or file) at run time, or demands a Perl version."},
    {"return", "return LIST", "Returns LIST from the sub (or eval/do block)."},
    {"reverse", "reverse LIST", "LIST in reverse order (a reversed string in scalar context)."},
    {"say", "say FILEHANDLE LIST", "Prints LIST followed by a newline (use feature 'say')."},
    {"scalar", "scalar EXPR", "Evaluates EXPR in scalar context (an array's length)."},
    {"shift", "shift ARRAY", "Removes and returns the first element of ARRAY (@_ in a sub)."},
    {"sort", "sort BLOCK LIST", "LIST sorted (by BLOCK comparing $a and $b, else as strings)."},
    {"splice", "splice ARRAY, OFFSET, LENGTH, LIST", "Removes (and replaces) elements of ARRAY."},
    {"split", "split /PATTERN/, EXPR, LIMIT", "The fields of EXPR separated by PATTERN."},
    {"sprintf", "sprintf FORMAT, LIST", "LIST formatted by FORMAT as a string."},
    {"sqrt", "sqrt EXPR", "The square root of EXPR."},
    {"substr", "substr EXPR, OFFSET, LENGTH, REPLACEMENT", "A substring of EXPR (assignable)."},
    {"system", "system LIST", "Runs a command and waits; returns its status ($? too)."},
    {"uc", "uc EXPR", "EXPR in upper case."},
    {"ucfirst", "ucfirst EXPR", "EXPR with its first character in upper case."},
    {"undef", "undef EXPR", "Undefines EXPR; the undefined value."},
    {"unshift", "unshift ARRAY, LIST", "Prepends LIST to ARRAY; returns the new length."},
    {"values", "values HASH", "The values of HASH (or an array)."},
    {"wantarray", "wantarray", "Whether the sub was called in list context (undef in void)."},
    {"warn", "warn LIST", "Prints LIST to STDERR as a warning."},
};

static const char *const keywords[] = {
    "if",     "elsif", "else",  "unless",  "while",   "until",       "for",      "foreach",  "last",     "next",
    "redo",   "sub",   "package", "use",   "no",      "my",          "our",      "local",    "state",    "do",
    "and",    "or",    "not",   "xor",     "eq",      "ne",          "lt",       "gt",       "le",       "ge",
    "cmp",    "qw",    "BEGIN", "END",     "strict",  "warnings",    "__PACKAGE__", "__FILE__", "__LINE__", "__END__",
    "__DATA__",
};

const PerlLspBuiltin *perl_lsp_find_builtin(StrView name) {
    for (size_t i = 0; i < sizeof(builtins) / sizeof(builtins[0]); ++i) {
        if (sv_eq_cstr(name, builtins[i].name)) return &builtins[i];
    }
    return NULL;
}

typedef struct {
    PerlCompletions items;
    StrMap seen;
    StrView prefix;
    int start, end;
} Completion;

static void add_item(Completion *out, StrView label, PerlCompletionKind kind, StrView detail, Str docs, int start) {
    bool added = false;
    strmap_put(&out->seen, label, &added);
    if (!added) {
        str_free(&docs);
        return;
    }
    const PerlCompletion item = {str_from(label), str_from(detail), docs, kind, start, out->end};
    array_push(&out->items, item);
}

static PerlCompletionKind declaration_kind(const PerlDecl *decl) {
    switch (decl->kind) {
        case PERL_DECL_PACKAGE: return PERL_COMPLETION_MODULE;
        case PERL_DECL_CONSTANT: return PERL_COMPLETION_CONSTANT;
        case PERL_DECL_SUB:
            if (sv_eq_cstr(str_view(&decl->name), "new")) return PERL_COMPLETION_CONSTRUCTOR;
            return decl->is_method ? PERL_COMPLETION_METHOD : PERL_COMPLETION_FUNCTION;
    }
    return PERL_COMPLETION_TEXT;
}

static void add_declaration(Completion *out, StrView label, const PerlDecl *decl) {
    if (strmap_has(&out->seen, label)) return;
    add_item(out, label, declaration_kind(decl), str_view(&decl->signature), perl_lsp_doc_body(decl), out->start);
}

static const PerlDecl *ref_declaration(PerlLspDeclRef ref) {
    return &ref.file->symbols.declarations.items[ref.index];
}

static void add_methods(Completion *out, const PerlLspTypeContext *ctx, const StrView *rows, size_t count,
                        int line, size_t arrow) {
    Str text = STR_INIT;
    for (size_t i = 0; i + 1 < count; ++i) {
        str_append(&text, rows[i]);
        str_push(&text, ' ');
    }
    str_append(&text, sv_sub(rows[count - 1], 0, arrow));
    bool class_name = false;
    Str receiver = perl_lsp_receiver_type(ctx, str_view(&text), text.len, line, &class_name);
    str_free(&text);
    if (!receiver.len) {
        str_free(&receiver);
        return;
    }

    PerlLspDeclRefs refs = perl_lsp_members(ctx->files, ctx->file_count, str_view(&receiver), NULL);
    for (size_t i = 0; i < refs.len; ++i) {
        const PerlDecl *decl = ref_declaration(refs.items[i]);
        const StrView name = str_view(&decl->name);
        if (decl->kind != PERL_DECL_SUB || sv_eq_cstr(name, "DESTROY") || sv_eq_cstr(name, "import") ||
            sv_eq_cstr(name, "unimport") || sv_eq_cstr(name, "AUTOLOAD") ||
            (sv_starts_with(name, SV_LIT("_")) && !sv_starts_with(out->prefix, SV_LIT("_"))) ||
            !sv_starts_with(name, out->prefix)) continue;
        add_declaration(out, name, decl);
    }
    array_free(&refs);
    str_free(&receiver);
}

static bool node_is(TSNode node, const char *type) {
    return !ts_node_is_null(node) && !strcmp(ts_node_type(node), type);
}

static void collect_variables(StrMap *names, TSNode node, StrView source, int line, int column) {
    if (ts_node_is_null(node)) return;
    const TSPoint point = ts_node_start_point(node);
    if ((int)point.row > line || node_is(node, "pod") || node_is(node, "comment")) return;
    if (node_is(node, "varname")) {
        if ((int)point.row != line || (int)point.column != column) {
            Str key = perl_lsp_variable_key(node, source);
            if (key.len) strmap_put(names, str_view(&key), NULL);
            str_free(&key);
        }
        return;
    }
    const uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
        collect_variables(names, ts_node_named_child(node, i), source, line, column);
    }
}

static void add_variables(Completion *out, const PerlLspFile *doc, const TSTree *tree, StrView source,
                          size_t total_lines, int line, char sigil) {
    StrMap names;
    strmap_init(&names, sizeof(bool));
    const TSNode root = tree ? ts_tree_root_node(tree) : (TSNode){0};
    const PerlDecl *sub = perl_lsp_declaration_at(&doc->symbols, PERL_DECL_SUB, line);
    if (sub) {
        const PerlLspRange r = sub->range;
        const TSPoint start = {(uint32_t)r.line, (uint32_t)r.col};
        const TSPoint end = {(uint32_t)r.end_line, (uint32_t)r.end_col};
        collect_variables(&names, ts_node_named_descendant_for_point_range(root, start, end), source, line, out->start);
        if (total_lines < 5000) {
            const uint32_t count = ts_node_named_child_count(root);
            for (uint32_t i = 0; i < count; ++i) {
                const TSNode node = ts_node_named_child(root, i);
                if (!node_is(node, "subroutine_declaration_statement") && !node_is(node, "package_statement")) {
                    collect_variables(&names, node, source, line, out->start);
                }
            }
        }
    } else if (total_lines < 20000) {
        collect_variables(&names, root, source, line, out->start);
    }
    static const char *const special[] = {"$_", "@_", "@ARGV", "%ENV", "$0", "$@", "$!"};
    for (size_t i = 0; i < sizeof(special) / sizeof(special[0]); ++i) {
        strmap_put(&names, sv_from_cstr(special[i]), NULL);
    }

    size_t *order = strmap_sorted_order(&names);
    for (size_t i = 0; i < strmap_len(&names); ++i) {
        const StrView name = strmap_key_at(&names, order[i]);
        if (name.len < 2 || (name.ptr[0] != sigil && sigil != '$')) continue;
        const StrView bare = sv_tail(name, 1);
        if (!sv_starts_with(bare, out->prefix)) continue;
        Str label = STR_INIT;
        str_push(&label, sigil);
        str_append(&label, bare);
        const StrView detail = name.ptr[0] == sigil ? SV_LIT("") : name;
        add_item(out, str_view(&label), PERL_COMPLETION_VARIABLE, detail, (Str)STR_INIT, out->start - 1);
        str_free(&label);
    }
    free(order);
    strmap_free(&names);
}

static void add_packages(Completion *out, const PerlLspTypeContext *ctx, bool qualified) {
    StrMap packages;
    strmap_init(&packages, sizeof(const PerlDecl *));
    for (size_t i = 0; i < ctx->file_count; ++i) {
        const PerlDecls *file = &ctx->files[i]->symbols;
        const StrMap *map = &file->maps[PERL_DECL_BY_PACKAGE];
        for (size_t j = 0; j < strmap_len(map); ++j) {
            const StrView name = strmap_key_at(map, j);
            if (!sv_starts_with(name, out->prefix)) continue;
            bool added = false;
            const PerlDecl **slot = strmap_put(&packages, name, &added);
            if (added) {
                const PerlDeclIndices *indices = strmap_value_at(map, j);
                *slot = &file->declarations.items[indices->items[0]];
            }
        }
    }
    size_t *order = strmap_sorted_order(&packages);
    for (size_t i = 0; i < strmap_len(&packages); ++i) {
        if (qualified ? out->items.len > 400 : i >= 200) break;
        const PerlDecl *const *decl = strmap_value_at(&packages, order[i]);
        add_item(out, strmap_key_at(&packages, order[i]), PERL_COMPLETION_MODULE, SV_LIT("package"),
                 perl_pod_summary(str_view(&(*decl)->pod)), out->start);
    }
    free(order);
    strmap_free(&packages);
}

static void add_qualified(Completion *out, const PerlLspTypeContext *ctx, size_t separator) {
    const StrView package = sv_sub(out->prefix, 0, separator);
    const StrView prefix = sv_tail(out->prefix, separator + 2);
    add_packages(out, ctx, true);
    PerlLspDeclRefs refs = perl_lsp_lookup(ctx->files, ctx->file_count, PERL_DECL_BY_CONTAINER, package);
    for (size_t i = 0; i < refs.len; ++i) {
        const PerlDecl *decl = ref_declaration(refs.items[i]);
        const StrView name = str_view(&decl->name);
        if (sv_starts_with(name, prefix) && !sv_starts_with(name, SV_LIT("_"))) {
            add_declaration(out, str_view(&decl->qualified), decl);
        }
    }
    array_free(&refs);
}

static void add_bare(Completion *out, const PerlLspTypeContext *ctx) {
    const PerlDecls *file = &ctx->document->symbols;
    for (size_t i = 0; i < file->declarations.len; ++i) {
        const PerlDecl *decl = &file->declarations.items[i];
        const StrView name = str_view(&decl->name);
        if (decl->kind != PERL_DECL_PACKAGE && sv_starts_with(name, out->prefix)) add_declaration(out, name, decl);
    }
    for (size_t i = 0; i < file->uses.len; ++i) {
        PerlLspDeclRefs refs = perl_lsp_lookup(ctx->files, ctx->file_count, PERL_DECL_BY_CONTAINER,
                                             str_view(&file->uses.items[i]));
        for (size_t j = 0; j < refs.len; ++j) {
            const PerlDecl *decl = ref_declaration(refs.items[j]);
            const StrView name = str_view(&decl->name);
            if (sv_starts_with(name, SV_LIT("_")) || sv_eq_cstr(name, "new") || !sv_starts_with(name, out->prefix)) continue;
            add_declaration(out, name, decl);
            if (out->items.len > 400) break;
        }
        array_free(&refs);
    }
    add_packages(out, ctx, false);
    for (size_t i = 0; i < sizeof(builtins) / sizeof(builtins[0]); ++i) {
        const PerlLspBuiltin *builtin = &builtins[i];
        const StrView name = sv_from_cstr(builtin->name);
        if (sv_starts_with(name, out->prefix)) {
            add_item(out, name, PERL_COMPLETION_FUNCTION, sv_from_cstr(builtin->sig), str_from_cstr(builtin->doc),
                     out->start);
        }
    }
    for (size_t i = 0; i < sizeof(keywords) / sizeof(keywords[0]); ++i) {
        const StrView name = sv_from_cstr(keywords[i]);
        if (sv_starts_with(name, out->prefix)) {
            add_item(out, name, PERL_COMPLETION_KEYWORD, SV_LIT(""), (Str)STR_INIT, out->start);
        }
    }
}

static bool name_byte(unsigned char c) {
    return isalnum(c) || c == '_' || c == ':' || c >= 0x80;
}

PerlCompletions perl_lsp_completions(const PerlLspTypeContext *ctx, const TSTree *tree, StrView source,
                                    const StrView *rows, size_t row_count, size_t total_lines, int line, int column) {
    if (!row_count || !ctx->document) return (PerlCompletions)ARRAY_INIT;
    const StrView row = rows[row_count - 1];
    size_t end = column > 0 ? (size_t)column : 0;
    if (end > row.len) end = row.len;
    size_t start = end;
    while (start && name_byte((unsigned char)row.ptr[start - 1])) --start;
    while (start < end && row.ptr[start] == ':') ++start;
    const char sigil = start ? row.ptr[start - 1] : '\0';
    Completion out = {.prefix = sv_sub(row, start, end - start), .start = (int)start, .end = (int)end};
    strmap_init(&out.seen, sizeof(bool));

    size_t arrow = start;
    while (arrow && (row.ptr[arrow - 1] == ' ' || row.ptr[arrow - 1] == '\t')) --arrow;
    if (arrow >= 2 && row.ptr[arrow - 1] == '>' && row.ptr[arrow - 2] == '-' &&
        sv_find_char(out.prefix, ':', 0) == SV_NPOS) {
        add_methods(&out, ctx, rows, row_count, line, arrow - 2);
    } else if (sigil == '$' || sigil == '@' || sigil == '%') {
        add_variables(&out, ctx->document, tree, source, total_lines, line, sigil);
    } else if (out.prefix.len) {
        const size_t colon = sv_rfind_char(out.prefix, ':');
        if (colon != SV_NPOS && colon && out.prefix.ptr[colon - 1] == ':') {
            add_qualified(&out, ctx, colon - 1);
        } else {
            size_t separator = SV_NPOS;
            for (size_t i = 0; i + 1 < out.prefix.len; ++i) {
                if (out.prefix.ptr[i] == ':' && out.prefix.ptr[i + 1] == ':') separator = i;
            }
            if (separator == SV_NPOS) add_bare(&out, ctx);
            else add_qualified(&out, ctx, separator);
        }
    }
    strmap_free(&out.seen);
    return out.items;
}

void perl_lsp_completions_free(PerlCompletions *items) {
    for (size_t i = 0; i < items->len; ++i) {
        str_free(&items->items[i].label);
        str_free(&items->items[i].detail);
        str_free(&items->items[i].documentation);
    }
    array_free(items);
}
