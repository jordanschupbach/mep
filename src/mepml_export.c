// mepml's exports: which writer each format goes to, the LaTeX/Beamer and
// HTML exports' glue, the build directory, the Post command and the
// pictures an export carries along. See mepml_export.h.
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L  // setenv, fchmod, fileno
#endif
#include "mepml_export.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif

#include "base/fs.h"
#include "doc_export.h"
#include "mepml_export_internal.h"
#include "mepml_slides.h"

static StrView sv_of(const Str *s) { return sv_make(s->ptr, s->len); }

// --- paths, as std::filesystem::path has them ----------------------------

static bool is_sep(char c) {
#ifdef _WIN32
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

// parent_path().
static StrView parent_of(StrView p) {
    StrView parent, name;
    path_split_parent(p, &parent, &name);
    return parent;
}

// operator/: `b` alone when it is absolute, else `a`, a separator unless
// `a` is empty or ends with one, and `b`.
static void path_append(Str *a, StrView b) {
    if (path_is_absolute(b)) {
        str_set(a, b);
        return;
    }
    if (a->len > 0 && !is_sep(a->ptr[a->len - 1])) str_push(a, '/');
    str_append(a, b);
}

// absolute(): the current directory / p, for a relative p. False when the
// current directory cannot be had (and *out is then p alone).
static bool path_absolute(StrView p, Str *out) {
    str_clear(out);
    if (path_is_absolute(p)) {
        str_set(out, p);
        return true;
    }
    if (!fs_cwd(out)) {
        str_set(out, p);
        return false;
    }
    if (p.len > 0) path_append(out, p);
    return true;
}

// stem(): the filename without its extension (".bashrc" is all stem).
static StrView path_stem(StrView p) {
    StrView parent, name;
    path_split_parent(p, &parent, &name);
    if (sv_eq_cstr(name, ".") || sv_eq_cstr(name, "..")) return name;
    const size_t dot = sv_rfind_char(name, '.');
    if (dot == SV_NPOS || dot == 0) return name;
    return sv_sub(name, 0, dot);
}

static bool trim_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

static void trim_into(Str *s) {
    size_t a = 0;
    while (a < s->len && trim_space(s->ptr[a])) a++;
    size_t b = s->len;
    while (b > a && trim_space(s->ptr[b - 1])) b--;
    str_truncate(s, b);
    str_erase(s, 0, a);
}

// --- the exports' glue ------------------------------------------------------

static void beamer_deck(const MepmlDocument *doc, StrView base_dir, Str *out) {
    MepmlHtmlOptions opts = mepml_html_options_default();
    opts.standalone = false;
    MepmlSlideHtmls frags = {NULL, 0, 0};
    mepml_slide_fragments(doc, &opts, &frags);
    DocBeamerFrame *frames = calloc(frags.len ? frags.len : 1, sizeof *frames);
    for (size_t i = 0; i < frags.len; i++) {
        frames[i].title_html = sv_of(&frags.items[i].title);
        frames[i].body_html = sv_of(&frags.items[i].body);
    }
    Str subtitle = STR_INIT, author = STR_INIT, date = STR_INIT, lang = STR_INIT;
    mepml_meta_value(doc, sv_from_cstr("subtitle"), &subtitle);
    mepml_meta_value(doc, sv_from_cstr("author"), &author);
    mepml_meta_value(doc, sv_from_cstr("date"), &date);
    mepml_document_language(doc, &lang);
    Str deck = doc_export_html_slides_to_beamer(frames, frags.len, sv_of(&doc->title), sv_of(&subtitle), sv_of(&author), sv_of(&date),
                                                base_dir, sv_of(&lang));
    str_append(out, sv_of(&deck));
    str_free(&deck);
    str_free(&subtitle);
    str_free(&author);
    str_free(&date);
    str_free(&lang);
    free(frames);
    mepml_slide_htmls_free(&frags);
}

bool mepml_to_beamer(const MepmlDocument *doc, StrView base_dir, Str *out, Str *error) {
    MepmlSlides slides = {NULL, 0, 0};
    mepml_slides(doc, 0, &slides);
    const bool none = slides.len == 0;
    mepml_slides_free(&slides);
    if (none) {
        if (error) str_set(error, sv_from_cstr("no \\slide in the document: a Beamer deck is made of its \\slide blocks"));
        return false;
    }
    beamer_deck(doc, base_dir, out);
    return true;
}

void mepml_to_latex(const MepmlDocument *doc, StrView base_dir, Str *out) {
    if (mepml_is_presentation(doc)) {
        beamer_deck(doc, base_dir, out);
        return;
    }
    MepmlHtmlOptions opts = mepml_html_options_default();
    opts.standalone = false;
    Str html = STR_INIT, author = STR_INIT, lang = STR_INIT;
    mepml_to_html(doc, &opts, &html);
    mepml_meta_value(doc, sv_from_cstr("author"), &author);
    mepml_document_language(doc, &lang);
    Str tex = doc_export_html_to_latex(sv_of(&html), sv_of(&doc->title), sv_of(&author), base_dir, sv_of(&lang));
    str_append(out, sv_of(&tex));
    str_free(&tex);
    str_free(&lang);
    str_free(&author);
    str_free(&html);
}

void mepml_to_html_for(const MepmlDocument *doc, Str *out) {
    const MepmlHtmlOptions opts = mepml_html_options_default();
    if (mepml_is_presentation(doc)) mepml_to_slides_html(doc, &opts, out);
    else mepml_to_html(doc, &opts, out);
}

void mepml_to_html_for_path(const MepmlDocument *doc, StrView path, StrView base_dir, Str *out) {
    MepmlHtmlOptions opts = mepml_html_options_default();
    opts.base_dir = base_dir;
    const StrView dir = parent_of(path);
    opts.out_dir = dir.len == 0 ? sv_from_cstr(".") : dir;
    opts.source_lines = true;
    if (mepml_is_presentation(doc)) mepml_to_slides_html(doc, &opts, out);
    else mepml_to_html(doc, &opts, out);
}

// --- the build directory and the Post command -------------------------------

static void shell_quoted(Str *o, StrView s) {
    str_push(o, '\'');
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] == '\'') str_append_cstr(o, "'\\''");
        else str_push(o, s.ptr[i]);
    }
    str_push(o, '\'');
}

// The document's directory, absolute; the working directory for an
// untitled buffer.
static void document_dir(StrView source, Str *out) {
    if (source.len == 0) {
        if (!fs_cwd(out)) str_clear(out);
        return;
    }
    Str abs = STR_INIT;
    path_absolute(source, &abs);
    str_set(out, parent_of(sv_of(&abs)));
    str_free(&abs);
}

void mepml_build_dir(const MepmlDocument *doc, Str *out) {
    str_clear(out);
    mepml_meta_value(doc, sv_from_cstr("build"), out);
    trim_into(out);
    if (out->len == 0) str_set(out, sv_from_cstr("build"));
    while (out->len > 1 && out->ptr[out->len - 1] == '/') str_truncate(out, out->len - 1);
}

void mepml_post_command(const MepmlDocument *doc, Str *out) {
    str_clear(out);
    mepml_meta_value(doc, sv_from_cstr("post"), out);
    trim_into(out);
}

static void build_path(const MepmlDocument *doc, StrView source, Str *out) {
    Str build = STR_INIT;
    mepml_build_dir(doc, &build);
    if (path_is_absolute(sv_of(&build))) {
        str_set(out, sv_of(&build));
    } else {
        document_dir(source, out);
        path_append(out, sv_of(&build));
    }
    str_free(&build);
}

void mepml_export_path(const MepmlDocument *doc, StrView source, StrView ext, Str *out) {
    Str stem = STR_INIT;
    str_set(&stem, source.len == 0 ? sv_from_cstr("untitled") : path_stem(source));
    if (stem.len == 0) str_set(&stem, sv_from_cstr("untitled"));
    StrView e = ext;
    if (e.len > 0 && e.ptr[0] == '.') e = sv_tail(e, 1);
    str_push(&stem, '.');
    str_append(&stem, e);
    str_clear(out);
    build_path(doc, source, out);
    path_append(out, sv_of(&stem));
    path_lexically_normal(out);
    str_free(&stem);
}

// create_directories(): every missing directory down to `dir`; false with
// errno as std::filesystem would report it.
static bool create_directories_at(const char *dir, bool top) {
    struct stat st;
    if (stat(dir, &st) == 0) {
        if (S_ISDIR(st.st_mode)) return true;
        // (libstdc++ reports no error for a file in the way of the whole
        // path -- the caller's message then has no reason after it -- and
        // mkdir's ENOTDIR for one in the way of a parent.)
        errno = top ? 0 : ENOTDIR;
        return false;
    }
    Str p = str_from_cstr(dir);
    while (p.len > 1 && is_sep(p.ptr[p.len - 1])) str_truncate(&p, p.len - 1);
    const StrView parent = parent_of(sv_of(&p));
    bool ok = true;
    if (parent.len > 0 && parent.len < p.len) {
        Str ps = str_from(parent);
        ok = create_directories_at(str_cstr(&ps), false);
        str_free(&ps);
    }
    if (ok) {
#ifdef _WIN32
        if (_mkdir(str_cstr(&p)) != 0 && errno != EEXIST) ok = false;
#else
        if (mkdir(str_cstr(&p), 0777) != 0 && errno != EEXIST) ok = false;
#endif
    }
    str_free(&p);
    return ok;
}

static bool create_directories(const char *dir) { return create_directories_at(dir, true); }

bool mepml_ensure_export_dir(StrView path, Str *error) {
    const StrView dir = parent_of(path);
    if (dir.len == 0) return true;
    Str d = str_from(dir);
    errno = 0;
    const bool made = create_directories(str_cstr(&d));
    const int err = made ? 0 : errno;
    if (fs_is_dir(str_cstr(&d))) {
        str_free(&d);
        return true;
    }
    if (error) {
        str_set(error, sv_from_cstr("cannot create "));
        str_append(error, sv_of(&d));
        if (err) {
            str_append_cstr(error, ": ");
            str_append_cstr(error, strerror(err));
        }
    }
    str_free(&d);
    return false;
}

static void absolute_normal(StrView p, Str *out) {
    path_absolute(p, out);
    path_lexically_normal(out);
}

void mepml_post_environment(const MepmlDocument *doc, StrView source, const StrList *outs, MepmlAttrs *env) {
    Str out = STR_INIT, abs = STR_INIT;
    for (size_t i = 0; i < outs->len; i++) {
        absolute_normal(sv_of(&outs->items[i]), &abs);
        if (out.len > 0) str_push(&out, ' ');
        str_append(&out, sv_of(&abs));
    }
    str_clear(&abs);
    if (source.len > 0) absolute_normal(source, &abs);
    mepml_attrs_push(env, sv_from_cstr("MEP_SOURCE"), sv_of(&abs));
    str_clear(&abs);
    build_path(doc, source, &abs);
    path_lexically_normal(&abs);
    mepml_attrs_push(env, sv_from_cstr("MEP_BUILD"), sv_of(&abs));
    mepml_attrs_push(env, sv_from_cstr("MEP_OUT"), sv_of(&out));
    str_free(&abs);
    str_free(&out);
}

void mepml_post_shell_script(const MepmlDocument *doc, StrView source, const StrList *outs, Str *out) {
    Str cmd = STR_INIT;
    mepml_post_command(doc, &cmd);
    if (cmd.len == 0) {
        str_free(&cmd);
        return;
    }
    MepmlAttrs env = {NULL, 0, 0};
    mepml_post_environment(doc, source, outs, &env);
    for (size_t i = 0; i < env.len; i++) {
        str_append(out, sv_of(&env.items[i].name));
        str_push(out, '=');
        shell_quoted(out, sv_of(&env.items[i].value));
        str_append_cstr(out, "; export ");
        str_append(out, sv_of(&env.items[i].name));
        str_append_cstr(out, "; ");
    }
    str_append(out, sv_of(&cmd));
    mepml_attrs_free(&env);
    str_free(&cmd);
}

bool mepml_run_post_command(const MepmlDocument *doc, StrView source, const StrList *outs, Str *error) {
    Str cmd = STR_INIT;
    mepml_post_command(doc, &cmd);
    if (cmd.len == 0) {
        str_free(&cmd);
        return true;
    }
    Str here = STR_INIT, dir = STR_INIT;
    if (!fs_cwd(&here)) str_clear(&here);
    document_dir(source, &dir);
#ifdef _WIN32
    const bool entered = _chdir(str_cstr(&dir)) == 0;
#else
    const bool entered = chdir(str_cstr(&dir)) == 0;
#endif
    if (!entered) {
        if (error) {
            str_set(error, sv_from_cstr("Post: cannot enter "));
            str_append(error, sv_of(&dir));
        }
        str_free(&dir);
        str_free(&here);
        str_free(&cmd);
        return false;
    }
    // The environment is set in the process (the child inherits it), so the
    // command runs the same under sh and under cmd.exe.
    MepmlAttrs env = {NULL, 0, 0};
    mepml_post_environment(doc, source, outs, &env);
    for (size_t i = 0; i < env.len; i++) {
#if defined(_WIN32)
        _putenv_s(str_cstr(&env.items[i].name), str_cstr(&env.items[i].value));
#else
        setenv(str_cstr(&env.items[i].name), str_cstr(&env.items[i].value), 1);
#endif
    }
    mepml_attrs_free(&env);
    int rc = system(str_cstr(&cmd));
#if !defined(_WIN32)
    // system() hands back wait()'s status word: the exit code is in the high byte.
    if (rc != -1 && (rc & 0x7f) == 0) rc = (rc >> 8) & 0xff;
#endif
    if (here.len > 0) {
#ifdef _WIN32
        (void)_chdir(str_cstr(&here));
#else
        if (chdir(str_cstr(&here)) != 0) {
        }
#endif
    }
    const bool ok = rc == 0;
    if (!ok && error) {
        str_set(error, sv_from_cstr("Post: `"));
        str_append(error, sv_of(&cmd));
        str_appendf(error, "` exited with %d", rc);
    }
    str_free(&dir);
    str_free(&here);
    str_free(&cmd);
    return ok;
}

// --- the pictures an export names, and their copies --------------------------

// Relative, and staying inside the document's directory once `.` and `..`
// segments are resolved: the paths mepml_copy_pictures can mirror.
static bool in_tree_picture(StrView p) {
    if (p.len == 0 || sv_find(p, sv_from_cstr("://"), 0) != SV_NPOS || sv_starts_with(p, sv_from_cstr("data:"))) return false;
    if (path_is_absolute(p) || p.ptr[0] == '/') return false;
    Str n = str_from(p);
    path_lexically_normal(&n);
    const StrView v = sv_of(&n);
    const bool ok = v.len > 0 && !sv_eq_cstr(v, ".") && !sv_starts_with(v, sv_from_cstr("../")) && !sv_eq_cstr(v, "..");
    str_free(&n);
    return ok;
}

static void add_picture(StrList *out, StrView p) {
    if (!in_tree_picture(p)) return;
    for (size_t i = 0; i < out->len; i++)
        if (sv_eq(sv_of(&out->items[i]), p)) return;
    strlist_push(out, p);
}

void mepml_document_pictures(const MepmlDocument *doc, StrList *out) {
    for (size_t bi = 0; bi < doc->blocks.len; bi++) {
        const MepmlBlock *b = &doc->blocks.items[bi];
        if (b->kind == MEPML_BLOCK_IMAGE || b->kind == MEPML_BLOCK_VIDEO) add_picture(out, sv_of(&b->value));
        if (b->kind == MEPML_BLOCK_CODE && b->result_format.len == 0)
            for (size_t i = 0; i < b->result_images.len; i++) add_picture(out, sv_of(&b->result_images.items[i].text));
        for (size_t r = 0; r < b->rows.len; r++)
            for (size_t c = 0; c < b->rows.items[r].len; c++)
                if (b->rows.items[r].items[c].image.len > 0) add_picture(out, sv_of(&b->rows.items[r].items[c].image));
    }
}

// equivalent(): the same file; false when either cannot be stat'ed.
static bool equivalent(const char *a, const char *b) {
    struct stat sa, sb;
    if (stat(a, &sa) != 0 || stat(b, &sb) != 0) return false;
    return sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
}

static bool copy_overwrite(const char *from, const char *to, int *err) {
    Str bytes = STR_INIT;
    errno = 0;
    if (!fs_read_file(from, &bytes)) {
        *err = errno ? errno : EIO;
        str_free(&bytes);
        return false;
    }
    FILE *f = fopen(to, "wb");
    if (!f) {
        *err = errno;
        str_free(&bytes);
        return false;
    }
#ifndef _WIN32
    // (std::filesystem::copy_file gives the copy the original's permissions.)
    struct stat st;
    if (stat(from, &st) == 0) (void)fchmod(fileno(f), st.st_mode & 07777);
#endif
    const bool ok = bytes.len == 0 || fwrite(bytes.ptr, 1, bytes.len, f) == bytes.len;
    *err = ok ? 0 : errno;
    if (fclose(f) != 0 && ok) {
        *err = errno;
        str_free(&bytes);
        return false;
    }
    str_free(&bytes);
    return ok;
}

bool mepml_copy_pictures(const MepmlDocument *doc, StrView base_dir, StrView out_dir, Str *error) {
    Str from_dir = STR_INIT, to_dir = STR_INIT;
    const bool a = path_absolute(base_dir.len == 0 ? sv_from_cstr(".") : base_dir, &from_dir);
    const bool b = path_absolute(out_dir.len == 0 ? sv_from_cstr(".") : out_dir, &to_dir);
    path_lexically_normal(&from_dir);
    path_lexically_normal(&to_dir);
    bool ok = true;
    if (!a || !b) goto done;  // (no working directory to speak of: nothing to mirror)
    if (equivalent(str_cstr(&from_dir), str_cstr(&to_dir)) || sv_eq(sv_of(&from_dir), sv_of(&to_dir))) goto done;
    StrList pictures = STRLIST_INIT;
    mepml_document_pictures(doc, &pictures);
    for (size_t i = 0; i < pictures.len && ok; i++) {
        const StrView p = sv_of(&pictures.items[i]);
        Str rel = str_from(p);
        path_lexically_normal(&rel);
        Str src = str_from(sv_of(&from_dir)), dst = str_from(sv_of(&to_dir));
        path_append(&src, sv_of(&rel));
        path_append(&dst, sv_of(&rel));
        bool skip = !fs_is_file(str_cstr(&src)) || equivalent(str_cstr(&src), str_cstr(&dst));
        if (!skip && fs_is_file(str_cstr(&dst))) {
            int64_t s = 0, d = 0;
            if (fs_mtime_ns(str_cstr(&src), &s) && fs_mtime_ns(str_cstr(&dst), &d) && !(s > d)) skip = true;
        }
        if (!skip) {
            Str parent = str_from(parent_of(sv_of(&dst)));
            if (parent.len > 0) (void)create_directories(str_cstr(&parent));
            str_free(&parent);
            int err = 0;
            if (!copy_overwrite(str_cstr(&src), str_cstr(&dst), &err)) {
                if (error) {
                    str_set(error, sv_from_cstr("cannot copy "));
                    str_append(error, p);
                    str_append_cstr(error, " to ");
                    str_append(error, sv_of(&dst));
                    str_append_cstr(error, ": ");
                    str_append_cstr(error, strerror(err));
                }
                ok = false;
            }
        }
        str_free(&src);
        str_free(&dst);
        str_free(&rel);
    }
    strlist_free(&pictures);
done:
    str_free(&from_dir);
    str_free(&to_dir);
    return ok;
}

// --- one export -------------------------------------------------------------

bool mepml_export_file(const MepmlDocument *doc, StrView path, StrView base_dir, Str *error, bool notice, StrView source) {
    const MepmlConvertFormat f = mepml_convert_format_from_path(path);
    Str p = str_from(path);
    bool ok = true;
    Str text = STR_INIT;
    switch (f) {
        case MEPML_CONVERT_DOCX: ok = mepml_write_docx(doc, str_cstr(&p), base_dir, error); goto done;
        case MEPML_CONVERT_ODT: ok = mepml_write_odt(doc, str_cstr(&p), base_dir, error); goto done;
        case MEPML_CONVERT_PPTX:
        case MEPML_CONVERT_ODP: {
            Str err = STR_INIT;
            ok = f == MEPML_CONVERT_PPTX ? mepml_write_pptx(doc, path, base_dir, &err) : mepml_write_odp(doc, path, base_dir, &err);
            if (!ok && error) str_set(error, sv_of(&err));
            str_free(&err);
            goto done;
        }
        case MEPML_CONVERT_HTML: mepml_to_html_for_path(doc, path, base_dir, &text); break;
        case MEPML_CONVERT_MARKDOWN: mepml_to_markdown(doc, &text); break;
        case MEPML_CONVERT_ORG: mepml_to_org(doc, &text); break;
        case MEPML_CONVERT_RTF: mepml_to_rtf(doc, base_dir, &text); break;
        case MEPML_CONVERT_LATEX: mepml_to_latex(doc, base_dir, &text); break;
        case MEPML_CONVERT_TEXT: mepml_to_plain_text(doc, &text); break;
        default:
            if (error) {
                str_set(error, sv_from_cstr("cannot export to "));
                str_append(error, path);
                str_append_cstr(error, " (PDF goes through LaTeX; see mep-mepml)");
            }
            ok = false;
            goto done;
    }
    if (notice) {
        Str with = STR_INIT;
        mepml_convert_append_notice(f, doc, source, sv_of(&text), &with);
        str_free(&text);
        text = with;
    }
    if (!fs_write_file(str_cstr(&p), sv_of(&text))) {
        if (error) {
            str_set(error, sv_from_cstr("cannot write "));
            str_append(error, path);
        }
        ok = false;
        goto done;
    }
    // The exports that name their pictures by path, read where they are
    // written: the pictures go along.
    if (f == MEPML_CONVERT_HTML || f == MEPML_CONVERT_MARKDOWN || f == MEPML_CONVERT_ORG) {
        const StrView dir = parent_of(path);
        ok = mepml_copy_pictures(doc, base_dir, dir.len == 0 ? sv_from_cstr(".") : dir, error);
    }
done:
    str_free(&text);
    str_free(&p);
    return ok;
}
