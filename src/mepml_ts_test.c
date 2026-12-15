// Cross-checks mepml's two parsers against each other: the tree-sitter
// grammar (grammars/tree-sitter-mepml -- highlighting, folds, other
// editors) and mep's own parser (src/mepml_doc.c -- rendering, export,
// running code). On test.mepml, the language's reference file, the grammar
// must produce no ERROR/MISSING node, the same blocks at the same rows, and
// the same number of each inline construct. Then a mutation run: the
// external scanner must survive thousands of damaged documents (build
// under the Sanitize config to have ASan/UBSan watch it).
// CHECK(), never assert(): the Release build strips assert() entirely.
#include "base/mt19937.h"
#include <tree_sitter/api.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/mem.h"
#include "base/thread.h"
#include "mepml_doc.h"

const TSLanguage *tree_sitter_mepml(void);

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)
#define COUNT(items) (sizeof(items) / sizeof((items)[0]))

typedef struct TsNode {
    const char *type;
    int start_row, end_row;  // end_row: last row with content (inclusive)
} TsNode;
typedef ARRAY(TsNode) TsNodes;

static void collect(TSNode n, TsNodes *out, bool *has_error) {
    if (ts_node_is_error(n) || ts_node_is_missing(n)) *has_error = true;
    if (ts_node_is_named(n)) {
        const TSPoint s = ts_node_start_point(n), e = ts_node_end_point(n);
        const int end_row = (int)e.row - (e.column == 0 && e.row > s.row ? 1 : 0);
        const TsNode node = {ts_node_type(n), (int)s.row, end_row};
        array_push(out, node);
    }
    for (uint32_t i = 0; i < ts_node_child_count(n); ++i) collect(ts_node_child(n, i), out, has_error);
}

static TSTree *parse(TSParser *parser, StrView text) {
    CHECK(text.len <= UINT32_MAX);
    TSTree *tree = ts_parser_parse_string(parser, NULL, text.ptr, (uint32_t)text.len);
    CHECK(tree != NULL);
    return tree;
}

static TsNodes parse_nodes(TSParser *parser, StrView text, bool *has_error) {
    TSTree *tree = parse(parser, text);
    TsNodes nodes = ARRAY_INIT;
    *has_error = false;
    collect(ts_tree_root_node(tree), &nodes, has_error);
    ts_tree_delete(tree);
    return nodes;
}

static const char *const block_nodes[MEPML_BLOCK_HTML + 1] = {
    [MEPML_BLOCK_PARAGRAPH] = "paragraph",
    [MEPML_BLOCK_HEADING] = "heading",
    [MEPML_BLOCK_COMMENT] = "comment",
    [MEPML_BLOCK_CALLOUT] = "callout",
    [MEPML_BLOCK_META] = "meta",
    [MEPML_BLOCK_IMPORT] = "import",
    [MEPML_BLOCK_MATH_BLOCK] = "display_math",
    [MEPML_BLOCK_CODE] = "code_block",
    [MEPML_BLOCK_IMAGE] = "image",
    [MEPML_BLOCK_VIDEO] = "video",
    [MEPML_BLOCK_TABLE] = "table",
    [MEPML_BLOCK_SVG] = "svg_block",
    [MEPML_BLOCK_HTML] = "html_block",
    [MEPML_BLOCK_LIST] = "list",
    [MEPML_BLOCK_RULE] = "rule_line",
    [MEPML_BLOCK_BIBLIOGRAPHY] = "bibliography",
    [MEPML_BLOCK_TABLE_OF_CONTENTS] = "toc",
    [MEPML_BLOCK_ABSTRACT] = "abstract",
    [MEPML_BLOCK_SLIDE_BEGIN] = "slide_open",
    [MEPML_BLOCK_SLIDE_END] = "slide_close",
    [MEPML_BLOCK_DEFINE] = "define",
    [MEPML_BLOCK_RAW] = "raw_block",
    [MEPML_BLOCK_COMMAND] = "command_block",
    [MEPML_BLOCK_BOX_BEGIN] = "box_open",
    [MEPML_BLOCK_BOX_END] = "box_close",
    [MEPML_BLOCK_LAYOUT_BEGIN] = "box_open",
    [MEPML_BLOCK_LAYOUT_END] = "box_close",
};

static const char *const inline_nodes[MEPML_INLINE_COMMAND + 1] = {
    [MEPML_INLINE_BOLD] = "bold",
    [MEPML_INLINE_ITALIC] = "italic",
    [MEPML_INLINE_UNDERLINE] = "underline",
    [MEPML_INLINE_SUPERSCRIPT] = "superscript",
    [MEPML_INLINE_SUBSCRIPT] = "subscript",
    [MEPML_INLINE_SMALL] = "small",
    [MEPML_INLINE_BIG] = "big",
    [MEPML_INLINE_MONO] = "monospace",
    [MEPML_INLINE_HIGHLIGHT] = "highlight",
    [MEPML_INLINE_STRIKE] = "strikethrough",
    [MEPML_INLINE_INSERT] = "insertion",
    [MEPML_INLINE_DELETE] = "deletion",
    [MEPML_INLINE_VERBATIM] = "verbatim",
    [MEPML_INLINE_LINK] = "link",
    [MEPML_INLINE_FONT] = "font",
    [MEPML_INLINE_FONT_SIZE] = "font_size",
    [MEPML_INLINE_CLASS] = "class",
    [MEPML_INLINE_COLOR] = "color",
    [MEPML_INLINE_FOOTNOTE] = "footnote",
    [MEPML_INLINE_CITE] = "cite",
    [MEPML_INLINE_CITEP] = "citep",
    [MEPML_INLINE_MATH] = "inline_math",
    [MEPML_INLINE_COMMENT] = "inline_comment",
    [MEPML_INLINE_RAW] = "raw",
    [MEPML_INLINE_COMMAND] = "command",
};

static void count_inlines(const MepmlInlines *inlines, int *counts) {
    for (size_t i = 0; i < inlines->len; ++i) {
        const MepmlInline *node = &inlines->items[i];
        if (inline_nodes[node->kind]) ++counts[node->kind];
        count_inlines(&node->children, counts);
    }
}

static void check_agreement(TSParser *parser, const StrView *lines, size_t count, const char *what) {
    Str text = STR_INIT;
    for (size_t i = 0; i < count; ++i) {
        str_append(&text, lines[i]);
        str_push(&text, '\n');
    }
    bool has_error = false;
    TsNodes nodes = parse_nodes(parser, str_view(&text), &has_error);
    str_free(&text);
    if (has_error) fprintf(stderr, "%s: tree has ERROR/MISSING nodes\n", what);
    CHECK(!has_error);

    MepmlDocument doc;
    mepml_document_init(&doc);
    mepml_parse(lines, count, false, &doc);
    int missing = 0;
    int want[COUNT(inline_nodes)] = {0}, got[COUNT(inline_nodes)] = {0};
    for (size_t i = 0; i < doc.blocks.len; ++i) {
        const MepmlBlock *b = &doc.blocks.items[i];
        const char *type = block_nodes[b->kind];
        int start = b->line_start;
        if (b->kind == MEPML_BLOCK_CITATION) type = b->keyword.len ? "bibtex_entry" : "citation";
        if (b->kind == MEPML_BLOCK_CODE) start = b->code_line_start - 1;
        CHECK(type != NULL);
        bool found = false;
        for (size_t j = 0; j < nodes.len; ++j) {
            const TsNode *node = &nodes.items[j];
            if (!strcmp(node->type, type) && node->start_row == start && node->end_row == b->line_end) {
                found = true;
                break;
            }
        }
        if (!found) {
            fprintf(stderr, "%s: no %s node at rows %d-%d\n", what, type, start + 1, b->line_end + 1);
            ++missing;
        }
        count_inlines(&b->inlines, want);
        count_inlines(&b->caption_inlines, want);
        for (size_t j = 0; j < b->items.len; ++j) count_inlines(&b->items.items[j].content, want);
        for (size_t j = 0; j < b->rows.len; ++j) {
            const MepmlTableRow *row = &b->rows.items[j];
            for (size_t k = 0; k < row->len; ++k) count_inlines(&row->items[k].content, want);
        }
    }
    CHECK(missing == 0);
    mepml_document_free(&doc);

    static const char *const starts[] = {"image", "video", "import", "display_math", "bibliography",
        "toc", "caption", "alttext", "slide_open", "slide_close", "box_close"};
    static const char *const ends[] = {"abstract", "define", "raw_block", "command_block"};
    bool *directives = xcalloc(count + 1, sizeof(*directives));
    for (size_t i = 0; i < nodes.len; ++i) {
        const TsNode *n = &nodes.items[i];
        for (size_t j = 0; j < COUNT(starts); ++j)
            if (!strcmp(n->type, starts[j])) directives[n->start_row] = true;
        for (size_t j = 0; j < COUNT(ends); ++j)
            if (!strcmp(n->type, ends[j])) directives[n->end_row] = true;
    }
    for (size_t i = 0; i < nodes.len; ++i) {
        const TsNode *n = &nodes.items[i];
        if (!strcmp(n->type, "inline_comment") && directives[n->start_row]) continue;
        for (size_t j = 0; j < COUNT(inline_nodes); ++j)
            if (inline_nodes[j] && !strcmp(n->type, inline_nodes[j])) ++got[j];
    }
    int mismatched = 0;
    for (size_t i = 0; i < COUNT(inline_nodes); ++i) {
        if (want[i] != got[i]) {
            fprintf(stderr, "%s: %s: mep parser %d, grammar %d\n", what, inline_nodes[i], want[i], got[i]);
            ++mismatched;
        }
    }
    CHECK(mismatched == 0);
    free(directives);
    array_free(&nodes);
}

static void fixture(TSParser *parser, const char *const *source, size_t count, const char *name) {
    StrView *lines = xcalloc(count, sizeof(*lines));
    for (size_t i = 0; i < count; ++i) lines[i] = sv_from_cstr(source[i]);
    check_agreement(parser, lines, count, name);
    free(lines);
}

static double parse_ms(TSParser *parser, StrView text) {
    double best = 1e9;
    for (int i = 0; i < 3; ++i) {
        const int64_t start = time_monotonic_ns();
        TSTree *tree = parse(parser, text);
        const double ms = (double)(time_monotonic_ns() - start) / 1e6;
        ts_tree_delete(tree);
        if (ms < best) best = ms;
    }
    return best;
}

static double display_ms(TSParser *parser, int sections) {
    Str text = str_from_cstr("> H\n\n$$\n  x^2\n$$ *unclosed \\fn(open $x^2\n\n");
    for (int i = 0; i < sections; ++i)
        str_append_cstr(&text, "Prose with *bold* and $a$ here.\n\n$$\n  \\int_0^1 x\\,dx\n$$\n\\alttext(an integral)\n\n");
    const double ms = parse_ms(parser, str_view(&text));
    str_free(&text);
    return ms;
}

static double line_ms(TSParser *parser, int words) {
    Str text = str_from_cstr("> H\n\n");
    for (int i = 0; i < words; ++i) str_append_cstr(&text, i % 7 == 0 ? "*b* " : "word ");
    str_push(&text, '\n');
    const double ms = parse_ms(parser, str_view(&text));
    str_free(&text);
    return ms;
}

static void mutations(TSParser *parser, StrView base) {
    Mt19937 rng;
    mt19937_seed(&rng, 424242);
    static const char alphabet[] = "*~_^,<>|=-+!`$\\{}[]()@/?:# \n\tabcXYZ123";
    Str text = STR_INIT;
    for (int iter = 0; iter < 4000; ++iter) {
        str_set(&text, base);
        const unsigned edits = 1 + mt19937_next(&rng) % 30;
        for (unsigned e = 0; e < edits && text.len; ++e) {
            const size_t pos = mt19937_next(&rng) % text.len;
            switch (mt19937_next(&rng) % 3) {
                case 0: str_erase(&text, pos, 1 + mt19937_next(&rng) % 6); break;
                case 1: str_insert(&text, pos, sv_make(&alphabet[mt19937_next(&rng) % (sizeof(alphabet) - 1)], 1)); break;
                default: {
                    const size_t from = mt19937_next(&rng) % text.len;
                    const size_t len = mt19937_next(&rng) % 40;
                    str_insert(&text, pos, sv_sub(str_view(&text), from, len));
                    break;
                }
            }
        }
        if (iter % 5 == 0) str_truncate(&text, mt19937_next(&rng) % (text.len + 1));
        TSTree *tree = parse(parser, sv_make(str_cstr(&text), text.len));
        ts_tree_delete(tree);
    }
    str_free(&text);
}

int main(void) {
    TSParser *parser = ts_parser_new();
    CHECK(ts_parser_set_language(parser, tree_sitter_mepml()));
    Str source = STR_INIT;
    CHECK(fs_read_file(MEPML_REFERENCE_FILE, &source));
    if (source.len && source.ptr[source.len - 1] != '\n') str_push(&source, '\n');
    typedef ARRAY(StrView) Lines;
    Lines ref = ARRAY_INIT;
    size_t start = 0;
    for (size_t i = 0; i < source.len; ++i) {
        if (source.ptr[i] != '\n') continue;
        const StrView line = sv_make(source.ptr + start, i - start);
        array_push(&ref, line);
        start = i + 1;
    }
    check_agreement(parser, ref.items, ref.len, "test.mepml");
    array_free(&ref);

    bool err = false;
    TsNodes nodes = parse_nodes(parser, SV_LIT("> A\nx\n>> B\ny\n> C\n"), &err);
    CHECK(!err);
    const int sections[][2] = {{0, 3}, {2, 3}, {4, 4}};
    size_t section = 0;
    for (size_t i = 0; i < nodes.len; ++i) {
        if (strcmp(nodes.items[i].type, "section")) continue;
        CHECK(section < COUNT(sections));
        CHECK(nodes.items[i].start_row == sections[section][0]);
        CHECK(nodes.items[i].end_row == sections[section][1]);
        ++section;
    }
    CHECK(section == COUNT(sections));
    array_free(&nodes);

    const char *const slides[] = {"> Deck", "", "\\slide(", "> Title", "- one", "- two", ") // end", "", "\\slide{", "Text that", "runs on",
                    "}", "", "@slide{", "```{r}", "x <- 1", "```", "  )", "  }", "after", ")"};
    fixture(parser, slides, COUNT(slides), "slides");
    const char *const closers[] = {"$$", "  x^2", "$$.", "", "After it.", "", "\\[ a \\] and more"};
    fixture(parser, closers, COUNT(closers), "display maths closer with trailing text");
    const char *const commands[] = {"\\define(box(title, body),", "\\when(html,", "\\raw(html, <div class=\"box\">(#title))", "", "#body", ")",
                    "\\otherwise(*#title.* #body)", ")", "", "\\define(today, 29 September 2026)", "", "Text before",
                    "\\box(Note, one, *two*,", "", "three) // a call",
                    "after, written \\today() with \\raw(html, <kbd>(k)</kbd>) and \\when(md, x).", "", "\\raw(tex|pdf,",
                    "\\newpage", ")", "", "\\box(inline) not a block", "\\definitionwithaveryveryverylongname(x)"};
    fixture(parser, commands, COUNT(commands), "commands");

    const double small_display = display_ms(parser, 250), large_display = display_ms(parser, 1000);
    printf("trailing-closer growth: %.2f ms -> %.2f ms (%.1fx for 4x the text)\n",
           small_display, large_display, large_display / small_display);
    CHECK(large_display < small_display * 9.0);
    const double small_line = line_ms(parser, 2000), large_line = line_ms(parser, 8000);
    printf("long-line growth: %.2f ms -> %.2f ms (%.1fx for 4x the text)\n",
           small_line, large_line, large_line / small_line);
    CHECK(large_line < small_line * 9.0);

    mutations(parser, str_view(&source));
    str_free(&source);
    ts_parser_delete(parser);
    printf("mepml_ts_test: all checks passed\n");
    return 0;
}
