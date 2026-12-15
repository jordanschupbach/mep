// Windowless checks for the COBOL analysis API.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/mem.h"
#include "base/thread.h"
#include "cobol_lsp.h"

#ifdef _WIN32
#include <process.h>
#define getpid _getpid
static int setenv(const char *key, const char *value, int overwrite) {
    (void)overwrite;
    return _putenv_s(key, value);
}
static int unsetenv(const char *key) { return _putenv_s(key, ""); }
#define PATH_LIST_SEPARATOR ";"
#else
#include <unistd.h>
#define PATH_LIST_SEPARATOR ":"
#endif

static int g_checks;

static void Check(bool ok, const char *expr, int line) {
    g_checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}
#define CHECK(c) Check((c), #c, __LINE__)

typedef void (*CleanupFn)(void *);

typedef struct Cleanup {
    CleanupFn free_value;
    void *value;
} Cleanup;

static ARRAY(Cleanup) cleanups;

static void defer(CleanupFn destroy, void *value) {
    array_push(&cleanups, ((Cleanup){destroy, value}));
}

static void clean_to(size_t mark) {
    while (cleanups.len > mark) {
        Cleanup cleanup = array_pop(&cleanups);
        cleanup.free_value(cleanup.value);
    }
}

// Track owned results until the end of the test group. Views into them remain valid.
#define KEEP_RESULT(type, name, destroy) \
    static void free_##name(void *ptr) { destroy(ptr); free(ptr); } \
    static type keep_##name(type value) { \
        type *saved = xmalloc(sizeof(*saved)); \
        *saved = value; \
        defer(free_##name, saved); \
        return value; \
    }

typedef ARRAY(StrView) Views;

static void destroy_uses(CobolLspUses *list) { array_free(list); }
static void destroy_folds(CobolLspFoldRanges *list) { array_free(list); }
KEEP_RESULT(Str, str, str_free)
KEEP_RESULT(StrList, list, strlist_free)
KEEP_RESULT(CobolLspDocText, doc_text, cobol_lsp_doc_free)
KEEP_RESULT(CobolLspReports, reports, cobol_lsp_reports_free)
KEEP_RESULT(CobolLspUses, uses, destroy_uses)
KEEP_RESULT(CobolLspEdits, edits, cobol_lsp_edits_free)
KEEP_RESULT(CobolLspCompletionList, completions, cobol_lsp_completions_free)
KEEP_RESULT(CobolLspSignature, signature, cobol_lsp_signature_free)
KEEP_RESULT(CobolLspOutline, outline, cobol_lsp_outline_free)
KEEP_RESULT(CobolLspFoldRanges, folds, destroy_folds)

static bool EQ(StrView view, const char *text) { return sv_eq_cstr(view, text); }
static bool Contains(Str text, const char *needle) {
    return sv_find(str_view(&text), sv_from_cstr(needle), 0) != SV_NPOS;
}

static const char *Path(const char *parent, const char *child) {
    Str path = keep_str(path_join(sv_from_cstr(parent), sv_from_cstr(child)));
    return str_cstr(&path);
}

static Views Lines(StrView text) {
    Views result = {0};
    StrView line;
    while (sv_split_next(&text, '\n', &line)) array_push(&result, line);
    defer(free, result.items);
    return result;
}

static Views L(const char *text) { return Lines(sv_from_cstr(text)); }

static Views ListViews(StrList list) {
    Views views = {0};
    for (size_t i = 0; i < list.len; i++) array_push(&views, str_view(&list.items[i]));
    defer(free, views.items);
    return views;
}

static void release_document(void *doc) { cobol_lsp_document_free(doc); }

static const CobolLspSourceDocument *Analyze(Views text, const char *path, const StrView *includes, size_t count) {
    CobolLspSourceDocument *doc = cobol_lsp_document_parse(text.items, text.len, sv_from_cstr(path), includes, count);
    defer(release_document, doc);
    return doc;
}

static const CobolLspSourceDocument *AnalyzeFile(Views text, const char *path) {
    return Analyze(text, path, NULL, 0);
}

static const CobolLspSourceDocument *AnalyzeText(Views text) { return AnalyzeFile(text, ""); }

static CobolLspDocText SplitDoc(const StrView *lines, size_t count) {
    return keep_doc_text(cobol_lsp_split_doc(lines, count));
}

static CobolLspHoverResult Hover(const CobolLspSourceDocument *doc, int line, int col) {
    CobolLspHoverResult hover = cobol_lsp_hover(doc, line, col);
    keep_str(hover.text);
    return hover;
}
static CobolLspReports Diagnostics(const CobolLspSourceDocument *doc) { return keep_reports(cobol_lsp_diagnostics(doc)); }
static CobolLspCompletionList Complete(const CobolLspSourceDocument *doc, int line, int col) {
    return keep_completions(cobol_lsp_completions(doc, line, col));
}
static CobolLspSignature Signature(const CobolLspSourceDocument *doc, int line, int col) {
    return keep_signature(cobol_lsp_signature_at(doc, line, col));
}
static CobolLspEdits Format(Views lines, int first, int last, Str *error) {
    return keep_edits(cobol_lsp_format(lines.items, lines.len, first, last, error));
}

static void WriteFile(const char *path, const char *text) {
    Str parent = str_from(path_dirname(sv_from_cstr(path)));
    if (!fs_mkdir_p(str_cstr(&parent)) || !fs_write_file(path, sv_from_cstr(text))) abort();
    str_free(&parent);
}

static const char *Canonical(const char *path) {
    Str result = STR_INIT;
    if (!fs_weakly_canonical(path, &result)) abort();
    keep_str(result);
    return str_cstr(&result);
}

static CobolSourceFormat *Formats(Views lines) {
    CobolSourceFormat *formats = xcalloc(lines.len, sizeof(*formats));
    cobol_line_formats(lines.items, lines.len, formats);
    defer(free, formats);
    return formats;
}

typedef struct ItemRef {
    const CobolLspUnitItem *item;
    StrView parent;
} ItemRef;
typedef ARRAY(ItemRef) ItemRefs;

static ItemRefs Items(const CobolLspSourceDocument *doc) {
    ItemRefs out = {0};
    for (size_t i = 0; i < doc->units.len; i++) {
        const CobolLspParsedUnit *unit = &doc->units.items[i]->parsed;
        for (size_t j = 0; j < unit->items.len; j++) {
            const CobolLspUnitItem *item = &unit->items.items[j];
            StrView parent = item->parent < 0 ? (StrView){0} : unit->items.items[item->parent].name;
            array_push(&out, ((ItemRef){item, parent}));
        }
    }
    defer(free, out.items);
    return out;
}

static bool Matches(StrList list, const StrView *expected, size_t count) {
    if (list.len != count) return false;
    for (size_t i = 0; i < count; i++) {
        if (!sv_eq(str_view(&list.items[i]), expected[i])) return false;
    }
    return true;
}

static Str ResolveCopy(const char *name, StrList dirs) {
    Views views = ListViews(dirs);
    return keep_str(cobol_lsp_resolve_copy(sv_from_cstr(name), views.items, views.len));
}



static StrView value_view(Str value) { return str_view(&value); }
static StrView view_identity(StrView value) { return value; }
#define EQUAL(value, expected) EQ(_Generic((value), Str: value_view, StrView: view_identity)(value), (expected))
#define DOC(...) SplitDoc((const StrView[]){__VA_ARGS__}, sizeof((const StrView[]){__VA_ARGS__}) / sizeof(StrView))
#define MATCHES(list, ...) Matches((list), (const StrView[]){__VA_ARGS__}, sizeof((const StrView[]){__VA_ARGS__}) / sizeof(StrView))

static CobolLineInfo Classify(const char *text, CobolSourceFormat format) {
    return cobol_classify_line(sv_from_cstr(text), format);
}

static bool DocComment(const char *text, StrView *body) {
    return cobol_doc_comment_text(sv_from_cstr(text), body);
}

// rosetta's datamunge.cpy, fixed format (`*>` in columns 7-8).
static const char *const kDatamunge =
    "      *> Generated by rosetta. Do not edit.\n"
    "      *>> Status of the last call.\n"
    "       01 DM-STATUS.\n"
    "      *>> 0 when the call succeeded.\n"
    "          05 DM-STATUS-CODE USAGE BINARY-LONG SIGNED.\n"
    "             88 DM-STATUS-OK VALUE 0.\n"
    "             88 DM-STATUS-RANGE VALUE 2.\n"
    "          05 DM-STATUS-KIND USAGE BINARY-LONG SIGNED.\n"
    "          05 DM-STATUS-LENGTH USAGE BINARY-LONG SIGNED.\n"
    "          05 DM-STATUS-MESSAGE PIC X(256).\n"
    "      *>> datamunge::Alternative::Less\n"
    "       78 DM-ALTERNATIVE-LESS VALUE 0.\n"
    "\n"
    "      *>> datamunge::cluster::KMeans::fit(const std::vector<double> &X, int k = 3) -> void\n"
    "      *>> CALL \"dm_kmeans_fit\" USING DM-KMEANS-FIT DM-STATUS\n"
    "      *>>\n"
    "      *>> Fits k-means to the data.\n"
    "      *>>\n"
    "      *>> Lloyd's algorithm, `k` random starts.\n"
    "       01 DM-KMEANS-FIT.\n"
    "      *>> KMeans handle.\n"
    "          05 DM-KMEANS-FIT-SELF USAGE BINARY-DOUBLE UNSIGNED.\n"
    "      *>> Arguments sent: 1 to 2 (C++ defaults fill the rest).\n"
    "          05 DM-KMEANS-FIT-GIVEN USAGE BINARY-LONG SIGNED VALUE 1.\n"
    "      *>> X (std::vector<double>: VECTOR-DOUBLE handle): The data.\n"
    "          05 DM-KMEANS-FIT-X USAGE BINARY-DOUBLE UNSIGNED.\n"
    "      *>> k (int, default 3): Number of clusters.\n"
    "          05 DM-KMEANS-FIT-K USAGE BINARY-LONG SIGNED.\n"
    "\n"
    "      *>> datamunge::cluster::KMeans::KMeans(int seed)\n"
    "      *>> CALL \"dm_kmeans_new\" USING DM-KMEANS-NEW DM-STATUS\n"
    "      *>>\n"
    "      *>> k-means clustering.\n"
    "       01 DM-KMEANS-NEW.\n"
    "      *>> seed (int): Random seed.\n"
    "          05 DM-KMEANS-NEW-SEED USAGE BINARY-LONG SIGNED.\n"
    "      *>> The new KMeans handle.\n"
    "          05 DM-KMEANS-NEW-RESULT USAGE BINARY-DOUBLE UNSIGNED.\n"
    // 38: the generic handle record, three CALLs, one wrapped.
    "      *>> Any handle: object, container or function.\n"
    "      *>> CALL \"dm_close\" USING DM-HANDLE DM-STATUS (destroys its\n"
    "      *>>   object; closing twice is harmless)\n"
    "      *>> CALL \"dm_handle_type\" USING DM-HANDLE DM-STATUS (sets -TYPE)\n"
    "      *>> CALL \"dm_handle_open\" USING DM-HANDLE DM-STATUS (sets -OPEN)\n"
    "       01 DM-HANDLE.\n"                                                   // 43
    "      *>> The handle.\n"
    "          05 DM-HANDLE-SELF USAGE BINARY-DOUBLE UNSIGNED.\n"
    // 46: an enum, documented once above its first constant.
    "      *>> C++ enum datamunge::Kind (KIND fields).\n"
    "      *>>\n"
    "      *>> Shape kinds.\n"
    "       78 DM-KIND-CIRCLE VALUE 0.\n"                                      // 49
    "       78 DM-KIND-SQUARE VALUE 1.\n"                                      // 50
    // 51: a field record: _get and _set.
    "      *>> datamunge::Square::side\n"
    "      *>> CALL \"dm_square_side_get\" USING DM-SQUARE-SIDE DM-STATUS\n"
    "      *>> CALL \"dm_square_side_set\" USING DM-SQUARE-SIDE DM-STATUS\n"
    "       01 DM-SQUARE-SIDE.\n"                                              // 54
    "      *>> Self: the SQUARE handle.\n"
    "          05 DM-SQUARE-SIDE-SELF USAGE BINARY-DOUBLE UNSIGNED.\n"
    "      *>> side (double): the value get reads and set writes.\n"
    "          05 DM-SQUARE-SIDE-VALUE USAGE COMP-2.\n"
    // 59: a -TABLE record, its CALL lines wrapped, a field spread over two lines, an OCCURS table.
    "      *>> Copies VECTOR-DOUBLE elements to or from a COBOL table of up\n"
    "      *>>   to 1000 entries.\n"
    "      *>> CALL \"dm_vector_double_from_table\" USING\n"
    "      *>>   DM-VECTOR-DOUBLE-TABLE DM-STATUS (sets -SELF to a new one\n"
    "      *>>   holding the -COUNT items)\n"
    "      *>> CALL \"dm_vector_double_to_table\" USING DM-VECTOR-DOUBLE-TABLE\n"
    "      *>>   DM-STATUS (copies elements from -START)\n"
    "       01 DM-VECTOR-DOUBLE-TABLE.\n"                                      // 66
    "      *>> The number of -ITEM entries used.\n"
    "          05 DM-VECTOR-DOUBLE-TABLE-COUNT USAGE BINARY-LONG SIGNED VALUE\n"
    "              0.\n"
    "          05 DM-VECTOR-DOUBLE-TABLE-ITEMS OCCURS 0 TO 1000 TIMES\n"
    "              DEPENDING ON DM-VECTOR-DOUBLE-TABLE-COUNT.\n"
    "      *>> An element: double.\n"
    "            10 DM-VECTOR-DOUBLE-TABLE-ITEM USAGE COMP-2.\n"            // 73
    "       COPY \"datamunge-callbacks.cpy\".\n";

// Free format, sequence-less, `*>>` at any indentation; reached through a nested COPY.
static const char *const kCallbacks =
    ">>SOURCE FORMAT IS FREE\n"
    "*> Callback argument records.\n"
    "  *>> Arguments of a double(double) callback.\n"
    "01 DM-FN-DOUBLE-OF-DOUBLE.\n"
    "    *>> The argument.\n"
    "    05 DM-FN-DOUBLE-OF-DOUBLE-ARG-1 USAGE COMP-2.\n"
    "    *>> What the callback returns.\n"
    "    05 DM-FN-DOUBLE-OF-DOUBLE-RESULT USAGE COMP-2.\n"
    "*>> Set non-zero to raise.\n"
    "01 DM-CALLBACK-STATUS.\n"
    "    05 DM-CALLBACK-STATUS-CODE USAGE BINARY-LONG SIGNED.\n"
    // The record of a program C++ calls: PROCEDURE DIVISION USING, no CALL.
    "  *>> datamunge::Shape::area() const -> double\n"
    "  *>> PROCEDURE DIVISION USING DM-SHAPE-AREA-ARGS DM-CALLBACK-STATUS\n"
    "  *>>\n"
    "  *>> The record of a COBOL program that C++ calls (the COBOL\n"
    "  *>>   override of datamunge::Shape::area).\n"
    "01 DM-SHAPE-AREA-ARGS.\n"
    "    *>> Result (double): double.\n"
    "    05 DM-SHAPE-AREA-ARGS-RESULT USAGE COMP-2.\n";

// Free format, several programs, COPY in WORKING-STORAGE and in LINKAGE --
// the shape of rosetta's tests/test_cobol_full.cob.
static const char *const kFullProgram =
    "*> Runtime tests of the full COBOL API.\n"                                     // 0
    "IDENTIFICATION DIVISION.\n"                                                    // 1
    "PROGRAM-ID. FULL.\n"                                                           // 2
    "DATA DIVISION.\n"                                                              // 3
    "WORKING-STORAGE SECTION.\n"                                                    // 4
    "COPY \"datamunge.cpy\".\n"                                                     // 5
    "01 T-I USAGE BINARY-LONG SIGNED.\n"                                            // 6
    "PROCEDURE DIVISION.\n"                                                         // 7
    "    MOVE 3 TO DM-SQUARE-SIDE-VALUE\n"                                          // 8
    "    CALL \"dm_square_side_set\" USING DM-SQUARE-SIDE DM-STATUS\n"              // 9
    "    MOVE DM-KIND-SQUARE TO T-I\n"                                              // 10
    "    IF DM-STATUS-MESSAGE(1:DM-STATUS-LENGTH) = SPACES\n"                       // 11
    "        DISPLAY \"ok\"\n"                                                       // 12
    "    END-IF\n"                                                                  // 13
    "    CALL \"dm_vector_double_to_table\" USING DM-VECTOR-DOUBLE-TABLE DM-STATUS\n"  // 14
    "    COMPUTE T-I = DM-VECTOR-DOUBLE-TABLE-ITEM(3) * 2\n"                        // 15
    "    CALL \"dm_handle_open\" USING DM-HANDLE DM-STATUS\n"                       // 16
    "    STOP RUN.\n"                                                               // 17
    "END PROGRAM FULL.\n"                                                           // 18
    "\n"                                                                            // 19
    "*> Shape::area override.\n"                                                    // 20
    "IDENTIFICATION DIVISION.\n"                                                    // 21
    "PROGRAM-ID. MY-AREA.\n"                                                        // 22
    "DATA DIVISION.\n"                                                              // 23
    "LINKAGE SECTION.\n"                                                            // 24
    "COPY \"datamunge-callbacks.cpy\".\n"                                           // 25
    "PROCEDURE DIVISION USING DM-SHAPE-AREA-ARGS DM-CALLBACK-STATUS.\n"             // 26
    "    MOVE 42 TO DM-SHAPE-AREA-ARGS-RESULT\n"                                    // 27
    "    GOBACK.\n"                                                                 // 28
    "END PROGRAM MY-AREA.\n";                                                       // 29

// A program using them, fixed format with sequence numbers in columns 1-6.
static const char *const kProgram =
    "000100 IDENTIFICATION DIVISION.\n"                                       // 0
    "000200 PROGRAM-ID. KMDEMO.\n"                                            // 1
    "000300 DATA DIVISION.\n"                                                 // 2
    "000400 WORKING-STORAGE SECTION.\n"                                       // 3
    "000500     COPY datamunge.\n"                                            // 4
    "000600*>> How many clusters to ask for.\n"                               // 5
    "000700 77 WS-K PIC 9(4) VALUE 3.\n"                                      // 6
    "000800 PROCEDURE DIVISION.\n"                                            // 7
    "000900*>> Entry point.\n"                                                // 8
    "001000 MAIN-PARA.\n"                                                     // 9
    "001100     MOVE WS-K TO DM-KMEANS-FIT-K\n"                               // 10
    "001200     CALL \"dm_kmeans_fit\" USING DM-KMEANS-FIT DM-STATUS\n"       // 11
    "001300     IF NOT DM-STATUS-OK\n"                                        // 12
    "001400         DISPLAY DM-STATUS-MESSAGE\n"                              // 13
    "001500     END-IF\n"                                                     // 14
    "001600     PERFORM CLEANUP\n"                                            // 15
    "001700     STOP RUN.\n"                                                  // 16
    "001800 CLEANUP.\n"                                                       // 17
    "001900     DISPLAY \"done\" *> trailing comment\n"                      // 18
    "002000     .\n";                                                         // 19

typedef struct Fixture {
    const char *root, *program, *copydir;
} Fixture;

static Fixture MakeFixture(void) {
    Str tmp = STR_INIT;
    fs_temp_dir(&tmp);
    Str dirname = str_printf("mep-cobol-lsp-test-%ld", (long)getpid());
    const char *root = Path(str_cstr(&tmp), str_cstr(&dirname));
    str_free(&tmp);
    str_free(&dirname);
    fs_remove_all(root);
    const Fixture f = {root, Path(root, "src/kmdemo.cob"), Path(root, "build/cobol/copybooks")};
    WriteFile(Path(f.copydir, "datamunge.cpy"), kDatamunge);
    WriteFile(Path(f.copydir, "datamunge-callbacks.cpy"), kCallbacks);
    WriteFile(f.program, kProgram);
    return f;
}

static void TestLineStructure(void) {
    // Fixed format: column 7 indicator, sequence area, floating comment.
    CobolLineInfo i = Classify("000100*comment", COBOL_FORMAT_FIXED);
    CHECK(i.comment_line && i.comment_start == 6);
    i = Classify("       01 X PIC X. *> note", COBOL_FORMAT_FIXED);
    CHECK(!i.comment_line && i.code_start == 7 && i.comment_start == 19 && i.code_end == 19);
    i = Classify("       DISPLAY \"a *> b\"", COBOL_FORMAT_FIXED);
    CHECK(i.comment_start == -1);  // `*>` inside a literal is not a comment
    i = Classify("      *>> doc", COBOL_FORMAT_FIXED);
    CHECK(i.comment_line);
    i = Classify("  *> free comment", COBOL_FORMAT_FREE);
    CHECK(i.comment_line && i.comment_start == 2);
    i = Classify("       >>SOURCE FORMAT IS FREE", COBOL_FORMAT_FIXED);
    CHECK(i.directive);

    // Format detection: default fixed, free when code sits in the sequence area, directives switch.
    CobolSourceFormat *f = Formats(L("       IDENTIFICATION DIVISION.\n000200 PROGRAM-ID. X."));
    CHECK(f[0] == COBOL_FORMAT_FIXED && f[1] == COBOL_FORMAT_FIXED);
    f = Formats(L("IDENTIFICATION DIVISION.\nPROGRAM-ID. X."));
    CHECK(f[0] == COBOL_FORMAT_FREE);
    f = Formats(L("       >>SOURCE FORMAT FREE\nIDENTIFICATION DIVISION.\n>>SOURCE FIXED\n       X."));
    CHECK(f[0] == COBOL_FORMAT_FIXED && f[1] == COBOL_FORMAT_FREE && f[3] == COBOL_FORMAT_FIXED);

    // Doc comments: fixed, free, behind a sequence number; `*>` alone is not one.
    StrView t;
    CHECK(DocComment("      *>> KMeans handle.", &t) && EQUAL(t, "KMeans handle."));
    CHECK(DocComment("*>> free", &t) && EQUAL(t, "free"));
    CHECK(DocComment("    *>>   indented body", &t) && EQUAL(t, "  indented body"));
    CHECK(DocComment("000600*>> numbered", &t) && EQUAL(t, "numbered"));
    CHECK(DocComment("      *>>", &t) && (t.len == 0));
    CHECK(!DocComment("      *> plain comment", &t));
    CHECK(!DocComment("       01 X.", &t));
}

static void TestDocBlocks(void) {
    const CobolLspDocText d = DOC(SV_LIT("datamunge::f(int k) -> void"), SV_LIT("CALL \"dm_f\" USING DM-F DM-STATUS"), SV_LIT(""),
                                                 SV_LIT("Does f."), SV_LIT(""), SV_LIT("More."));
    CHECK(d.signature.len == 1 && EQUAL(d.signature.items[0], "datamunge::f(int k) -> void"));
    CHECK(EQUAL(d.calls.items[0].name, "dm_f") && EQUAL(d.calls.items[0].line, "CALL \"dm_f\" USING DM-F DM-STATUS"));
    CHECK(d.body.len == 3 && EQUAL(d.body.items[0], "Does f.") && EQUAL(d.body.items[2], "More."));
    const CobolLspDocText plain = DOC(SV_LIT("k (int, default 3): Number of clusters."));
    CHECK(!plain.calls.len && (plain.signature.len == 0) && plain.body.len == 1);

    // Attachment, both formats, in one unit->
    const CobolLspSourceDocument *fixed = AnalyzeText(L(kDatamunge));
    bool fit = false, k = false, ok88 = false, less = false;
    const ItemRefs fixed_items = Items(fixed);
    for (size_t j = 0; j < fixed_items.len; j++) {
        const ItemRef entry = fixed_items.items[j];
        const CobolLspUnitItem *it = entry.item;
        if (EQUAL(it->name, "DM-KMEANS-FIT")) {
            fit = it->level == 1 && EQUAL(it->call_name, "dm_kmeans_fit") && it->doc.len == 6 && it->line == 19;
        }
        if (EQUAL(it->name, "DM-KMEANS-FIT-K")) {
            k = it->level == 5 && EQUAL(entry.parent, "DM-KMEANS-FIT") && it->doc.len == 1 &&
                EQUAL(it->doc.items[0], "k (int, default 3): Number of clusters.");
        }
        if (EQUAL(it->name, "DM-STATUS-OK")) ok88 = it->level == 88 && EQUAL(entry.parent, "DM-STATUS-CODE") && (it->doc.len == 0);
        if (EQUAL(it->name, "DM-ALTERNATIVE-LESS")) less = it->level == 78 && it->doc.len == 1;
    }
    CHECK(fit && k && ok88 && less);
    const CobolLspSourceDocument *free = AnalyzeText(L(kCallbacks));
    bool arg = false, status = false;
    const ItemRefs free_items = Items(free);
    for (size_t j = 0; j < free_items.len; j++) {
        const ItemRef entry = free_items.items[j];
        const CobolLspUnitItem *it = entry.item;
        if (EQUAL(it->name, "DM-FN-DOUBLE-OF-DOUBLE-ARG-1")) arg = it->doc.len == 1 && EQUAL(it->doc.items[0], "The argument.");
        if (EQUAL(it->name, "DM-CALLBACK-STATUS")) status = it->doc.len == 1 && !entry.parent.len;
    }
    CHECK(arg && status);
    // An ordinary comment between a doc block and its entry does not break it; code does.
    const CobolLspSourceDocument *mixed = AnalyzeText(L("      *>> Doc for A.\n      *> not doc\n       01 A PIC X.\n       01 B PIC X."));
    const ItemRefs items = Items(mixed);
    CHECK(items.len == 2 && items.items[0].item->doc.len == 1 && (items.items[1].item->doc.len == 0));
}

static void TestCopyResolution(Fixture f) {
    unsetenv("COBCPY");
    unsetenv("COB_COPY_DIR");
    const CobolLspSourceDocument *doc = AnalyzeFile(L(kProgram), f.program);
    CobolLspReports diags = Diagnostics(doc);
    CHECK(diags.len == 1 && EQUAL(diags.items[0].code, "copy-not-found") && diags.items[0].range.line == 4);
    CHECK(!Hover(doc, 11, 20).found);

    // $COBCPY (':'-separated, a missing directory first).
    const Str cobcpy = keep_str(str_printf("%s%s%s", Path(f.root, "nowhere"), PATH_LIST_SEPARATOR, f.copydir));
    setenv("COBCPY", str_cstr(&cobcpy), 1);
    StrList dirs = keep_list(cobol_lsp_copy_dirs(sv_from_cstr(f.program), NULL, 0));
    CHECK(dirs.len == 3 && EQUAL(dirs.items[0], Path(f.root, "src")) && EQUAL(dirs.items[2], f.copydir));
    // The order: the file's directory, $COBCPY, then includeDirs (the Run Setup's -I), relative to the file.
    const char *absolute = Path(f.root, "opt/inc");
    const StrView includes[] = {sv_from_cstr(absolute), SV_LIT("../lib")};
    StrList ordered = keep_list(cobol_lsp_copy_dirs(sv_from_cstr(f.program), includes, 2));
    CHECK(ordered.len == 5 && EQUAL(ordered.items[1], Path(f.root, "nowhere")) && EQUAL(ordered.items[2], f.copydir) &&
          EQUAL(ordered.items[3], absolute) && EQUAL(ordered.items[4], Path(f.root, "lib")));
    CHECK(EQUAL(ResolveCopy("datamunge", dirs), Canonical(Path(f.copydir, "datamunge.cpy"))));
    CHECK(EQUAL(ResolveCopy("DATAMUNGE", dirs), Canonical(Path(f.copydir, "datamunge.cpy"))));
    CHECK(ResolveCopy("datamunge-callbacks.cpy", dirs).len != 0);
    CHECK(!ResolveCopy("nope", dirs).len);
    doc = AnalyzeFile(L(kProgram), f.program);
    CHECK((Diagnostics(doc).len == 0));
    int nested = 0;
    const ItemRefs nested_items = Items(doc);
    for (size_t j = 0; j < nested_items.len; j++) nested += EQ(nested_items.items[j].item->name, "DM-FN-DOUBLE-OF-DOUBLE");
    CHECK(nested == 1);  // datamunge.cpy's own COPY of the callbacks copybook was followed

    // includeDirs (cobc -I), relative to the document's directory, without $COBCPY.
    unsetenv("COBCPY");
    doc = Analyze(L(kProgram), f.program, (StrView[]){SV_LIT("../build/cobol/copybooks")}, 1);
    CHECK((Diagnostics(doc).len == 0));
    // The document's own directory.
    WriteFile(Path(f.root, "src/local.cpy"), "       01 LOCAL-REC PIC X.\n");
    doc = AnalyzeFile(L("       WORKING-STORAGE SECTION.\n       COPY local.\n"), f.program);
    CHECK((Diagnostics(doc).len == 0) && Hover(doc, 1, 13).found);
    setenv("COBCPY", f.copydir, 1);
}

static void TestHover(Fixture f) {
    const CobolLspSourceDocument *doc = AnalyzeFile(L(kProgram), f.program);

    // The CALL literal: the record's doc block, its declaration and fields.
    CobolLspHoverResult h = Hover(doc, 11, 20);
    printf("--- hover CALL \"dm_kmeans_fit\" ---\n%s\n", str_cstr(&h.text));
    CHECK(h.found && h.range.line == 11 && h.range.col == 16);
    CHECK(Contains(h.text, "```cpp\ndatamunge::cluster::KMeans::fit(const std::vector<double> &X, int k = 3) -> void\n```"));
    CHECK(Contains(h.text, "CALL \"dm_kmeans_fit\" USING DM-KMEANS-FIT DM-STATUS\n01 DM-KMEANS-FIT.\n```"));
    CHECK(Contains(h.text, "Fits k-means to the data.\n\nLloyd's algorithm"));
    CHECK(Contains(h.text, "- `DM-KMEANS-FIT-K` `USAGE BINARY-LONG SIGNED`: k (int, default 3): Number of clusters."));
    CHECK(Contains(h.text, "- `DM-KMEANS-FIT-GIVEN` `USAGE BINARY-LONG SIGNED VALUE 1`"));
    CHECK(Contains(h.text, "*datamunge.cpy:20*"));

    // The record name: the same hover.
    CobolLspHoverResult h2 = Hover(doc, 11, 45);
    CHECK(h2.found && sv_eq(str_view(&h2.text), str_view(&h.text)));

    // A field.
    h = Hover(doc, 10, 25);
    printf("--- hover DM-KMEANS-FIT-K ---\n%s\n", str_cstr(&h.text));
    CHECK(h.found && Contains(h.text, "```cobol\n05 DM-KMEANS-FIT-K USAGE BINARY-LONG SIGNED.\n```"));
    CHECK(Contains(h.text, "k (int, default 3): Number of clusters."));
    CHECK(Contains(h.text, "In `DM-KMEANS-FIT` (`CALL \"dm_kmeans_fit\"`)"));

    // An 88 condition and the field that carries 88s.
    h = Hover(doc, 12, 20);
    CHECK(h.found && Contains(h.text, "88 DM-STATUS-OK VALUE 0.") && Contains(h.text, "Condition on `DM-STATUS-CODE`, in `DM-STATUS`"));
    const CobolLspSourceDocument *status = AnalyzeFile(L("       COPY datamunge.\n       PROCEDURE DIVISION.\n           MOVE 0 TO DM-STATUS-CODE."), f.program);
    h = Hover(status, 2, 30);
    CHECK(h.found && Contains(h.text, "**Values**") && Contains(h.text, "- `DM-STATUS-OK` VALUE 0"));
    // A 78 constant.
    const CobolLspSourceDocument *cst = AnalyzeFile(L("       COPY datamunge.\n       PROCEDURE DIVISION.\n           MOVE DM-ALTERNATIVE-LESS TO X."), f.program);
    h = Hover(cst, 2, 20);
    CHECK(h.found && Contains(h.text, "78 DM-ALTERNATIVE-LESS VALUE 0.") && Contains(h.text, "datamunge::Alternative::Less"));

    // The program's own items: a 77 with its doc, and paragraphs.
    h = Hover(doc, 10, 17);
    CHECK(h.found && Contains(h.text, "77 WS-K PIC 9(4) VALUE 3.") && Contains(h.text, "How many clusters") &&
          Contains(h.text, "*line 7*"));
    h = Hover(doc, 15, 22);
    CHECK(h.found && Contains(h.text, "CLEANUP.") && Contains(h.text, "Paragraph"));
    h = Hover(doc, 9, 9);
    CHECK(h.found && Contains(h.text, "Entry point."));

    // COPY: the copybook and its records.
    h = Hover(doc, 4, 18);
    CHECK(h.found && Contains(h.text, "datamunge.cpy") && Contains(h.text, "`DM-KMEANS-FIT` `CALL \"dm_kmeans_fit\"`: Fits k-means"));

    // A CALL literal no doc block names still finds the record rosetta names after it->
    const CobolLspSourceDocument *byname = AnalyzeFile(L("       COPY datamunge.\n       PROCEDURE DIVISION.\n           CALL \"dm_status\" USING X."), f.program);
    CHECK(Hover(byname, 2, 20).found);
    // A literal elsewhere, a keyword, unknown names: nothing.
    CHECK(!Hover(doc, 18, 22).found);
    CHECK(!Hover(doc, 10, 12).found);
    CHECK(!Hover(doc, 18, 40).found);  // in the trailing comment
}

static void TestDefinition(Fixture f) {
    const CobolLspSourceDocument *doc = AnalyzeFile(L(kProgram), f.program);
    const char *cpy = Canonical(Path(f.copydir, "datamunge.cpy"));
    CobolLspDefinitionResult locs = cobol_lsp_definition(doc, 11, 20);  // CALL literal -> the 01 record
    CHECK(locs.found && EQUAL(locs.path, cpy) && locs.range.line == 19 && locs.range.col == 10);
    locs = cobol_lsp_definition(doc, 10, 25);  // field
    CHECK(locs.found && EQUAL(locs.path, cpy) && locs.range.line == 27);
    locs = cobol_lsp_definition(doc, 15, 22);  // paragraph, in this file
    CHECK(locs.found && !locs.path.len && locs.range.line == 17);
    locs = cobol_lsp_definition(doc, 4, 18);  // COPY name -> the file
    CHECK(locs.found && EQUAL(locs.path, cpy) && locs.range.line == 0);

    CobolLspUses refs = keep_uses(cobol_lsp_references(doc, 15, 22));
    CHECK(refs.len == 2 && refs.items[1].definition);
    Str error = STR_INIT;
    CobolLspEdits edits = keep_edits(cobol_lsp_rename(doc, 15, 22, SV_LIT("TIDY-UP"), &error));
    CHECK((error.len == 0) && edits.len == 2);
    keep_edits(cobol_lsp_rename(doc, 10, 25, SV_LIT("X"), &error));
    CHECK(error.len != 0);  // a copybook's name is not this file's to rename

    CobolLspSignature sig = Signature(doc, 11, 52);
    CHECK(sig.found && sig.params.len == 2 && EQUAL(sig.params.items[0], "DM-KMEANS-FIT") && sig.active_param == 1);
    str_free(&error);
}

static void TestCompletion(Fixture f) {
    // Inside the CALL literal: the programs the copybooks document.
    const CobolLspSourceDocument *doc = AnalyzeFile(L("       COPY datamunge.\n       PROCEDURE DIVISION.\n           CALL \"dm_km"), f.program);
    CobolLspCompletionList items = Complete(doc, 2, 22);
    CHECK(items.len == 2 && EQUAL(items.items[0].label, "dm_kmeans_fit") && EQUAL(items.items[1].label, "dm_kmeans_new"));
    CHECK(items.items[0].replace_start == 17 && items.items[0].replace_end == 22 && EQUAL(items.items[0].insert_text, "dm_kmeans_fit"));
    CHECK(EQUAL(items.items[0].detail, "USING DM-KMEANS-FIT DM-STATUS") && Contains(items.items[0].documentation, "Fits k-means"));
    // After CALL, before the quote: quoted names.
    doc = AnalyzeFile(L("       COPY datamunge.\n       PROCEDURE DIVISION.\n           CALL "), f.program);
    items = Complete(doc, 2, 16);
    CHECK(items.len == 9 && EQUAL(items.items[0].insert_text, "\"dm_close\"") && EQUAL(items.items[3].insert_text, "\"dm_kmeans_fit\""));
    // Every CALL line of a record is offered, each with its own USING.
    doc = AnalyzeFile(L("       COPY datamunge.\n       PROCEDURE DIVISION.\n           CALL \"dm_square_side_"), f.program);
    items = Complete(doc, 2, 32);
    CHECK(items.len == 2 && EQUAL(items.items[0].label, "dm_square_side_get") && EQUAL(items.items[1].label, "dm_square_side_set") &&
          EQUAL(items.items[1].detail, "USING DM-SQUARE-SIDE DM-STATUS"));

    // Record and field names, case-insensitive, then keywords.
    doc = AnalyzeFile(L("       COPY datamunge.\n       PROCEDURE DIVISION.\n           MOVE 1 TO dm-kmeans-fit-"), f.program);
    items = Complete(doc, 2, 35);
    bool k = false;
    for (size_t j = 0; j < items.len; j++) {
        const CobolLspCompletion *it = &items.items[j];
        k = k || (EQUAL(it->label, "DM-KMEANS-FIT-K") && it->kind == COBOL_LSP_COMPLETE_FIELD && it->replace_start == 21 &&
                  Contains(it->detail, "datamunge.cpy") && Contains(it->documentation, "Number of clusters"));
    }
    CHECK(items.len == 4 && k);
    doc = AnalyzeFile(L("       COPY datamunge.\n       PROCEDURE DIVISION.\n           MOVE 1 TO DM-KM"), f.program);
    items = Complete(doc, 2, 26);
    CHECK(items.len != 0 && EQUAL(items.items[0].label, "DM-KMEANS-FIT") && items.items[0].kind == COBOL_LSP_COMPLETE_STRUCT);
    doc = AnalyzeFile(L("       PROCEDURE DIVISION.\n           PERF"), f.program);
    items = Complete(doc, 1, 15);
    CHECK(items.len == 1 && EQUAL(items.items[0].label, "PERFORM") && items.items[0].kind == COBOL_LSP_COMPLETE_KEYWORD);
    // COPY offers the .cpy files on the search path.
    doc = AnalyzeFile(L("       WORKING-STORAGE SECTION.\n       COPY data"), f.program);
    items = Complete(doc, 1, 16);
    CHECK(items.len == 2 && EQUAL(items.items[0].label, "datamunge") && EQUAL(items.items[1].label, "datamunge-callbacks"));
}

static void TestOutline(Fixture f) {
    const CobolLspSourceDocument *doc = AnalyzeFile(L(kProgram), f.program);
    CobolLspOutline syms = keep_outline(cobol_lsp_symbols(doc));
    CHECK(syms.len == 3 && EQUAL(syms.items[0].name, "WS-K") && EQUAL(syms.items[1].name, "MAIN-PARA") && EQUAL(syms.items[2].name, "CLEANUP"));
    CHECK(syms.items[1].range.end_line == 16 && syms.items[2].range.end_line == 19);
    const CobolLspSourceDocument *book = AnalyzeText(L(kDatamunge));
    bool record_fold = false, doc_fold = false;
    const CobolLspFoldRanges folds = keep_folds(cobol_lsp_folds(book));
    for (size_t j = 0; j < folds.len; j++) {
        const CobolLspFoldRange fo = folds.items[j];
        record_fold = record_fold || (fo.start_line == 19 && fo.end_line == 27);
        doc_fold = doc_fold || (fo.start_line == 13 && fo.end_line == 18 && fo.comment);
    }
    CHECK(record_fold && doc_fold);
}

static void TestLineFormats(void) {
    // Code in the sequence area makes a file free format; a sequence number, or a word filling the
    // area with an indicator after it, does not.
    CobolSourceFormat *formats = Formats(L("000100 IDENTIFICATION DIVISION.\nrogerw     DISPLAY \"x\".\n000300     STOP RUN."));
    CHECK(formats[0] == COBOL_FORMAT_FIXED && formats[2] == COBOL_FORMAT_FIXED);
    formats = Formats(L("*> free\nIDENTIFICATION DIVISION.\n    STOP RUN."));
    CHECK(formats[0] == COBOL_FORMAT_FREE && formats[2] == COBOL_FORMAT_FREE);
    formats = Formats(L("       IDENTIFICATION DIVISION.\n      >>SOURCE FORMAT FREE\nMOVE 1 TO X."));
    CHECK(formats[0] == COBOL_FORMAT_FIXED && formats[1] == COBOL_FORMAT_FIXED && formats[2] == COBOL_FORMAT_FREE);
}

static void TestFormatting(void) {
    // One edit per changed line, the whole line replaced.
    const Views lines = L("       PROCEDURE DIVISION.\n       IF X\n       DISPLAY X\n       END-IF.");
    Str error = STR_INIT;
    CobolLspEdits edits = Format(lines, 0, -1, &error);
    CHECK((error.len == 0));
    CHECK(edits.len == 3);
    CHECK(edits.items[0].range.line == 1 && edits.items[0].range.col == 0 && edits.items[0].range.end_col == 11);
    CHECK(EQUAL(edits.items[0].replacement, "           IF X"));
    CHECK(EQUAL(edits.items[1].replacement, "               DISPLAY X"));
    CHECK(edits.items[2].range.line == 3 && EQUAL(edits.items[2].replacement, "           END-IF."));
    // A range: only its lines (formatted in the whole document's context).
    edits = Format(lines, 2, 2, &error);
    CHECK((error.len == 0) && edits.len == 1 && edits.items[0].range.line == 2);
    // Formatted text: no edits.
    Views done = L("       PROCEDURE DIVISION.\n       IF X\n       DISPLAY X\n       END-IF.");
    const CobolLspEdits all = Format(lines, 0, -1, &error);
    for (size_t j = 0; j < all.len; j++) {
        const CobolLspEdit *e = &all.items[j];
        done.items[e->range.line] = str_view(&e->replacement);
    }
    CHECK((Format(done, 0, -1, &error).len == 0) && (error.len == 0));
    // A refusal: no edits, the reason.
    edits = Format(L("000100 PROCEDURE DIVISION.\nDISPLAY-IT. DISPLAY 1."), 0, -1, &error);
    CHECK((edits.len == 0) && error.len != 0);
    str_free(&error);
}

static void TestRobustness(Fixture f) {
    // Every query on every prefix of a file must not crash.
    Str source = str_from_cstr(kProgram);
    str_append_cstr(&source, kDatamunge);
    str_append_cstr(&source, kCallbacks);
    str_append_cstr(&source, "      \"unterminated\n   01 .\n  88\n");
    for (size_t n = 0; n <= source.len; n += 3) {
        const size_t mark = cleanups.len;
        const Views lines = Lines(sv_sub(str_view(&source), 0, n));
        const CobolLspSourceDocument *doc = AnalyzeFile(lines, f.program);
        const int last = (int)lines.len - 1;
        const int col = (int)lines.items[last].len;
        Diagnostics(doc);
        Complete(doc, last, col);
        Hover(doc, last, col);
        Hover(doc, last, col > 0 ? col - 1 : 0);
        cobol_lsp_definition(doc, last, col);
        Signature(doc, last, col);
        keep_outline(cobol_lsp_symbols(doc));
        keep_folds(cobol_lsp_folds(doc));
        clean_to(mark);
    }
    str_free(&source);
}

static void TestUnwrap(void) {
    // Rosetta's continuation lines (two extra spaces) join the line they continue; not inside a fence,
    // not a nested list item, not across a blank line.
    const StrView doc[] = {SV_LIT("Solve it for"), SV_LIT("  real."), SV_LIT(""), SV_LIT("- MFEM: weak forms."), SV_LIT("  P1 intervals."),
                                          SV_LIT("  - nested"), SV_LIT("```cpp"), SV_LIT("auto x = f(1,"), SV_LIT("  2);"), SV_LIT("```"), SV_LIT("Done.")};
    const StrList u = keep_list(cobol_lsp_unwrap_doc(doc, sizeof(doc) / sizeof(*doc)));
    CHECK(u.len == 9 && EQUAL(u.items[0], "Solve it for real.") && EQUAL(u.items[2], "- MFEM: weak forms. P1 intervals.") && EQUAL(u.items[3], "  - nested") &&
          EQUAL(u.items[5], "auto x = f(1,") && EQUAL(u.items[6], "  2);") && EQUAL(u.items[8], "Done."));

    // Several CALL lines, wrapped; a summary head (not C++); body after the blank line.
    CobolLspDocText d = DOC(SV_LIT("Any handle."), SV_LIT("CALL \"x_close\" USING X-HANDLE X-STATUS (destroys its"),
                                           SV_LIT("  object)"), SV_LIT("CALL \"x_handle_type\" USING X-HANDLE X-STATUS"), SV_LIT(""), SV_LIT("Body."));
    CHECK(d.signature.len == 1 && EQUAL(d.signature.items[0], "Any handle.") && d.calls.len == 2);
    CHECK(EQUAL(d.calls.items[0].name, "x_close") && EQUAL(d.calls.items[0].line, "CALL \"x_close\" USING X-HANDLE X-STATUS (destroys its object)"));
    CHECK(EQUAL(d.calls.items[1].name, "x_handle_type") && EQUAL(d.calls.items[0].name, "x_close") && d.body.len == 1 && EQUAL(d.body.items[0], "Body."));
    // A CALL whose USING wraps onto the next line.
    d = DOC(SV_LIT("Copies."), SV_LIT("CALL \"x_from_table\" USING"), SV_LIT("  X-TABLE X-STATUS (sets -SELF)"));
    CHECK(d.calls.len == 1 && EQUAL(d.calls.items[0].line, "CALL \"x_from_table\" USING X-TABLE X-STATUS (sets -SELF)"));
    // The callbacks copybook: PROCEDURE DIVISION USING instead of CALL.
    d = DOC(SV_LIT("ns::Shape::area() const -> double"), SV_LIT("PROCEDURE DIVISION USING X-ARGS X-CALLBACK-STATUS"), SV_LIT(""),
                          SV_LIT("The record."));
    CHECK((d.calls.len == 0) && EQUAL(d.using_line, "PROCEDURE DIVISION USING X-ARGS X-CALLBACK-STATUS") &&
          d.signature.len == 1 && d.body.len == 1);
    // A CALL mentioned in the body is not a CALL line; a block with no head is all body.
    d = DOC(SV_LIT("C++ class ns::Shape. Close the handle with CALL"), SV_LIT("  \"x_close\"."));
    CHECK((d.calls.len == 0) && (d.signature.len == 0) && d.body.len == 1);
}

static void TestMultipleCalls(Fixture f) {
    const CobolLspSourceDocument *doc = AnalyzeFile(L(kFullProgram), Path(f.root, "src/full.cob"));
    CHECK((Diagnostics(doc).len == 0));
    bool handle = false, side = false, table = false;
    const ItemRefs doc_items = Items(doc);
    for (size_t j = 0; j < doc_items.len; j++) {
        const ItemRef entry = doc_items.items[j];
        const CobolLspUnitItem *it = entry.item;
        if (EQUAL(it->name, "DM-HANDLE")) {
            handle = MATCHES(it->calls, SV_LIT("dm_close"), SV_LIT("dm_handle_type"), SV_LIT("dm_handle_open"));
        }
        if (EQUAL(it->name, "DM-SQUARE-SIDE")) side = MATCHES(it->calls, SV_LIT("dm_square_side_get"), SV_LIT("dm_square_side_set"));
        if (EQUAL(it->name, "DM-VECTOR-DOUBLE-TABLE")) {
            table = MATCHES(it->calls, SV_LIT("dm_vector_double_from_table"), SV_LIT("dm_vector_double_to_table"));
        }
    }
    CHECK(handle && side && table);

    // Each CALL literal finds its record: _set, a wrapped table call, the handle's third call.
    CobolLspHoverResult h = Hover(doc, 9, 15);
    printf("--- hover CALL \"dm_square_side_set\" ---\n%s\n", str_cstr(&h.text));
    CHECK(h.found && Contains(h.text, "```cpp\ndatamunge::Square::side\n```") &&
          Contains(h.text, "CALL \"dm_square_side_get\" USING DM-SQUARE-SIDE DM-STATUS\nCALL \"dm_square_side_set\" USING "
                           "DM-SQUARE-SIDE DM-STATUS\n01 DM-SQUARE-SIDE.") &&
          Contains(h.text, "- `DM-SQUARE-SIDE-VALUE` `USAGE COMP-2`: side (double): the value get reads and set writes."));
    h = Hover(doc, 14, 15);
    CHECK(h.found && Contains(h.text, "Copies VECTOR-DOUBLE elements to or from a COBOL table of up to 1000 entries.\n\n```cobol") &&
          Contains(h.text, "CALL \"dm_vector_double_from_table\" USING DM-VECTOR-DOUBLE-TABLE DM-STATUS (sets -SELF to a new "
                           "one holding the -COUNT items)") &&
          Contains(h.text, "  - `DM-VECTOR-DOUBLE-TABLE-ITEM` `USAGE COMP-2`: An element: double."));
    h = Hover(doc, 16, 15);
    CHECK(h.found && Contains(h.text, "01 DM-HANDLE.") && Contains(h.text, "(destroys its object; closing twice is harmless)"));
    CobolLspDefinitionResult locs = cobol_lsp_definition(doc, 16, 15);
    CHECK(locs.found && locs.range.line == 43);
    CobolLspSignature sig = Signature(doc, 16, 45);
    CHECK(sig.found && EQUAL(sig.label, "CALL \"dm_handle_open\" USING DM-HANDLE DM-STATUS") && sig.params.len == 2);

    // Names in MOVE / IF / COMPUTE, with subscripts and reference modification.
    h = Hover(doc, 10, 12);  // 78 sharing its enum's block
    CHECK(h.found && Contains(h.text, "78 DM-KIND-SQUARE VALUE 1.") && Contains(h.text, "**Value:** `1`") &&
          Contains(h.text, "C++ enum datamunge::Kind (KIND fields).\n\nShape kinds."));
    h = Hover(doc, 11, 10);  // DM-STATUS-MESSAGE(1:...)
    CHECK(h.found && Contains(h.text, "05 DM-STATUS-MESSAGE PIC X(256).") && Contains(h.text, "In `DM-STATUS`"));
    h = Hover(doc, 11, 32);  // DM-STATUS-LENGTH inside the parentheses
    CHECK(h.found && Contains(h.text, "DM-STATUS-LENGTH"));
    h = Hover(doc, 15, 25);  // DM-VECTOR-DOUBLE-TABLE-ITEM(3)
    CHECK(h.found && Contains(h.text, "10 DM-VECTOR-DOUBLE-TABLE-ITEM USAGE COMP-2.") && Contains(h.text, "An element: double.") &&
          Contains(h.text, "In `DM-VECTOR-DOUBLE-TABLE` (`CALL \"dm_vector_double_from_table\"`)"));
    h = Hover(doc, 8, 20);  // a field of a _get/_set record
    CHECK(h.found && Contains(h.text, "In `DM-SQUARE-SIDE` (`CALL \"dm_square_side_get\"`)"));
    // A multi-line entry reads as one declaration.
    const CobolLspHoverResult count = Hover(AnalyzeFile(L("       COPY datamunge.\n       PROCEDURE DIVISION.\n"
                                                          "           MOVE 0 TO DM-VECTOR-DOUBLE-TABLE-COUNT."), f.program),
                                     2, 30);
    CHECK(count.found && Contains(count.text, "05 DM-VECTOR-DOUBLE-TABLE-COUNT USAGE BINARY-LONG SIGNED VALUE 0."));

    // The second program: COPY in LINKAGE, the record named in PROCEDURE DIVISION USING.
    h = Hover(doc, 26, 30);
    printf("--- hover DM-SHAPE-AREA-ARGS ---\n%s\n", str_cstr(&h.text));
    CHECK(h.found && Contains(h.text, "```cpp\ndatamunge::Shape::area() const -> double\n```") &&
          Contains(h.text, "PROCEDURE DIVISION USING DM-SHAPE-AREA-ARGS DM-CALLBACK-STATUS\n01 DM-SHAPE-AREA-ARGS.") &&
          Contains(h.text, "(the COBOL override of datamunge::Shape::area)"));
    h = Hover(doc, 27, 20);
    CHECK(h.found && Contains(h.text, "Result (double): double.") && Contains(h.text, "In `DM-SHAPE-AREA-ARGS`"));
    // COPY: on the name and on the keyword.
    h = Hover(doc, 5, 10);
    CHECK(h.found && Contains(h.text, "Copybook `") && Contains(h.text, "datamunge.cpy`"));
    CHECK(Hover(doc, 5, 1).found && Hover(doc, 25, 10).found);
    CHECK(Contains(Hover(doc, 25, 10).text, "datamunge-callbacks.cpy`"));
    // Paragraph detection is not fooled by the second program's header lines.
    const CobolLspOutline syms = keep_outline(cobol_lsp_symbols(doc));
    for (size_t j = 0; j < syms.len; j++) {
        const StrView name = syms.items[j].name;
        CHECK(!EQ(name, "GOBACK") && !EQ(name, "MY-AREA"));
    }
}

// Optional coverage for generated copybooks and the real Rosetta programs.
static Views ReadAll(const char *path) {
    Str input = STR_INIT;
    if (!fs_read_file(path, &input) || !input.len) {
        str_free(&input);
        return (Views){0};
    }
    keep_str(input);
    Views lines = Lines(str_view(&input));
    if (input.ptr[input.len - 1] == '\n') lines.len--;
    return lines;
}

static void CheckEveryCall(const char *copydir, const char *book) {
    Views lines = ReadAll(Path(copydir, book));
    CHECK(lines.len != 0);
    Views calls = {0}, usings = {0};
    const StrView using_prefix = SV_LIT("PROCEDURE DIVISION USING ");
    for (size_t i = 0; i < lines.len; i++) {
        StrView text;
        if (!cobol_doc_comment_text(lines.items[i], &text)) continue;
        for (size_t at = sv_find(text, SV_LIT("CALL \""), 0); at != SV_NPOS;
             at = sv_find(text, SV_LIT("CALL \""), at + 1)) {
            const size_t end = sv_find_char(text, '"', at + 6);
            if (end != SV_NPOS) array_push(&calls, sv_sub(text, at + 6, end - at - 6));
        }
        if (sv_starts_with(text, using_prefix)) {
            const StrView args = sv_tail(text, using_prefix.len);
            array_push(&usings, sv_sub(args, 0, sv_find_char(args, ' ', 0)));
        }
    }
    Str program = str_printf("       COPY \"%s\".\n       PROCEDURE DIVISION.\n", book);
    for (size_t i = 0; i < calls.len; i++) {
        str_append_cstr(&program, "           CALL \"");
        str_append(&program, calls.items[i]);
        str_append_cstr(&program, "\" USING X\n");
    }
    for (size_t i = 0; i < usings.len; i++) {
        str_append_cstr(&program, "           MOVE ");
        str_append(&program, usings.items[i]);
        str_append_cstr(&program, " TO X\n");
    }
    const CobolLspSourceDocument *doc = AnalyzeFile(Lines(str_view(&program)), Path(copydir, "probe.cob"));
    CHECK(!Diagnostics(doc).len);
    int row = 2;
    for (size_t i = 0; i < calls.len; i++) {
        CobolLspHoverResult hover = cobol_lsp_hover(doc, row++, 18);
        const StrView name = calls.items[i];
        Str quoted = str_from_cstr("\"");
        str_append(&quoted, name);
        str_push(&quoted, '"');
        const bool found = hover.found && Contains(hover.text, str_cstr(&quoted));
        if (!found) fprintf(stderr, "unmapped CALL %s in %s\n", str_cstr(&quoted), book);
        CHECK(found);
        str_free(&quoted);
        str_free(&hover.text);
    }
    for (size_t i = 0; i < usings.len; i++) {
        CobolLspHoverResult hover = cobol_lsp_hover(doc, row++, 17);
        Str declaration = str_from_cstr("PROCEDURE DIVISION USING ");
        str_append(&declaration, usings.items[i]);
        CHECK(hover.found && Contains(hover.text, str_cstr(&declaration)));
        str_free(&declaration);
        str_free(&hover.text);
    }
    printf("%s: %zu CALL literals and %zu callback records map to their records\n", book, calls.len, usings.len);
    str_free(&program);
    array_free(&calls);
    array_free(&usings);
}

static double ElapsedMs(int64_t first, int64_t last) {
    return (double)(last - first) / 1000000.0;
}

static void TestRosettaSamples(void) {
    const char *root = getenv("MEP_COBOL_ROSETTA");
    if (root && *root) {
        const char *copydir = Path(root, "build/cobol-tests/cobol");
        CheckEveryCall(copydir, "features.cpy");
        CheckEveryCall(copydir, "features-callbacks.cpy");
        setenv("COBCPY", copydir, 1);
        // Free format, five programs, and COPY in WORKING-STORAGE and LINKAGE.
        const char *full = Path(root, "tests/test_cobol_full.cob");
        const Views lines = ReadAll(full);
        const CobolLspSourceDocument *doc = AnalyzeFile(lines, full);
        CHECK(!Diagnostics(doc).len);
        int calls = 0;
        for (size_t row = 0; row < lines.len; row++) {
            const StrView text = lines.items[row];
            const size_t at = sv_find(text, SV_LIT("CALL \""), 0);
            if (at == SV_NPOS) continue;
            const CobolLspHoverResult h = Hover(doc, (int)row, (int)at + 7);
            if (!h.found) fprintf(stderr, "no hover: %.*s\n", (int)text.len, text.ptr);
            CHECK(h.found && Contains(h.text, "```cobol\n"));
            calls++;
        }
        CHECK(calls > 30);
        const char *fixed = Path(root, "tests/test_cobol_fixed.cob");
        const CobolLspSourceDocument *fdoc = AnalyzeFile(ReadAll(fixed), fixed);
        CHECK(!Diagnostics(fdoc).len);
        // Plain comments still allow lookup by the program's record name.
        const CobolLspHoverResult h = Hover(fdoc, 11, 20);
        CHECK(h.found && Contains(h.text, "01 COBOL-DEMO-ADD.") && Contains(h.text, "`COBOL-DEMO-ADD-RESULT`"));
        CHECK(Hover(fdoc, 9, 25).found);
        printf("rosetta samples: %d CALL hovers in test_cobol_full.cob\n", calls);
    } else {
        printf("(MEP_COBOL_ROSETTA unset: skipping rosetta's generated copybooks)\n");
    }
    const char *dm = getenv("MEP_COBOL_DATAMUNGE");
    if (dm && *dm) {
        const char *path = Path(dm, "probe.cob");
        const int64_t t0 = time_monotonic_ns();
        const CobolLspSourceDocument *doc = AnalyzeFile(L("       COPY datamunge.\n"), path);
        const int64_t t1 = time_monotonic_ns();
        AnalyzeFile(L("       COPY datamunge.\n"), path);
        const int64_t t2 = time_monotonic_ns();
        printf("datamunge.cpy: first analysis %.1f ms, cached %.2f ms\n", ElapsedMs(t0, t1), ElapsedMs(t1, t2));
        CHECK(!Diagnostics(doc).len && ElapsedMs(t1, t2) < 50);

        // Completion over about 2800 records stays interactive.
        const CobolLspSourceDocument *probe = AnalyzeFile(L("       COPY datamunge.\n       PROCEDURE DIVISION.\n"
                                                            "           CALL \"\n           MOVE 1 TO DM-"), path);
        const int64_t t3 = time_monotonic_ns();
        const CobolLspCompletionList calls = Complete(probe, 2, 17);
        const int64_t t4 = time_monotonic_ns();
        const CobolLspCompletionList names = Complete(probe, 3, 24);
        const int64_t t5 = time_monotonic_ns();
        printf("datamunge.cpy: CALL \" completion %zu items in %.1f ms, DM- %zu items in %.1f ms\n",
               calls.len, ElapsedMs(t3, t4), names.len, ElapsedMs(t4, t5));
        CHECK(calls.len >= 2000 && names.len >= 2000 && ElapsedMs(t3, t4) < 500 && ElapsedMs(t4, t5) < 500);
        CheckEveryCall(dm, "datamunge.cpy");
        CheckEveryCall(dm, "datamunge-callbacks.cpy");
    }
}

int main(void) {
    const Fixture fixture = MakeFixture();
    const size_t mark = cleanups.len;
    TestLineStructure();
    TestDocBlocks();
    TestUnwrap();
    clean_to(mark);
    TestCopyResolution(fixture);
    TestMultipleCalls(fixture);
    TestHover(fixture);
    TestDefinition(fixture);
    TestCompletion(fixture);
    TestOutline(fixture);
    TestLineFormats();
    TestFormatting();
    clean_to(mark);
    TestRobustness(fixture);
    TestRosettaSamples();
    fs_remove_all(fixture.root);
    clean_to(0);
    array_free(&cleanups);
    printf("cobol_lsp_test: %d checks passed\n", g_checks);
    return 0;
}
