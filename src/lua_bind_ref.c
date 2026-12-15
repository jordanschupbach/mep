// The reference manager's native half (kBuiltinReferenceManager):
// mep.ref_path (a library path as std::filesystem::weakly_canonical of
// its absolute form gave it), mep.ref_write (an atomic, compare-and-swap
// rewrite of a library file that reloads the buffers showing it) and
// mep.ref_scan_pdfs (a background job reading the Info dictionary and XMP
// packet of every new PDF under a folder).

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L  // realpath, opendir
#endif
#if !defined(_WIN32) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE  // d_type, DT_*
#endif

#include "lua_bind_ref.h"

#include "base/fs.h"
#include "base/str.h"
#include "editor_bridge.h"
#include "git/util.h"
#include "job.h"
#include "json.h"
#include "lua_env.h"
#include "lua_json.h"
#include "pdf_doc.h"
#include "pdf_filters.h"
#include "pdf_object.h"
#include "pdf_xref.h"
#include "xml_doc.h"

#include "lauxlib.h"
#include "lua.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)
#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#endif

#if !defined(__EMSCRIPTEN__)

// --- weakly_canonical, as libstdc++ computes it ---------------------------------

typedef enum RefStat { REF_STAT_EXISTS, REF_STAT_MISSING, REF_STAT_ERROR } RefStat;

#ifndef _WIN32
// std::filesystem::status: missing for ENOENT/ENOTDIR, any other failure an error.
static RefStat ref_status(const char *path, struct stat *st) {
    if (stat(path, st) == 0) return REF_STAT_EXISTS;
    return (errno == ENOENT || errno == ENOTDIR) ? REF_STAT_MISSING : REF_STAT_ERROR;
}

// `result /= elem` for one element of a path ("/", a name, or "" for a trailing separator).
static void ref_path_append(Str *result, StrView elem) {
    if (sv_eq(elem, SV_LIT("/"))) {
        str_set(result, elem);
        return;
    }
    if (result->len > 0 && result->ptr[result->len - 1] != '/') str_push(result, '/');
    str_append(result, elem);
}

// The next element of `p` from *pos as std::filesystem::path iterates
// it: the root "/", then names; a trailing separator is one empty element.
static bool ref_path_next(StrView p, size_t *pos, StrView *elem) {
    size_t i = *pos;
    if (i > p.len) return false;
    if (i == p.len) {
        *pos = i + 1;
        // A trailing separator after a name is one more, empty, element.
        bool has_name = false;
        for (size_t k = 0; k < p.len && !has_name; k++) has_name = p.ptr[k] != '/';
        if (!has_name || p.ptr[p.len - 1] != '/') return false;
        *elem = sv_make(p.ptr + i, 0);
        return true;
    }
    if (i == 0 && p.ptr[0] == '/') {
        while (i < p.len && p.ptr[i] == '/') i++;
        *pos = i;
        *elem = SV_LIT("/");
        return true;
    }
    size_t j = i;
    while (j < p.len && p.ptr[j] != '/') j++;
    *elem = sv_make(p.ptr + i, j - i);
    while (j < p.len && p.ptr[j] == '/') j++;
    *pos = j;
    return true;
}

// realpath(3), as std::filesystem::canonical uses it.
static bool ref_canonical(const char *path, Str *out) {
    char *rp = realpath(path, NULL);
    if (!rp) return false;
    str_set(out, sv_from_cstr(rp));
    free(rp);
    return true;
}
#endif

// std::filesystem::weakly_canonical(std::filesystem::absolute(path)); false where either set an error.
static bool ref_weakly_canonical(const char *path, Str *out) {
    if (path[0] == '\0') return false;
#ifdef _WIN32
    Str full = STR_INIT;
    bool ok = fs_windows_full_path(path, &full) && fs_weakly_canonical(str_cstr(&full), out);
    str_free(&full);
    for (size_t i = 0; ok && i < out->len; i++)
        if (out->ptr[i] == '\\') out->ptr[i] = '/';
    return ok;
#else
    Str abs = STR_INIT;
    if (path[0] == '/') {
        str_set(&abs, sv_from_cstr(path));
    } else {
        if (!fs_cwd(&abs)) {
            str_free(&abs);
            return false;
        }
        ref_path_append(&abs, sv_from_cstr(path));
    }
    struct stat st;
    const RefStat whole = ref_status(str_cstr(&abs), &st);
    bool ok = false;
    if (whole == REF_STAT_EXISTS) {
        ok = ref_canonical(str_cstr(&abs), out);
    } else if (whole == REF_STAT_MISSING) {
        const StrView p = str_view(&abs);
        Str result = STR_INIT, tmp = STR_INIT;
        size_t pos = 0, rest = 0;
        StrView elem;
        bool error = false;
        while (ref_path_next(p, &pos, &elem)) {
            str_set(&tmp, str_view(&result));
            ref_path_append(&tmp, elem);
            const RefStat s = ref_status(str_cstr(&tmp), &st);
            if (s != REF_STAT_EXISTS) {
                error = s == REF_STAT_ERROR;
                break;
            }
            str_set(&result, str_view(&tmp));
            rest = pos;
        }
        if (!error && result.len > 0) {
            Str canon = STR_INIT;
            error = !ref_canonical(str_cstr(&result), &canon);
            str_free(&result);
            result = canon;
        }
        if (!error) {
            pos = rest;
            while (ref_path_next(p, &pos, &elem)) ref_path_append(&result, elem);
            path_lexically_normal(&result);
            str_set(out, str_view(&result));
            ok = true;
        }
        str_free(&result);
        str_free(&tmp);
    }
    str_free(&abs);
    return ok;
#endif
}
#endif  // !__EMSCRIPTEN__

/**
 * @brief Implements mep.ref_path(path): returns a canonical path and its filesystem kind.
 */
int l_ref_path(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
#if defined(__EMSCRIPTEN__)
    (void)path;
    lua_pushnil(L);
    return 1;
#else
    Str resolved = STR_INIT;
    if (!ref_weakly_canonical(path, &resolved)) {
        str_free(&resolved);
        return 0;
    }
    const char *kind = "other";
    switch (fs_kind(str_cstr(&resolved), true)) {
        case FS_FILE: kind = "file"; break;
        case FS_DIR: kind = "directory"; break;
        case FS_NONE: {
#ifndef _WIN32
            struct stat st;
            if (ref_status(str_cstr(&resolved), &st) == REF_STAT_MISSING) kind = "missing";
#else
            kind = "missing";
#endif
            break;
        }
        default: break;
    }
    lua_pushstring(L, str_cstr(&resolved));
    str_free(&resolved);
    lua_pushstring(L, kind);
    return 2;
#endif
}

/**
 * @brief Implements mep.ref_write(path, before, after): updates a reference file if the snapshot still matches.
 */
int l_ref_write(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    size_t before_size = 0, after_size = 0;
    const char *before = luaL_checklstring(L, 2, &before_size);
    const char *after = luaL_checklstring(L, 3, &after_size);
    Str error = STR_INIT;
#if defined(__EMSCRIPTEN__)
    (void)path;
    (void)before;
    (void)after;
    str_set(&error, SV_LIT("Reference libraries require a native filesystem"));
#else
    EditorState *ed = lua_env_editor(L);
    ARRAY(int) open = ARRAY_INIT;
    Str name = STR_INIT, resolved = STR_INIT;
    const int count = editor_buffer_count_for_lua(ed);
    for (int id = 0; id < count; ++id) {
        if (!editor_buffer_resolved_filename(ed, id, &name)) continue;
        if (!ref_weakly_canonical(str_cstr(&name), &resolved) || strcmp(str_cstr(&resolved), path) != 0) continue;
        if (editor_buffer_modified_for_lua(ed, id)) {
            str_set(&error, SV_LIT("Save the open buffer before updating "));
            str_append(&error, sv_from_cstr(path));
            break;
        }
        array_push(&open, id);
    }
    str_free(&name);
    str_free(&resolved);
    if (error.len == 0) {
        const StrView expected = sv_make(before, before_size);
        if (git_write_file_atomic(path, sv_make(after, after_size), &error, &expected)) {
            for (size_t i = 0; i < open.len; i++) editor_buffer_reload_from_disk(ed, open.items[i], false);
        }
    }
    array_free(&open);
#endif
    const bool ok = error.len == 0;
    lua_pushboolean(L, ok);
    if (ok) {
        str_free(&error);
        return 1;
    }
    lua_pushstring(L, str_cstr(&error));
    str_free(&error);
    return 2;
}

#if !defined(__EMSCRIPTEN__)

// --- PDF metadata ------------------------------------------------------------------------

// `fields[key] = value` when value is non-empty and at most 4 KB.
static void ref_put(JsonValue *fields, const char *key, StrView value) {
    if (value.len > 0 && value.len <= 4096) json_set_string(json_object_set(fields, sv_from_cstr(key)), value);
}

// `*out` = the object `value` points at (NULL: null; a reference: resolved).
static void ref_resolve(const Str *bytes, const PdfXref *xref, const PdfObj *value, PdfObj *out) {
    pdf_obj_free(out);
    pdf_obj_init(out);
    if (!value) return;
    if (value->type == PDF_REFERENCE) {
        pdf_xref_resolve_object((const unsigned char *)bytes->ptr, bytes->len, xref, value->ref_val.num,
                                value->ref_val.gen, out);
    } else {
        pdf_obj_copy(out, value);
    }
}

static bool ref_xml_named(const XmlNode *n, const char *name) {
    return n->type == XML_NODE_ELEMENT && sv_eq(str_view(&n->name), sv_from_cstr(name));
}

static const char *ref_xml_attr(const XmlNode *n, const char *name) {
    const size_t i = xml_node_attribute(n, name);
    return i == XML_NO_ATTR ? "" : xml_attr_as_string(n, i, "");
}

// The XMP packet's Dublin Core / PRISM fields into `fields`.
static void ref_read_xmp(const XmlNode *root, JsonValue *fields) {
    static const char *const kKeys[][2] = {
        {"dc:title", "title"},           {"dc:creator", "author"},  {"dc:publisher", "publisher"},
        {"prism:publicationDate", "date"}, {"prism:doi", "doi"},      {"prism:isbn", "isbn"},
        {"prism:publicationName", "journal"}, {"prism:volume", "volume"}, {"prism:number", "number"}};
    const XmlNode *rdf = strcmp(xml_node_name(root), "rdf:RDF") == 0 ? root : xml_node_child(root, "rdf:RDF");
    if (!rdf) return;
    Str value = STR_INIT;
    for (size_t d = 0; d < rdf->nchildren; d++) {
        const XmlNode *description = rdf->children[d];
        if (!ref_xml_named(description, "rdf:Description")) continue;
        for (size_t k = 0; k < sizeof kKeys / sizeof kKeys[0]; k++) {
            const char *key = kKeys[k][0], *field = kKeys[k][1];
            const XmlNode *element = xml_node_child(description, key);
            str_set(&value, sv_from_cstr(xml_text_get(element)));
            if (value.len == 0) str_set(&value, sv_from_cstr(ref_xml_attr(description, key)));
            if (value.len == 0) {
                const XmlNode *container = xml_node_first_child(element);
                const bool alt = strcmp(xml_node_name(container), "rdf:Alt") == 0;
                for (size_t i = 0; container && i < container->nchildren; i++) {
                    const XmlNode *item = container->children[i];
                    if (!ref_xml_named(item, "rdf:li")) continue;
                    if (alt) {
                        if (value.len == 0 || strcmp(ref_xml_attr(item, "xml:lang"), "x-default") == 0)
                            str_set(&value, sv_from_cstr(xml_text_get(item)));
                    } else {
                        const char *text = xml_text_get(item);
                        if (text[0] != '\0') {
                            if (value.len > 0) str_append(&value, strcmp(field, "author") == 0 ? SV_LIT(" and ") : SV_LIT("; "));
                            str_append(&value, sv_from_cstr(text));
                        }
                    }
                }
            }
            ref_put(fields, field, str_view(&value));
        }
    }
    str_free(&value);
}

// The Info dictionary's and the XMP packet's bibliographic fields of one PDF.
static void ref_read_pdf_fields(const char *path, JsonValue *fields) {
    json_set_object(fields);
    uint64_t size = 0;
    enum { kMaxPdfBytes = 128 * 1024 * 1024, kMaxXmpBytes = 1024 * 1024 };
    if (!fs_file_size(path, &size) || size == 0 || size > kMaxPdfBytes) return;
    Str bytes = STR_INIT;
    if (!fs_read_file(path, &bytes) || bytes.len != size) {
        str_free(&bytes);
        return;
    }
    // The trailer and catalog are sufficient for metadata. Avoid loading
    // the page tree or rasterizing pages for a directory full of books.
    PdfXref xref;
    pdf_xref_init(&xref);
    pdf_xref_load(&xref, (const unsigned char *)bytes.ptr, bytes.len);
    PdfObj info, value, catalog, dictionary;
    pdf_obj_init(&info);
    pdf_obj_init(&value);
    pdf_obj_init(&catalog);
    pdf_obj_init(&dictionary);
    Str raw = STR_INIT, packet = STR_INIT, text = STR_INIT;
    XmlDocument xmp;
    xml_document_init(&xmp);
    if (pdf_xref_is_encrypted(&xref) && !pdf_xref_encryption(&xref)) goto done;
    static const char *const kInfo[][2] = {{"Title", "title"}, {"Author", "author"}, {"Publisher", "publisher"},
                                           {"PublicationDate", "date"}, {"DOI", "doi"}, {"ISBN", "isbn"}};
    ref_resolve(&bytes, &xref, pdf_obj_find(&xref.trailer, "Info"), &info);
    for (size_t i = 0; i < sizeof kInfo / sizeof kInfo[0]; i++) {
        ref_resolve(&bytes, &xref, pdf_obj_find(&info, kInfo[i][0]), &value);
        if (value.type != PDF_STRING) continue;
        str_clear(&text);
        pdf_text_string_to_utf8(str_view(&value.str_val), &text);
        ref_put(fields, kInfo[i][1], str_view(&text));
    }
    ref_resolve(&bytes, &xref, pdf_obj_find(&xref.trailer, "Root"), &catalog);
    const PdfObj *metadata = pdf_obj_find(&catalog, "Metadata");
    if (!metadata || metadata->type != PDF_REFERENCE) goto done;
    if (!pdf_xref_resolve_stream((const unsigned char *)bytes.ptr, bytes.len, &xref, metadata->ref_val.num,
                                 metadata->ref_val.gen, &dictionary, &raw) ||
        raw.len > kMaxXmpBytes || !pdffilter_decode_stream(str_view(&raw), &dictionary, &packet) ||
        packet.len > kMaxXmpBytes)
        goto done;
    if (!xml_document_load(&xmp, packet.ptr, packet.len, NULL)) goto done;
    ref_read_xmp(xml_document_element(&xmp), fields);
done:
    xml_document_free(&xmp);
    str_free(&raw);
    str_free(&packet);
    str_free(&text);
    pdf_obj_free(&info);
    pdf_obj_free(&value);
    pdf_obj_free(&catalog);
    pdf_obj_free(&dictionary);
    pdf_xref_free(&xref);
    str_free(&bytes);
}

// --- The scan job -----------------------------------------------------------------------

typedef struct RefScanTask {
    Str folder;
    StrList known;  // sorted
} RefScanTask;

static void ref_scan_task_free(void *ctx) {
    RefScanTask *t = (RefScanTask *)ctx;
    str_free(&t->folder);
    strlist_free(&t->known);
    free(t);
}

static int ref_known_cmp(const void *key, const void *item) {
    return strcmp((const char *)key, str_cstr((const Str *)item));
}

// The regular (not symlinked) files under `dir`, depth first, as
// recursive_directory_iterator(skip_permission_denied) walks; false on an error.
static bool ref_scan_walk(MepJob *job, const char *dir, const RefScanTask *t, StrList *paths) {
#ifndef _WIN32
    DIR *d = opendir(dir);
    if (!d) return errno == EACCES;
    bool ok = true;
    for (;;) {
        if (job_task_cancelled(job)) break;
        errno = 0;
        struct dirent *e = readdir(d);
        if (!e) {
            ok = errno == 0;
            break;
        }
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        Str path = STR_INIT;
        str_set(&path, sv_from_cstr(dir));
        if (path.len > 0 && path.ptr[path.len - 1] != '/') str_push(&path, '/');
        str_append(&path, sv_from_cstr(e->d_name));
        unsigned char type = e->d_type;
        if (type == DT_UNKNOWN) {
            struct stat st;
            if (lstat(str_cstr(&path), &st) == 0) type = S_ISDIR(st.st_mode) ? DT_DIR : S_ISREG(st.st_mode) ? DT_REG : DT_LNK;
        }
        if (type == DT_REG) {
            if (pdf_is_pdf_path(str_view(&path)) &&
                !bsearch(str_cstr(&path), t->known.items, t->known.len, sizeof(Str), ref_known_cmp))
                strlist_push(paths, str_view(&path));
        } else if (type == DT_DIR) {
            ok = ref_scan_walk(job, str_cstr(&path), t, paths);
        }
        str_free(&path);
        if (!ok) break;
    }
    closedir(d);
    return ok;
#else
    StrList names = STRLIST_INIT;
    if (!fs_list_dir_native_order(dir, &names, SIZE_MAX)) {
        strlist_free(&names);
        return false;
    }
    bool ok = true;
    for (size_t i = 0; ok && i < names.len && !job_task_cancelled(job); i++) {
        Str path = path_join(sv_from_cstr(dir), str_view(&names.items[i]));
        for (size_t c = 0; c < path.len; c++)
            if (path.ptr[c] == '\\') path.ptr[c] = '/';
        const FsKind kind = fs_kind(str_cstr(&path), false);
        if (kind == FS_FILE) {
            if (pdf_is_pdf_path(str_view(&path)) &&
                !bsearch(str_cstr(&path), t->known.items, t->known.len, sizeof(Str), ref_known_cmp))
                strlist_push(paths, str_view(&path));
        } else if (kind == FS_DIR) {
            ok = ref_scan_walk(job, str_cstr(&path), t, paths);
        }
        str_free(&path);
    }
    strlist_free(&names);
    return ok;
#endif
}

static int ref_scan_run(void *ctx, MepJob *job) {
    const RefScanTask *t = (const RefScanTask *)ctx;
    StrList paths = STRLIST_INIT;
    const bool ok = ref_scan_walk(job, str_cstr(&t->folder), t, &paths);
    if (!ok || job_task_cancelled(job)) {
        strlist_free(&paths);
        return 1;
    }
    strlist_sort(&paths);
    JsonValue row;
    json_init(&row);
    Str line = STR_INIT;
    int rc = 0;
    for (size_t i = 0; i < paths.len; i++) {
        if (job_task_cancelled(job)) {
            rc = 1;
            break;
        }
        json_set_object(&row);
        json_set_string(json_object_set(&row, SV_LIT("path")), str_view(&paths.items[i]));
        ref_read_pdf_fields(str_cstr(&paths.items[i]), json_object_set(&row, SV_LIT("fields")));
        str_clear(&line);
        json_dump(&line, &row);
        json_free(&row);
        job_task_emit(job, str_view(&line));
    }
    str_free(&line);
    json_free(&row);
    strlist_free(&paths);
    return rc;
}

typedef struct RefScanCallbacks {
    LuaEnvState *env;
    int ref;
    JsonValue results;  // an array of the parsed rows
} RefScanCallbacks;

static void ref_scan_on_stdout(void *ctx, StrView line) {
    RefScanCallbacks *cb = (RefScanCallbacks *)ctx;
    JsonValue row;
    json_init(&row);
    if (json_parse(line, &row)) {
        JsonValue *slot = json_array_push(&cb->results);
        *slot = row;
    } else {
        json_free(&row);
    }
}

static void ref_scan_on_exit(void *ctx, int code) {
    RefScanCallbacks *cb = (RefScanCallbacks *)ctx;
    if (!lua_env_ref_is_empty(cb->ref)) {
        lua_State *L = cb->env->L;
        lua_rawgeti(L, LUA_REGISTRYINDEX, cb->ref);
        JsonValue null_value;
        json_init(&null_value);
        lua_push_json(L, code == 0 ? &cb->results : &null_value);
        if (lua_pcall(L, 1, 0, 0) != LUA_OK) lua_env_report_error(cb->env);
    }
    lua_env_unref(cb->env, cb->ref);
}

static void ref_scan_callbacks_free(void *ctx) {
    RefScanCallbacks *cb = (RefScanCallbacks *)ctx;
    json_free(&cb->results);
    free(cb);
}
#endif  // !__EMSCRIPTEN__

/**
 * @brief Implements mep.ref_scan_pdfs(folder, known_files, done): scans for uncatalogued PDFs and reads metadata in the background.
 */
int l_ref_scan_pdfs(lua_State *L) {
    const char *folder = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    luaL_checktype(L, 3, LUA_TFUNCTION);
#if defined(__EMSCRIPTEN__)
    (void)folder;
    return 0;
#else
    const lua_Integer count = (lua_Integer)lua_rawlen(L, 2);
    // Every element is checked before anything is allocated.
    for (lua_Integer i = 1; i <= count; ++i) {
        lua_rawgeti(L, 2, i);
        luaL_checkstring(L, -1);
        lua_pop(L, 1);
    }
    RefScanTask *t = (RefScanTask *)calloc(1, sizeof *t);
    if (!t) return luaL_error(L, "out of memory");
    str_set(&t->folder, sv_from_cstr(folder));
    for (lua_Integer i = 1; i <= count; ++i) {
        lua_rawgeti(L, 2, i);
        strlist_push_cstr(&t->known, lua_tostring(L, -1));
        lua_pop(L, 1);
    }
    strlist_sort(&t->known);
    RefScanCallbacks *cb = (RefScanCallbacks *)calloc(1, sizeof *cb);
    if (!cb) {
        ref_scan_task_free(t);
        return luaL_error(L, "out of memory");
    }
    cb->env = lua_env_from_state(L);
    json_init(&cb->results);
    json_set_array(&cb->results);
    lua_pushvalue(L, 3);
    cb->ref = luaL_ref(L, LUA_REGISTRYINDEX);
    JobCallbacks callbacks;
    memset(&callbacks, 0, sizeof callbacks);
    callbacks.on_stdout = ref_scan_on_stdout;
    callbacks.on_exit = ref_scan_on_exit;
    callbacks.ctx = cb;
    callbacks.ctx_free = ref_scan_callbacks_free;
    JobTask task = {ref_scan_run, NULL, ref_scan_task_free, t};
    lua_pushinteger(L, job_manager_spawn_task(task, &callbacks, "reference PDF import"));
    return 1;
#endif
}
