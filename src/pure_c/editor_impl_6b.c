// Pure-C core, slice E6b: src/editor.cpp lines 14433-end -- file I/O (the
// :set pyindent realign, save/write of every buffer kind, directory and
// project lists, :wa/:q/:qa, reload, LoadFile's per-format routing) and the
// menu-facing API. Translated from the former C++; see
// plans/pure_c_translation_brief.md.
//
// Not translated: the __EMSCRIPTEN__ branches (mep_js_* file bridge, the
// "isn't supported in the web build" refusals). The pure-C build is
// native-only and those imports have no C declaration here.

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "editor.h"
#include "editor_helpers.h"
#include "editor_internal.h"

#include "base/fs.h"
#include "editor_buffer_core.h"
#include "editor_pdf.h"
#include "editor_sheet.h"
#include "image_doc.h"
#include "indent.h"
#include "json.h"
#include "lua_env.h"
#include "model3d_blend_import.h"
#include "model3d_doc.h"
#include "mov_container.h"
#include "notebook_doc.h"
#include "office_doc.h"
#include "pdf_doc.h"
#include "persist.h"
#include "pres_doc.h"
#include "python_format.h"
#include "sheet_doc.h"

static void set_status_cstr(EditorState *e, const char *c) { str_set(&e->status_message_, sv_from_cstr(c)); }
// Takes ownership of `s` as the new status message.
static void set_status_take(EditorState *e, Str s) {
    str_free(&e->status_message_);
    e->status_message_ = s;
}
// "<prefix><a><suffix>" as the new status message.
static void status3(EditorState *e, const char *prefix, StrView a, const char *suffix) {
    Str msg = str_from_cstr(prefix);
    str_append(&msg, a);
    str_append_cstr(&msg, suffix);
    set_status_take(e, msg);
}

static int line_count(const BufferCore *b) { return (int)b->lines.len; }

static bool disk_stamp_eq(DiskStamp a, DiskStamp b) {
    return a.valid == b.valid && a.mtime == b.mtime && a.size == b.size;
}

// std::ofstream(path, std::ios::binary) + write + close: false only when
// the file cannot be opened (the C++ never checked the stream after the
// open).
static bool write_whole_file(const char *path, const char *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    if (len) (void)fwrite(data, 1, len, f);
    fclose(f);
    return true;
}

// --- File I/O ------------------------------------------------------------

// `:set pyindent` -- see the declaration in the old C++ editor.h for the contract.
bool ed_realign_python_indent(EditorState *e, int buffer_id) {
    if (!e->py_indent_) return false;
    if (buffer_id < 0 || buffer_id >= (int)e->buffers_.len) return false;
    BufferCore *buf = ed_buffer_at(e, (size_t)buffer_id);
    Str ft = LspFiletype(str_view(&buf->filename));
    const bool is_py = sv_eq_cstr(str_view(&ft), "py") || sv_eq_cstr(str_view(&ft), "pyi");
    str_free(&ft);
    if (!is_py) return false;

    Str before = STR_INIT;
    for (size_t i = 0; i < buf->lines.len; i++) {
        str_append(&before, str_view(&buf->lines.items[i]));
        str_push(&before, '\n');
    }
    // Defaults, whose indent_width is the 4 of mepindent::kShift -- the same
    // soft tab auto-indent, >>/<< and the paste re-indent all use.
    PythonFormatResult result = python_format_realign(str_view(&before), python_format_defaults());
    StrView remaining = str_view(&result.text);
    if (!result.ok || sv_eq(remaining, str_view(&before))) {
        python_format_result_free(&result);
        str_free(&before);
        return false;
    }

    // Drop the empty element left by the final newline, as the Lua
    // formatter does when it replaces the buffer's lines.
    StrList lines = STRLIST_INIT;
    StrView line;
    while (sv_split_next(&remaining, '\n', &line)) strlist_push(&lines, line);
    if (lines.len != 0 && array_last(&lines).len == 0) {
        str_free(&array_last(&lines));
        lines.len--;
    }
    python_format_result_free(&result);
    str_free(&before);
    // An indentation-only pass cannot add or remove a line. If one ever did,
    // that is a bug, and a save is the worst possible moment to trust it.
    if (lines.len != buf->lines.len) {
        strlist_free(&lines);
        return false;
    }

    ed_push_undo_for_buffer(e, buffer_id);
    buf = ed_buffer_at(e, (size_t)buffer_id);
    // The cursor rides its own line's indent change instead of staying at a
    // byte column the text moved out from under it. The active pane's only:
    // another pane showing the same buffer has its cursor clamped the next
    // time it is drawn or moved, the same accepted limitation ReplaceLinesAt
    // documents for a buffer that isn't the active one.
    const bool active = ed_current_buffer_id(e) == buffer_id;
    if (active) {
        CursorPos *cursor = &ed_cur_pane(e)->cursor;
        const size_t row = (size_t)cursor->row;
        if (cursor->row >= 0 && row < lines.len && row < buf->lines.len) {
            const int old_ws = (int)indent_leading_whitespace(str_view(&buf->lines.items[row])).len;
            const int new_ws = (int)indent_leading_whitespace(str_view(&lines.items[row])).len;
            cursor->col = cursor->col >= old_ws ? cursor->col + (new_ws - old_ws)
                                                : (cursor->col < new_ws ? cursor->col : new_ws);
        }
    }
    strlist_free(&buf->lines);
    buf->lines = lines;
    buf->modified = true;
    if (active) ed_clamp_cursor(e);
    return true;
}

static bool save_buffer_impl(EditorState *e, int buffer_id, StrView path, bool force) {
    BufferCore *buf = ed_buffer_at(e, (size_t)buffer_id);
    // THE GUARD THAT STOPS A SAVE FROM UNDOING A PULL.
    //
    // mep watches no files (see DiskStamp), so when `git pull` -- or a
    // rebase, a `git checkout`, a formatter, another editor, `git` typed
    // into one of mep's own terminal panes -- rewrites a file under an
    // open buffer, nothing tells the buffer. The write below then truncates
    // the file and replaces it with text that predates all of it. That is
    // silent, permanent-looking data loss: the working tree is reverted
    // while `git pull` keeps saying "Already up to date" (correctly -- HEAD
    // did move), so it reads as "I must have forgotten to push" rather than
    // as a bug. Reported after it ate real work across two machines.
    //
    // So a write whose target changed since this buffer read or last wrote
    // it is REFUSED, with nothing touched, and the user is told the two ways
    // forward (`:w!` to overwrite anyway, `:e!` to take what's on disk).
    // Vim's W11/W12 do the same job; this is deliberately the stricter
    // refuse-by-default rather than a warning, because the warning is
    // exactly what went unnoticed here.
    //
    // Scope, on purpose:
    //   - Only when writing the buffer's OWN file. `:w other.txt` is a
    //     save-as, where Buffer::disk describes a different file entirely
    //     and comparing the two would refuse a perfectly ordinary write.
    //   - Only for a stamped, plain-text buffer. An unstamped buffer (a new
    //     file, the wasm build, a buffer whose file did not exist at open)
    //     carries no information to compare, and every non-text buffer's
    //     `lines` are not its file's bytes anyway -- both behave exactly as
    //     they did before this guard existed, rather than guessing.
    //
    // BufferTextIsFileBytes here is deliberately the SAME predicate
    // BufferChangedOnDisk uses. A guard that fires where the detector says
    // nothing changed would strand the quit popup: it would offer a plain
    // "Save?", the save would be refused, and it would ask again forever.
    // Costs nothing today either -- the viewer/notebook/deck kinds the wider
    // BufferHasFileText would also cover are opened through their own
    // Open*InPlace + CreateEmptyBuffer, never through the read that stamps,
    // so they have no stamp for either predicate to act on.
    if (!force && path.len != 0 && buf->disk.valid && ed_buffer_text_is_file_bytes(e, buffer_id)) {
        Str target = ed_resolve_buffer_path(e, buf, path);
        Str own = ed_resolve_buffer_path(e, buf, str_view(&buf->filename));
        const bool same_file = sv_eq(str_view(&target), str_view(&own));
        str_free(&own);
        if (same_file) {
            const DiskStamp now = StatDiskStamp(str_view(&target));
            // `now.valid == false` means the file is gone, which is not a
            // conflict: there are no newer bytes to protect and a save that
            // recreates the file is what the user is asking for.
            if (now.valid && !disk_stamp_eq(now, buf->disk)) {
                str_free(&target);
                status3(e, "E13: \"", path, "\" changed on disk since it was read -- :e! reloads it, :w! overwrites it");
                return false;
            }
        }
        str_free(&target);
    }

    if (!ed_write_buffer_to_path(e, buffer_id, path)) return false;

    // Buffer and file agree again, so this is the new baseline. Taken from
    // buf.filename rather than `path` because a save-as has just repointed
    // the buffer at its new file, and that is the file whose changes the
    // next save has to notice.
    buf = ed_buffer_at(e, (size_t)buffer_id);
    if (buf->filename.len != 0) {
        Str own = ed_resolve_buffer_path(e, buf, str_view(&buf->filename));
        buf->disk = StatDiskStamp(str_view(&own));
        str_free(&own);
    }
    // A mepml document open elsewhere may take lines from this file.
    ed_mepml_resync_includers_of(e, buffer_id);
    return true;
}

bool ed_save_buffer(EditorState *e, int buffer_id, StrView path, bool force) {
    // A copy: callers pass views of buffer state (its own filename) that the
    // save rewrites, where the C++ took a std::string copy.
    Str p = str_from(path);
    const bool ok = save_buffer_impl(e, buffer_id, str_view(&p), force);
    str_free(&p);
    return ok;
}

// Each kind's "the buffer now matches `path`" bookkeeping.
static void mark_written(EditorState *e, BufferCore *buf, StrView path) {
    str_set(&buf->filename, path);
    buf->modified = false;
    e->save_epoch_++;
}

static bool write_buffer_to_path_impl(EditorState *e, int buffer_id, StrView path) {
    BufferCore *buf = ed_buffer_at(e, (size_t)buffer_id);
    if (ed_is_html_buffer(e, buffer_id)) {
        set_status_cstr(e, "Switch to HTML source before saving");
        return false;
    }
    // A write-hook buffer (mep.buffer_set_on_write) has no real file to
    // write regardless of `path` -- checked ahead of the "no file name"
    // guard below since it doesn't need a filename at all (kBuiltinFileTree's
    // editable tree view, the first caller, never calls buffer_set_filename).
    int write_ref = e->lua_ ? ed_buffer_hook_ref(e, EDITOR_HOOK_WRITE, buffer_id) : 0;
    if (write_ref) {
        if (!lua_env_call_write_hook(e->lua_, write_ref)) return false;
        ed_buffer_at(e, (size_t)buffer_id)->modified = false;
        e->save_epoch_++;
        return true;
    }
    if (buf->mepml_present_view) {
        set_status_cstr(e, "The presentation's slides are generated from its source; save that instead");
        return false;
    }
    if (path.len == 0) {
        set_status_cstr(e, "E32: No file name");
        return false;
    }
    // WORKSPACES_PLAN.md Phase 4: a relative `path` belongs to the
    // buffer's own workspace root, which is only the process cwd while
    // that workspace is active -- `:wa` from another workspace (a global
    // reader by design) must still write the right file. Only the I/O
    // below uses the resolved form; buf.filename/status text keep the
    // user's own spelling.
    Str io_path_s = ed_resolve_buffer_path(e, buf, path);
    const char *io_path = str_cstr(&io_path_s);
    const StrView io_path_v = str_view(&io_path_s);
    bool ret = false;
    // An image/PDF buffer's Buffer::lines is a dummy single empty line
    // (see OpenImageInPlace/OpenPdfInPlace); writing it out would silently
    // replace the real file with that instead -- confirmed this was
    // missing for PDF specifically (only the image guard existed), meaning
    // `:w` on a focused PDF pane was overwriting the real PDF file on disk
    // with a blank line.
    ImageEditorSession *img = ed_get_image_editor_mutable(e, buffer_id);
    if (img) {
        // std::filesystem::path(io_path).extension(), lowercased, == ".png"
        Str ext = path_extension_lower(io_path_v);
        const bool is_png = sv_eq_cstr(str_view(&ext), "png");
        str_free(&ext);
        if (!is_png) {
            set_status_cstr(e, "E-The image editor writes PNG -- save it under a .png name (:w name.png)");
            goto done;
        }
        if (!ed_save_image_editor_png(e, img, io_path_v)) goto done;
        mark_written(e, buf, path);
        ret = true;
        goto done;
    }
    if (ed_is_image_buffer(e, buffer_id)) {
        set_status_cstr(e, "E382: Cannot write, image buffer");
        goto done;
    }
    if (ed_is_pdf_buffer(e, buffer_id)) {
        // A plain PDF viewer pane has nothing to write (same reject as
        // before); a pane with unsaved markup annotations writes them into
        // the file's /Annots as an appended incremental-update revision
        // (PdfDoc::BytesWithAddedAnnots), mirroring the image-editor's
        // "viewer rejects :w, edited session saves" split above.
        // editor_pdf.c writes the file (backing the original up once),
        // reloads the document from the written bytes and clears the
        // pending set; on failure it has set the status message.
        if (!editor_pdf_save_annotations(e, buffer_id, path, io_path_v)) goto done;
        str_set(&buf->filename, path);
        buf->modified = false;
        // The file now holds exactly the bytes in `doc`: the auto-reload
        // watcher must not take our own write for an outside change.
        ed_stamp_pdf_buffer(e, ed_pdf_buffer_for(e, buffer_id));
        e->save_epoch_++;
        status3(e, "\"", path, "\" written (annotations added)");
        ret = true;
        goto done;
    }
    if (ed_is_model3_d_buffer(e, buffer_id)) {
        Model3DSession *sess = ed_get_model3_d_mutable(e, buffer_id);
        if (!ed_save_model3_d_file(e, sess, io_path_v)) goto done;
        mark_written(e, buf, path);
        ret = true;
        goto done;
    }
    // A deck is written in the format its path names -- so `:w deck.odp`
    // on a .pptx is also how one converts.
    if (ed_is_pres_buffer(e, buffer_id)) {
        PresSession *sess = ed_get_pres_mutable(e, buffer_id);
        Str err = STR_INIT;
        if (!pres_save(&sess->doc, io_path_v, &err)) {
            Str msg = str_from(SV_LIT("E212: Can't write \""));
            str_append(&msg, path);
            str_append(&msg, SV_LIT("\": "));
            str_append(&msg, str_view(&err));
            set_status_take(e, msg);
            str_free(&err);
            goto done;
        }
        str_free(&err);
        str_set(&buf->filename, path);
        buf->modified = false;
        sess->modified = false;
        e->save_epoch_++;
        const size_t n = sess->doc.slides.len;
        Str msg = str_from(SV_LIT("\""));
        str_append(&msg, path);
        str_appendf(&msg, "\" written, %zu slide%s", n, n == 1 ? "" : "s");
        set_status_take(e, msg);
        ret = true;
        goto done;
    }
    SheetSession *sheet = ed_get_sheet_mutable(e, buffer_id);
    if (sheet) {
        if (sv_eq_cstr(str_view(&sheet->wb.source_format), "csv")) {
            // Plain text, same as the main-buffer save path below -- works
            // natively and under wasm alike (no binary-write bridge needed).
            Str content = STR_INIT;
            Str err = STR_INIT;
            if (!sheet_save_csv(&sheet->wb, &content, &err)) {
                Str msg = str_from(SV_LIT("E212: Can't write \""));
                str_append(&msg, path);
                str_append(&msg, SV_LIT("\": "));
                str_append(&msg, str_view(&err));
                set_status_take(e, msg);
                str_free(&err);
                str_free(&content);
                goto done;
            }
            str_free(&err);
            const bool opened = write_whole_file(io_path, content.ptr, content.len);
            str_free(&content);
            if (!opened) {
                set_status_cstr(e, "E212: Can't open file for writing");
                goto done;
            }
            str_set(&buf->filename, path);
            buf->modified = false;
            sheet->modified = false;
            e->save_epoch_++;
            status3(e, "\"", path, "\" written");
            ret = true;
            goto done;
        }
        Str out_bytes = STR_INIT, error = STR_INIT;
        const bool ok = editor_sheet_encode(sheet, &out_bytes, &error);
        if (!ok) {
            Str msg = str_from(SV_LIT("E212: Can't write \""));
            str_append(&msg, path);
            str_append(&msg, SV_LIT("\": "));
            str_append(&msg, str_view(&error));
            set_status_take(e, msg);
        }
        str_free(&error);
        if (!ok) {
            str_free(&out_bytes);
            goto done;
        }
        if (!write_whole_file(io_path, str_cstr(&out_bytes), out_bytes.len)) {
            str_free(&out_bytes);
            set_status_cstr(e, "E212: Can't open file for writing");
            goto done;
        }
        editor_sheet_take_original(sheet, &out_bytes);
        str_set(&buf->filename, path);
        buf->modified = false;
        sheet->modified = false;
        e->save_epoch_++;
        status3(e, "\"", path, "\" written");
        ret = true;
        goto done;
    }
    if (ed_is_office_buffer(e, buffer_id)) {
        OfficeSession *office = ed_get_office_mutable(e, buffer_id);
        if (!office) {
            set_status_cstr(e, "E382: Cannot write, office buffer");
            goto done;
        }
        const unsigned char *original = (const unsigned char *)str_cstr(&office->original_bytes);
        const size_t original_len = office->original_bytes.len;
        Str out_bytes = STR_INIT;
        Str err = STR_INIT;
        bool ok = false;
        const StrView fmt = str_view(&office->doc.source_format);
        if (sv_eq_cstr(fmt, "docx")) {
            ok = office_save_docx(&office->doc, original, original_len, &out_bytes, &err);
        } else if (sv_eq_cstr(fmt, "odt")) {
            ok = office_save_odt(&office->doc, original, original_len, &out_bytes, &err);
        } else if (sv_eq_cstr(fmt, "rtf")) {
            // (Written fresh: RTF has no container to copy parts through.)
            ok = office_save_rtf(&office->doc, &out_bytes, &err);
        } else {
            str_set(&err, SV_LIT("unknown office document format"));
        }
        if (!ok) {
            Str msg = str_from(SV_LIT("E212: Can't write \""));
            str_append(&msg, path);
            str_append(&msg, SV_LIT("\": "));
            str_append(&msg, str_view(&err));
            set_status_take(e, msg);
            str_free(&err);
            str_free(&out_bytes);
            goto done;
        }
        str_free(&err);
        if (!write_whole_file(io_path, out_bytes.ptr, out_bytes.len)) {
            str_free(&out_bytes);
            set_status_cstr(e, "E212: Can't open file for writing");
            goto done;
        }
        // Re-baselines original_bytes to what was just written so a later
        // save in the same session copies untouched ZIP entries from the
        // latest saved structure, not the file's state from open time.
        str_set(&office->original_bytes, str_view(&out_bytes));
        str_free(&out_bytes);
        str_set(&buf->filename, path);
        buf->modified = false;
        office->modified = false;
        e->save_epoch_++;
        status3(e, "\"", path, "\" written");
        ret = true;
        goto done;
    }
    // An .Rmd notebook's buffer is the file itself: it falls through to
    // the ordinary text write below, and only its output cache (never the
    // document) is written here.
    if (ed_is_rmd_notebook(e, buffer_id)) ed_notebook_write_output_cache(e, buffer_id);
    if (ed_is_notebook_buffer(e, buffer_id) && !ed_is_rmd_notebook(e, buffer_id)) {
        // The buffer's lines are cell sources in percent format, not the
        // file's bytes -- SaveNotebook re-serializes text + stored outputs
        // as nbformat JSON (see notebook_doc.h).
        Str error = STR_INIT;
        if (!ed_save_notebook(e, buffer_id, io_path_v, &error)) {
            status3(e, "E-notebook: ", str_view(&error), "");
            str_free(&error);
            goto done;
        }
        str_free(&error);
        mark_written(e, buf, path);
        Str msg = str_from(SV_LIT("\""));
        str_append(&msg, path);
        str_appendf(&msg, "\" %zu cells written", ed_get_notebook(e, buffer_id)->doc.cells.len);
        set_status_take(e, msg);
        ret = true;
        goto done;
    }
    {
        // `:set pyindent`: a Python buffer's indentation goes back onto the
        // 4-space grid *before* the write, not after -- the aligned text is what
        // should land on disk, and doing it here (rather than in a Lua on-save
        // poll, which only ever sees a save that already happened) is also what
        // keeps the file and the buffer on screen from disagreeing. Placed after
        // every special-buffer branch above has returned, so an image/PDF/sheet/
        // notebook buffer -- whose `lines` are not the file's bytes -- can never
        // reach it.
        const bool realigned = ed_realign_python_indent(e, buffer_id);
        buf = ed_buffer_at(e, (size_t)buffer_id);
        // A mepml document's include blocks go back to their files first
        // (MepmlSyncIncludesOut), and the document's own file gets its lines
        // without theirs (MepmlLinesForDisk); the save then says which files
        // it wrote, and which block it could not.
        StrList include_notes = STRLIST_INIT;
        EdStrViewList disk_lines = ARRAY_INIT;
        Str ft = LspFiletype(path);
        const bool mepml_doc = sv_eq_cstr(str_view(&ft), "mepml");
        str_free(&ft);
        if (mepml_doc) {
            ed_mepml_sync_includes_out(e, buffer_id, &include_notes);
            buf = ed_buffer_at(e, (size_t)buffer_id);
            disk_lines = ed_mepml_lines_for_disk(e, buf);
        } else {
            for (size_t i = 0; i < buf->lines.len; i++) array_push(&disk_lines, str_view(&buf->lines.items[i]));
        }
        FILE *out = fopen(io_path, "wb");
        if (!out) {
            set_status_cstr(e, "E212: Can't open file for writing");
            array_free(&disk_lines);
            strlist_free(&include_notes);
            goto done;
        }
        for (size_t i = 0; i < disk_lines.len; i++) {
            if (disk_lines.items[i].len) (void)fwrite(disk_lines.items[i].ptr, 1, disk_lines.items[i].len, out);
            (void)fputc('\n', out);
        }
        array_free(&disk_lines);
        mark_written(e, buf, path);
        Str msg = str_from(SV_LIT("\""));
        str_append(&msg, path);
        str_appendf(&msg, "\" %dL written", line_count(buf));
        if (realigned) str_append(&msg, SV_LIT(", indent realigned"));
        for (size_t i = 0; i < include_notes.len; i++) {
            str_append(&msg, SV_LIT("; "));
            str_append(&msg, str_view(&include_notes.items[i]));
        }
        set_status_take(e, msg);
        strlist_free(&include_notes);
        // AFTER THE STREAM IS CLOSED, and that is not tidiness.
        //
        // Part L.4: saving a script a viewer is bound to rebuilds that
        // viewer's scene -- edit the script in one pane, `:w`, and watch the
        // other pane change. The rebuild *reads the file back*, and the
        // first version of this ran while `out` was still open, so it read
        // whatever had reached the disk so far. Usually nothing. An empty
        // Lua chunk loads and runs perfectly happily, so the viewer reported
        // no error at all: it simply went blank, lost its timeline, and came
        // back the moment anything ran the script again. Closing the stream
        // first is the whole fix.
        fclose(out);
        const int rebuilt = ed_viewer_script_saved(e, path);
        if (rebuilt > 0) {
            str_appendf(&e->status_message_, ", %d viewer%s rebuilt", rebuilt, rebuilt == 1 ? "" : "s");
        }
        ret = true;
    }
done:
    str_free(&io_path_s);
    return ret;
}

bool ed_write_buffer_to_path(EditorState *e, int buffer_id, StrView path) {
    // A copy: `path` may view the buffer's own filename, which the write
    // reassigns (the C++ got a std::string copy at every call site).
    Str p = str_from(path);
    const bool ok = write_buffer_to_path_impl(e, buffer_id, str_view(&p));
    str_free(&p);
    return ok;
}

bool ed_save_file(EditorState *e, StrView path, bool force) {
    return ed_save_buffer(e, ed_current_buffer_id(e), path, force);
}

DirEntryList ed_list_directory(EditorState *e, StrView path) {
    (void)e;
    DirEntryList entries = ARRAY_INIT;
    // std::filesystem::directory_iterator(path, skip_permission_denied, ec):
    // the iterator's own order; an unreadable directory lists nothing.
    Str dir = str_from(path);
    StrList names = STRLIST_INIT;
    if (fs_list_dir_native_order(str_cstr(&dir), &names, SIZE_MAX)) {
        for (size_t i = 0; i < names.len; i++) {
            Str full = path_join(path, str_view(&names.items[i]));
            double mtime = 0;
            int64_t ns = 0;
            // entry.last_write_time(): libstdc++'s file_time_type counts
            // from its own epoch, 6437664000 s before the Unix one
            // (__file_clock::_S_epoch_diff), so the number is opaque but
            // comparable -- the same value the C++ produced.
            if (fs_mtime_ns(str_cstr(&full), &ns)) mtime = (double)ns / 1e9 - 6437664000.0;
            const bool is_dir = fs_kind(str_cstr(&full), true) == FS_DIR;
            DirEntry d = {str_from(str_view(&names.items[i])), is_dir, mtime};
            array_push(&entries, d);
            str_free(&full);
        }
    }
    strlist_free(&names);
    str_free(&dir);
    return entries;
}

static Str project_list_path(void) {
    Str dir = persist_data_dir();
    if (dir.len == 0) return dir;
    str_append(&dir, SV_LIT("/projects.json"));
    return dir;
}

StrList ed_list_projects(EditorState *e) {
    (void)e;
    StrList out = STRLIST_INIT;
    Str path = project_list_path();
    JsonValue doc;
    json_init(&doc);
    if (persist_read_json_file(str_cstr(&path), &doc)) {
        const JsonValue *arr = json_object_get(&doc, SV_LIT("projects"));
        if (arr && arr->type == JSON_ARRAY) {
            for (size_t i = 0; i < arr->len; i++) {
                const JsonValue *v = &arr->items[i];
                if (v->type == JSON_STRING) strlist_push(&out, str_view(&v->string));
            }
        }
    }
    json_free(&doc);
    str_free(&path);
    return out;
}

static bool write_project_list(const StrList *list) {
    JsonValue doc;
    json_init(&doc);
    json_set_object(&doc);
    JsonValue *arr = json_object_set(&doc, SV_LIT("projects"));
    json_set_array(arr);
    for (size_t i = 0; i < list->len; i++) json_set_string(json_array_push(arr), str_view(&list->items[i]));
    Str path = project_list_path();
    const bool ok = persist_write_json_file(str_cstr(&path), &doc);
    str_free(&path);
    json_free(&doc);
    return ok;
}

bool ed_add_project(EditorState *e, StrView path) {
    // Resolved to an absolute, symlink-free path before storing -- callers
    // pass "." (mep.projects()'s "add current directory"), and a bare "."
    // would both display uselessly in the picker (every entry just says
    // ".") and silently mean "whatever mep's cwd happens to be later" when
    // mep.project_open() eventually mep.chdir()s to it, rather than the
    // directory actually meant at add time.
    Str p = str_from(path);
    Str canonical_path = STR_INIT;
    if (!fs_realpath(str_cstr(&p), &canonical_path)) str_set(&canonical_path, path);
    str_free(&p);

    StrList list = ed_list_projects(e);
    bool present = false;
    for (size_t i = 0; i < list.len; i++) {
        if (sv_eq(str_view(&list.items[i]), str_view(&canonical_path))) {
            present = true;
            break;
        }
    }
    bool ok = true;
    if (!present) {
        strlist_push(&list, str_view(&canonical_path));
        ok = write_project_list(&list);
    }
    strlist_free(&list);
    str_free(&canonical_path);
    return ok;
}

void ed_remove_project(EditorState *e, StrView path) {
    StrList list = ed_list_projects(e);
    size_t w = 0;
    for (size_t i = 0; i < list.len; i++) {
        if (sv_eq(str_view(&list.items[i]), path)) {
            str_free(&list.items[i]);
        } else {
            list.items[w++] = list.items[i];
        }
    }
    list.len = w;
    write_project_list(&list);
    strlist_free(&list);
}

bool ed_write_all_modified(EditorState *e) {
    int written = 0;
    Str failed = STR_INIT;
    int failed_count = 0;
    for (size_t i = 0; i < e->buffers_.len; i++) {
        BufferCore *buf = ed_buffer_at(e, i);
        if (!buf->modified || buf->deleted) continue;
        // A buffer with no possible save (terminal snapshot, PDF/image
        // viewer -- BufferUnsavable) isn't a failure, it's simply not
        // :wa's business: attempting it would fail every single time and
        // bury real write errors under a permanent E141.
        if (ed_buffer_unsavable(e, (int)i)) continue;
        if (ed_save_buffer(e, (int)i, str_view(&buf->filename), false)) {
            written++;
        } else {
            failed_count++;
            if (failed_count <= 4) {
                buf = ed_buffer_at(e, i);
                if (failed.len != 0) str_append(&failed, SV_LIT(", "));
                str_append(&failed, buf->filename.len == 0 ? SV_LIT("[No Name]") : str_view(&buf->filename));
            }
        }
    }
    if (failed_count == 0) {
        set_status_take(e, str_printf("%d buffer(s) written", written));
        str_free(&failed);
        return true;
    }
    if (failed_count > 4) str_appendf(&failed, " (+%d more)", failed_count - 4);
    status3(e, "E141: not written: ", str_view(&failed), " (no file name, or a write error)");
    str_free(&failed);
    return false;
}

bool ed_is_only_pane_overall(EditorState *e) {
    const LayoutTabs *tabs = ed_tabs(e);
    return tabs->len == 1 && tabs->items[0].root->dir == SPLIT_LEAF;
}

bool ed_is_unsaved_for_quit(EditorState *e, int buffer_id) {
    // Same skips as WriteAllModified/WorkspaceHasModifiedBuffers: a deleted
    // buffer or one with no possible save (terminal snapshot, PDF viewer)
    // has a `modified` flag nothing can clear, so counting it would make
    // :qa refuse forever even right after a successful :wa.
    if (buffer_id < 0 || buffer_id >= (int)e->buffers_.len) return false;
    const BufferCore *buf = ed_buffer_at(e, (size_t)buffer_id);
    if (!buf->modified || buf->deleted) return false;
    if (ed_buffer_unsavable(e, buffer_id)) return false;
    return true;
}

int ed_first_modified_buffer_id(EditorState *e) {
    for (size_t i = 0; i < e->buffers_.len; i++) {
        if (ed_is_unsaved_for_quit(e, (int)i)) return (int)i;
    }
    return -1;
}

bool ed_any_buffer_modified(EditorState *e) { return ed_first_modified_buffer_id(e) >= 0; }

EdIntStrPairList ed_unsaved_buffer_list(EditorState *e) {
    EdIntStrPairList out = ARRAY_INIT;
    for (size_t i = 0; i < e->buffers_.len; i++) {
        if (!ed_is_unsaved_for_quit(e, (int)i)) continue;
        const BufferCore *buf = ed_buffer_at(e, i);
        EdIntStrPair p = {(int)i, buf->filename.len == 0 ? str_from(SV_LIT("[No Name]"))
                                                         : ed_display_path_for_buffer(e, buf)};
        array_push(&out, p);
    }
    return out;
}

bool ed_save_buffer_by_id(EditorState *e, int buffer_id, bool force) {
    if (buffer_id < 0 || buffer_id >= (int)e->buffers_.len) return false;
    BufferCore *buf = ed_buffer_at(e, (size_t)buffer_id);
    if (buf->filename.len == 0) {
        // No target path -- the save/discard popup surfaces this and leaves
        // the buffer in its list rather than silently losing it.
        set_status_cstr(e, "E32: No file name");
        return false;
    }
    return ed_save_buffer(e, buffer_id, str_view(&buf->filename), force);
}

bool ed_read_disk_lines(EditorState *e, StrView path, StrList *out) {
    (void)e;
    if (!out) return false;
    strlist_free(out);
    // ReadFileLines (this TU) is the raw disk read ReadLinesForPath falls
    // back to; call it directly so an open buffer's unsaved edits never
    // shadow the file the popup wants to diff against.
    return ed_internal_read_file_lines(path, out);
}

void ed_quit_current(EditorState *e, bool force) {
    if (!force && ed_is_unsaved_for_quit(e, ed_current_buffer_id(e))) {
        // Hand off to the save/discard popup (mep.set_on_quit_unsaved) with
        // scope "current": it lists just this buffer, lets the user save or
        // discard via a yes/no, then closes the window (:q!) for them. This
        // replaces the bare E37 -- and the old advice to press ":q! to
        // discard", which actually only closed the pane and left the buffer
        // dirty, so the next :qa kept re-prompting for it.
        if (e->quit_unsaved_hook_ref_ != 0 && e->lua_) {
            lua_env_call_ref_with_string(e->lua_, e->quit_unsaved_hook_ref_, SV_LIT("current"));
            return;
        }
        set_status_cstr(e, "E37: No write since last change (add ! to override)");
        return;
    }
    if (e->float_node_) {
        ed_close_float_pane(e, false);
        return;
    }
    if (ed_is_only_pane_overall(e)) {
        e->should_quit_ = true;
    } else {
        ed_close_pane(e);
    }
}

void ed_quit_all(EditorState *e, bool force) {
    if (!force && ed_any_buffer_modified(e)) {
        // Hand off to the save/discard popup (mep.set_on_quit_unsaved) with
        // scope "all": a telescope-style list of every unsaved buffer with a
        // preview, where the user saves or discards each one and the app
        // quits once the list is empty. Replaces the bare E37 refusal.
        if (e->quit_unsaved_hook_ref_ != 0 && e->lua_) {
            lua_env_call_ref_with_string(e->lua_, e->quit_unsaved_hook_ref_, SV_LIT("all"));
            return;
        }
        set_status_cstr(e, "E37: Some buffers have unsaved changes (add ! to override)");
        return;
    }
    e->should_quit_ = true;
}

void ed_reload_current_buffer(EditorState *e, bool force) {
    if (ed_buf(e)->filename.len == 0) {
        set_status_cstr(e, "E32: No file name");
        return;
    }
    if (!force && ed_buf(e)->modified) {
        set_status_cstr(e, "E37: No write since last change (add ! to override)");
        return;
    }
    const int buffer_id = ed_cur_pane(e)->buffer_id;
    if (!ed_buffer_text_is_file_bytes(e, buffer_id)) {
        // Previously this read the raw file straight into `lines`, which for
        // a PDF/image/spreadsheet/office pane means its bytes decoded as
        // text -- garbage in place of the document, and a `modified` flag
        // over the top of it.
        set_status_cstr(e, "This buffer isn't plain text; reopen the file instead");
        return;
    }
    // The whole-vector swap, the fold/mark recovery across it, and the
    // re-clamp of every pane showing this buffer all live in
    // ReloadBufferFromDisk now -- `:e!` and the post-git-action reload are
    // the same operation and must not drift apart.
    if (!ed_reload_buffer_from_disk(e, buffer_id, force)) {
        status3(e, "E484: Can't open file \"", str_view(&ed_buf(e)->filename), "\"");
        return;
    }
    Str msg = str_from(SV_LIT("\""));
    str_append(&msg, str_view(&ed_buf(e)->filename));
    str_appendf(&msg, "\" %dL reloaded", line_count(ed_buf(e)));
    set_status_take(e, msg);
}

// `std::ifstream in(path, std::ios::binary); if (!in) E484 else read it all`
static bool read_whole_file(EditorState *e, StrView path, Str *bytes) {
    Str p = str_from(path);
    const bool ok = fs_read_file(str_cstr(&p), bytes);
    str_free(&p);
    if (!ok) status3(e, "E484: Can't open file \"", path, "\"");
    return ok;
}

static void load_file_impl(EditorState *e, StrView path, bool force_text) {
    if (path.len == 0) {
        set_status_cstr(e, "E32: No file name");
        return;
    }
    {
        // ":e"/"mep.open" on a directory: hand off to whatever's registered via
        // mep.set_on_directory_open (kBuiltinFileTree's mep.tree_open_in_pane)
        // instead of falling through to the FindOrCreateBuffer path below, which
        // would otherwise silently create an empty buffer named after the
        // directory (std::ifstream can't read one). Native-only for now, same
        // as Model3D/mov above -- unlike those, a directory isn't bytes that
        // could be pre-read through the wasm bridge, and nothing yet forwards
        // "is this path a directory" across it.
        Str p = str_from(path);
        const bool is_dir = fs_is_dir(str_cstr(&p));
        str_free(&p);
        if (is_dir) {
            if (e->directory_open_hook_ref_ != 0 && e->lua_) {
                lua_env_call_ref_with_string(e->lua_, e->directory_open_hook_ref_, path);
            }
            return;
        }
    }
    if (image_is_viewer_path(path)) {
        Str bytes = STR_INIT;
        if (read_whole_file(e, path, &bytes)) ed_open_image_in_place(e, path, (const unsigned char *)bytes.ptr, bytes.len);
        str_free(&bytes);
        ed_sync_mode_to_active_pane_buffer(e);
        return;
    }
    // CAD files. `.mepcad` carries the feature tree and reopens
    // parametric; STEP and IGES carry the faces a tree produced and
    // reopen as geometry, which the pane says out loud rather than
    // letting the user discover by trying to change a dimension.
    {
        Str extension = ed_internal_cad_lower_extension(path);
        const StrView ext = str_view(&extension);
        const bool cad = sv_eq_cstr(ext, "mepcad") || sv_eq_cstr(ext, "step") || sv_eq_cstr(ext, "stp") ||
                         sv_eq_cstr(ext, "iges") || sv_eq_cstr(ext, "igs");
        str_free(&extension);
        if (cad) {
            ed_open_cad_in_place(e, path);
            ed_sync_mode_to_active_pane_buffer(e);
            return;
        }
    }
    if (model3d_is_path(path) || model3d_is_blend_path(path)) {
        // Unlike Image/Pdf/Docx above, no bytes-bridge dance: raylib's
        // LoadModel wants a real filesystem path (not an in-memory buffer)
        // for every format it handles, so this whole feature is native-only
        // for now (see MODEL3D.md) -- OpenModel3DInPlace reads the file
        // itself rather than LoadFile pre-reading it.
        ed_open_model3_d_in_place(e, path);
        ed_sync_mode_to_active_pane_buffer(e);
        return;
    }
    if (mov_is_path(path)) {
        // Same "no bytes-bridge dance" reasoning as Model3D just above --
        // mov::OpenMovFile is deliberately lazy (never reads `mdat`, see
        // its own comment), so pre-reading the whole file into `bytes`
        // here would defeat the point.
        ed_open_video_in_place(e, path);
        ed_sync_mode_to_active_pane_buffer(e);
        return;
    }
    if (pdf_is_pdf_path(path)) {
        Str bytes = STR_INIT;
        if (read_whole_file(e, path, &bytes)) ed_open_pdf_in_place(e, path, (const unsigned char *)bytes.ptr, bytes.len);
        str_free(&bytes);
        ed_sync_mode_to_active_pane_buffer(e);
        return;
    }
    if (office_is_docx_path(path) || office_is_odt_path(path) || office_is_rtf_path(path)) {
        Str bytes = STR_INIT;
        if (read_whole_file(e, path, &bytes)) {
            ed_open_office_in_place(e, path, (const unsigned char *)bytes.ptr, bytes.len);
        }
        str_free(&bytes);
        ed_sync_mode_to_active_pane_buffer(e);
        return;
    }
    // Reuse the same buffer for the page and its editable source. A literal
    // :edit opens the source, while normal opens render the page.
    if (html_is_path(path)) {
        int id = editor_html_host_find_buffer(e, path);
        if (id >= 0) {
            if (force_text) editor_html_convert_to_text(e, id);
            else editor_html_convert_to_html(e, id);
            editor_html_host_show_buffer(e, id);
            str_clear(&e->status_message_);
            ed_sync_mode_to_active_pane_buffer(e);
            return;
        }
        if (!force_text) {
            Str bytes = STR_INIT;
            if (read_whole_file(e, path, &bytes))
                editor_html_open_in_place(e, path, path, (const unsigned char *)bytes.ptr, bytes.len);
            str_free(&bytes);
            ed_sync_mode_to_active_pane_buffer(e);
            return;
        }
    }
    if (nb_is_ipynb_path(path) && !force_text) {
        // Same shape as the sheet branch below; the notebook's JSON text
        // is handed over whole and converted to percent-format cell text
        // by OpenNotebookInPlace. `:e` (force_text) shows the raw JSON.
        Str text = STR_INIT;
        if (read_whole_file(e, path, &text)) ed_open_notebook_in_place(e, path, str_view(&text));
        str_free(&text);
        ed_sync_mode_to_active_pane_buffer(e);
        return;
    }
    // A slide deck: the presentation editor (editor_pres_impl.c). A path
    // that does not exist yet starts a new deck to be saved there.
    if (pres_is_presentation_path(path)) {
        ed_open_pres_in_place(e, path);
        ed_sync_mode_to_active_pane_buffer(e);
        return;
    }
    if (sheet_is_csv_path(path) || sheet_is_xlsx_path(path) || sheet_is_ods_path(path)) {
        Str bytes = STR_INIT;
        if (read_whole_file(e, path, &bytes)) {
            ed_open_sheet_in_place(e, path, (const unsigned char *)bytes.ptr, bytes.len);
        }
        str_free(&bytes);
        ed_sync_mode_to_active_pane_buffer(e);
        return;
    }
    bool existed = false;
    int id = ed_find_or_create_buffer(e, path, &existed);
    if (id < 0) return;  // FindOrCreateBuffer already set status_message_
    ed_cur_pane(e)->buffer_id = id;
    ed_cur_pane(e)->cursor = (CursorPos){0, 0};
    ed_cur_pane(e)->scroll_row = 0;
    Str msg = str_from(SV_LIT("\""));
    str_append(&msg, path);
    if (existed) {
        str_appendf(&msg, "\" %dL loaded", line_count(ed_buffer_at(e, (size_t)id)));
    } else {
        str_append(&msg, SV_LIT("\" [New]"));
    }
    set_status_take(e, msg);
    // An .Rmd is ordinary text with a notebook session on top (chunks run
    // in place; see notebook_doc.h). `:e` (force_text) skips the session.
    if (nb_is_rmd_path(path) && !force_text) ed_open_rmd_session(e, id);
    ed_sync_mode_to_active_pane_buffer(e);
}

void ed_load_file(EditorState *e, StrView path, bool force_text) {
    // A copy: callers pass views of editor state (a buffer's filename, the
    // command line) that opening a file can change.
    Str p = str_from(path);
    load_file_impl(e, str_view(&p), force_text);
    str_free(&p);
}

void ed_drop_unused_initial_buffer(EditorState *e) {
    if (e->buffers_.len < 2 || ed_cur_pane(e)->buffer_id == 0) return;
    BufferCore *first = ed_buffer_at(e, 0);
    if (first->deleted || first->filename.len != 0 || first->modified || first->lines.len != 1 ||
        first->lines.items[0].len != 0)
        return;
    // Soft-delete (Buffer::deleted's own comment) rather than erase+shift:
    // a directory argument's on_directory_open hook (kBuiltinFileTree's
    // mep.tree_open_in_pane) runs synchronously inside the LoadFile call
    // just above this function's own call site (main()), and caches the
    // buffer id it creates in a Lua upvalue (mep_oil_by_dir) before this
    // function ever runs -- so "narrow, startup-only, nothing has cached an
    // id yet" doesn't actually hold here. Erasing shifted every later
    // buffer down by one without any way to patch that cached id, silently
    // pointing the tree's own bookkeeping at the wrong buffer (or an
    // out-of-range one) for the rest of the process.
    first->deleted = true;
}

// --- Menu-facing API -------------------------------------------------------

void ed_copy(EditorState *e) { ed_apply_operator_to_selection_or_current_line(e, 'y'); }
void ed_cut(EditorState *e) { ed_apply_operator_to_selection_or_current_line(e, 'd'); }
void ed_paste(EditorState *e) { ed_paste_after(e, 1, 0); }

void ed_new_buffer(EditorState *e) {
    if (ed_buf(e)->modified) {
        set_status_cstr(e, "E37: No write since last change (add ! to override)");
        return;
    }
    int id = ed_create_empty_buffer(e);
    ed_cur_pane(e)->buffer_id = id;
    ed_cur_pane(e)->cursor = (CursorPos){0, 0};
    ed_cur_pane(e)->scroll_row = 0;
    str_clear(&e->status_message_);
}

void ed_begin_command(EditorState *e, StrView prefix) {
    e->mode_ = EDITOR_MODE_COMMAND;
    Str copy = str_from(prefix);
    str_free(&e->command_line_);
    e->command_line_ = copy;
}

void ed_run_command(EditorState *e, StrView cmd) { ed_execute_command_line(e, cmd); }
