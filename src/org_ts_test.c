// mep's two readers of org agree: the tree-sitter grammar
// (grammars/tree-sitter-org: highlighting, folds, the structure sidebar)
// and org_doc.c (the outline behind the agenda, kanban and org-lsp; the
// link scan behind concealment), over every .org file in the repository.
// Where they disagree, one of them is wrong (plans/TREESITTER_GRAMMAR_PLAN.md
// Phase 6), so this fails and names the line.
//
//   - Headlines: the same rows, levels, priorities and tags. Neither
//     counts a headline-looking line inside a block.
//   - Bracket links: the same `[[...]]` at the same columns, on lines in
//     prose. Not compared: lines inside a block (the grammar keeps a
//     block's contents as text, quote blocks included; org_doc's scan is
//     per line and leaves blocks to its caller), comment lines (org parses
//     no links there; org_doc's scan does not know a line is a comment),
//     and inline =verbatim=/~code~ (literal in org and in org_doc; the
//     grammar has no emphasis objects, so a link inside one is a link).
// CHECK(), never assert(): the Release build strips assert() entirely.
#include <tree_sitter/api.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/map.h"
#include "base/mem.h"
#include "org_doc.h"

const TSLanguage *tree_sitter_org(void);

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

typedef ARRAY(StrView) Lines;
typedef struct Headline {
    StrList tags;
    int level;
    char priority;
    bool present;
} Headline;

typedef struct Tree {
    Headline *headlines;
    bool *compared;
    size_t lines;
    IntMap links;
    bool error;
} Tree;

static StrView text(TSNode node, StrView source) {
    const uint32_t start = ts_node_start_byte(node);
    return sv_sub(source, start, ts_node_end_byte(node) - start);
}

static TSNode field(TSNode node, const char *name) {
    return ts_node_child_by_field_name(node, name, (uint32_t)strlen(name));
}

static uint64_t link_key(uint32_t row, uint32_t column) {
    return ((uint64_t)row << 32) | column;
}

static void walk(TSNode node, StrView source, Tree *tree) {
    const char *type = ts_node_type(node);
    const TSPoint start = ts_node_start_point(node);
    if (ts_node_is_error(node) || ts_node_is_missing(node)) tree->error = true;
    if (!strcmp(type, "headline")) {
        CHECK(start.row < tree->lines);
        Headline *headline = &tree->headlines[start.row];
        strlist_free(&headline->tags);
        *headline = (Headline){.present = true};
        const TSNode stars = field(node, "stars");
        if (!ts_node_is_null(stars)) headline->level = (int)(ts_node_end_byte(stars) - ts_node_start_byte(stars));
        const TSNode item = field(node, "item");
        if (!ts_node_is_null(item)) {
            const TSNode priority = field(item, "priority");
            if (!ts_node_is_null(priority)) {
                const StrView value = text(priority, source);
                CHECK(value.len > 2);
                headline->priority = value.ptr[2];
            }
        }
        const TSNode tags = field(node, "tags");
        if (!ts_node_is_null(tags)) {
            for (uint32_t i = 0; i < ts_node_named_child_count(tags); ++i)
                strlist_push(&headline->tags, text(ts_node_named_child(tags, i), source));
        }
    } else if (!strcmp(type, "link") || !strcmp(type, "link_desc")) {
        (void)intmap_put(&tree->links, link_key(start.row, start.column), NULL);
    } else if (!strcmp(type, "block") || !strcmp(type, "dynamic_block") || !strcmp(type, "comment")) {
        const TSPoint end = ts_node_end_point(node);
        for (size_t row = start.row; row <= end.row && row < tree->lines; ++row) tree->compared[row] = false;
    }
    for (uint32_t i = 0; i < ts_node_child_count(node); ++i) walk(ts_node_child(node, i), source, tree);
}

static bool same_tags(const StrList *a, const StrList *b) {
    if (a->len != b->len) return false;
    for (size_t i = 0; i < a->len; ++i)
        if (!sv_eq(str_view(&a->items[i]), str_view(&b->items[i]))) return false;
    return true;
}

static bool in_literal(const OrgLiteralSpanArray *literal, uint32_t row, uint32_t column) {
    for (size_t i = 0; i < literal->len; ++i) {
        const OrgLiteralSpan *span = &literal->items[i];
        if (span->row == (int)row + 1 && (int)column + 1 >= span->col_start && (int)column + 1 < span->col_end) return true;
    }
    return false;
}

static void report(const char *name, const Lines *lines, size_t row, const char *what, int *bad) {
    if ((*bad)++ < 10) {
        const StrView line = row < lines->len ? lines->items[row] : SV_LIT("");
        fprintf(stderr, "%s:%zu: %s: %.*s\n", name, row + 1, what, (int)line.len, line.ptr);
    }
}

static int check_agreement(TSParser *parser, const char *name, StrView source, const Lines *lines) {
    CHECK(source.len <= UINT32_MAX);
    TSTree *parsed = ts_parser_parse_string(parser, NULL, source.ptr, (uint32_t)source.len);
    CHECK(parsed != NULL);
    Tree tree = {
        .headlines = xcalloc(lines->len, sizeof(Headline)),
        .compared = xcalloc(lines->len, sizeof(bool)),
        .lines = lines->len
    };
    for (size_t i = 0; i < lines->len; ++i) tree.compared[i] = true;
    intmap_init(&tree.links, 1);
    walk(ts_tree_root_node(parsed), source, &tree);
    ts_tree_delete(parsed);
    if (tree.error) fprintf(stderr, "%s: the tree has ERROR/MISSING nodes\n", name);

    int bad = 0;
    OrgDocOutline outline;
    org_outline_init(&outline);
    org_parse_outline(lines->items, lines->len, &outline);
    const OrgDocHeadline **org_headlines = xcalloc(lines->len, sizeof(*org_headlines));
    for (size_t i = 0; i < outline.headlines.len; ++i) {
        const OrgDocHeadline *headline = &outline.headlines.items[i];
        CHECK(headline->line_start >= 0 && (size_t)headline->line_start < lines->len);
        org_headlines[headline->line_start] = headline;
    }
    for (size_t i = 0; i < lines->len; ++i) {
        const OrgDocHeadline *org = org_headlines[i];
        const Headline *ts = &tree.headlines[i];
        if (org && !ts->present) {
            report(name, lines, i, "a headline to ParseOrgOutline, not to the grammar", &bad);
        } else if (!org && ts->present) {
            report(name, lines, i, "a headline to the grammar, not to ParseOrgOutline", &bad);
        } else if (org && (org->level != ts->level || org->priority != ts->priority || !same_tags(&org->tags, &ts->tags))) {
            report(name, lines, i, "level, priority or tags differ", &bad);
        }
    }
    free(org_headlines);
    org_outline_free(&outline);

    OrgLiteralSpanArray literal = ARRAY_INIT;
    org_literal_spans(lines->items, lines->len, &literal);
    IntMap org_links;
    intmap_init(&org_links, 1);
    for (size_t row = 0; row < lines->len; ++row) {
        if (!tree.compared[row]) continue;
        OrgDocLinkSpanArray links = ARRAY_INIT;
        org_scan_link_spans(lines->items[row], &links);
        for (size_t i = 0; i < links.len; ++i) {
            const OrgDocLinkSpan *link = &links.items[i];
            if (link->bracketed && !in_literal(&literal, (uint32_t)row, (uint32_t)link->col_start))
                (void)intmap_put(&org_links, link_key((uint32_t)row, (uint32_t)link->col_start), NULL);
        }
        org_link_spans_free(&links);
    }
    size_t *order = intmap_sorted_order(&tree.links);
    for (size_t i = 0; i < intmap_len(&tree.links); ++i) {
        const uint64_t key = intmap_key_at(&tree.links, order[i]);
        const uint32_t row = (uint32_t)(key >> 32), column = (uint32_t)key;
        if (row < lines->len && tree.compared[row] && !in_literal(&literal, row, column) && !intmap_has(&org_links, key))
            report(name, lines, row, "a link to the grammar, not to ScanOrgLinkSpans", &bad);
    }
    free(order);
    order = intmap_sorted_order(&org_links);
    for (size_t i = 0; i < intmap_len(&org_links); ++i) {
        const uint64_t key = intmap_key_at(&org_links, order[i]);
        if (!intmap_has(&tree.links, key))
            report(name, lines, (size_t)(key >> 32), "a link to ScanOrgLinkSpans, not to the grammar", &bad);
    }
    free(order);
    intmap_free(&org_links);
    intmap_free(&tree.links);
    array_free(&literal);
    for (size_t i = 0; i < lines->len; ++i) strlist_free(&tree.headlines[i].tags);
    free(tree.headlines);
    free(tree.compared);
    return bad;
}

static int compare_text(TSParser *parser, const char *name, StrView source) {
    Lines lines = ARRAY_INIT;
    size_t start = 0;
    for (size_t i = 0; i < source.len; ++i) {
        if (source.ptr[i] != '\n') continue;
        const StrView line = sv_sub(source, start, i - start);
        array_push(&lines, line);
        start = i + 1;
    }
    if (start < source.len) {
        const StrView line = sv_sub(source, start, source.len - start);
        array_push(&lines, line);
    }
    const int bad = check_agreement(parser, name, source, &lines);
    array_free(&lines);
    return bad;
}

static void check_directory(TSParser *parser, StrView relative, int *files, int *bad) {
    Str dir = path_join(SV_LIT(MEP_SOURCE_DIR), relative);
    StrList names = STRLIST_INIT;
    CHECK(fs_list_dir(str_cstr(&dir), &names));
    for (size_t i = 0; i < names.len; ++i) {
        const StrView name = str_view(&names.items[i]);
        if (!relative.len && (sv_starts_with(name, SV_LIT("build")) || sv_starts_with(name, SV_LIT(".git")) ||
                              sv_starts_with(name, SV_LIT("third_party")))) continue;
        Str path = path_join(str_view(&dir), name);
        Str rel = path_join(relative, name);
        if (fs_kind(str_cstr(&path), false) == FS_DIR) {
            check_directory(parser, str_view(&rel), files, bad);
        } else if (sv_eq_cstr(path_extension(name), "org") && fs_is_file(str_cstr(&path))) {
            Str source = STR_INIT;
            CHECK(fs_read_file(str_cstr(&path), &source));
            ++*files;
            *bad += compare_text(parser, str_cstr(&rel), sv_make(str_cstr(&source), source.len));
            str_free(&source);
        }
        str_free(&rel);
        str_free(&path);
    }
    strlist_free(&names);
    str_free(&dir);
}

int main(void) {
    TSParser *parser = ts_parser_new();
    CHECK(ts_parser_set_language(parser, tree_sitter_org()));
    const StrView cases = SV_LIT(
        "* TODO [#A] Head :a:b:\n"
        "#+begin_example\n"
        "* Not a headline [[file:x]]\n"
        "#+end_example\n"
        "#+begin_details\n"
        "#+begin_summary\n"
        "S\n"
        "#+end_summary\n"
        "#+end_details\n"
        "** Two\n"
        "See [[https://orgmode.org][Org]] and =[[file:y]]=.\n");
    CHECK(compare_text(parser, "cases", cases) == 0);
    int files = 0, bad = 0;
    check_directory(parser, SV_LIT(""), &files, &bad);
    printf("org_ts_test: %d files, %d disagreements\n", files, bad);
    CHECK(files > 50);
    CHECK(bad == 0);
    ts_parser_delete(parser);
    printf("org_ts_test: all checks passed\n");
    return 0;
}
