// mep-ts-corpus-test: runs grammars/tree-sitter-<name>/test/corpus/*.txt
// against the compiled-in grammars, as `tree-sitter test` does, so changing
// a grammar needs neither the tree-sitter CLI nor Node
// (plans/TREESITTER_GRAMMAR_PLAN.md Phase 9).
//
//   mep-ts-corpus-test [NAME...]      (default: every grammar)
//
// A corpus file holds cases:
//
//   ==========
//   case name
//   ==========
//   input
//   ---
//   (expected (s-expression))
//
// A header may carry attribute lines between the name and its closing
// rule: `:error` (the input must parse with an error; no tree is given)
// and `:skip`; others are ignored.
//
// The tree is compared as `tree-sitter test` compares it: whitespace
// collapsed, and field names dropped from the actual tree when the
// expected one has none.
#include <tree_sitter/api.h>

#include "base/array.h"
#include "base/fs.h"

#include <ctype.h>
#include <stdio.h>

#define MEP_TS_GRAMMARS(X) \
    X(ada) X(apl) X(bash) X(c) X(c_sharp) X(clojure) X(cobol) X(commonlisp) X(cpp) X(crystal) X(d) X(dart) X(fish) X(fortran) X(gap) X(go) X(haskell) X(java) X(javascript) X(julia) X(just) X(kotlin) X(lua) X(markdown) X(markdown_inline) X(matlab) X(maxima) X(mepml) X(nim) X(nix) X(objc) X(ocaml) X(ocaml_interface) X(org) X(pascal) X(perl) X(php) X(prolog) X(python) X(r) X(ruby) X(rust) X(scheme) X(sql) X(swift) X(tcl) X(tsx) X(typescript) X(vb) X(zig)

#define DECLARE(name) extern const TSLanguage *tree_sitter_##name(void);
MEP_TS_GRAMMARS(DECLARE)
#undef DECLARE

typedef struct Grammar {
    const char *name;
    const TSLanguage *(*language)(void);
} Grammar;

static const Grammar grammars[] = {
#define ENTRY(name) {#name, tree_sitter_##name},
    MEP_TS_GRAMMARS(ENTRY)
#undef ENTRY
};

typedef ARRAY(StrView) Lines;

typedef struct Case {
    StrView name;
    Str input, expected;
    size_t line;
    bool error, skip;
} Case;

static bool is_rule(StrView line, char rule) {
    if (line.len < 3) return false;
    for (size_t i = 0; i < line.len; ++i)
        if (line.ptr[i] != rule) return false;
    return true;
}

static void split_lines(StrView text, Lines *lines) {
    while (text.len) {
        const size_t lf = sv_find_char(text, '\n', 0);
        StrView line = sv_sub(text, 0, lf);
        if (line.len && line.ptr[line.len - 1] == '\r') --line.len;
        array_push(lines, line);
        if (lf == SV_NPOS) break;
        text = sv_tail(text, lf + 1);
    }
}

// A header is a rule, a name, zero or more attributes, then another rule.
static size_t header_length(const Lines *lines, size_t i) {
    if (!is_rule(lines->items[i], '=') || i + 2 >= lines->len) return 0;
    size_t end = i + 2;
    while (end < lines->len && sv_starts_with(lines->items[end], SV_LIT(":"))) ++end;
    return end < lines->len && is_rule(lines->items[end], '=') ? end - i + 1 : 0;
}

static Case parse_case(const Lines *lines, size_t start, size_t body, size_t end) {
    Case test = {0};
    test.name = lines->items[start + 1];
    test.line = start + 2;
    for (size_t i = start + 2; i + 1 < body; ++i) {
        test.error |= sv_starts_with(lines->items[i], SV_LIT(":error"));
        test.skip |= sv_starts_with(lines->items[i], SV_LIT(":skip"));
    }

    // Longest dash rule wins, taking the later one if lengths tie.
    size_t divider = end;
    for (size_t i = body; i < end; ++i) {
        const StrView line = lines->items[i];
        if (is_rule(line, '-') && (divider == end || line.len >= lines->items[divider].len)) divider = i;
    }
    for (size_t i = body; i < divider; ++i) {
        if (i > body) str_push(&test.input, '\n');
        str_append(&test.input, lines->items[i]);
    }
    for (size_t i = divider + 1; i < end; ++i) {
        const StrView line = lines->items[i];
        size_t first = 0;
        while (first < line.len && (line.ptr[first] == ' ' || line.ptr[first] == '\t')) ++first;
        if (first < line.len && line.ptr[first] == ';') continue;
        str_append(&test.expected, line);
        str_push(&test.expected, '\n');
    }
    return test;
}

// Collapse whitespace and remove it next to parentheses.
static Str normalize(StrView tree) {
    Str out = STR_INIT;
    bool space = false;
    for (size_t i = 0; i < tree.len; ++i) {
        const char ch = tree.ptr[i];
        if (isspace((unsigned char)ch)) {
            space = true;
            continue;
        }
        if (space && out.len && out.ptr[out.len - 1] != '(' && ch != ')') str_push(&out, ' ');
        space = false;
        str_push(&out, ch);
    }
    return out;
}

static bool field_char(char ch) { return isalnum((unsigned char)ch) || ch == '_'; }

static bool has_fields(StrView tree) {
    for (size_t i = 1; i + 1 < tree.len; ++i) {
        if (tree.ptr[i] == ':' && tree.ptr[i + 1] == ' ' && field_char(tree.ptr[i - 1])) return true;
    }
    return false;
}

static void strip_fields(Str *tree) {
    Str out = STR_INIT;
    for (size_t i = 0; i < tree->len;) {
        size_t end = i;
        while (end < tree->len && field_char(tree->ptr[end])) ++end;
        if (end == i) {
            str_push(&out, tree->ptr[i++]);
        } else if (end + 1 < tree->len && tree->ptr[end] == ':' && tree->ptr[end + 1] == ' ' &&
                   (i == 0 || tree->ptr[i - 1] == ' ' || tree->ptr[i - 1] == '(')) {
            i = end + 2;
        } else {
            str_append_n(&out, tree->ptr + i, end - i);
            i = end;
        }
    }
    str_free(tree);
    *tree = out;
}

static bool run_case(TSParser *parser, const Grammar *grammar, const char *file, const Case *test) {
    TSTree *tree = test->input.len <= UINT32_MAX
        ? ts_parser_parse_string(parser, NULL, str_cstr(&test->input), (uint32_t)test->input.len) : NULL;
    if (!tree) {
        printf("FAIL %s: %s:%zu %.*s\n  could not parse input\n",
               grammar->name, file, test->line, (int)test->name.len, test->name.ptr);
        return false;
    }
    const TSNode root = ts_tree_root_node(tree);
    bool passed;
    if (test->error) {
        passed = ts_node_has_error(root);
        if (!passed)
            printf("FAIL %s: %s:%zu %.*s\n  expected an error, the input parsed without one\n",
                   grammar->name, file, test->line, (int)test->name.len, test->name.ptr);
    } else {
        char *raw = ts_node_string(root);
        Str actual = normalize(sv_from_cstr(raw));
        free(raw);
        Str expected = normalize(str_view(&test->expected));
        if (!has_fields(str_view(&expected))) strip_fields(&actual);
        passed = sv_eq(str_view(&actual), str_view(&expected));
        if (!passed)
            printf("FAIL %s: %s:%zu %.*s\n  expected: %s\n  actual:   %s\n",
                   grammar->name, file, test->line, (int)test->name.len, test->name.ptr,
                   str_cstr(&expected), str_cstr(&actual));
        str_free(&actual);
        str_free(&expected);
    }
    ts_tree_delete(tree);
    return passed;
}

static size_t run_file(TSParser *parser, const Grammar *grammar, const char *path, size_t *passed) {
    Str text = STR_INIT;
    fs_read_file(path, &text);
    Lines lines = ARRAY_INIT;
    split_lines(str_view(&text), &lines);
    size_t failed = 0;
    for (size_t i = 0; i < lines.len;) {
        const size_t header = header_length(&lines, i);
        if (!header) {
            ++i;
            continue;
        }
        const size_t body = i + header;
        size_t end = body;
        while (end < lines.len && !header_length(&lines, end)) ++end;
        Case test = parse_case(&lines, i, body, end);
        if (!test.skip) {
            if (run_case(parser, grammar, path, &test)) ++*passed;
            else ++failed;
        }
        str_free(&test.input);
        str_free(&test.expected);
        i = end;
    }
    array_free(&lines);
    str_free(&text);
    return failed;
}

static size_t run_grammar(const Grammar *grammar, StrView root, size_t *passed) {
    Str subdir = str_from_cstr("tree-sitter-");
    str_appendf(&subdir, "%s/test/corpus", grammar->name);
    Str dir = path_join(root, str_view(&subdir));
    str_free(&subdir);
    if (!fs_is_dir(str_cstr(&dir))) {
        str_free(&dir);
        return 0;
    }
    TSParser *parser = ts_parser_new();
    if (!parser || !ts_parser_set_language(parser, grammar->language())) {
        if (parser) ts_parser_delete(parser);
        str_free(&dir);
        printf("FAIL %s: could not initialize grammar\n", grammar->name);
        return 1;
    }
    StrList files = STRLIST_INIT;
    fs_list_dir(str_cstr(&dir), &files);
    size_t failed = 0;
    for (size_t i = 0; i < files.len; ++i) {
        const StrView name = str_view(&files.items[i]);
        if (!sv_eq(path_extension(name), SV_LIT("txt"))) continue;
        Str file = path_join(str_view(&dir), name);
        failed += run_file(parser, grammar, str_cstr(&file), passed);
        str_free(&file);
    }
    strlist_free(&files);
    str_free(&dir);
    ts_parser_delete(parser);
    return failed;
}

typedef ARRAY(const Grammar *) SelectedGrammars;

int main(int argc, char **argv) {
    SelectedGrammars selected = ARRAY_INIT;
    const size_t count = sizeof(grammars) / sizeof(grammars[0]);
    for (int i = 1; i < argc; ++i) {
        size_t index = 0;
        while (index < count && strcmp(grammars[index].name, argv[i]) != 0) ++index;
        if (index == count) {
            fprintf(stderr, "mep-ts-corpus-test: no compiled-in grammar `%s`\n", argv[i]);
            array_free(&selected);
            return 2;
        }
        array_push(&selected, &grammars[index]);
    }
    if (!selected.len) {
        for (size_t i = 0; i < count; ++i) array_push(&selected, &grammars[i]);
    }
    const StrView root = SV_LIT(MEP_SOURCE_DIR "/grammars");
    size_t passed = 0, failed = 0;
    for (size_t i = 0; i < selected.len; ++i) failed += run_grammar(selected.items[i], root, &passed);
    array_free(&selected);
    printf("%zu passed, %zu failed\n", passed, failed);
    return failed ? 1 : 0;
}
