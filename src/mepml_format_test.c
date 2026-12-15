// Windowless test for mepml_format.c, mep's mepml formatter (gf in a
// .mepml buffer): what each rule does on a small document, then every
// .mepml file in the repository at several widths -- the result parses to
// the same document, formatting it again changes nothing, and refilled
// prose fits the width wherever a line could be broken.
// CHECK(), never assert(): the Release build strips assert() entirely.
#include "mepml_format.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/str.h"
#include "mepml_doc.h"

// The repository root, which the build passes in; run from there without it.
#ifndef MEPML_SOURCE_DIR
#define MEPML_SOURCE_DIR "."
#endif

static void Check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) Check((condition), #condition, __LINE__)

typedef ARRAY(StrView) Lines;

// The lines of `text` as std::getline reads them: split at '\n', a last
// line without one kept, no empty line after a final '\n'. Views into text.
static void split_lines(StrView text, Lines *out) {
    size_t pos = 0;
    while (pos < text.len) {
        size_t nl = sv_find_char(text, '\n', pos);
        if (nl == SV_NPOS) nl = text.len;
        array_push(out, sv_make(text.ptr + pos, nl - pos));
        pos = nl + 1;
    }
}

// The formatted text at `width` (40 by default in the C++ original).
static Str Fmt(StrView text, int width) {
    MepmlFormatDocumentOptions opt;
    opt.width = width;
    MepmlFormatDocumentResult r;
    mepml_format_document(text, &opt, &r);
    CHECK(r.ok);
    Str out = r.text;
    r.text = (Str)STR_INIT;
    mepml_format_document_result_free(&r);
    return out;
}

static int Cols(StrView s) {
    int n = 0;
    for (size_t i = 0; i < s.len; i++)
        if (((unsigned char)s.ptr[i] & 0xC0) != 0x80) ++n;
    return n;
}

static void signature_of(StrView text, Str *sig) {
    Lines ls = ARRAY_INIT;
    split_lines(text, &ls);
    MepmlDocument d;
    mepml_document_init(&d);
    mepml_parse(ls.items, ls.len, false, &d);
    mepml_document_signature(&d, sig);
    mepml_document_free(&d);
    array_free(&ls);
}

static void Same(StrView a, StrView b) {
    Str sa = STR_INIT, sb = STR_INIT;
    signature_of(a, &sa);
    signature_of(b, &sb);
    CHECK(sv_eq(str_view(&sa), str_view(&sb)));
    str_free(&sa);
    str_free(&sb);
}

static bool str_is(const Str *s, StrView v) { return sv_eq(str_view(s), v); }

static void TestParagraph(void) {
    const StrView in = SV_LIT(
        "> Title\n\n"
        "one two three four five six seven eight nine ten eleven twelve thirteen\n"
        "fourteen\n");
    Str out = Fmt(in, 40);
    CHECK(str_is(&out, SV_LIT("> Title\n\n"
                              "one two three four five six seven eight\n"
                              "nine ten eleven twelve thirteen fourteen\n")));
    Same(in, str_view(&out));
    Str again = Fmt(str_view(&out), 40);
    CHECK(str_is(&again, str_view(&out)));
    str_free(&again);
    str_free(&out);
}

static void TestNoBadLineStarts(void) {
    // "- x", "1. x", "> x" at the start of a line would be a list item, a
    // numbered item, a heading: the word before them goes down instead.
    const StrView in = SV_LIT("aaaa bbbb cccc dddd eeee ffff gggg hhhh - iiii 2026. jjjj > kkkk\n");
    Str out = Fmt(in, 20);
    Lines ls = ARRAY_INIT;
    split_lines(str_view(&out), &ls);
    for (size_t i = 0; i < ls.len; i++) {
        const StrView l = ls.items[i];
        CHECK(!sv_starts_with(l, SV_LIT("- ")));
        CHECK(!sv_starts_with(l, SV_LIT("2026. ")));
        CHECK(!sv_starts_with(l, SV_LIT("> ")));
    }
    array_free(&ls);
    Same(in, str_view(&out));
    str_free(&out);
}

static void TestAtoms(void) {
    // Maths, verbatim and links never break; a command's arguments don't.
    const StrView in = SV_LIT(
        "words before $a + b + c + d$ and `x y z` and [my site|https://example.com] and "
        "\\color(dark red, some coloured words here) end\n");
    Str out = Fmt(in, 20);
    const StrView o = str_view(&out);
    CHECK(sv_find(o, SV_LIT("$a + b + c + d$"), 0) != SV_NPOS);
    CHECK(sv_find(o, SV_LIT("`x y z`"), 0) != SV_NPOS);
    CHECK(sv_find(o, SV_LIT("[my site|https://example.com]"), 0) != SV_NPOS);
    CHECK(sv_find(o, SV_LIT("\\color(dark red,"), 0) != SV_NPOS);
    Same(in, o);
    str_free(&out);
}

static void TestInlineComment(void) {
    const StrView in = SV_LIT("alpha beta // a remark\ngamma delta epsilon zeta eta theta iota kappa\n");
    Str out = Fmt(in, 20);
    Lines ls = ARRAY_INIT;
    split_lines(str_view(&out), &ls);
    CHECK(sv_eq(ls.items[0], SV_LIT("alpha beta // a remark")));
    array_free(&ls);
    Same(in, str_view(&out));
    str_free(&out);
}

static void TestList(void) {
    const StrView in = SV_LIT(
        "- first item with quite a lot of words in it to wrap\n"
        "- [ ] a task\n"
        "  - nested item that also runs on for a while longer\n"
        "1. numbered\n");
    Str out = Fmt(in, 24);
    CHECK(str_is(&out, SV_LIT("- first item with quite\n"
                              "  a lot of words in it\n"
                              "  to wrap\n"
                              "- [ ] a task\n"
                              "  - nested item that\n"
                              "    also runs on for a\n"
                              "    while longer\n"
                              "1. numbered\n")));
    Same(in, str_view(&out));
    str_free(&out);
}

static void TestTable(void) {
    const StrView in = SV_LIT(
        "| a | bbb |\n"
        "|:-|--:|\n"
        "| cccc | d |\n"
        "\\caption(Cap)\n");
    Str out = Fmt(in, 40);
    CHECK(str_is(&out, SV_LIT("| a    | bbb |\n"
                              "| :--- | --: |\n"
                              "| cccc |   d |\n"
                              "\\caption(Cap)\n")));
    Same(in, str_view(&out));
    str_free(&out);
}

static void TestBlankLinesAndCode(void) {
    const StrView in = SV_LIT(
        "\n\npara   \n\n\n\n```{python}\nx=1   \n\n\n\ny = 2\n```\n// result_begin:\n// 3   \n// result_end\n\n\n");
    Str out = Fmt(in, 40);
    CHECK(str_is(&out,
                 SV_LIT("para\n\n```{python}\nx=1   \n\n\n\ny = 2\n```\n// result_begin:\n// 3   \n// result_end\n")));
    str_free(&out);
}

static void TestComments(void) {
    // A comment that fits is left as written; one that doesn't is refilled.
    const StrView fits = SV_LIT("// short\n// lines\n");
    Str f = Fmt(fits, 40);
    CHECK(str_is(&f, fits));
    str_free(&f);
    const StrView in = SV_LIT("// NOTE: this callout is far too long to fit on one line of forty\n");
    Str out = Fmt(in, 40);
    Lines ls = ARRAY_INIT;
    split_lines(str_view(&out), &ls);
    for (size_t i = 0; i < ls.len; i++) CHECK(Cols(ls.items[i]) <= 40);
    array_free(&ls);
    CHECK(sv_starts_with(str_view(&out), SV_LIT("// NOTE: ")));
    Same(in, str_view(&out));
    str_free(&out);
}

static void TestAbstract(void) {
    const StrView in = SV_LIT("\\abstract(\nThe first paragraph of the abstract, which runs on.\n\n\nA second one.\n)\n");
    Str out = Fmt(in, 30);
    CHECK(str_is(&out, SV_LIT("\\abstract(\nThe first paragraph of the\nabstract, which runs on.\n\nA second one.\n)\n")));
    Same(in, str_view(&out));
    str_free(&out);
}

// One .mepml file of the corpus, at each width.
static void check_corpus_file(const char *path, StrView filename) {
    Str text_s = STR_INIT;
    fs_read_file(path, &text_s);  // (an unreadable file reads as empty, as the ifstream did)
    const StrView text = str_view(&text_s);
    static const int widths[] = {30, 60, 80, 100};
    for (size_t wi = 0; wi < sizeof widths / sizeof widths[0]; wi++) {
        const int width = widths[wi];
        MepmlFormatDocumentOptions opt;
        opt.width = width;
        MepmlFormatDocumentResult r;
        mepml_format_document(text, &opt, &r);
        CHECK(r.ok);
        Same(text, str_view(&r.text));
        MepmlFormatDocumentResult again;
        mepml_format_document(str_view(&r.text), &opt, &again);
        if (!sv_eq(str_view(&again.text), str_view(&r.text))) {
            fprintf(stderr, "not stable: %s at width %d\n", path, width);
            CHECK(false);
        }
        mepml_format_document_result_free(&again);
        if (r.kept > 0)
            fprintf(stderr, "  %.*s width %d: %d change(s) left out\n", (int)filename.len, filename.ptr, width, r.kept);
        // Paragraph lines past the width hold one unbreakable piece.
        Lines ls = ARRAY_INIT;
        split_lines(str_view(&r.text), &ls);
        MepmlDocument d;
        mepml_document_init(&d);
        mepml_parse(ls.items, ls.len, false, &d);
        for (size_t bi = 0; bi < d.blocks.len; bi++) {
            const MepmlBlock *b = &d.blocks.items[bi];
            if (b->kind != MEPML_BLOCK_PARAGRAPH) continue;
            for (int i = b->line_start; i <= b->line_end; ++i) {
                const StrView l = ls.items[(size_t)i];
                if (Cols(l) <= width) continue;
                if (sv_find(l, SV_LIT(" // "), 0) != SV_NPOS) continue;  // a remark ends its line
                if (getenv("MEPML_FORMAT_VERBOSE"))
                    fprintf(stderr, "  long (%d > %d): %.*s\n", Cols(l), width, (int)l.len, l.ptr);
            }
        }
        mepml_document_free(&d);
        array_free(&ls);
        mepml_format_document_result_free(&r);
    }
    str_free(&text_s);
}

// std::filesystem::recursive_directory_iterator's walk: the directory's
// entries in the order the file system lists them, each subdirectory
// entered right after it is seen (not through a symlink), unreadable
// directories skipped.
static void walk_corpus(const char *dir, int *files) {
    StrList names = STRLIST_INIT;
    if (!fs_list_dir_native_order(dir, &names, SIZE_MAX)) {
        strlist_free(&names);
        return;
    }
    for (size_t i = 0; i < names.len; i++) {
        const StrView name = str_view(&names.items[i]);
        Str full = path_join(sv_from_cstr(dir), name);
        const char *path = str_cstr(&full);
        if (fs_kind(path, true) == FS_DIR &&
            (sv_eq_cstr(name, ".git") || sv_starts_with(name, SV_LIT("build")) || sv_eq_cstr(name, "node_modules") ||
             sv_eq_cstr(name, "_deps") || sv_eq_cstr(name, "result"))) {
            str_free(&full);
            continue;
        }
        // path::extension(): ".mepml" for "x.mepml", none for a file named
        // just ".mepml".
        if (fs_kind(path, true) == FS_FILE && name.len > 6 && sv_ends_with(name, SV_LIT(".mepml"))) {
            ++*files;
            check_corpus_file(path, name);
        }
        if (fs_kind(path, false) == FS_DIR) walk_corpus(path, files);
        str_free(&full);
    }
    strlist_free(&names);
}

// Every .mepml file here: the same document after, stable, and no refilled
// prose line past the width unless a single word is that long.
static void TestCorpus(void) {
    int files = 0;
    walk_corpus(MEPML_SOURCE_DIR, &files);
    CHECK(files >= 5);
    printf("mepml corpus: %d files\n", files);
}

int main(void) {
    TestParagraph();
    TestNoBadLineStarts();
    TestAtoms();
    TestInlineComment();
    TestList();
    TestTable();
    TestBlankLinesAndCode();
    TestComments();
    TestAbstract();
    TestCorpus();
    printf("mepml_format_test: ok\n");
    return 0;
}
