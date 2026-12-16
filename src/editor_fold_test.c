// Drive the editor's public fold API, keyboard commands and workspace restore.
#include "pure_c/tests/fixture.h"
#include "treesitter_extract.h"
#include "treesitter_queries.h"
#include <string.h>

static const FoldSpan *find_fold(const FoldList *folds, int start, int end) {
    for (size_t i = 0; i < folds->len; i++) {
        const FoldSpan *f = &folds->items[i];
        if (f->start_row == start && f->end_row == end) return f;
    }
    return NULL;
}
static int count_folds(const FoldList *folds, int start, int end) {
    int count = 0;
    for (size_t i = 0; i < folds->len; i++) {
        const FoldSpan *f = &folds->items[i];
        if (f->start_row == start && f->end_row == end) count++;
    }
    return count;
}
static bool line_is(EditorState *ed, int row, const char *want) {
    Str line = ed_get_line_for_lua(ed, row);
    bool ok = sv_eq_cstr(str_view(&line), want);
    str_free(&line);
    return ok;
}
static bool starts_with(EditorState *ed, int row, const char *want) {
    Str line = ed_get_line_for_lua(ed, row);
    bool ok = sv_starts_with(str_view(&line), sv_from_cstr(want));
    str_free(&line);
    return ok;
}

static void write_parts(const char *path, const char *prefix, const char *text) {
    Str body = str_from_cstr(prefix);
    str_append_cstr(&body, text);
    if (!fs_write_file(path, str_view(&body))) {
        perror(path);
        exit(1);
    }
    str_free(&body);
}

static StrList paths = STRLIST_INIT;
static const char *child(const char *dir, const char *name) {
    Str path = path_join(sv_from_cstr(dir), sv_from_cstr(name));
    strlist_push(&paths, str_view(&path));
    str_free(&path);
    return str_cstr(&paths.items[paths.len - 1]);
}

// A small but realistic Python file: two module-level functions and a
// class with two methods, so there are nested fold ranges to get wrong.
static const char *kPythonSource = "import os\n"              // row 0
                                   "import sys\n"             // row 1
                                   "\n"                       // row 2
                                   "\n"                       // row 3
                                   "def alpha(x):\n"          // row 4
                                   "    total = 0\n"          // row 5
                                   "    for i in range(x):\n" // row 6
                                   "        total += i\n"     // row 7
                                   "    return total\n"       // row 8
                                   "\n"                       // row 9
                                   "\n"                       // row 10
                                   "def beta(y):\n"           // row 11
                                   "    if y > 0:\n"          // row 12
                                   "        return y\n"       // row 13
                                   "    return -y\n"          // row 14
                                   "\n"                       // row 15
                                   "\n"                       // row 16
                                   "class Gamma:\n"           // row 17
                                   "    def one(self):\n"     // row 18
                                   "        return 1\n"       // row 19
                                   "\n"                       // row 20
                                   "    def two(self):\n"     // row 21
                                   "        return 2\n"       // row 22
                                   "\n"                       // row 23
                                   "\n"                       // row 24
                                   "print(alpha(3))\n"        // row 25
                                   "print(beta(4))\n";        // row 26

static const char *write_python(const char *dir, const char *name) {
    const char *path = child(dir, name);
    write_parts(path, "", kPythonSource);
    return path;
}
typedef enum { CONCEALED, OVERLAY, BOLD } Mark;
static int marks(EditorState *ed, int ns, int row, Mark kind) {
    const DecorationList *list = editor_decorations_find(editor_current_buffer_decorations(ed), ns);
    int count = 0;
    if (list)
        for (size_t i = 0; i < list->len; i++) {
            const Decoration *d = &list->items[i];
            if (d->row == row &&
                ((kind == CONCEALED && d->conceal) || (kind == OVERLAY && d->virt_overlay && d->virt_text.len) ||
                 (kind == BOLD && d->bold)))
                count++;
        }
    return count;
}
static const MepmlTabRow *tab_row(EditorState *ed, int row) {
    const MepmlTabRowEntry *entry = editor_org_row_map_get(&ed_current_buffer(ed)->mepml_tab_rows, row);
    return entry ? &entry->value : NULL;
}
static bool tab_folds(EditorState *ed, int first_end, int second_start) {
    const FoldList *folds = ed_current_buffer_folds(ed);
    int n = 0;
    for (size_t i = 0; i < folds->len; i++) {
        const FoldSpan *f = &folds->items[i];
        if (!f->closed || !sv_eq_cstr(str_view(&f->provider), "mepml-tabs")) continue;
        if (f->start_row != (n ? second_start : 2) || f->end_row != (n ? 13 : first_end)) return false;
        n++;
    }
    return n == 2;
}
static bool strip_lines(const MepmlTabRow *tab, int cols, const char *want) {
    if (!tab) return false;
    EdIntList lines = ed_mepml_tab_strip_lines(tab, cols);
    bool ok = lines.len == strlen(want);
    for (size_t i = 0; ok && i < lines.len; i++)
        ok = lines.items[i] == want[i] - '0';
    array_free(&lines);
    return ok;
}
static bool tab_at(EditorState *ed, const char *want) {
    int row = 0, col = 0;
    ed_get_cursor_for_lua(ed, &row, &col);
    const MepmlTabRow *tab = tab_row(ed, 1);
    char actual[60];
    snprintf(actual, sizeof actual, "%d/%d", row, tab ? tab->active : -1);
    return !strcmp(actual, want);
}
int main(void) {
    test_setup();
    Str root = test_path("");
    const char *dir = str_cstr(&root);
    // ---------------------------------------------------------------- 1
    // Baseline: a manual fold over a hand-picked range stays exactly the
    // range that was picked, and hides exactly its interior.
    printf("\n== 1. a fresh manual fold covers exactly the chosen rows\n");
    {
        EditorState *ed = editor_new();
        ed_load_file(ed, sv_from_cstr(write_python(dir, "t1.py")), false);
        // The body of `def alpha` as a user would select it: rows 4..8.
        ed_create_fold(ed, 4, 8, /*closed=*/true, SV_LIT("manual"));
        const FoldList *folds = ed_current_buffer_folds(ed);
        expect(folds->len == 1, "one fold exists");
        expect(find_fold(folds, 4, 8) != NULL, "fold is exactly 4..8");
        int hidden_start = -1;
        expect(!ed_is_row_hidden_by_fold(ed, 4, &hidden_start), "row 4 (summary) stays visible");
        expect(ed_is_row_hidden_by_fold(ed, 8, &hidden_start), "row 8 (last folded row) is hidden");
        expect(!ed_is_row_hidden_by_fold(ed, 9, &hidden_start), "row 9 (after the fold) stays visible");
        editor_free(ed);
    }

    // ---------------------------------------------------------------- 2
    // Typing above a fold: the fold must follow its text down.
    printf("\n== 2. inserting a line above a fold moves the fold with its text\n");
    {
        EditorState *ed = editor_new();
        ed_load_file(ed, sv_from_cstr(write_python(dir, "t2.py")), false);
        ed_create_fold(ed, 11, 14, /*closed=*/true, SV_LIT("manual")); // def beta
        ed_run_command(ed, SV_LIT("normal gg"));
        ed_run_command(ed, SV_LIT("normal oimport json")); // insert a line at row 1
        const FoldList *folds = ed_current_buffer_folds(ed);
        expect(find_fold(folds, 12, 15) != NULL, "fold shifted 11..14 -> 12..15");
        editor_free(ed);
    }

    // ---------------------------------------------------------------- 3
    // The reported "it drifts as I keep editing" case: an edit followed by
    // an undo must leave the fold on the same text it started on.
    printf("\n== 3. undo after a line delete puts the fold back\n");
    {
        EditorState *ed = editor_new();
        ed_load_file(ed, sv_from_cstr(write_python(dir, "t3.py")), false);
        ed_create_fold(ed, 11, 14, /*closed=*/true, SV_LIT("manual")); // def beta
        const int lines_before = ed_line_count_for_lua(ed);
        ed_run_command(ed, SV_LIT("normal gg"));
        ed_run_command(ed, SV_LIT("normal dd")); // delete `import os` (row 0)
        {
            const FoldList *folds = ed_current_buffer_folds(ed);
            expect(find_fold(folds, 10, 13) != NULL, "after dd the fold is 10..13");
        }
        ed_run_command(ed, SV_LIT("normal u")); // undo it
        expect(ed_line_count_for_lua(ed) == lines_before, "undo restored the line count");
        {
            const FoldList *folds = ed_current_buffer_folds(ed);
            expect(find_fold(folds, 11, 14) != NULL, "after undo the fold is 11..14 again");
            expect(line_is(ed, 11, "def beta(y):"), "row 11 is `def beta` again");
        }
        editor_free(ed);
    }

    // ---------------------------------------------------------------- 4
    // The same drift, accumulated: five delete/undo rounds.
    printf("\n== 4. repeated edit+undo rounds do not accumulate drift\n");
    {
        EditorState *ed = editor_new();
        ed_load_file(ed, sv_from_cstr(write_python(dir, "t4.py")), false);
        ed_create_fold(ed, 17, 22, /*closed=*/true, SV_LIT("manual")); // class Gamma
        for (int round = 0; round < 5; round++) {
            ed_run_command(ed, SV_LIT("normal gg"));
            ed_run_command(ed, SV_LIT("normal dd"));
            ed_run_command(ed, SV_LIT("normal u"));
        }
        const FoldList *folds = ed_current_buffer_folds(ed);
        expect(find_fold(folds, 17, 22) != NULL, "fold is still 17..22 after 5 rounds");
        editor_free(ed);
    }

    // ---------------------------------------------------------------- 5
    // Deleting a block then undoing it: the clamp in the shifter must not
    // permanently shrink a fold that ran past the (temporarily) shorter
    // file.
    printf("\n== 5. deleting past a fold's end then undoing keeps its span\n");
    {
        EditorState *ed = editor_new();
        ed_load_file(ed, sv_from_cstr(write_python(dir, "t5.py")), false);
        ed_create_fold(ed, 17, 22, /*closed=*/true, SV_LIT("manual")); // class Gamma
        ed_run_command(ed, SV_LIT("normal gg"));
        ed_run_command(ed, SV_LIT("normal 20dd")); // delete 20 lines from the top
        ed_run_command(ed, SV_LIT("normal u"));
        const FoldList *folds = ed_current_buffer_folds(ed);
        expect(find_fold(folds, 17, 22) != NULL, "fold survived the delete+undo as 17..22");
        editor_free(ed);
    }

    // ---------------------------------------------------------------- 6
    // Two folds over the same range must not stack up: a second identical
    // one makes za look like it does nothing (it toggles one copy while
    // the other keeps the rows hidden).
    printf("\n== 6. a duplicate fold over the same range does not shadow za\n");
    {
        EditorState *ed = editor_new();
        ed_load_file(ed, sv_from_cstr(write_python(dir, "t6.py")), false);
        ed_create_fold(ed, 4, 8, /*closed=*/true, SV_LIT("manual"));
        ed_create_fold(ed, 4, 8, /*closed=*/true, SV_LIT("manual")); // e.g. zf pressed twice
        expect(count_folds(ed_current_buffer_folds(ed), 4, 8) == 1, "identical folds are not duplicated");
        ed_toggle_fold_at_row(ed, 4); // za
        int hidden_start = -1;
        expect(!ed_is_row_hidden_by_fold(ed, 6, &hidden_start), "one za opens the fold");
        editor_free(ed);
    }

    // ---------------------------------------------------------------- 7
    // A provider recompute must not silently reopen what the user closed
    // (this is what mep.syntax_fold does on every rebuild: it clears its
    // provider and recreates every range with closed=false).
    printf("\n== 7. a provider rebuild preserves the user's closed folds\n");
    {
        EditorState *ed = editor_new();
        ed_load_file(ed, sv_from_cstr(write_python(dir, "t7.py")), false);
        // What mep.syntax_fold builds on first run: every range open.
        ed_create_fold(ed, 4, 8, /*closed=*/false, SV_LIT("treesitter"));
        ed_create_fold(ed, 11, 14, /*closed=*/false, SV_LIT("treesitter"));
        ed_close_folds_at_row(ed, 4, /*recursive=*/false); // the user closes one (zc)
        expect(find_fold(ed_current_buffer_folds(ed), 4, 8) != NULL &&
                   find_fold(ed_current_buffer_folds(ed), 4, 8)->closed,
               "the fold is closed before the rebuild");
        // The rebuild mep.syntax_fold performs verbatim.
        ed_clear_folds_from_provider(ed, SV_LIT("treesitter"));
        ed_create_fold(ed, 4, 8, /*closed=*/false, SV_LIT("treesitter"));
        ed_create_fold(ed, 11, 14, /*closed=*/false, SV_LIT("treesitter"));
        const FoldSpan *f = find_fold(ed_current_buffer_folds(ed), 4, 8);
        expect(f != NULL && f->closed, "the fold is still closed after the rebuild");
        editor_free(ed);
    }

    // ---------------------------------------------------------------- 8
    // Reloading the buffer from disk (`:e!`, or an external change picked
    // up on focus) must not leave folds pointing at rows that moved.
    printf("\n== 8. reloading the file from disk does not leave stale folds\n");
    {
        const char *path = write_python(dir, "t8.py");
        EditorState *ed = editor_new();
        ed_load_file(ed, sv_from_cstr(path), false);
        ed_create_fold(ed, 17, 22, /*closed=*/true, SV_LIT("manual")); // class Gamma
        // The file grows by three lines at the top, outside the editor.
        {
            write_parts(path, "# header\n# header\n# header\n", kPythonSource);
        }
        ed_run_command(ed, SV_LIT("e!"));
        expect(line_is(ed, 20, "class Gamma:"), "class Gamma moved to row 20");
        const FoldList *folds = ed_current_buffer_folds(ed);
        expect(find_fold(folds, 17, 22) == NULL, "the stale 17..22 fold was not kept verbatim");
        expect(find_fold(folds, 20, 25) != NULL, "the fold followed its text to 20..25");
        const FoldSpan *moved = find_fold(folds, 20, 25);
        expect(moved != NULL && moved->closed, "and it is still collapsed");
        editor_free(ed);
    }

    // ---------------------------------------------------------------- 8b
    // The same reload, but the fold's own text is gone: dropping the fold
    // is right, leaving it pointing at whatever now occupies those rows is
    // not.
    printf("\n== 8b. a reload that deletes the folded text drops the fold\n");
    {
        const char *path = write_python(dir, "t8b.py");
        EditorState *ed = editor_new();
        ed_load_file(ed, sv_from_cstr(path), false);
        ed_create_fold(ed, 17, 22, /*closed=*/true, SV_LIT("manual")); // class Gamma
        {
            // class Gamma deleted outright, file otherwise intact.
            write_parts(path, "",
                        "import os\nimport sys\n\n\ndef alpha(x):\n    total = 0\n    for i in range(x):\n"
                        "        total += i\n    return total\n\n\ndef beta(y):\n    if y > 0:\n"
                        "        return y\n    return -y\n\n\nprint(alpha(3))\nprint(beta(4))\n");
        }
        ed_run_command(ed, SV_LIT("e!"));
        const FoldList *folds = ed_current_buffer_folds(ed);
        expect(!folds->len, "the fold was dropped rather than left on unrelated rows");
        editor_free(ed);
    }

    // ---------------------------------------------------------------- 9
    // A closed fold's hidden interior counts as one displayed line for
    // j/k, and must stay consistent when two folds share a start row.
    printf("\n== 9. j/k steps over a closed fold as a single display line\n");
    {
        EditorState *ed = editor_new();
        ed_load_file(ed, sv_from_cstr(write_python(dir, "t9.py")), false);
        ed_create_fold(ed, 4, 8, /*closed=*/true, SV_LIT("manual"));
        expect(ed_step_visible_row(ed, 4, +1) == 9, "j from the summary row lands past the fold");
        expect(ed_step_visible_row(ed, 9, -1) == 4, "k from below lands on the summary row");
        editor_free(ed);
    }

    // --------------------------------------------------------------- 10
    // Editing *inside* an open fold: the range must grow, and the rows
    // the user never selected must stay out of it.
    printf("\n== 10. typing inside a fold grows it; typing after it does not\n");
    {
        EditorState *ed = editor_new();
        ed_load_file(ed, sv_from_cstr(write_python(dir, "t10.py")), false);
        ed_create_fold(ed, 4, 8, /*closed=*/false, SV_LIT("manual")); // def alpha, open
        ed_run_command(ed, SV_LIT("normal 6gg"));                     // row 5, inside the fold
        ed_run_command(ed, SV_LIT("normal ototal = 1"));              // a line at row 6
        {
            const FoldList *folds = ed_current_buffer_folds(ed);
            expect(find_fold(folds, 4, 9) != NULL, "a line typed inside grows the fold to 4..9");
        }
        // Now a line typed on the row *after* the fold must stay outside.
        ed_run_command(ed, SV_LIT("normal 10gg")); // row 9, the fold's new last row
        ed_run_command(ed, SV_LIT("normal o# after"));
        {
            const FoldList *folds = ed_current_buffer_folds(ed);
            expect(find_fold(folds, 4, 9) != NULL, "a line typed after the fold leaves it at 4..9");
        }
        editor_free(ed);
    }

    // --------------------------------------------------------------- 11
    // Pasting whole lines above a fold shifts it; pasting inside grows it.
    printf("\n== 11. paste above a fold shifts it rather than resizing it\n");
    {
        EditorState *ed = editor_new();
        ed_load_file(ed, sv_from_cstr(write_python(dir, "t11.py")), false);
        ed_create_fold(ed, 11, 14, /*closed=*/true, SV_LIT("manual")); // def beta
        ed_run_command(ed, SV_LIT("normal gg"));
        ed_run_command(ed, SV_LIT("normal yy"));
        ed_run_command(ed, SV_LIT("normal 3p")); // three copies of row 0 below it
        const FoldList *folds = ed_current_buffer_folds(ed);
        expect(find_fold(folds, 14, 17) != NULL, "fold shifted 11..14 -> 14..17");
        editor_free(ed);
    }

    // --------------------------------------------------------------- 12
    // Session round trip: what the user collapsed must come back on the
    // same text, and must not come back twice.
    printf("\n== 12. folds survive a save/restore round trip exactly once\n");
    {
        const char *proj = child(dir, "proj12");
        expect(fs_mkdir_p(proj), "create project directory");
        const char *path = write_python(proj, "t12.py");
        int saved_project = -1;
        {
            EditorState *ed = editor_new();
            ed_load_file(ed, sv_from_cstr(path), false);
            ed_create_fold(ed, 17, 22, /*closed=*/true, SV_LIT("manual"));
            ed_create_fold(ed, 4, 8, /*closed=*/true, SV_LIT("treesitter"));
            saved_project = ed_active_project(ed)->id;
            const bool ok = ed_save_workspace_state(ed, saved_project);
            expect(ok, "session state saved");
            editor_free(ed);
        }
        {
            EditorState *ed = editor_new();
            ed_load_file(ed, sv_from_cstr(path), false);
            // What a provider would have rebuilt before the restore runs.
            ed_create_fold(ed, 4, 8, /*closed=*/false, SV_LIT("treesitter"));
            ed_restore_folds_only(ed, ed_active_project(ed)->id);
            const FoldList *folds = ed_current_buffer_folds(ed);
            expect(count_folds(folds, 4, 8) == 1, "the restored provider fold is not duplicated");
            const FoldSpan *f = find_fold(folds, 4, 8);
            expect(f != NULL && f->closed, "the provider fold came back closed");
            expect(count_folds(folds, 17, 22) == 1, "the manual fold came back exactly once");
            editor_free(ed);
        }
    }

    // --------------------------------------------------------------- 13
    // The Python fold provider's own ranges: the rows the Treesitter query
    // hands mep.syntax_fold must be the rows the constructs actually
    // occupy, or every fold built from them starts out offset.
    printf("\n== 13. the Python Treesitter fold query returns the real row ranges\n");
    {
        expect(ts_fold_query(SV_LIT("py")) != NULL, "py has a fold query");
        MepTsFoldRanges ranges = mep_ts_fold_ranges_collect(SV_LIT("py"), sv_from_cstr(kPythonSource));
        bool has_alpha = false, has_beta = false, has_gamma = false;
        for (size_t i = 0; i < ranges.len; i++) {
            MepTsFoldRange r = ranges.items[i];
            has_alpha = has_alpha || (r.start_row == 4 && r.end_row == 8);   // def alpha
            has_beta = has_beta || (r.start_row == 11 && r.end_row == 14);   // def beta
            has_gamma = has_gamma || (r.start_row == 17 && r.end_row == 22); // class Gamma
        }
        expect(has_alpha, "def alpha folds as 4..8");
        expect(has_beta, "def beta folds as 11..14");
        expect(has_gamma, "class Gamma folds as 17..22");
        mep_ts_fold_ranges_free(&ranges);
    }

    // --------------------------------------------------------------- 14
    // Real Python that makes the Treesitter query emit two captures over
    // the *same* rows -- nested brackets. mep.syntax_fold feeds each
    // capture straight to fold_create, so this is the duplicate-fold
    // shadow from check 6 arriving on its own, with no user mistake.
    printf("\n== 14. coincident Treesitter captures do not stack into shadowed folds\n");
    {
        const char *src = "matrix = [[\n"
                          "    1, 2,\n"
                          "]]\n";
        MepTsFoldRanges ranges = mep_ts_fold_ranges_collect(SV_LIT("py"), sv_from_cstr(src));
        // Whether or not the query happens to coincide here, the editor
        // must survive it: feed every range in, as mep.syntax_fold does.
        EditorState *ed = editor_new();
        const char *path = child(dir, "t14.py");

        {
            write_parts(path, "", src);
        }
        ed_load_file(ed, sv_from_cstr(path), false);
        for (size_t i = 0; i < ranges.len; i++)
            ed_create_fold(ed, ranges.items[i].start_row, ranges.items[i].end_row, /*closed=*/true,
                           SV_LIT("treesitter"));
        ed_toggle_fold_at_row(ed, 0); // za on the outermost
        int hidden_start = -1;
        expect(!ed_is_row_hidden_by_fold(ed, 1, &hidden_start), "one za opens the fold the provider built");
        editor_free(ed);
        mep_ts_fold_ranges_free(&ranges);
    }

    // --------------------------------------------------------------- 15
    // Control: the marker provider does preserve what the user collapsed
    // across its own recompute (it looks the old fold up by start row).
    printf("\n== 15. control -- the marker provider keeps its closed state\n");
    {
        const char *path = child(dir, "t15.py");
        {
            write_parts(path, "",
                        "# region {{{\n"
                        "x = 1\n"
                        "y = 2\n"
                        "# }}}\n"
                        "z = 3\n");
        }
        EditorState *ed = editor_new();
        ed_load_file(ed, sv_from_cstr(path), false);
        ed_recompute_marker_folds(ed);
        expect(find_fold(ed_current_buffer_folds(ed), 0, 3) != NULL, "marker fold built as 0..3");
        ed_close_folds_at_row(ed, 0, false);
        ed_recompute_marker_folds(ed);
        const FoldSpan *f = find_fold(ed_current_buffer_folds(ed), 0, 3);
        expect(f != NULL && f->closed, "still closed after the recompute");
        editor_free(ed);
    }

    // --------------------------------------------------------------- 16
    // A long editing session with no undo at all: pure insert/delete churn
    // above, inside and below the fold. This is the shifter's own job and
    // should hold -- it isolates the drift to the paths that skip it.
    printf("\n== 16. a long insert/delete session (no undo) keeps the fold on its text\n");
    {
        EditorState *ed = editor_new();
        ed_load_file(ed, sv_from_cstr(write_python(dir, "t16.py")), false);
        ed_create_fold(ed, 17, 22, /*closed=*/false, SV_LIT("manual")); // class Gamma
        for (int round = 0; round < 10; round++) {
            ed_run_command(ed, SV_LIT("normal gg"));
            ed_run_command(ed, SV_LIT("normal o# churn"));
            ed_run_command(ed, SV_LIT("normal gg"));
            ed_run_command(ed, SV_LIT("normal dd"));
        }
        const FoldList *folds = ed_current_buffer_folds(ed);
        const FoldSpan *f = !folds->len ? NULL : folds->items;
        const bool on_text =
            f != NULL && line_is(ed, f->start_row, "class Gamma:") && line_is(ed, f->end_row, "        return 2");
        expect(on_text, "the fold still spans exactly `class Gamma` .. `return 2`");
        editor_free(ed);
    }

    // --------------------------------------------------------------- 17
    // End to end, as the user hits it: fold something, edit and undo for a
    // while, quit (session save), reopen (session restore). What comes back
    // must be the fold that was made, not a drifted copy of it.
    printf("\n== 17. edit, undo, quit, reopen -- the fold comes back on its own text\n");
    {
        const char *proj = child(dir, "proj17");
        expect(fs_mkdir_p(proj), "create project directory");
        const char *path = write_python(proj, "t17.py");
        {
            EditorState *ed = editor_new();
            ed_load_file(ed, sv_from_cstr(path), false);
            ed_create_fold(ed, 17, 22, /*closed=*/true, SV_LIT("manual")); // class Gamma
            for (int round = 0; round < 3; round++) {
                ed_run_command(ed, SV_LIT("normal gg"));
                ed_run_command(ed, SV_LIT("normal dd"));
                ed_run_command(ed, SV_LIT("normal u"));
            }
            ed_save_workspace_state(ed, ed_active_project(ed)->id);
            editor_free(ed);
        }
        {
            EditorState *ed = editor_new();
            ed_load_file(ed, sv_from_cstr(path), false);
            ed_restore_folds_only(ed, ed_active_project(ed)->id);
            const FoldList *folds = ed_current_buffer_folds(ed);
            const FoldSpan *f = !folds->len ? NULL : folds->items;
            const bool on_text =
                f != NULL && line_is(ed, f->start_row, "class Gamma:") && line_is(ed, f->end_row, "        return 2");
            expect(on_text, "the restored fold spans `class Gamma` .. `return 2`");
            editor_free(ed);
        }
    }

    // --------------------------------------------------------------- 18
    // zm/zr work off Buffer::fold_level. Vim's rule is "a fold whose level
    // is higher than 'foldlevel' is closed", so zm from zR closes the
    // *innermost* level first and a second zm takes the outer one -- this
    // check pins that down rather than assuming the other order.
    printf("\n== 18. zm closes one level at a time, innermost first (vim's foldlevel rule)\n");
    {
        EditorState *ed = editor_new();
        ed_load_file(ed, sv_from_cstr(write_python(dir, "t18.py")), false);
        ed_create_fold(ed, 17, 22, false, SV_LIT("manual")); // class Gamma
        ed_create_fold(ed, 18, 19, false, SV_LIT("manual")); // def one, nested inside it
        ed_set_all_folds_closed(ed, false);                  // zR: everything open
        ed_adjust_fold_level(ed, -1);                        // zm
        {
            const FoldSpan *outer = find_fold(ed_current_buffer_folds(ed), 17, 22);
            const FoldSpan *inner = find_fold(ed_current_buffer_folds(ed), 18, 19);
            expect(inner != NULL && inner->closed, "the first zm closes the nested fold");
            expect(outer != NULL && !outer->closed, "the first zm leaves the outer fold open");
        }
        ed_adjust_fold_level(ed, -1); // zm again
        {
            const FoldSpan *outer = find_fold(ed_current_buffer_folds(ed), 17, 22);
            expect(outer != NULL && outer->closed, "the second zm closes the outer fold");
        }
        ed_adjust_fold_level(ed, 1); // zr
        {
            const FoldSpan *outer = find_fold(ed_current_buffer_folds(ed), 17, 22);
            expect(outer != NULL && !outer->closed, "zr reopens the outer fold");
        }
        editor_free(ed);
    }

    // --------------------------------------------------------------- 19
    // Joining two lines (J, and backspace at column 0) removes a row, so a
    // fold below must come up with it.
    printf("\n== 19. J above a fold brings it up one row\n");
    {
        EditorState *ed = editor_new();
        ed_load_file(ed, sv_from_cstr(write_python(dir, "t19.py")), false);
        ed_create_fold(ed, 17, 22, true, SV_LIT("manual")); // class Gamma
        ed_run_command(ed, SV_LIT("normal gg"));
        ed_run_command(ed, SV_LIT("normal J")); // join rows 0 and 1
        const FoldList *folds = ed_current_buffer_folds(ed);
        expect(find_fold(folds, 16, 21) != NULL, "fold shifted 17..22 -> 16..21");
        editor_free(ed);
    }

    // --------------------------------------------------------------- 20
    // A delete that straddles a fold's *tail*: the fold must shrink to the
    // lines of its own that survived, not reach down and annex the first
    // line after the deleted block.
    printf("\n== 20. a delete overlapping a fold's end does not annex the line after it\n");
    {
        EditorState *ed = editor_new();
        ed_load_file(ed, sv_from_cstr(write_python(dir, "t20.py")), false);
        ed_create_fold(ed, 11, 14, /*closed=*/false, SV_LIT("manual")); // def beta, rows 11..14
        ed_run_command(ed, SV_LIT("normal 14gg"));                      // row 13
        ed_run_command(ed, SV_LIT("normal 4dd"));                       // delete rows 13..16
        const FoldList *folds = ed_current_buffer_folds(ed);
        const FoldSpan *f = !folds->len ? NULL : folds->items;
        // Rows 11..12 (`def beta` / `if y > 0:`) are all that is left of it.
        expect(f != NULL && f->start_row == 11 && f->end_row == 12, "the fold shrank to its surviving rows 11..12");
        expect(f != NULL && line_is(ed, f->end_row, "    if y > 0:"), "the fold's last row is still its own text");
        editor_free(ed);
    }

    // --------------------------------------------------------------- 21
    // A delete that straddles a fold's *head*: the surviving tail keeps
    // exactly the rows it moved to.
    printf("\n== 21. a delete overlapping a fold's start keeps the surviving tail\n");
    {
        EditorState *ed = editor_new();
        ed_load_file(ed, sv_from_cstr(write_python(dir, "t21.py")), false);
        ed_create_fold(ed, 11, 14, /*closed=*/false, SV_LIT("manual")); // def beta, rows 11..14
        ed_run_command(ed, SV_LIT("normal 10gg"));                      // row 9
        ed_run_command(ed, SV_LIT("normal 4dd"));                       // delete rows 9..12
        const FoldList *folds = ed_current_buffer_folds(ed);
        const FoldSpan *f = !folds->len ? NULL : folds->items;
        const bool ok =
            f != NULL && line_is(ed, f->start_row, "        return y") && line_is(ed, f->end_row, "    return -y");
        expect(ok, "the fold spans exactly the two surviving rows");
        editor_free(ed);
    }

    // --------------------------------------------------------------- 22
    // mepml view mode (<leader>kv, Buffer::mepml_view): the cursor's row
    // is rendered like every other -- its markup concealed, its wrap
    // length the collapsed one -- rather than shown as its source; and
    // entering it leaves raw text (Buffer::mepml_raw).
    printf("\n== 22. mepml view mode renders the cursor's own row\n");
    {

        const char *path = child(dir, "t22.mepml");
        {
            write_parts(path, "",
                        "//? Title: View\n"
                        "\n"
                        "> Heading\n"
                        "\n"
                        "Some *bold* and ~italic~ text here.\n" // row 4
                        "\n"
                        "Another ~italic~ line.\n"); // row 6
        }
        EditorState *ed = editor_new();
        ed_load_file(ed, sv_from_cstr(path), false);
        const int ns = ed_create_namespace(ed, SV_LIT("fold-test-mepml"));
        ed_run_command(ed, SV_LIT("normal 5gg")); // the marked-up row, 4
        const int row = 4;
        Str raw_line = ed_get_line_for_lua(ed, row);
        ed_mepml_scan(ed, ns, true);
        expect(!ed_mepml_view(ed, ed_current_buffer_id(ed)), "a document opens out of view mode");
        expect(marks(ed, ns, row, CONCEALED) == 0, "editing: the cursor's row shows its markup");
        expect(marks(ed, ns, 6, CONCEALED) > 0, "editing: another marked-up row conceals its markup");
        expect(ed_wrap_len_for_row(ed, ed_current_buffer(ed), row, row) == (int)raw_line.len,
               "editing: the cursor's row wraps at its raw length");

        expect(ed_mepml_toggle_view(ed), "the toggle enters view mode");
        expect(ed_mepml_view(ed, ed_current_buffer_id(ed)), "the buffer reports view mode");
        ed_mepml_scan(ed, ns, true);
        expect(marks(ed, ns, row, CONCEALED) > 0, "view mode: the cursor's row conceals its markup like any other");
        const int collapsed = ed_wrap_len_for_row(ed, ed_current_buffer(ed), row, row);
        expect(collapsed > 0 && collapsed < (int)raw_line.len,
               "view mode: the cursor's row wraps at its collapsed length");
        // Moving the cursor changes nothing drawn.
        ed_run_command(ed, SV_LIT("normal 7gg"));
        ed_mepml_scan(ed, ns, true);
        expect(marks(ed, ns, row, CONCEALED) > 0, "view mode: a row the cursor left stays rendered");
        expect(marks(ed, ns, 6, CONCEALED) > 0, "view mode: the row the cursor is now on is rendered too");

        expect(!ed_mepml_toggle_view(ed), "the toggle leaves view mode");
        ed_run_command(ed, SV_LIT("normal 5gg"));
        ed_mepml_scan(ed, ns, true);
        expect(marks(ed, ns, row, CONCEALED) == 0, "editing again: the cursor's row shows its markup");

        // Raw text and view mode: entering the view leaves raw.
        expect(ed_mepml_toggle_raw(ed), "raw text on");
        expect(ed_mepml_toggle_view(ed), "view mode on over raw");
        expect(!ed_mepml_raw(ed, ed_current_buffer_id(ed)), "entering view mode turned raw text off");
        ed_mepml_scan(ed, ns, true);
        expect(marks(ed, ns, row, CONCEALED) > 0, "and the document renders");
        str_free(&raw_line);
        editor_free(ed);
    }

    // --------------------------------------------------------------- 23
    // The same view mode for an Org and a Markdown document
    // (:OrgViewToggle, :MarkdownViewToggle -- Buffer::mepml_view): their
    // scans conceal the cursor's row too, and draw from the default sheet
    // -- a heading's size, a bullet's glyph, an emphasis' weight -- as the
    // mepml scan does, so a document and its exports look alike.
    printf("\n== 23. org and markdown view modes render the cursor's own row from the sheet\n");
    {

        const char *org_path = child(dir, "t23.org");
        const char *md_path = child(dir, "t23.md");
        {
            write_parts(org_path, "",
                        "* Heading\n"
                        "\n"
                        "Some *bold* and ~code~ text here.\n" // row 2
                        "\n"
                        "- an item\n"); // row 4
        }
        {
            write_parts(md_path, "",
                        "# Heading\n"
                        "\n"
                        "Some **bold** and `code` text here.\n" // row 2
                        "\n"
                        "- an item\n"); // row 4
        }
        {
            EditorState *ed = editor_new();
            ed_load_file(ed, sv_from_cstr(org_path), false);
            const int ns = ed_create_namespace(ed, SV_LIT("fold-test-org"));
            ed_run_command(ed, SV_LIT("normal 3gg")); // the marked-up row, 2
            ed_org_highlight_emphasis(ed, ns, NULL);
            expect(marks(ed, ns, 2, OVERLAY) == 0, "org, editing: the cursor's row shows its markup");
            expect(marks(ed, ns, 4, OVERLAY) == 1, "org, editing: a bullet elsewhere is drawn as the sheet's marker");
            expect(ed_mepml_toggle_view(ed), "org: the toggle enters view mode");
            ed_clear_namespace(ed, ns);
            ed_org_highlight_emphasis(ed, ns, NULL);
            expect(marks(ed, ns, 2, OVERLAY) == 2, "org, view mode: the cursor's row conceals its *bold* and ~code~");
            expect(marks(ed, ns, 2, BOLD), "org: `bold` is bold, as the default sheet says");

            const MepmlRowFloatEntry *scale = editor_org_row_map_get(&ed_current_buffer(ed)->mepml_heading_scale, 0);
            expect(scale && scale->value > 1.59f && scale->value < 1.61f,
                   "org: the headline's size is heading[level=1]'s (1.6)");
            expect(!ed_mepml_toggle_view(ed), "org: the toggle leaves view mode");
            editor_free(ed);
        }
        {
            EditorState *ed = editor_new();
            ed_load_file(ed, sv_from_cstr(md_path), false);
            const int ns = ed_create_namespace(ed, SV_LIT("fold-test-md"));
            ed_run_command(ed, SV_LIT("normal 3gg")); // the marked-up row, 2
            ed_md_conceal(ed, ns);
            expect(marks(ed, ns, 2, OVERLAY) == 0, "markdown, editing: the cursor's row shows its markup");
            expect(marks(ed, ns, 4, OVERLAY) == 1,
                   "markdown, editing: a bullet elsewhere is drawn as the sheet's marker");
            expect(ed_heading_level_for_row(ed_current_buffer(ed), 0) == 1,
                   "markdown: `# Heading` is a level-1 heading");
            expect(ed_mepml_toggle_view(ed), "markdown: the toggle enters view mode");
            ed_clear_namespace(ed, ns);
            ed_md_conceal(ed, ns);
            expect(marks(ed, ns, 2, OVERLAY) == 2,
                   "markdown, view mode: the cursor's row conceals its **bold** and `code`");
            expect(marks(ed, ns, 2, BOLD), "markdown: `bold` is bold, as the default sheet says");
            const OrgHeadingStyle hs = ed_heading_style_for_row(ed_current_buffer(ed), 0);
            expect(hs.scale > 1.59f && hs.scale < 1.61f && hs.slots == 2,
                   "markdown: the heading is drawn at 1.6 over two slots");
            expect(!ed_mepml_toggle_view(ed), "markdown: the toggle leaves view mode");
            editor_free(ed);
        }
    }

    // mepml tabs (\tabs, ed_recompute_mepml_tab_folds): one tab of a set
    // shown, the others folded into the strip on the set's opening row and
    // the rule on the shown tab's closing one; switching moves the folds.
    printf("\n== 24. mepml tabs show one tab at a time\n");
    {

        const char *path = child(dir, "t24.mepml");
        {
            write_parts(path, "",
                        "Intro.\n"
                        "\n"
                        "\\tabs(\n"
                        "\\tab(C++,\n"
                        "int a;\n"
                        ")\n"
                        "\\tab(Python,\n"
                        "> Heading\n"
                        "a = 1\n"
                        ")\n"
                        "\\tab(R,\n"
                        "a <- 1\n"
                        ")\n"
                        ")\n"
                        "\n"
                        "After.\n"); // 15
        }
        EditorState *ed = editor_new();
        ed_load_file(ed, sv_from_cstr(path), false);
        const int ns = ed_create_namespace(ed, SV_LIT("fold-test-tabs"));
        ed_mepml_scan(ed, ns, true);
        expect(tab_folds(ed, 3, 5), "the first tab is shown: the strip folds to its opener, the rule to the set's end");

        const MepmlTabRow *strip = tab_row(ed, 2);
        expect(strip && !strip->footer && strip->active == 0 && strip->titles.len == 3 &&
                   sv_eq_cstr(str_view(&strip->titles.items[0]), "C++") &&
                   sv_eq_cstr(str_view(&strip->titles.items[1]), "Python") &&
                   sv_eq_cstr(str_view(&strip->titles.items[2]), "R"),
               "the strip row lists the three titles, the first shown");
        expect(tab_row(ed, 5) && tab_row(ed, 5)->footer, "the shown tab's closing row is the rule");
        expect(ed_mepml_select_tab(ed, 0, 1), "selecting the second tab");
        expect(tab_folds(ed, 6, 9), "the second tab is shown");
        // (The heading inside it folds no further than its tab's end.)
        bool heading_ok = false;
        const FoldList *folds = ed_current_buffer_folds(ed);
        for (size_t i = 0; i < folds->len; i++) {
            const FoldSpan *f = &folds->items[i];
            if (sv_eq_cstr(str_view(&f->provider), "mepml") && f->start_row == 7) heading_ok = f->end_row <= 8;
        }
        expect(heading_ok, "a heading in a tab folds within the tab");
        expect(ed_mepml_select_tab(ed, 0, 3), "selecting past the end wraps around");
        expect(tab_folds(ed, 3, 5), "back on the first tab");
        ed_set_cursor_for_lua(ed, 2, 0);
        Str title = ed_mepml_cycle_tab(ed, -1);
        expect(sv_eq_cstr(str_view(&title), "R"), "cycling back from the first tab shows the last");
        expect(tab_folds(ed, 10, 12), "the last tab is shown");
        expect(!ed_mepml_select_tab(ed, 1, 0), "there is no second set");
        // A strip too long for the pane wraps (" C++ " " Python " " R ":
        // 5, 8 and 3 columns, one apart), its first lines in headroom
        // above the row.
        {
            const MepmlTabRow *tr = tab_row(ed, 2);
            expect(strip_lines(tr, 80, "000") && strip_lines(tr, 0, "000"),
                   "a wide (or unmeasured) pane keeps the strip on one line");
            expect(strip_lines(tr, 18, "000") && strip_lines(tr, 14, "001") && strip_lines(tr, 12, "011") &&
                       strip_lines(tr, 10, "012"),
                   "a narrower one starts a title that does not fit on a new line");
            expect(ed_row_top_pad_slots(ed, ed_current_buffer(ed), 2, 80) == 0 &&
                       ed_row_top_pad_slots(ed, ed_current_buffer(ed), 2, 10) == 2,
                   "the strip's extra lines are headroom above its row");
            expect(ed_row_top_pad_slots(ed, ed_current_buffer(ed), 12, 3) == 0,
                   "the rule under the shown tab never wraps");
        }
        // The cursor in a tab when the folds are built (a set just
        // written) shows that tab.
        EditorState *ed2 = editor_new();
        ed_load_file(ed2, sv_from_cstr(path), false);
        ed_run_command(ed2, SV_LIT("normal 9gg"));
        ed_mepml_scan(ed2, ed_create_namespace(ed2, SV_LIT("fold-test-tabs")), true);
        expect(tab_folds(ed2, 6, 9), "the cursor's tab is the one shown");
        editor_free(ed2);
        str_free(&title);
        editor_free(ed);
    }

    // Stepping through a set (ed_mepml_tab_step): j off the last line of
    // a tab shows the next one, k off the first line the previous one; in
    // view mode the set is passed over, its tabs left as they are.
    printf("\n== 25. mepml tabs are stepped through one at a time\n");
    {
        const char *path = child(dir, "t25.mepml");
        {
            write_parts(path, "",
                        "Intro.\n"
                        "\\tabs(\n"
                        "\\tab(A,\n"
                        "a1\n"
                        "a2\n"
                        ")\n"
                        "\\tab(B,\n"
                        "b1\n"
                        ")\n"
                        "\\tab(C,\n"
                        "c1\n"
                        "c2\n"
                        ")\n"
                        ")\n"
                        "After.\n"); // 14
        }
        EditorState *ed = editor_new();
        ed_load_file(ed, sv_from_cstr(path), false);
        ed_mepml_scan(ed, ed_create_namespace(ed, SV_LIT("fold-test-tab-steps")), true);
        const char *const down[] = {"1/0", "3/0", "4/0", "7/1", "10/2", "11/2", "12/2", "14/2"};
        ed_set_cursor_for_lua(ed, 0, 0);
        for (size_t i = 0; i < sizeof down / sizeof *down; i++) {
            const char *want = down[i];
            ed_run_command(ed, SV_LIT("normal j"));
            expect(tab_at(ed, want), want);
        }
        // And back up: into C from below, then B's last line, A's last, the strip.
        const char *const up[] = {"12/2", "11/2", "10/2", "7/1", "4/0", "3/0", "1/0", "0/0"};
        for (size_t i = 0; i < sizeof up / sizeof *up; i++) {
            const char *want = up[i];
            ed_run_command(ed, SV_LIT("normal k"));
            expect(tab_at(ed, want), want);
        }
        // View mode: no stepping between tabs (a click on a title does it).
        ed_mepml_toggle_view(ed);
        ed_set_cursor_for_lua(ed, 3, 0);
        ed_run_command(ed, SV_LIT("normal j"));
        ed_run_command(ed, SV_LIT("normal j"));
        expect(tab_at(ed, "5/0"), "in view mode j goes from A's end to its rule");
        ed_run_command(ed, SV_LIT("normal j"));
        expect(tab_at(ed, "14/0"), "and then past the set, A still shown");
        editor_free(ed);
    }

    // --------------------------------------------------------------- 26
    // The reported bug, in the shape it actually arrives in: the folds are
    // saved, the file then changes *on disk* (another editor, a formatter,
    // an agent in a terminal pane, a git pull -- mep watches no files), and
    // the file is opened again in a new session. Saved rows are only true
    // of the version they were taken from, so applying them to the new
    // text is what put every fold a few lines above its own function.
    printf("\n== 26. a file edited on disk between sessions comes back folded on its own text\n");
    {
        const char *proj = child(dir, "proj26");
        expect(fs_mkdir_p(proj), "create project directory");
        const char *path = write_python(proj, "t26.py");
        {
            EditorState *ed = editor_new();
            ed_load_file(ed, sv_from_cstr(path), false);
            ed_create_fold(ed, 4, 8, /*closed=*/true, SV_LIT("manual"));   // def alpha
            ed_create_fold(ed, 17, 22, /*closed=*/true, SV_LIT("manual")); // class Gamma
            ed_save_workspace_state(ed, ed_active_project(ed)->id);
            editor_free(ed);
        }
        // Four lines added at the top by something that is not mep.
        {
            write_parts(path, "# ext 1\n# ext 2\n# ext 3\n# ext 4\n", kPythonSource);
        }
        {
            EditorState *ed = editor_new();
            ed_load_file(ed, sv_from_cstr(path), false);
            ed_restore_folds_only(ed, ed_active_project(ed)->id);
            const FoldList *folds = ed_current_buffer_folds(ed);
            expect(find_fold(folds, 8, 12) != NULL, "the alpha fold followed its text to 8..12");
            expect(find_fold(folds, 21, 26) != NULL, "the class fold followed its text to 21..26");
            expect(find_fold(folds, 4, 8) == NULL && find_fold(folds, 17, 22) == NULL,
                   "neither came back on the rows it was saved at");
            for (size_t i = 0; i < folds->len; i++) {
                const FoldSpan *f = &folds->items[i];

                expect(line_is(ed, f->start_row, "def alpha(x):") || line_is(ed, f->start_row, "class Gamma:"),
                       "fold starts on its own text");
            }
            editor_free(ed);
        }
    }

    // --------------------------------------------------------------- 27
    // The other half: a file whose folded text is *gone* on disk. The fold
    // has to go with it -- left behind, it is a summary line claiming to
    // be a function that isn't there, hiding rows that belong to something
    // else entirely.
    printf("\n== 27. a fold whose text was deleted on disk does not come back on other rows\n");
    {
        const char *proj = child(dir, "proj27");
        expect(fs_mkdir_p(proj), "create project directory");
        const char *path = write_python(proj, "t27.py");
        {
            EditorState *ed = editor_new();
            ed_load_file(ed, sv_from_cstr(path), false);
            ed_create_fold(ed, 17, 22, /*closed=*/true, SV_LIT("manual")); // class Gamma
            ed_create_fold(ed, 4, 8, /*closed=*/true, SV_LIT("manual"));   // def alpha
            ed_save_workspace_state(ed, ed_active_project(ed)->id);
            editor_free(ed);
        }
        {
            // class Gamma deleted outright; def alpha left where it was.
            write_parts(path, "",
                        "import os\nimport sys\n\n\ndef alpha(x):\n    total = 0\n    for i in range(x):\n"
                        "        total += i\n    return total\n\n\ndef beta(y):\n    if y > 0:\n"
                        "        return y\n    return -y\n\n\nprint(alpha(3))\nprint(beta(4))\n");
        }
        {
            EditorState *ed = editor_new();
            ed_load_file(ed, sv_from_cstr(path), false);
            ed_restore_folds_only(ed, ed_active_project(ed)->id);
            const FoldList *folds = ed_current_buffer_folds(ed);
            expect(folds->len == 1, "only the fold whose text survived came back");
            expect(find_fold(folds, 4, 8) != NULL, "and it is still def alpha's 4..8");
            editor_free(ed);
        }
    }

    // --------------------------------------------------------------- 28
    // A file of repeated lines -- which real Python is, class after class
    // of `    def __init__(self):` -- edited on disk above the folds. Each
    // fold must come back on *its* copy, not on the first one in the file.
    printf("\n== 28. in a file of identical methods each fold finds its own copy\n");
    {
        const char *proj = child(dir, "proj28");
        expect(fs_mkdir_p(proj), "create project directory");
        const char *path = child(proj, "many.py");
        Str generated = STR_INIT;
        for (int i = 0; i < 12; i++) {
            str_appendf(&generated, "class Thing%d:\n", i);
            str_append_cstr(&generated, "    def __init__(self):\n        self.x = 0\n        return None\n\n");
        }
        {
            write_parts(path, "", str_cstr(&generated));
        }
        // class N starts at row 5N; its __init__ at 5N+1, returning at 5N+3.
        {
            EditorState *ed = editor_new();
            ed_load_file(ed, sv_from_cstr(path), false);
            ed_create_fold(ed, 16, 18, /*closed=*/true, SV_LIT("manual")); // Thing3's __init__
            ed_create_fold(ed, 51, 53, /*closed=*/true, SV_LIT("manual")); // Thing10's
            ed_save_workspace_state(ed, ed_active_project(ed)->id);
            editor_free(ed);
        }
        {
            write_parts(path, "# a\n# b\n# c\n# d\n# e\n", str_cstr(&generated));
        }
        {
            EditorState *ed = editor_new();
            ed_load_file(ed, sv_from_cstr(path), false);
            ed_restore_folds_only(ed, ed_active_project(ed)->id);
            const FoldList *folds = ed_current_buffer_folds(ed);
            expect(find_fold(folds, 21, 23) != NULL, "Thing3's fold moved by five, to 21..23");
            expect(find_fold(folds, 56, 58) != NULL, "Thing10's moved by five, to 56..58");
            expect(folds->len == 2, "and no third fold was invented");
            editor_free(ed);
        }
        str_free(&generated);
    }

    // --------------------------------------------------------------- 29
    // An agent rewriting the file through mep's own buffer tools
    // (mep_buffer_set_lines -> ed_set_buffer_lines_for_lua, which
    // MEP_AGENT_API.md tells agents to use in preference to writing to
    // disk). It replaces the line vector wholesale; nothing told the folds
    // about it, so every fold stayed on its old rows -- offset, live, with
    // no reload or restart anywhere in the story.
    printf("\n== 29. an agent's whole-buffer rewrite leaves the folds on their own text\n");
    {
        EditorState *ed = editor_new();
        ed_load_file(ed, sv_from_cstr(write_python(dir, "t29.py")), false);
        ed_create_fold(ed, 17, 22, /*closed=*/true, SV_LIT("manual")); // class Gamma
        ed_create_fold(ed, 4, 8, /*closed=*/true, SV_LIT("manual"));   // def alpha
        // The same file with two lines added at the top and one inside
        // the class -- an ordinary agent edit.
        StrList rewritten = STRLIST_INIT;
        strlist_push_cstr(&rewritten, "from typing import List");
        strlist_push_cstr(&rewritten, "");
        for (int r = 0; r < ed_line_count_for_lua(ed); r++) {
            strlist_push(&rewritten, str_view(&ed_current_buffer(ed)->lines.items[r]));
            if (line_is(ed, r, "class Gamma:")) strlist_push_cstr(&rewritten, "    \"\"\"Docs.\"\"\"");
        }
        ed_set_buffer_lines_for_lua(ed, ed_current_buffer_id(ed), &rewritten, false);
        const FoldList *folds = ed_current_buffer_folds(ed);
        expect(find_fold(folds, 6, 10) != NULL, "def alpha's fold followed the insert to 6..10");
        const FoldSpan *gamma = NULL;
        for (size_t i = 0; i < folds->len; i++) {
            const FoldSpan *f = &folds->items[i];
            if (line_is(ed, f->start_row, "class Gamma:")) gamma = f;
        }
        expect(gamma != NULL, "the class fold is still on `class Gamma`");
        expect(gamma != NULL && line_is(ed, gamma->end_row, "        return 2"), "and still ends on its own last line");
        strlist_free(&rewritten);
        editor_free(ed);
    }

    // --------------------------------------------------------------- 30
    // :Format (and every Lua command built on mep.replace_lines) rewrites
    // a whole file as one replacement covering every fold in it. The
    // two-step row arithmetic had no answer for that -- the delete took
    // every fold with it -- so formatting a Python file emptied the fold
    // set, and the folds had to be made again by hand.
    printf("\n== 30. formatting the whole file keeps the folds it did not change\n");
    {
        EditorState *ed = editor_new();
        ed_load_file(ed, sv_from_cstr(write_python(dir, "t30.py")), false);
        ed_create_fold(ed, 17, 22, /*closed=*/true, SV_LIT("manual"));  // class Gamma
        ed_create_fold(ed, 11, 14, /*closed=*/false, SV_LIT("manual")); // def beta, open
        // What a formatter hands back: the same code, two blank lines
        // collapsed to one above `def beta`, everything else as it was.
        StrList formatted = STRLIST_INIT;
        for (int r = 0; r < ed_line_count_for_lua(ed); r++) {
            if (r == 10) continue; // one of the two blank lines before `def beta`
            strlist_push(&formatted, str_view(&ed_current_buffer(ed)->lines.items[r]));
        }
        ed_replace_lines_for_lua(ed, 0, ed_line_count_for_lua(ed), &formatted);
        const FoldList *folds = ed_current_buffer_folds(ed);
        expect(folds->len == 2, "both folds survived the whole-file replace");
        expect(find_fold(folds, 10, 13) != NULL, "def beta's fold came up a row with its text");
        expect(find_fold(folds, 16, 21) != NULL, "class Gamma's did too");
        const FoldSpan *beta = find_fold(folds, 10, 13);
        expect(beta != NULL && !beta->closed, "and the open one is still open");
        expect(line_is(ed, 16, "class Gamma:"), "row 16 really is `class Gamma` now");
        strlist_free(&formatted);
        editor_free(ed);
    }

    // --------------------------------------------------------------- 31
    // The anchor is stored in the session file as JSON, so it has to
    // survive every byte a line of Python can hold: quotes, backslashes,
    // tabs, non-ASCII. A mangled anchor means a fold that can never be
    // found again -- it would just silently stop coming back.
    printf("\n== 31. an anchor round-trips through the session file verbatim\n");
    {
        const char *proj = child(dir, "proj31");
        expect(fs_mkdir_p(proj), "create project directory");
        const char *path = child(proj, "odd.py");
        const char *body = "import re\n"
                           "\n"
                           "def quote(s):  # \"double\" and 'single'\n"
                           "\tpattern = re.compile(\"\\\\d+\\t\")  # tab-indented, backslashes\n"
                           "\treturn pattern.sub('\u2014', s)  # em dash\n"
                           "\n"
                           "print(quote('x'))\n";
        {
            write_parts(path, "", body);
        }
        {
            EditorState *ed = editor_new();
            ed_load_file(ed, sv_from_cstr(path), false);
            ed_create_fold(ed, 2, 4, /*closed=*/true, SV_LIT("manual")); // def quote .. return
            ed_save_workspace_state(ed, ed_active_project(ed)->id);
            editor_free(ed);
        }
        // Two lines added at the top on disk, so the restore has to use
        // the anchor rather than the saved rows.
        {
            write_parts(path, "# one\n# two\n", body);
        }
        {
            EditorState *ed = editor_new();
            ed_load_file(ed, sv_from_cstr(path), false);
            ed_restore_folds_only(ed, ed_active_project(ed)->id);
            const FoldList *folds = ed_current_buffer_folds(ed);
            expect(find_fold(folds, 4, 6) != NULL, "the fold followed its text to 4..6");
            expect(starts_with(ed, 4, "def quote(s):"), "row 4 is `def quote`");
            editor_free(ed);
        }
    }

    // --------------------------------------------------------------- 32
    // Folds inside folds, across a session and an on-disk change -- which
    // is what a folded Python file actually is: the class, and a fold per
    // method inside it. Each has to come back on its own text, still
    // nested, with the outer one covering exactly what it covered before.
    printf("\n== 32. nested folds survive an on-disk change still nested\n");
    {
        const char *proj = child(dir, "proj32");
        expect(fs_mkdir_p(proj), "create project directory");
        const char *path = write_python(proj, "t32.py");
        {
            EditorState *ed = editor_new();
            ed_load_file(ed, sv_from_cstr(path), false);
            ed_create_fold(ed, 17, 22, /*closed=*/true, SV_LIT("manual"));  // class Gamma
            ed_create_fold(ed, 18, 19, /*closed=*/false, SV_LIT("manual")); // def one, inside it
            ed_create_fold(ed, 21, 22, /*closed=*/false, SV_LIT("manual")); // def two, inside it
            expect(ed_current_buffer_folds(ed)->len == 3, "three nested folds made");
            ed_save_workspace_state(ed, ed_active_project(ed)->id);
            editor_free(ed);
        }
        // Three lines at the top, and one added inside the class, by
        // something that is not mep.
        {
            const char *after = strstr(kPythonSource, "class Gamma:\n") + strlen("class Gamma:\n");
            Str modified = str_from_cstr("# ext 1\n# ext 2\n# ext 3\n");
            str_append(&modified, sv_make(kPythonSource, (size_t)(after - kPythonSource)));
            str_append_cstr(&modified, "    \"\"\"Docs.\"\"\"\n");
            str_append_cstr(&modified, after);
            write_parts(path, "", str_cstr(&modified));
            str_free(&modified);
        }
        {
            EditorState *ed = editor_new();
            ed_load_file(ed, sv_from_cstr(path), false);
            ed_restore_folds_only(ed, ed_active_project(ed)->id);
            const FoldList *folds = ed_current_buffer_folds(ed);
            expect(folds->len == 3, "all three came back");
            // class Gamma moved 17 -> 20 and grew by its new docstring row.
            expect(find_fold(folds, 20, 26) != NULL, "the class fold is 20..26");
            expect(find_fold(folds, 22, 23) != NULL, "`def one` is 22..23 inside it");
            expect(find_fold(folds, 25, 26) != NULL, "`def two` is 25..26 inside it");
            const FoldSpan *outer = find_fold(folds, 20, 26);
            bool nested = outer != NULL;
            for (size_t i = 0; i < folds->len; i++) {
                const FoldSpan *f = &folds->items[i];
                if (outer == NULL || f == outer) continue;
                nested = nested && f->start_row >= outer->start_row && f->end_row <= outer->end_row;
            }
            expect(nested, "both methods are still inside the class");
            expect(outer != NULL && outer->closed, "the class fold is still the closed one");
            expect(line_is(ed, 20, "class Gamma:") && line_is(ed, 22, "    def one(self):"),
                   "and each sits on its own text");
            editor_free(ed);
        }
    }

    // --------------------------------------------------------------- 33
    // The nested case that goes wrong if each fold is re-found on its own:
    // a method whose last line was edited, with an identical line just
    // below its class. Found freely it crosses out of the class, and the
    // crossing rule then widens the class over everything between -- "the
    // fold swallowed lines I never selected", from a new direction.
    printf("\n== 33. a method fold cannot escape its class and drag it wider\n");
    {
        const char *proj = child(dir, "proj33");
        expect(fs_mkdir_p(proj), "create project directory");
        const char *path = child(proj, "esc.py");
        const char *src = "class Gamma:\n"       // 0
                          "    def one(self):\n" // 1
                          "        return 1\n"   // 2
                          "    done = True\n"    // 3
                          "\n"                   // 4
                          "        return 1\n"   // 5  the same line, outside the class
                          "print(1)\n";          // 6
        {
            write_parts(path, "", src);
        }
        {
            EditorState *ed = editor_new();
            ed_load_file(ed, sv_from_cstr(path), false);
            ed_create_fold(ed, 0, 3, /*closed=*/true, SV_LIT("manual"));  // the class
            ed_create_fold(ed, 1, 2, /*closed=*/false, SV_LIT("manual")); // the method
            ed_save_workspace_state(ed, ed_active_project(ed)->id);
            editor_free(ed);
        }
        {
            // A header line added, and the method's last line edited.
            write_parts(path, "",
                        "# header\n"
                        "class Gamma:\n"
                        "    def one(self):\n"
                        "        return 42\n"
                        "    done = True\n"
                        "\n"
                        "        return 1\n"
                        "print(1)\n");
        }
        {
            EditorState *ed = editor_new();
            ed_load_file(ed, sv_from_cstr(path), false);
            ed_restore_folds_only(ed, ed_active_project(ed)->id);
            const FoldList *folds = ed_current_buffer_folds(ed);
            const FoldSpan *klass = find_fold(folds, 1, 4);
            expect(klass != NULL, "the class fold is 1..4, where its own text is");
            for (size_t i = 0; i < folds->len; i++) {
                const FoldSpan *f = &folds->items[i];
                expect(f->end_row <= 4, "no fold reaches past the class's own last line");
            }
            expect(line_is(ed, 4, "    done = True"), "row 4 is the class's last line");
            editor_free(ed);
        }
    }

    strlist_free(&paths);
    str_free(&root);
    return test_finish();
}
