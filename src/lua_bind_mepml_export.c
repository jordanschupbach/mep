// mep.mepml_* -- exports, imports and conversions of mepml documents
// (mepml_convert_format.h, mepml_export.h, mepml_import.h), the run cache,
// and mep.mepml_citations.

#if defined(__linux__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L  // mkstemp, fdopen, close
#endif

#include "lua_bind_mepml.h"

#include "base/fs.h"
#include "base/mem.h"
#include "base/str.h"
#include "editor_buffer_core.h"
#include "editor_mepml.h"
#include "editor_mepml_runs.h"
#include "editor_state.h"
#include "lua_env.h"
#include "mepml_convert_format.h"
#include "mepml_doc.h"
#include "mepml_export.h"
#include "mepml_import.h"
#include "mepml_import_rtf.h"

#include "lauxlib.h"
#include "lua.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__linux__) || defined(__APPLE__)
#include <unistd.h>
#endif

static const MepmlDocument *mepml_export_current(EditorState *ed, bool with_imports) {
    return &editor_mepml_parse_entry(ed, editor_mepml_host_current_buffer(ed), editor_mepml_host_current_core(ed), with_imports)
                ->doc;
}

// The current buffer's file as an absolute path (Editor::MepmlCurrentFile).
static void mepml_export_current_file(EditorState *ed, Str *out) {
    editor_mepml_absolute_file(str_view(&editor_mepml_host_current_core(ed)->filename), out);
}

// std::filesystem::path(file).parent_path(), or "." for "" (the export base).
static void mepml_export_base(StrView file, Str *out) {
    if (file.len == 0) {
        str_set(out, SV_LIT("."));
        return;
    }
    StrView parent, name;
    path_split_parent(file, &parent, &name);
    str_set(out, parent);
}

// What an export of the current buffer to `format` is called, for \when /
// \raw (mepml_convert_export_tags of its plain parse).
static void mepml_export_tags(EditorState *ed, MepmlConvertFormat format, bool beamer, StrList *out) {
    const MepmlExportTags tags =
        mepml_convert_export_tags(format, !beamer && mepml_is_presentation(mepml_export_current(ed, false)), beamer);
    for (size_t i = 0; i < tags.count; i++) strlist_push(out, sv_from_cstr(tags.items[i]));
}

// The current buffer parsed for an export to `format` (Editor::MepmlParseForExport).
static void mepml_export_parse(EditorState *ed, MepmlConvertFormat format, bool beamer, MepmlDocument *out) {
    StrList tags = STRLIST_INIT;
    mepml_export_tags(ed, format, beamer, &tags);
    editor_mepml_parse_for_export(ed, &tags, out);
    strlist_free(&tags);
}

// The generated-file notice names the .mepml it came from.
static void mepml_export_source(StrView file, Str *out) {
    str_clear(out);
    if (file.len == 0) return;
    StrView parent, name;
    path_split_parent(file, &parent, &name);
    str_set(out, name);
}

// `path` written with `text`, as an ofstream did it: false when it could
// not be opened, or (with `check_write`) when the writing failed.
static bool mepml_export_write(const char *path, StrView text, bool check_write) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    const bool ok = text.len == 0 || fwrite(text.ptr, 1, text.len, f) == text.len;
    fclose(f);
    return ok || !check_write;
}

// mepml_ensure_export_dir, *err (replaced) set only when it fails.
static bool mepml_export_ensure_dir(const char *path, Str *err) {
    Str why = STR_INIT;
    const bool ok = mepml_ensure_export_dir(sv_from_cstr(path), &why);
    if (!ok) str_set(err, str_view(&why));
    str_free(&why);
    return ok;
}

static void mepml_export_push_str(lua_State *L, const Str *s) { lua_pushlstring(L, s->ptr ? s->ptr : "", s->len); }

// mep.mepml_run_cache(document, id, key [, output]) -> cached output or nil
// on lookup; true/false on store. Each block has one replaceable entry.
int l_mepml_run_cache(lua_State *L) {
    const bool store = !lua_isnoneornil(L, 4);
#if defined(__linux__) || defined(__APPLE__)
    const char *document = luaL_checkstring(L, 1);
    size_t id_size, key_size;
    const char *id_text = luaL_checklstring(L, 2, &id_size);
    const char *key_text = luaL_checklstring(L, 3, &key_size);
    // A store whose output is no string raises once the entry is known to
    // be writable; nothing is allocated before then.
    bool usable = false;
    Str source = STR_INIT, dir = STR_INIT, path = STR_INIT, key_header = STR_INIT;
    if (document[0]) {
        editor_mepml_absolute_file(sv_from_cstr(document), &source);
        usable = source.len && fs_is_file(source.ptr) && mepml_valid_code_id(sv_make(id_text, id_size));
    }
    if (usable) {
        str_set(&dir, str_view(&source));
        path_lexically_normal(&dir);
        str_append_cstr(&dir, ".mep-cache");
        str_set(&path, str_view(&dir));
        str_append_cstr(&path, "/block-");
        str_append(&path, sv_make(id_text, id_size));
        str_appendf(&key_header, "%zu\n", key_size);
        if (!store && fs_is_file(path.ptr)) {
            Str all = STR_INIT;
            bool hit = false;
            size_t out_at = 0, out_len = 0;
            if (fs_read_file(path.ptr, &all)) {
                const char *p = all.ptr ? all.ptr : "";
                const size_t n = all.len;
                // <key length>\n<key><output length>\n<output>, read the
                // way the istream did: the first line must end in a
                // newline, the second may run to the end of the file.
                const char *nl = memchr(p, '\n', n);
                if (nl && (size_t)(nl - p) + 1 == key_header.len && memcmp(p, key_header.ptr, key_header.len) == 0) {
                    size_t at = key_header.len;
                    if (n - at >= key_size && memcmp(p + at, key_text, key_size) == 0) {
                        at += key_size;
                        if (at < n) {
                            const char *nl2 = memchr(p + at, '\n', n - at);
                            const size_t line_end = nl2 ? (size_t)(nl2 - p) : n;
                            out_at = nl2 ? line_end + 1 : n;
                            out_len = n - out_at;
                            char want[32];
                            const int w = snprintf(want, sizeof want, "%zu", out_len);
                            hit = w > 0 && line_end - at == (size_t)w && memcmp(p + at, want, (size_t)w) == 0;
                        }
                    }
                }
            }
            if (hit) {
                lua_pushlstring(L, all.ptr + out_at, out_len);
                str_free(&all);
                str_free(&source);
                str_free(&dir);
                str_free(&path);
                str_free(&key_header);
                return 1;
            }
            str_free(&all);
        }
    }
    if (usable && store) {
        if (!lua_isstring(L, 4)) {
            str_free(&source);
            str_free(&dir);
            str_free(&path);
            str_free(&key_header);
            luaL_checklstring(L, 4, NULL);  // raises
        }
        size_t output_size;
        const char *output = lua_tolstring(L, 4, &output_size);
        if (fs_mkdir(dir.ptr) || fs_is_dir(dir.ptr)) {
            Str tmp = STR_INIT;
            str_set(&tmp, str_view(&path));
            str_append_cstr(&tmp, ".XXXXXX");
            const int fd = mkstemp(tmp.ptr);
            if (fd >= 0) {
                bool ok = false;
                FILE *file = fdopen(fd, "wb");
                if (file) {
                    char output_header[32];
                    const int oh = snprintf(output_header, sizeof output_header, "%zu\n", output_size);
                    ok = fwrite(key_header.ptr, 1, key_header.len, file) == key_header.len &&
                         fwrite(key_text, 1, key_size, file) == key_size && oh > 0 &&
                         fwrite(output_header, 1, (size_t)oh, file) == (size_t)oh &&
                         fwrite(output, 1, output_size, file) == output_size;
                    ok = (fclose(file) == 0) && ok;
                } else {
                    close(fd);
                }
                if (ok && fs_rename(tmp.ptr, path.ptr)) {
                    str_free(&tmp);
                    str_free(&source);
                    str_free(&dir);
                    str_free(&path);
                    str_free(&key_header);
                    lua_pushboolean(L, true);
                    return 1;
                }
                fs_remove(tmp.ptr);
            }
            str_free(&tmp);
        }
    }
    str_free(&source);
    str_free(&dir);
    str_free(&path);
    str_free(&key_header);
#endif
    if (store) lua_pushboolean(L, false);
    else lua_pushnil(L);
    return 1;
}

// mep.mepml_export_html(path) -> true | nil, err: exports the current
// buffer (imports expanded) as a standalone HTML page.
/**
 * @brief Implements mep.mepml_export_html(path): writes the current mepml buffer as standalone HTML.
 * @param L Lua state; arg 1 is the output path.
 * @return Number of values pushed (1 on success: true; 2 on failure: nil, message).
 */
int l_mepml_export_html(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    EditorState *ed = lua_env_editor(L);
    MepmlDocument doc;
    mepml_document_init(&doc);
    mepml_export_parse(ed, MEPML_CONVERT_HTML, false, &doc);
    Str file = STR_INIT, base = STR_INIT, source = STR_INIT, body = STR_INIT, html = STR_INIT, err = STR_INIT;
    mepml_export_current_file(ed, &file);
    mepml_export_base(str_view(&file), &base);
    mepml_export_source(str_view(&file), &source);
    mepml_to_html_for_path(&doc, sv_from_cstr(path), str_view(&base), &body);  // a presentation is a slideshow
    mepml_convert_append_notice(MEPML_CONVERT_HTML, &doc, str_view(&source), str_view(&body), &html);
    const bool ok = mepml_export_ensure_dir(path, &err) && mepml_export_write(path, str_view(&html), false);
    mepml_document_free(&doc);
    str_free(&file);
    str_free(&base);
    str_free(&source);
    str_free(&body);
    str_free(&html);
    if (!ok) {
        if (err.len == 0) {
            str_set(&err, SV_LIT("cannot write "));
            str_append_cstr(&err, path);
        }
        lua_pushnil(L);
        lua_pushstring(L, str_cstr(&err));
        str_free(&err);
        return 2;
    }
    str_free(&err);
    lua_pushboolean(L, 1);
    return 1;
}

// mep.mepml_export(path [, 'beamer'] [, 'pdf'] [, 'no-notice']) -> true | nil, err:
// exports the current buffer (imports expanded) to the format `path`'s
// extension names -- html, md, org, rtf, docx, odt, tex, txt, pptx or odp
// (mepml_convert.h); a presentation's html and tex are its slideshow and
// Beamer deck. Images resolve against the buffer's own directory. PDF is
// the .tex compiled by the caller (kBuiltinMepml runs mep.tex_compile without
// blocking the editor). With 'beamer', `path` is a .tex and gets the
// Beamer deck whatever the Type; a further 'pdf' says the .tex is on its
// way to a PDF (so \when(pdf, ...) matches). The text exports start with a
// comment saying the file was generated from the .mepml and is not the one
// to edit; 'no-notice' leaves it out, as does `//? Notice: no` in the
// document.
/**
 * @brief Implements mep.mepml_export(path [, 'beamer'] [, 'pdf'] [, 'no-notice']): writes the current mepml buffer in the format named by the path's extension.
 * @param L Lua state; arg 1 is the output path.
 * @return Number of values pushed (1 on success: true; 2 on failure: nil, message).
 */
int l_mepml_export(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    bool beamer = false, pdf = false, notice = true;
    for (int i = 2; i <= lua_gettop(L); ++i) {
        if (!lua_isstring(L, i)) continue;
        const char *flag = lua_tostring(L, i);
        if (strcmp(flag, "beamer") == 0) beamer = true;
        else if (strcmp(flag, "pdf") == 0) pdf = true;
        else if (strcmp(flag, "no-notice") == 0) notice = false;
    }
    const MepmlConvertFormat format = mepml_convert_format_from_path(sv_from_cstr(path));
    // What the export is, for \when / \raw.
    const MepmlConvertFormat tags_format = pdf && format == MEPML_CONVERT_LATEX ? MEPML_CONVERT_PDF : format;
    Str err = STR_INIT;
    bool ok = false;
    if (beamer && format != MEPML_CONVERT_LATEX) {
        str_set(&err, SV_LIT("a Beamer export is written as .tex, not "));
        str_append_cstr(&err, path);
    } else if (!mepml_export_ensure_dir(path, &err)) {
        // (the build directory: `err` says why it could not be made)
    } else if (beamer) {
        EditorState *ed = lua_env_editor(L);
        Str file = STR_INIT, base = STR_INIT, source = STR_INIT, tex = STR_INIT, why = STR_INIT;
        mepml_export_current_file(ed, &file);
        mepml_export_base(str_view(&file), &base);
        mepml_export_source(str_view(&file), &source);
        MepmlDocument doc;
        mepml_document_init(&doc);
        mepml_export_parse(ed, tags_format, beamer, &doc);
        if (!mepml_to_beamer(&doc, str_view(&base), &tex, &why)) str_set(&err, str_view(&why));
        if (tex.len) {
            Str text = STR_INIT;
            if (notice) mepml_convert_append_notice(MEPML_CONVERT_LATEX, &doc, str_view(&source), str_view(&tex), &text);
            else str_set(&text, str_view(&tex));
            ok = mepml_export_write(path, str_view(&text), true);
            if (!ok) {
                str_set(&err, SV_LIT("cannot write "));
                str_append_cstr(&err, path);
            }
            str_free(&text);
        }
        mepml_document_free(&doc);
        str_free(&file);
        str_free(&base);
        str_free(&source);
        str_free(&tex);
        str_free(&why);
    } else if (format == MEPML_CONVERT_MEPML || !mepml_convert_can_export(format) || format == MEPML_CONVERT_PDF) {
        str_set(&err, SV_LIT("cannot export to "));
        str_append_cstr(&err, path);
        str_append_cstr(&err, " (html, md, org, rtf, docx, odt, tex, txt, pptx, odp)");
    } else {
        EditorState *ed = lua_env_editor(L);
        Str file = STR_INIT, base = STR_INIT, source = STR_INIT;
        mepml_export_current_file(ed, &file);
        mepml_export_base(str_view(&file), &base);
        mepml_export_source(str_view(&file), &source);
        MepmlDocument doc;
        mepml_document_init(&doc);
        mepml_export_parse(ed, tags_format, beamer, &doc);
        ok = mepml_export_file(&doc, sv_from_cstr(path), str_view(&base), &err, notice, str_view(&source));
        mepml_document_free(&doc);
        str_free(&file);
        str_free(&base);
        str_free(&source);
    }
    if (ok) {
        str_free(&err);
        lua_pushboolean(L, 1);
        return 1;
    }
    lua_pushnil(L);
    lua_pushstring(L, str_cstr(&err));
    str_free(&err);
    return 2;
}

// mep.mepml_export_path(ext) -> path: where an export of the current
// buffer to `ext` (html, pdf, docx ...) goes: `<stem>.<ext>` in the
// document's build directory -- `build` beside it, or what its
// `//? Build:` header names (mepml_convert.h, ExportPath). An untitled
// buffer exports as `untitled.<ext>` under the working directory's.
/**
 * @brief Implements mep.mepml_export_path(ext): the path an export of the current mepml buffer to `ext` is written to, inside the document's build directory (`build` beside it, or its `//? Build:` header's).
 * @param L Lua state; arg 1 is the extension (html, pdf, docx ...).
 * @return Number of values pushed (1: the path).
 */
int l_mepml_export_path(lua_State *L) {
    const char *ext = luaL_checkstring(L, 1);
    EditorState *ed = lua_env_editor(L);
    Str file = STR_INIT, out = STR_INIT;
    mepml_export_current_file(ed, &file);
    mepml_export_path(mepml_export_current(ed, true), str_view(&file), sv_from_cstr(ext), &out);
    lua_pushstring(L, str_cstr(&out));
    str_free(&file);
    str_free(&out);
    return 1;
}

// mep.mepml_post_script(out...) -> script, dir | nil: the current buffer's
// `//? Post:` command as a Bourne-shell script for `sh -c`, with
// MEP_SOURCE, MEP_BUILD and MEP_OUT (the exports `out...`, absolute)
// exported in front, and the directory to run it in (the document's);
// nil when the document has no Post line.
/**
 * @brief Implements mep.mepml_post_script(out...): the current mepml buffer's `//? Post:` command as a shell script (MEP_SOURCE, MEP_BUILD and MEP_OUT exported in front) and the directory to run it in; nil without one.
 * @param L Lua state; args are the export paths just written.
 * @return Number of values pushed (2: script, directory; 1: nil when the document has no Post).
 */
int l_mepml_post_script(lua_State *L) {
    StrList outs = STRLIST_INIT;
    for (int i = 1; i <= lua_gettop(L); ++i)
        if (lua_isstring(L, i)) strlist_push(&outs, sv_from_cstr(lua_tostring(L, i)));
    EditorState *ed = lua_env_editor(L);
    Str file = STR_INIT, script = STR_INIT, dir = STR_INIT;
    mepml_export_current_file(ed, &file);
    mepml_post_shell_script(mepml_export_current(ed, true), str_view(&file), &outs, &script);
    strlist_free(&outs);
    if (script.len == 0) {
        str_free(&file);
        str_free(&script);
        lua_pushnil(L);
        return 1;
    }
    if (file.len == 0) {
        if (!fs_cwd(&dir)) str_clear(&dir);
    } else {
        StrView parent, name;
        path_split_parent(str_view(&file), &parent, &name);
        str_set(&dir, parent);
    }
    lua_pushstring(L, str_cstr(&script));
    lua_pushstring(L, str_cstr(&dir));
    str_free(&file);
    str_free(&script);
    str_free(&dir);
    return 2;
}

// mep.mepml_import(in_path, out_path) -> out_path | nil, err: converts an
// html/md/org/rtf/docx/odt/txt file to mepml and writes it to out_path
// (pictures inside DOCX/ODT/RTF go to a "<stem>_media" directory beside
// it). Overwrites out_path: the caller asks first.
/**
 * @brief Implements mep.mepml_import(in_path, out_path): converts a document to mepml and writes it.
 * @param L Lua state; arg 1 is the document, arg 2 the .mepml to write.
 * @return Number of values pushed (1 on success: the output path; 2 on failure: nil, message).
 */
int l_mepml_import(lua_State *L) {
    const char *in = luaL_checkstring(L, 1);
    const char *out = luaL_checkstring(L, 2);
    Str text = STR_INIT, err = STR_INIT;
    if (!mepml_convert_can_import(mepml_convert_format_from_path(sv_from_cstr(in)))) {
        str_set(&err, SV_LIT("cannot import "));
        str_append_cstr(&err, in);
        str_append_cstr(&err, " (html, md, org, rtf, docx, odt, txt)");
    } else if (mepml_import_file(in, sv_from_cstr(out), &text, &err)) {
        if (mepml_export_write(out, str_view(&text), true)) {
            str_free(&text);
            str_free(&err);
            lua_pushstring(L, out);
            return 1;
        }
        str_set(&err, SV_LIT("cannot write "));
        str_append_cstr(&err, out);
    }
    str_free(&text);
    lua_pushnil(L);
    lua_pushstring(L, str_cstr(&err));
    str_free(&err);
    return 2;
}

// `text` split into lines at '\n', each without a trailing '\r'; a final
// newline ends the last line rather than starting another.
static void mepml_export_split(StrView text, StrList *out) {
    size_t pos = 0;
    while (pos < text.len) {
        const char *nl = memchr(text.ptr + pos, '\n', text.len - pos);
        const size_t end = nl ? (size_t)(nl - text.ptr) : text.len;
        StrView line = sv_make(text.ptr + pos, end - pos);
        if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
        strlist_push(out, line);
        pos = end + 1;
    }
}

// mep.mepml_convert_text(text, from, to [, path]) -> text | nil, err:
// converts `text`, a document in the format `from` (mepml, md, org, html,
// rtf), to the text format `to` (md, org, html, txt, tex) by way of mepml:
// the same conversion `mep-mepml convert` and mep.mepml_import do, in
// memory. `path`, the document's file, resolves what it imports and the
// base of its pictures (the current buffer's file when omitted). The
// result carries no generated-file notice: it is not an export of a
// .mepml. The Org export commands' Markdown backend (<leader>oem).
/**
 * @brief Implements mep.mepml_convert_text(text, from, to [, path]): converts a document between text formats through mepml.
 * @param L Lua state; arg 1 is the document text, arg 2 its format, arg 3 the format wanted, arg 4 its file path.
 * @return Number of values pushed (1 on success: the converted text; 2 on failure: nil, message).
 */
int l_mepml_convert_text(lua_State *L) {
    const char *text_arg = luaL_checkstring(L, 1);
    const MepmlConvertFormat from = mepml_convert_format_from_name(sv_from_cstr(luaL_checkstring(L, 2)));
    const MepmlConvertFormat to = mepml_convert_format_from_name(sv_from_cstr(luaL_checkstring(L, 3)));
    const StrView text = sv_from_cstr(text_arg);
    EditorState *ed = lua_env_editor(L);
    Str path = STR_INIT, base = STR_INIT, err = STR_INIT, source = STR_INIT, out = STR_INIT;
    if (lua_isstring(L, 4)) str_set(&path, sv_from_cstr(lua_tostring(L, 4)));
    else mepml_export_current_file(ed, &path);
    mepml_export_base(str_view(&path), &base);
    switch (from) {
        case MEPML_CONVERT_MEPML: str_set(&source, text); break;
        case MEPML_CONVERT_MARKDOWN: mepml_from_markdown(text, &source); break;
        case MEPML_CONVERT_ORG: mepml_from_org(text, &source); break;
        case MEPML_CONVERT_HTML: mepml_from_html(text, &source); break;
        case MEPML_CONVERT_RTF: mepml_rtf_import(text, sv_make("", 0), sv_make("", 0), &source); break;
        default:
            str_set(&err, SV_LIT("cannot read "));
            str_append_cstr(&err, lua_tostring(L, 2));
            str_append_cstr(&err, " text (mepml, md, org, html, rtf)");
    }
    if (err.len == 0) {
        StrList lines = STRLIST_INIT;
        mepml_export_split(str_view(&source), &lines);
        StrView *views = xmalloc(xmul(lines.len ? lines.len : 1, sizeof *views));
        for (size_t i = 0; i < lines.len; i++) views[i] = str_view(&lines.items[i]);
        MepmlDocument plain;
        mepml_document_init(&plain);
        mepml_parse(views, lines.len, false, &plain);
        const MepmlExportTags tags = mepml_convert_export_tags(to, mepml_is_presentation(&plain), false);
        mepml_document_free(&plain);
        StrView tag_views[5];
        for (size_t i = 0; i < tags.count && i < 5; i++) tag_views[i] = sv_from_cstr(tags.items[i]);
        const MepmlReader reader = {editor_mepml_read_file_lines, NULL};
        MepmlDocument doc;
        mepml_document_init(&doc);
        mepml_parse_for_export(str_view(&path), views, lines.len, &reader, tag_views, tags.count, &doc);
        free(views);
        strlist_free(&lines);
        switch (to) {
            case MEPML_CONVERT_MEPML: str_set(&out, str_view(&source)); break;
            case MEPML_CONVERT_MARKDOWN: mepml_to_markdown(&doc, &out); break;
            case MEPML_CONVERT_ORG: mepml_to_org(&doc, &out); break;
            case MEPML_CONVERT_HTML: mepml_to_html_for(&doc, &out); break;
            case MEPML_CONVERT_TEXT: mepml_to_plain_text(&doc, &out); break;
            case MEPML_CONVERT_LATEX: mepml_to_latex(&doc, str_view(&base), &out); break;
            default:
                str_set(&err, SV_LIT("cannot write "));
                str_append_cstr(&err, lua_tostring(L, 3));
                str_append_cstr(&err, " text (mepml, md, org, html, txt, tex)");
        }
        mepml_document_free(&doc);
    }
    str_free(&path);
    str_free(&base);
    str_free(&source);
    if (err.len == 0) {
        mepml_export_push_str(L, &out);
        str_free(&out);
        str_free(&err);
        return 1;
    }
    str_free(&out);
    lua_pushnil(L);
    lua_pushstring(L, str_cstr(&err));
    str_free(&err);
    return 2;
}

/**
 * @brief Implements mep.mepml_citations(text): returns citation declarations and their line ranges in source order.
 */
int l_mepml_citations(lua_State *L) {
    size_t size = 0;
    const char *data = luaL_checklstring(L, 1, &size);
    StrList lines = STRLIST_INIT;
    mepml_export_split(sv_make(data, size), &lines);
    StrView *views = xmalloc(xmul(lines.len ? lines.len : 1, sizeof *views));
    for (size_t i = 0; i < lines.len; i++) views[i] = str_view(&lines.items[i]);
    MepmlDocument doc;
    mepml_document_init(&doc);
    mepml_parse(views, lines.len, true, &doc);
    free(views);
    strlist_free(&lines);
    lua_newtable(L);
    int index = 1;
    for (size_t bi = 0; bi < doc.blocks.len; bi++) {
        const MepmlBlock *block = &doc.blocks.items[bi];
        if (block->kind != MEPML_BLOCK_CITATION || block->value.len == 0) continue;
        lua_createtable(L, 0, 5);
        mepml_export_push_str(L, &block->value);
        lua_setfield(L, -2, "key");
        lua_pushstring(L, str_cstr(&block->keyword));
        lua_setfield(L, -2, "type");
        lua_pushinteger(L, (lua_Integer)block->line_start + 1);
        lua_setfield(L, -2, "first");
        lua_pushinteger(L, (lua_Integer)block->line_end + 1);
        lua_setfield(L, -2, "last");
        lua_createtable(L, 0, (int)block->fields.len);
        for (size_t i = 0; i < block->fields.len; i++) {
            mepml_export_push_str(L, &block->fields.items[i].value);
            lua_setfield(L, -2, str_cstr(&block->fields.items[i].name));
        }
        lua_setfield(L, -2, "fields");
        lua_rawseti(L, -2, index++);
    }
    mepml_document_free(&doc);
    return 1;
}
