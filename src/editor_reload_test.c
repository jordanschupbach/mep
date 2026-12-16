// mep-editor-reload-test: the regression harness for the reported bug where
// `git pull` inside mep silently lost the pulled commits.
//
// What was reported: work pushed from one machine, pulled on another from
// inside mep. The pull succeeded -- but the pane kept showing the pre-pull
// text, and once mep was closed and reopened the pulled changes were gone,
// while `git pull` insisted the repository was "Already up to date". It read
// as a forgotten push and went unrecognised as a bug for a long time.
//
// What was actually happening: mep watches no files (there is no inotify /
// kqueue / FSEvents anywhere in this codebase), and `struct Buffer` recorded
// nothing about the file it was read from, so nothing could detect that a
// file had been rewritten underneath an open buffer. `git pull` updated the
// working tree; the buffer went on holding pre-pull text; and the next write
// -- very often the "Save main.py?" prompt on the way out -- truncated the
// file and put that stale text back. HEAD had genuinely moved, so git was
// telling the truth; only the working tree had been reverted.
//
// Every check below drives a real Editor against real files on disk, and
// rewrites those files behind its back the way git does, so a failure here
// is a failure a person can hit. No window is opened.

#include "pure_c/tests/fixture.h"
#include "pdf_doc.h"
#include <string.h>

static Str buffer_text(EditorState *ed, int id) {
    Str text = STR_INIT;
    const StrList *lines = &ed_get_buffer(ed, id)->lines;
    for (size_t i = 0; i < lines->len; i++) {
        str_append(&text, str_view(&lines->items[i]));
        str_push(&text, '\n');
    }
    return text;
}
static bool buffer_is(EditorState *ed, int id, const char *want) {
    Str text = buffer_text(ed, id);
    bool ok = sv_eq_cstr(str_view(&text), want);
    if (!ok) fprintf(stderr, "unexpected contents: %s\n", str_cstr(&text));
    str_free(&text);
    return ok;
}
static bool file_is(Str path, const char *want) {
    Str data = STR_INIT;
    bool ok = fs_read_file(str_cstr(&path), &data) && sv_eq_cstr(str_view(&data), want);
    str_free(&data);
    return ok;
}
static void write_file(Str path, const char *data) {
    Str dir = str_from(path_dirname(str_view(&path)));
    if (!fs_mkdir_p(str_cstr(&dir)) || !fs_write_file(str_cstr(&path), sv_from_cstr(data))) {
        perror(str_cstr(&path));
        exit(1);
    }
    str_free(&dir);
}
static int reload_under(EditorState *ed, const char *dir, StrList *conflicts) {
    Str root = test_path(dir);
    int count = ed_reload_changed_buffers_under(ed, str_view(&root), conflicts);
    str_free(&root);
    return count;
}

// The pre-pull file: what the laptop had checked out.
static const char *kBeforePull = "def gain_ratio(df, feature):\n"
                                 "    gain_f = gain(df, feature)\n"
                                 "    iv_f = shannon_sum(df[feature])\n"
                                 "    if iv_f > 0:\n"
                                 "        return gain_f/iv_f\n"
                                 "    else:\n"
                                 "        return 0\n";

// What `git pull` brought in: deliberately a different length as well as
// different bytes, so the stamp differs in size and not only in mtime --
// a filesystem with a coarse clock must not be able to turn this test
// green by accident.
static const char *kAfterPull = "def gain_ratio(df, feature):\n"
                                "    \"\"\"Information gain normalised by the feature's split info.\"\"\"\n"
                                "    gain_f = gain(df, feature)\n"
                                "    iv_f = shannon_sum(df[feature])\n"
                                "    if iv_f > 0:\n"
                                "        return gain_f / iv_f\n"
                                "    return 0.0\n"
                                "\n"
                                "\n"
                                "def evaluate(folds, model):\n"
                                "    scores = [model.score(f) for f in folds]\n"
                                "    return sum(scores) / len(scores)\n";

// A minimal classic-xref PDF with `pages` empty US-letter pages (the same
// hand-built shape pdf_document_test.c uses); offsets are computed, not
// hardcoded. Each page count gives a different byte length, so the stamp
// differs in size as well as mtime, as for kBeforePull/kAfterPull.
static void write_pdf(Str path, int pages) {
    Str doc = str_from_cstr("%PDF-1.4\n");
    size_t *offsets = calloc((size_t)pages + 3, sizeof *offsets);
    if (!offsets) abort();
    offsets[1] = doc.len;
    str_append_cstr(&doc, "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");
    offsets[2] = doc.len;
    str_append_cstr(&doc, "2 0 obj\n<< /Type /Pages /Kids [");
    for (int i = 0; i < pages; i++)
        str_appendf(&doc, "%d 0 R ", i + 3);
    str_appendf(&doc, "] /Count %d /MediaBox [0 0 612 792] >>\nendobj\n", pages);
    for (int i = 3; i <= pages + 2; i++) {
        offsets[i] = doc.len;
        str_appendf(&doc, "%d 0 obj\n<< /Type /Page /Parent 2 0 R >>\nendobj\n", i);
    }
    size_t xref = doc.len;
    str_appendf(&doc, "xref\n0 %d\n0000000000 65535 f \n", pages + 3);
    for (int i = 1; i <= pages + 2; i++)
        str_appendf(&doc, "%010zu 00000 n \n", offsets[i]);
    str_appendf(&doc, "trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%zu\n%%%%EOF\n", pages + 3, xref);
    free(offsets);
    write_file(path, str_cstr(&doc));
    str_free(&doc);
}

#ifdef _WIN32
static void windows_paths(void) {
    const char *relative = "OneDrive/Documents/WindowsPowerShell/Microsoft.PowerShell_profile.ps1";
    Str path = test_path(relative);
    write_file(path, "# profile\n");
    EditorState *ed = editor_new();
    ed_load_file(ed, str_view(&path), false);
    expect(ed_save_buffer_by_id(ed, ed_current_buffer_id(ed), false), "a mixed-separator absolute path saves");
    expect(file_is(path, "# profile\n"), "the save writes the original file");
    Str cmd = str_from_cstr("w ");
    str_append(&cmd, str_view(&path));
    for (size_t i = 2; i < cmd.len; i++)
        if (cmd.ptr[i] == '/') cmd.ptr[i] = '\\';
    ed_run_command(ed, str_view(&cmd));
    expect(sv_find(ed_status_message(ed), SV_LIT("written"), 0) != SV_NPOS, "a backslash absolute save-as succeeds");
    str_free(&cmd);
    editor_free(ed);
    Str home = str_from_cstr(getenv("HOME") ? getenv("HOME") : "");
    Str profile = str_from_cstr(getenv("USERPROFILE") ? getenv("USERPROFILE") : "");
    Str dir = test_path("");
    _putenv_s("HOME", "");
    _putenv_s("USERPROFILE", str_cstr(&dir));
    for (int i = 0; i < 2; i++) {
        ed = editor_new();
        cmd = str_from_cstr(i ? "e ~\\" : "e ~/");
        str_append_cstr(&cmd, relative);
        ed_run_command(ed, str_view(&cmd));
        str_free(&cmd);
        expect(buffer_is(ed, ed_current_buffer_id(ed), "# profile\n"), "tilde opens the profile without HOME");
        expect(ed_save_buffer_by_id(ed, ed_current_buffer_id(ed), false), "the tilde-opened profile saves");
        editor_free(ed);
    }
    _putenv_s("HOME", str_cstr(&home));
    _putenv_s("USERPROFILE", str_cstr(&profile));
    str_free(&home);
    str_free(&profile);
    str_free(&dir);
    str_free(&path);
}
#endif
int main(void) {
    test_setup();
#ifdef _WIN32
    windows_paths();
#endif
    // ------------------------------------------------------------------ 1
    // THE REPORTED BUG, END TO END. A buffer open on a file, the file
    // replaced underneath it (what `git pull` does), then a save. Before the
    // fix the save succeeded and the pulled content was gone for good.
    printf("\n== 1. a save cannot overwrite a file that changed on disk\n");
    {
        Str path = test_path("pull/main.py");
        write_file(path, kBeforePull);

        EditorState *ed = editor_new();
        ed_load_file(ed, str_view(&path), false);
        const int id = ed_current_buffer_id(ed);
        expect(buffer_is(ed, id, kBeforePull), "the buffer opened on the pre-pull file");
        expect(!ed_buffer_changed_on_disk(ed, id), "a freshly opened file is not reported as changed");

        // `git pull` lands. mep is told nothing -- that is the whole premise.
        write_file(path, kAfterPull);

        expect(ed_buffer_changed_on_disk(ed, id), "the pulled file is detected as changed on disk");

        // The exact call the quit prompt's "Save" made.
        const bool saved = ed_save_buffer_by_id(ed, id, false);
        expect(!saved, "the save is refused rather than performed");
        expect(file_is(path, kAfterPull), "THE REGRESSION: the pulled file on disk is untouched by the refused save");
        expect(sv_find(ed_status_message(ed), SV_LIT("changed on disk"), 0) != SV_NPOS,
               "the refusal says why, and names both ways out");

        editor_free(ed);
        str_free(&path);
    }

    // ------------------------------------------------------------------ 2
    // The override has to exist, or the guard above is just an obstacle:
    // `:w!` means "I know, mine wins".
    printf("\n== 2. :w! deliberately overwrites it\n");
    {
        Str path = test_path("force/main.py");
        write_file(path, kBeforePull);
        EditorState *ed = editor_new();
        ed_load_file(ed, str_view(&path), false);
        const int id = ed_current_buffer_id(ed);
        write_file(path, kAfterPull);

        expect(!ed_save_buffer_by_id(ed, id, false), "a plain save is still refused");
        ed_run_command(ed, SV_LIT("w!"));
        expect(file_is(path, kBeforePull), "w! wrote the buffer over the newer file");
        expect(!ed_buffer_changed_on_disk(ed, id), "and the buffer is in step with the file again");
        expect(ed_save_buffer_by_id(ed, id, false), "so an ordinary save works again");

        editor_free(ed);
        str_free(&path);
    }

    // ------------------------------------------------------------------ 3
    // The other half of the report: "sometimes they never appeared". The
    // pull worked, the file on disk was right, and the pane went on showing
    // the old text because nothing ever re-read it.
    printf("\n== 3. an unmodified buffer is re-read after the working tree moves\n");
    {
        Str path = test_path("sync/main.py");
        write_file(path, kBeforePull);
        EditorState *ed = editor_new();
        ed_load_file(ed, str_view(&path), false);
        const int id = ed_current_buffer_id(ed);
        write_file(path, kAfterPull);

        StrList conflicts = STRLIST_INIT;
        const int reloaded = reload_under(ed, "sync", &conflicts);
        expect(reloaded == 1, "one buffer was reloaded");
        expect(!conflicts.len, "an unmodified buffer is not a conflict");
        expect(buffer_is(ed, id, kAfterPull), "the pane now shows the pulled text");
        expect(!ed_get_buffer(ed, id)->modified, "and is not left looking locally modified");
        expect(!ed_buffer_changed_on_disk(ed, id), "and is in step with the file");

        editor_free(ed);
        str_free(&path);
        strlist_free(&conflicts);
    }

    // ------------------------------------------------------------------ 4
    // A buffer with unsaved edits must NOT be silently reloaded: those edits
    // exist nowhere else, and discarding them to take the file's version is
    // the same class of silent loss pointed the other way. It is reported so
    // the user can decide, and left exactly as it was.
    printf("\n== 4. a buffer with unsaved edits is reported, never silently reloaded\n");
    {
        Str path = test_path("dirty/main.py");
        write_file(path, kBeforePull);
        EditorState *ed = editor_new();
        ed_load_file(ed, str_view(&path), false);
        const int id = ed_current_buffer_id(ed);
        ed_run_command(ed, SV_LIT("normal ggOimport numpy as np")); // a local edit, unsaved
        Str edited = buffer_text(ed, id);
        expect(ed_get_buffer(ed, id)->modified, "the buffer has unsaved edits");

        write_file(path, kAfterPull);

        StrList conflicts = STRLIST_INIT;
        const int reloaded = reload_under(ed, "dirty", &conflicts);
        expect(reloaded == 0, "nothing was reloaded");
        expect(conflicts.len == 1, "the clash is reported to the caller");
        expect(buffer_is(ed, id, str_cstr(&edited)), "the unsaved edits are still there untouched");
        expect(file_is(path, kAfterPull), "and the pulled file is still there untouched");

        // Both ways out of the clash, which is what the quit prompt offers.
        expect(!ed_save_buffer_by_id(ed, id, false), "a plain save of the clashing buffer is refused");
        expect(ed_reload_buffer_from_disk(ed, id, /*force=*/true), "a forced reload takes the file's version");
        expect(buffer_is(ed, id, kAfterPull), "the buffer holds the file's text");
        ed_run_command(ed, SV_LIT("normal u"));
        expect(buffer_is(ed, id, str_cstr(&edited)),
               "and undo brings the discarded edits back -- a reload never loses text outright");

        editor_free(ed);
        str_free(&path);
        str_free(&edited);
        strlist_free(&conflicts);
    }

    // ------------------------------------------------------------------ 5
    // Scope. The guard must not fire where there is no conflict to find, or
    // it becomes a prompt people learn to dismiss.
    printf("\n== 5. the guard stays out of the way where nothing changed\n");
    {
        // An ordinary edit-then-save cycle, repeated: every write re-stamps,
        // so the second save must not think the first one was someone else.
        Str path = test_path("quiet/main.py");
        write_file(path, kBeforePull);
        EditorState *ed = editor_new();
        ed_load_file(ed, str_view(&path), false);
        const int id = ed_current_buffer_id(ed);
        ed_run_command(ed, SV_LIT("normal ggOimport os"));
        expect(ed_save_buffer_by_id(ed, id, false), "the first save goes through");
        ed_run_command(ed, SV_LIT("normal ggOimport sys"));
        expect(ed_save_buffer_by_id(ed, id, false), "and so does the next one");
        expect(!ed_buffer_changed_on_disk(ed, id), "repeated saves never report a false disk change");

        // A brand-new file has nothing to be stale against.
        Str fresh = test_path("quiet/brand-new.py");
        ed_load_file(ed, str_view(&fresh), false);
        const int fresh_id = ed_current_buffer_id(ed);
        ed_run_command(ed, SV_LIT("normal iprint('hello')"));
        expect(!ed_buffer_changed_on_disk(ed, fresh_id), "a file that does not exist yet is not 'changed'");
        expect(ed_save_buffer_by_id(ed, fresh_id, false), "and saving it creates it");

        // A file deleted under the buffer is not a conflict either: there are
        // no newer bytes to protect, and a save that recreates it is the
        // point.
        fs_remove(str_cstr(&path));
        ed_run_command(ed, SV_LIT("normal ggOimport json"));
        expect(ed_save_buffer_by_id(ed, id, false), "a save recreates a file deleted under the buffer");

        editor_free(ed);
        str_free(&path);
        str_free(&fresh);
    }

    // ------------------------------------------------------------------ 6
    // A save-as is not this guard's business: Buffer::disk describes the
    // file the buffer was read from, and comparing it against a *different*
    // target would refuse a perfectly ordinary `:w other.py`.
    printf("\n== 6. a save-as to another existing file is not refused\n");
    {
        Str src = test_path("saveas/from.py");
        Str dst = test_path("saveas/to.py");
        write_file(src, kBeforePull);
        write_file(dst, kAfterPull);
        EditorState *ed = editor_new();
        ed_load_file(ed, str_view(&src), false);
        const int id = ed_current_buffer_id(ed);
        expect(ed_save_file(ed, str_view(&dst), false), "the save-as went through");
        expect(file_is(dst, kBeforePull), "it wrote the buffer to the new path");
        // ...and the buffer now tracks its new file, so the guard protects
        // *that* one from here on.
        write_file(dst, kAfterPull);
        expect(ed_buffer_changed_on_disk(ed, id), "and the buffer now tracks the file it was saved as");

        editor_free(ed);
        str_free(&src);
        str_free(&dst);
    }

    // ------------------------------------------------------------------ 7
    // Buffers outside the directory a git action ran in are nobody's
    // business: a pull in one project must not re-read files in another.
    printf("\n== 7. only buffers under the given root are considered\n");
    {
        Str inside = test_path("roots/repo/main.py");
        Str outside = test_path("roots/elsewhere/notes.py");
        write_file(inside, kBeforePull);
        write_file(outside, kBeforePull);
        EditorState *ed = editor_new();
        ed_load_file(ed, str_view(&inside), false);
        const int in_id = ed_current_buffer_id(ed);
        ed_load_file(ed, str_view(&outside), false);
        const int out_id = ed_current_buffer_id(ed);
        write_file(inside, kAfterPull);
        write_file(outside, kAfterPull);

        const int reloaded = reload_under(ed, "roots/repo", NULL);
        expect(reloaded == 1, "only the buffer under the root was reloaded");
        expect(buffer_is(ed, in_id, kAfterPull), "the in-root buffer was re-read");
        expect(buffer_is(ed, out_id, kBeforePull), "the out-of-root buffer was left alone");

        editor_free(ed);
        str_free(&inside);
        str_free(&outside);
    }

    // ------------------------------------------------------------------ 8
    // The same file open in two split panes: a reload that shrinks the file
    // must not leave the other pane's cursor past the new end of it.
    printf("\n== 8. every pane's cursor survives a reload that shrinks the file\n");
    {
        Str path = test_path("splits/main.py");
        write_file(path, kAfterPull); // the long version first
        EditorState *ed = editor_new();
        ed_load_file(ed, str_view(&path), false);
        const int id = ed_current_buffer_id(ed);
        ed_run_command(ed, SV_LIT("split"));
        ed_run_command(ed, SV_LIT("normal G")); // last line, in this pane
        write_file(path, kBeforePull);          // now a much shorter file

        expect(ed_reload_buffer_from_disk(ed, id, false), "the reload went through");
        const int lines = (int)ed_get_buffer(ed, id)->lines.len;
        expect(buffer_is(ed, id, kBeforePull), "the buffer holds the shorter file");
        // The real assertion: no pane is left pointing past the end. An
        // out-of-range cursor is a crash or a garbage row at draw time, not
        // something that shows up as wrong text.
        expect(ed_cursor(ed).row >= 0 && ed_cursor(ed).row < lines,
               "the focused pane's cursor is inside the shortened file");

        editor_free(ed);
        str_free(&path);
    }

    // ------------------------------------------------------------------ 9
    // The same no-watcher gap for a PDF viewer: a document recompiled
    // beside mep (pdflatex writing main.pdf) has to show up on its own,
    // without a half-written file being decoded mid-build and without the
    // reader being thrown back to page one. ed_tick_pdf_auto_reload is
    // what HandleInput runs every frame; here it is driven with its own
    // clock, so the poll interval and settle wait are exercised exactly.
    printf("\n== 9. an open PDF follows its file on disk\n");
    {
        Str path = test_path("latex/main.pdf");
        write_pdf(path, 3);
        EditorState *ed = editor_new();
        ed_load_file(ed, str_view(&path), false);
        const int id = ed_current_buffer_id(ed);
        expect(ed_is_pdf_buffer(ed, id), "the file opened as a PDF buffer");
        PdfSession *sess = ed_any_pdf_session_for_buffer(ed, id);
        expect(sess != NULL && sess->doc && pdf_file_page_count(sess->doc->file) == 3,
               "the viewer holds the three-page build");
        if (!sess || !sess->doc) {
            editor_free(ed);
            str_free(&path);
            return test_finish();
        }
        sess->page = 2; // proofreading the last page
        sess->scroll_y = 120.0f;

        // Nothing changed: however often the tick runs, nothing happens.
        ed_tick_pdf_auto_reload(ed, 1.0);
        ed_tick_pdf_auto_reload(ed, 2.0);
        expect(sess->page == 2 && pdf_file_page_count(sess->doc->file) == 3, "an unchanged file is left alone");

        // The build rewrites the file: a longer document this time. The
        // first poll after the write sees a new stamp and starts the wait;
        // a poll inside the settle window must NOT decode yet (the real
        // file would still be half-written), the one after it must.
        write_pdf(path, 5);
        ed_tick_pdf_auto_reload(ed, 10.0);
        expect(pdf_file_page_count(sess->doc->file) == 3, "the first sight of a changed file only starts the wait");
        ed_tick_pdf_auto_reload(ed, 10.3);
        expect(pdf_file_page_count(sess->doc->file) == 3, "a file seen 0.3 s ago is still waited on");
        ed_tick_pdf_auto_reload(ed, 10.7);
        expect(pdf_file_page_count(sess->doc->file) == 5, "THE FEATURE: once the file holds still it is re-read");
        expect(sess->page == 2 && sess->scroll_y == 120.0f,
               "the reader is still on the page they were on, at the same scroll");

        // Settled: later polls see the stamp the reload recorded and do
        // nothing (in particular, no reload loop).
        ed_tick_pdf_auto_reload(ed, 11.0);
        ed_tick_pdf_auto_reload(ed, 11.5);
        expect(pdf_file_page_count(sess->doc->file) == 5 && sess->page == 2, "a re-read file is not re-read again");

        // A file that keeps changing (the compiler still writing) keeps
        // restarting the wait: three different stamps 0.3 s apart never
        // trigger a decode, the still one after them does.
        sess->page = 4;
        write_pdf(path, 1);
        ed_tick_pdf_auto_reload(ed, 20.0);
        write_pdf(path, 2);
        ed_tick_pdf_auto_reload(ed, 20.3);
        write_pdf(path, 4);
        ed_tick_pdf_auto_reload(ed, 20.6);
        expect(pdf_file_page_count(sess->doc->file) == 5, "a file still being written is not decoded");
        ed_tick_pdf_auto_reload(ed, 20.9);
        ed_tick_pdf_auto_reload(ed, 21.2);
        expect(pdf_file_page_count(sess->doc->file) == 4, "the final write is picked up once it settles");
        expect(sess->page == 3, "a page past the new end is clamped to the last page");

        // The ticks are throttled: two polls within the interval are one.
        write_pdf(path, 6);
        ed_tick_pdf_auto_reload(ed, 30.0);
        ed_tick_pdf_auto_reload(ed, 30.1); // same poll window: not a second sighting
        ed_tick_pdf_auto_reload(ed, 30.2);
        expect(pdf_file_page_count(sess->doc->file) == 4, "polls inside the interval do not advance the wait");
        ed_tick_pdf_auto_reload(ed, 30.5);
        expect(pdf_file_page_count(sess->doc->file) == 6, "and the settled file is read after the interval");

        // `:set nopdfautoreload` switches the whole thing off.
        ed_run_command(ed, SV_LIT("set nopdfautoreload"));
        expect(!ed_pdf_auto_reload(ed), "the option turned off");
        write_pdf(path, 2);
        ed_tick_pdf_auto_reload(ed, 40.0);
        ed_tick_pdf_auto_reload(ed, 41.0);
        expect(pdf_file_page_count(sess->doc->file) == 6, "with the option off the file is not followed");
        ed_run_command(ed, SV_LIT("set pdfautoreload"));
        ed_tick_pdf_auto_reload(ed, 42.0);
        ed_tick_pdf_auto_reload(ed, 43.0);
        expect(pdf_file_page_count(sess->doc->file) == 2, "turning it back on picks the change up");

        // Deleted out from under the viewer (a clean before a rebuild):
        // the stale document stays up, and the rebuilt file is followed.
        fs_remove(str_cstr(&path));
        ed_tick_pdf_auto_reload(ed, 50.0);
        ed_tick_pdf_auto_reload(ed, 51.0);
        expect(pdf_file_page_count(sess->doc->file) == 2, "a missing file leaves the document up");
        write_pdf(path, 3);
        ed_tick_pdf_auto_reload(ed, 52.0);
        ed_tick_pdf_auto_reload(ed, 53.0);
        expect(pdf_file_page_count(sess->doc->file) == 3, "the rebuilt file is followed");

        editor_free(ed);
        str_free(&path);
    }

    printf("\n== 10. buffer identity survives growth and reopening\n");
    {
        Str path = test_path("boxed/reopen.txt");
        write_file(path, "original\n");
        EditorState *ed = editor_new();
        ed_load_file(ed, str_view(&path), false);
        const int id = ed_current_buffer_id(ed);
        const BufferCore *address = ed_get_buffer(ed, id);
        ed_run_command(ed, SV_LIT("vsplit"));
        for (int i = 0; i < 512; ++i)
            ed_create_buffer_for_lua(ed);
        expect(ed_get_buffer(ed, id) == address, "growing the buffer table keeps the same Buffer address");
        expect(ed_current_buffer_id(ed) == id && buffer_is(ed, id, "original\n"),
               "the pane keeps its original buffer and text");

        ed_buffer_delete_for_lua(ed, id, true);
        expect(!ed_buffer_is_live(ed, id), "deleting hides the buffer id");
        write_file(path, "reopened\n");
        ed_load_file(ed, str_view(&path), false);
        expect(ed_current_buffer_id(ed) == id && ed_buffer_is_live(ed, id), "reopening revives the same id");
        expect(ed_get_buffer(ed, id) == address, "reviving the slot keeps the same Buffer address");
        expect(buffer_is(ed, id, "reopened\n"), "the revived buffer reads current disk contents");
        ed_set_line_at(ed, id, 0, SV_LIT("saved"));
        expect(ed_save_file(ed, str_view(&path), false) && file_is(path, "saved\n"),
               "saving the revived buffer writes to its original path");

        editor_free(ed);
        str_free(&path);
    }

    return test_finish();
}
