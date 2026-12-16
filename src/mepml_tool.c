// mep-mepml: mepml's converter as a command-line tool.
//
//   mep-mepml convert [--beamer] [--no-notice] [TEX OPTIONS] IN OUT
//   mep-mepml build [--beamer] [--no-notice] [TEX OPTIONS] IN.mepml [FORMAT...]
//
// Formats come from the file extensions. From .mepml to anything mep can
// export (html md org rtf docx odt tex pdf txt); from anything it can
// import (html md org rtf docx odt txt) to .mepml; and between any two of
// those by way of mepml. PDF is the LaTeX export compiled by the TeX
// switch's engine (tex/tex_backend.h): `--tex-engine builtin|system`
// (default $MEP_TEX_ENGINE, else builtin) and `--tex-command CMD` (the
// system engine: tectonic, pdflatex, xelatex, lualatex, latexmk or an
// argv; default $MEP_TEX_COMMAND, else tectonic) -- the editor's
// tex_engine / tex_system_command settings, for the command line. An
// export of a .mepml starts with a comment saying it was generated from
// that file and is not the one to edit (mepml_export.h); --no-notice
// leaves it out, as does `//? Notice: no` in the document.
//
// `run` runs every code block of the documents and writes their results
// into them, as the editor's C-c C-c does, with no window: it is `mep
// --run-mepml` (ui_mepml_cli.c, RunHeadlessMepml), which holds the editor's block
// runner, and is found beside this binary ($MEP_EXECUTABLE or --mep PATH
// otherwise). `convert --run` and `build --run` run the blocks first and
// then export, so a document compiles from any directory to any format in
// one command; the export is written even when a block failed (the block
// keeps its previous results), and the exit status is then 1.
//
// `build` is what the editor's export does: each FORMAT (the header's
// `//? Export:`, else html, when none is given) is written into the
// document's build directory (`build` beside it, or its `//? Build:`),
// and then the document's `//? Post:` command runs once, in the
// document's directory, with MEP_SOURCE, MEP_BUILD and MEP_OUT set
// (mepml_export.h, mepml_post_environment).
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <process.h>  // _spawnvp
#include <windows.h>  // GetModuleFileNameW
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "a11y_file.h"
#include "base/fs.h"
#include "mepml_convert_format.h"
#include "mepml_doc.h"
#include "mepml_export.h"
#include "mepml_import.h"
#include "mepml_style.h"
#include "tex/tex_backend.h"

static StrView sv_of(const Str *s) { return sv_make(s->ptr, s->len); }
#define SV(lit) sv_from_cstr(lit)

// The TeX switch for a PDF export (see the file's head).
static struct {
    Str engine, command, builtin_tool;
} g_tex;

#if defined(_WIN32)
static const char *const kExeSuffix = ".exe";
#else
static const char *const kExeSuffix = "";
#endif

// --- paths, as std::filesystem::path has them ----------------------------

static StrView parent_of(StrView p) {
    StrView parent, name;
    path_split_parent(p, &parent, &name);
    return parent;
}

static StrView filename_of(StrView p) {
    StrView parent, name;
    path_split_parent(p, &parent, &name);
    return name;
}

static StrView stem_of(StrView p) {
    const StrView name = filename_of(p);
    if (sv_eq_cstr(name, ".") || sv_eq_cstr(name, "..")) return name;
    const size_t dot = sv_rfind_char(name, '.');
    if (dot == SV_NPOS || dot == 0) return name;
    return sv_sub(name, 0, dot);
}

static bool is_sep(char c) {
#ifdef _WIN32
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

static void path_append(Str *a, StrView b) {
    if (path_is_absolute(b)) {
        str_set(a, b);
        return;
    }
    if (a->len > 0 && !is_sep(a->ptr[a->len - 1])) str_push(a, '/');
    str_append(a, b);
}

// absolute(): false (and *out = p) without a current directory.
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

// replace_extension(ext): the filename's extension (stem rules) replaced.
static void replace_extension(StrView p, const char *ext, Str *out) {
    const StrView parent = parent_of(p), name = filename_of(p), stem = stem_of(p);
    str_set(out, sv_sub(p, 0, (size_t)(name.ptr - p.ptr)));
    (void)parent;
    str_append(out, stem);
    str_append_cstr(out, ext);
}

static bool path_exists(const char *p) {
    struct stat st;
    return stat(p, &st) == 0;
}

// This executable's own path; false without one.
static bool self_path(Str *out) {
    str_clear(out);
#if defined(_WIN32)
    wchar_t buf[32768];
    const DWORD len = GetModuleFileNameW(NULL, buf, (DWORD)(sizeof buf / sizeof buf[0]));
    if (len == 0 || len >= sizeof buf / sizeof buf[0]) return false;
    char narrow[4 * 32768];
    const int n = WideCharToMultiByte(CP_UTF8, 0, buf, (int)len, narrow, (int)sizeof narrow, NULL, NULL);
    if (n <= 0) return false;
    str_set(out, sv_make(narrow, (size_t)n));
    return true;
#else
    char buf[4096];
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof buf);
    if (n < 0 || (size_t)n >= sizeof buf) return false;
    str_set(out, sv_make(buf, (size_t)n));
    return true;
#endif
}

// --- reading ------------------------------------------------------------------

// A file's lines (getline: a last unterminated line counts, '\r' before
// '\n' dropped). A directory opens and reads as nothing, as an ifstream did.
static bool read_lines(const char *path, StrList *lines) {
    struct stat st;
    if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) return true;
    Str text = STR_INIT;
    if (!fs_read_file(path, &text)) {
        str_free(&text);
        return false;
    }
    size_t start = 0;
    for (size_t i = 0; i <= text.len; i++) {
        if (i < text.len && text.ptr[i] != '\n') continue;
        if (i == text.len && start == text.len) break;
        size_t end = i;
        if (end > start && text.ptr[end - 1] == '\r') end--;
        strlist_push(lines, sv_make(text.ptr + start, end - start));
        start = i + 1;
    }
    str_free(&text);
    return true;
}

static bool reader_fn(void *ctx, StrView path, StrList *lines) {
    (void)ctx;
    Str p = str_from(path);
    const bool ok = read_lines(str_cstr(&p), lines);
    str_free(&p);
    return ok;
}

static const MepmlReader kReader = {reader_fn, NULL};

// getline over a string: each '\n'-ended piece, and a last one when not empty.
static void split_text(StrView s, StrList *out) {
    size_t start = 0;
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] != '\n') continue;
        strlist_push(out, sv_make(s.ptr + start, i - start));
        start = i + 1;
    }
    if (start < s.len) strlist_push(out, sv_tail(s, start));
}

static StrView *views_of(const StrList *l) {
    StrView *v = calloc(l->len ? l->len : 1, sizeof *v);
    for (size_t i = 0; i < l->len; i++) v[i] = sv_of(&l->items[i]);
    return v;
}

static void read_text(const char *path, Str *out) {
    str_clear(out);
    if (!fs_read_file(path, out)) str_clear(out);
}

// `text` written to `path`; false when it cannot be.
static bool write_text(const char *path, StrView text) {
    FILE *f = fopen(path, "w");
    if (!f) return false;
    const bool ok = text.len == 0 || fwrite(text.ptr, 1, text.len, f) == text.len;
    return fclose(f) == 0 && ok;
}

// --- tree / style -------------------------------------------------------------

static void color_text(const MepmlColor *c, Str *out) {
    if (c->kind == MEPML_COLOR_NONE) {
        str_append_cstr(out, "none");
        return;
    }
    char hex[16];
    snprintf(hex, sizeof(hex), "#%06x", (unsigned)(c->rgb & 0xffffffu));
    Str o = STR_INIT;
    if (c->kind == MEPML_COLOR_RGB) {
        str_append_cstr(&o, hex);
    } else {
        str_append_cstr(&o, "theme(");
        str_append(&o, sv_of(&c->group));
        if (c->has_fallback) {
            str_append_cstr(&o, ", ");
            str_append_cstr(&o, hex);
        }
        str_push(&o, ')');
    }
    if (c->alpha != 1.0f) {
        char a[32];
        snprintf(a, sizeof(a), "%.3g", (double)c->alpha);
        str_append_cstr(out, "fade(");
        str_append(out, sv_of(&o));
        str_append_cstr(out, ", ");
        str_append_cstr(out, a);
        str_push(out, ')');
    } else {
        str_append(out, sv_of(&o));
    }
    str_free(&o);
}

static void put_prop(Str *o, const char *name, StrView value) {
    str_push(o, ' ');
    str_append_cstr(o, name);
    str_append_cstr(o, ": ");
    str_append(o, value);
    str_push(o, ';');
}

static void put_color(Str *o, const char *name, const MepmlColor *c) {
    Str v = STR_INIT;
    color_text(c, &v);
    put_prop(o, name, sv_of(&v));
    str_free(&v);
}

// The properties of a computed style that differ from the initial ones.
static void style_text(const MepmlComputed *c, Str *o) {
    if (c->has_color) put_color(o, "color", &c->color);
    if (c->background.kind != MEPML_COLOR_NONE) put_color(o, "background", &c->background);
    if (c->bold) put_prop(o, "font-weight", SV("bold"));
    if (c->italic) put_prop(o, "font-style", SV("italic"));
    if (c->underline || c->strike) {
        Str v = STR_INIT;
        if (c->underline) str_append_cstr(&v, "underline");
        if (c->underline && c->strike) str_push(&v, ' ');
        if (c->strike) str_append_cstr(&v, "line-through");
        put_prop(o, "text-decoration", sv_of(&v));
        str_free(&v);
    }
    if (c->has_decoration_color) put_color(o, "text-decoration-color", &c->decoration_color);
    if (c->font_size != 1.0f) {
        char n[32];
        snprintf(n, sizeof(n), "%.4g", (double)c->font_size);
        put_prop(o, "font-size", SV(n));
    }
    if (c->font_family.len > 0 || c->font_names.len > 0) {
        Str f = STR_INIT;
        for (size_t i = 0; i < c->font_names.len; i++) {
            str_push(&f, '"');
            str_append(&f, sv_of(&c->font_names.items[i]));
            str_append_cstr(&f, "\", ");
        }
        if (c->font_family.len == 0) str_append_cstr(&f, "body");
        else str_append(&f, sv_of(&c->font_family));
        put_prop(o, "font-family", sv_of(&f));
        str_free(&f);
    }
    if (c->vertical_align != MEPML_VALIGN_BASELINE) put_prop(o, "vertical-align", SV(c->vertical_align == MEPML_VALIGN_SUPER ? "super" : "sub"));
    if (c->text_align != MEPML_TALIGN_LEFT) put_prop(o, "text-align", SV(c->text_align == MEPML_TALIGN_CENTER ? "center" : "right"));
    if (c->has_content) {
        Str v = str_from_cstr("\"");
        str_append(&v, sv_of(&c->content));
        str_push(&v, '"');
        put_prop(o, "content", sv_of(&v));
        str_free(&v);
    }
    if (c->border_color.kind != MEPML_COLOR_NONE) put_color(o, "border-color", &c->border_color);
    if (c->border_left_color.kind != MEPML_COLOR_NONE) put_color(o, "border-left-color", &c->border_left_color);
}

static bool add_sheet(MepmlCascade *cascade, StrView text, StrView origin, const char *file, bool inline_sheet) {
    MepmlSheet *sheet = mepml_style_parse(text, origin);
    for (size_t i = 0; i < sheet->diagnostics.len; i++) {
        const MepmlStyleDiagnostic *d = &sheet->diagnostics.items[i];
        if (inline_sheet) fprintf(stderr, "%s: in \\raw(style, ...): %s\n", file, str_cstr(&d->message));
        else fprintf(stderr, "%s:%d:%d: %s\n", file, d->line + 1, d->col + 1, str_cstr(&d->message));
    }
    mepml_cascade_add_sheet(cascade, sheet);
    mepml_sheet_release(sheet);
    return true;
}

// `mep-mepml tree FILE` and `mep-mepml style FILE [--media a,b] [--sheet
// S.mepss]...`: the document's structure, and the style every element of
// it computes to (docs/mepml-spec).
static int inspect(int argc, char **argv) {
    const char *what = argv[1];
    Str file = STR_INIT, media = str_from_cstr("editor,screen");
    StrList sheets = STRLIST_INIT, lines = STRLIST_INIT;
    int rc = 0;
    for (int i = 2; i < argc; ++i) {
        const char *a = argv[i];
        if (strcmp(a, "--media") == 0 && i + 1 < argc) str_set(&media, SV(argv[++i]));
        else if (strcmp(a, "--sheet") == 0 && i + 1 < argc) strlist_push_cstr(&sheets, argv[++i]);
        else if (file.len == 0) str_set(&file, SV(a));
        else {
            rc = 2;
            goto out;
        }
    }
    if (file.len == 0 || !read_lines(str_cstr(&file), &lines)) {
        fprintf(stderr, "mep-mepml: cannot read %s\n", str_cstr(&file));
        rc = 1;
        goto out;
    }
    Str abs = STR_INIT;
    path_absolute(sv_of(&file), &abs);
    MepmlDocument doc;
    mepml_document_init(&doc);
    StrView *lv = views_of(&lines);
    mepml_parse_with_imports(sv_of(&abs), lv, lines.len, &kReader, &doc);
    free(lv);
    if (strcmp(what, "tree") == 0) {
        Str json = STR_INIT;
        mepml_element_tree_json(&doc, &json);
        printf("%s\n", str_cstr(&json));
        str_free(&json);
    } else {
        MepmlCascade cascade;
        mepml_cascade_init(&cascade);
        mepml_cascade_add_sheet(&cascade, mepml_style_default_sheet());
        // The document's own sheets, then any named on the command line.
        StrList paths = STRLIST_INIT;
        for (size_t i = 0; i < doc.styles.len; i++) {
            const MepmlStyleRef *ref = &doc.styles.items[i];
            Str p = STR_INIT;
            mepml_resolve_path(ref->base.len == 0 ? sv_of(&abs) : sv_of(&ref->base), sv_of(&ref->path), &p);
            strlist_push(&paths, sv_of(&p));
            str_free(&p);
        }
        for (size_t i = 0; i < sheets.len; i++) strlist_push(&paths, sv_of(&sheets.items[i]));
        for (size_t i = 0; i < paths.len && rc == 0; i++) {
            const char *path = str_cstr(&paths.items[i]);
            FILE *probe = fopen(path, "r");
            if (!probe) {
                fprintf(stderr, "mep-mepml: cannot read %s\n", path);
                rc = 1;
                break;
            }
            fclose(probe);
            Str text = STR_INIT;
            read_text(path, &text);
            add_sheet(&cascade, sv_of(&text), sv_of(&paths.items[i]), path, false);
            str_free(&text);
        }
        strlist_free(&paths);
        if (rc == 0) {
            // ... then the sheets written in the document (`\raw(style, ...)`).
            StrList inl = STRLIST_INIT;
            mepml_inline_style_sheets(&doc, &inl);
            for (size_t i = 0; i < inl.len; i++) add_sheet(&cascade, sv_of(&inl.items[i]), sv_of(&file), str_cstr(&file), true);
            strlist_free(&inl);
            Str m = str_from(sv_of(&media));
            for (size_t i = 0; i < m.len; i++)
                if (m.ptr[i] == ',') m.ptr[i] = '\n';
            StrList tags = STRLIST_INIT;
            split_text(sv_of(&m), &tags);
            for (size_t i = 0; i < tags.len; i++)
                if (tags.items[i].len > 0) strlist_push(&cascade.media, sv_of(&tags.items[i]));
            strlist_free(&tags);
            str_free(&m);
            MepmlElementPaths tree;
            mepml_element_paths_init(&tree);
            MepmlSpans spans;
            memset(&spans, 0, sizeof spans);
            mepml_highlight(&doc, &tree, NULL, NULL, &spans);
            mepml_spans_free(&spans);
            MepmlComputedList styles = {NULL, 0, 0};
            mepml_cascade_compute_all(&cascade, &tree, &styles);
            for (size_t n = 0; n < tree.nodes.len; ++n) {
                MepmlElementPtrs chain = {NULL, 0, 0};
                mepml_element_paths_path(&tree, (int)n, &chain);
                Str path = STR_INIT;
                for (size_t k = 0; k < chain.len; k++) {
                    const MepmlElement *e = chain.items[k];
                    if (e->part.len > 0) {
                        str_append_cstr(&path, "::");
                        str_append(&path, sv_of(&e->part));
                        continue;
                    }
                    if (path.len > 0) str_append_cstr(&path, " > ");
                    str_append(&path, sv_of(&e->name));
                    for (size_t a = 0; a < e->attrs.len; a++) {
                        str_push(&path, '[');
                        str_append(&path, sv_of(&e->attrs.items[a].name));
                        if (e->attrs.items[a].value.len > 0) {
                            str_push(&path, '=');
                            str_append(&path, sv_of(&e->attrs.items[a].value));
                        }
                        str_push(&path, ']');
                    }
                }
                Str st = STR_INIT;
                style_text(&styles.items[n], &st);
                printf("%s {%s }\n", str_cstr(&path), str_cstr(&st));
                str_free(&st);
                str_free(&path);
                free(chain.items);
            }
            mepml_computed_list_free(&styles);
            mepml_element_paths_free(&tree);
        }
        mepml_cascade_free(&cascade);
    }
    mepml_document_free(&doc);
    str_free(&abs);
out:
    strlist_free(&lines);
    strlist_free(&sheets);
    str_free(&media);
    str_free(&file);
    return rc;
}

// --- running blocks -----------------------------------------------------------

// The mep that runs code blocks: --mep, else $MEP_EXECUTABLE, else the
// `mep` beside this binary, else whatever `mep` is on PATH.
static Str g_mep;

static void mep_executable(Str *out) {
    if (g_mep.len > 0) {
        str_set(out, sv_of(&g_mep));
        return;
    }
    const char *e = getenv("MEP_EXECUTABLE");
    if (e && *e) {
        str_set(out, SV(e));
        return;
    }
    Str self = STR_INIT;
    if (self_path(&self)) {
        Str sibling = str_from(parent_of(sv_of(&self)));
        Str name = str_printf("mep%s", kExeSuffix);
        path_append(&sibling, sv_of(&name));
        str_free(&name);
        if (path_exists(str_cstr(&sibling))) {
            str_free(out);
            *out = sibling;
            str_free(&self);
            return;
        }
        str_free(&sibling);
    }
    str_free(&self);
    str_set(out, SV("mep"));
}

// `mep --run-mepml ARGS...`, waited for. Its exit status (127 when it
// could not be started).
static int run_blocks(const StrList *args) {
    StrList argv = STRLIST_INIT;
    Str exe = STR_INIT;
    mep_executable(&exe);
    strlist_push(&argv, sv_of(&exe));
    str_free(&exe);
    strlist_push_cstr(&argv, "--run-mepml");
    for (size_t i = 0; i < args->len; i++) strlist_push(&argv, sv_of(&args->items[i]));
    fflush(stdout);
    fflush(stderr);
    int rc;
#if defined(_WIN32)
    // _spawnvp joins argv into one command line, so each argument is quoted.
    StrList quoted = STRLIST_INIT;
    for (size_t i = 0; i < argv.len; i++) {
        const StrView a = sv_of(&argv.items[i]);
        Str q = str_from_cstr("\"");
        size_t slashes = 0;
        for (size_t k = 0; k < a.len; k++) {
            const char ch = a.ptr[k];
            if (ch == '\\') {
                slashes++;
            } else {
                const size_t n = ch == '"' ? slashes * 2 + 1 : slashes;
                for (size_t s = 0; s < n; s++) str_push(&q, '\\');
                slashes = 0;
            }
            str_push(&q, ch);
        }
        for (size_t s = 0; s < slashes; s++) str_push(&q, '\\');
        str_push(&q, '"');
        strlist_push(&quoted, sv_of(&q));
        str_free(&q);
    }
    const char **qc = calloc(quoted.len + 1, sizeof *qc);
    for (size_t i = 0; i < quoted.len; i++) qc[i] = str_cstr(&quoted.items[i]);
    const intptr_t r = _spawnvp(_P_WAIT, str_cstr(&argv.items[0]), qc);
    free(qc);
    strlist_free(&quoted);
    if (r < 0) {
        fprintf(stderr, "mep-mepml: cannot run %s (set $MEP_EXECUTABLE or pass --mep PATH)\n", str_cstr(&argv.items[0]));
        rc = 127;
    } else {
        rc = (int)r;
    }
#else
    char **c = calloc(argv.len + 1, sizeof *c);
    for (size_t i = 0; i < argv.len; i++) c[i] = (char *)str_cstr(&argv.items[i]);
    const pid_t pid = fork();
    if (pid < 0) {
        rc = 127;
    } else if (pid == 0) {
        execvp(c[0], c);
        fprintf(stderr, "mep-mepml: cannot run %s (set $MEP_EXECUTABLE or pass --mep PATH)\n", c[0]);
        _exit(127);
    } else {
        int status = 0;
        rc = -1;
        while (waitpid(pid, &status, 0) < 0) {
            if (errno != EINTR) {
                rc = 127;
                break;
            }
        }
        if (rc != 127) rc = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
    }
    free(c);
#endif
    strlist_free(&argv);
    return rc;
}

static int usage(void) {
    fprintf(stderr, "usage: mep-mepml convert [--run [RUN OPTIONS]] [--beamer] [--no-notice] [TEX OPTIONS] IN OUT\n"
                    "       mep-mepml build [--run [RUN OPTIONS]] [-d DIR] [--no-post] [--beamer] [--no-notice]\n"
                    "                       [TEX OPTIONS] IN.mepml [FORMAT...]\n"
                    "                                                export into the document's build directory\n"
                    "                                                (//? Build:, `build` by default; -d/--out-dir DIR\n"
                    "                                                instead) in each FORMAT (//? Export:, else html),\n"
                    "                                                then run its //? Post: (not with --no-post)\n"
                    "       mep-mepml run [RUN OPTIONS] FILE.mepml...  run every code block, as C-c C-c does, and\n"
                    "                                                write the results into the document\n"
                    "       mep-mepml tree FILE                      the document's element tree, as JSON\n"
                    "       mep-mepml style FILE [--media a,b] [--sheet S.mepss]...\n"
                    "                                                the style each element computes to\n"
                    "       mep-mepml a11y FILE [read|tree|check]    the document as a screen reader meets it: how it\n"
                    "                                                reads, its structure, or what such a reader is\n"
                    "                                                missing (mepml pdf html docx odt rtf md org)\n"
                    "  export from .mepml to: html md org rtf docx odt tex pdf txt pptx odp\n"
                    "  (with //? Type: presentation, html/tex/pdf are a slideshow and a Beamer deck;\n"
                    "  --beamer makes tex/pdf the Beamer deck of the \\slide blocks whatever the Type;\n"
                    "  --no-notice leaves out the comment at the top saying the file is generated)\n"
                    "  TEX OPTIONS, for pdf: --tex-engine builtin|system ($MEP_TEX_ENGINE, else builtin)\n"
                    "  and --tex-command tectonic|pdflatex|xelatex|lualatex|latexmk|'ARGV'\n"
                    "  ($MEP_TEX_COMMAND, else tectonic; in an ARGV %%f is the .tex and %%o the output dir)\n"
                    "  import to .mepml from: html md org rtf docx odt txt\n"
                    "  --run, with convert/build: run the code blocks first (in the document's directory,\n"
                    "  writing their results into it), then export; the export is written even if a\n"
                    "  block fails (it keeps its previous results), but the exit status is then 1\n"
                    "  RUN OPTIONS: --timeout SECONDS (per block), --report FILE.json (each block's\n"
                    "  outcome), --refresh-cache (rerun cached blocks), --write-errors (write errors),\n"
                    "  -q/--quiet, -v/--verbose, --mep PATH (the mep that runs them; $MEP_EXECUTABLE,\n"
                    "  else the mep beside this program, else mep on PATH); `run` also takes -o OUT\n"
                    "  Options may come before or after the files.\n");
    return 2;
}

typedef struct ExportOpts {
    bool notice;
    Str source;  // the .mepml's name, for the notice; "" names none
} ExportOpts;

// `in` to `out`, formats by extension (see the file's head). Exit status.
static int convert(const char *in, const char *out, bool beamer, const ExportOpts *opts0) {
    const MepmlConvertFormat fin = mepml_convert_format_from_path(SV(in)), fout = mepml_convert_format_from_path(SV(out));
    ExportOpts opts = {opts0->notice, str_from(sv_of(&opts0->source))};
    Str in_abs = STR_INIT, out_abs = STR_INIT, err = STR_INIT, latex = STR_INIT;
    StrList lines = STRLIST_INIT;
    MepmlDocument doc;
    mepml_document_init(&doc);
    int rc = 0;
    path_absolute(SV(in), &in_abs);
    Str base_dir = str_from(parent_of(sv_of(&in_abs)));
    // The notice names the .mepml the export came from; a conversion between
    // two other formats only passed through mepml, and gets none.
    if (fin == MEPML_CONVERT_MEPML) str_set(&opts.source, filename_of(SV(in)));
    else opts.notice = false;
    // OUT may be anywhere: its directory is made when missing.
    path_absolute(SV(out), &out_abs);
    if (!mepml_ensure_export_dir(sv_of(&out_abs), &err)) {
        fprintf(stderr, "mep-mepml: %s\n", str_cstr(&err));
        rc = 1;
        goto done;
    }
    if (fin == MEPML_CONVERT_MEPML) {
        if (!read_lines(in, &lines)) {
            fprintf(stderr, "mep-mepml: cannot read %s\n", in);
            rc = 1;
            goto done;
        }
    } else if (mepml_convert_can_import(fin)) {
        Str text = STR_INIT, target = STR_INIT;
        if (fout == MEPML_CONVERT_MEPML) str_set(&target, SV(out));
        else replace_extension(SV(out), ".mepml", &target);
        const bool ok = mepml_import_file(in, sv_of(&target), &text, &err);
        str_free(&target);
        if (!ok) {
            fprintf(stderr, "mep-mepml: %s\n", str_cstr(&err));
            str_free(&text);
            rc = 1;
            goto done;
        }
        if (fout == MEPML_CONVERT_MEPML) {
            rc = write_text(out, sv_of(&text)) ? 0 : 1;
            str_free(&text);
            goto done;
        }
        split_text(sv_of(&text), &lines);
        str_free(&text);
    } else {
        fprintf(stderr, "mep-mepml: cannot read %s files\n", in);
        rc = 2;
        goto done;
    }
    {
        // Commands, \when and \raw are expanded for this export: its tags
        // say what it is (html, pdf, beamer, docx ...).
        StrView *lv = views_of(&lines);
        MepmlDocument plain;
        mepml_document_init(&plain);
        mepml_parse(lv, lines.len, false, &plain);
        const MepmlExportTags tags = mepml_convert_export_tags(fout, !beamer && mepml_is_presentation(&plain), beamer);
        mepml_document_free(&plain);
        StrView *tv = calloc(tags.count ? tags.count : 1, sizeof *tv);
        for (size_t i = 0; i < tags.count; i++) tv[i] = SV(tags.items[i]);
        mepml_parse_for_export(sv_of(&in_abs), lv, lines.len, &kReader, tv, tags.count, &doc);
        free(tv);
        free(lv);
    }
    for (size_t i = 0; i < doc.diagnostics.len; i++) {
        const Str *m = &doc.diagnostics.items[i].message;
        if (sv_starts_with(sv_of(m), SV("expanding commands: "))) fprintf(stderr, "mep-mepml: %s\n", str_cstr(m));
    }
    if (fout == MEPML_CONVERT_PDF || fout == MEPML_CONVERT_LATEX) {
        if (beamer) mepml_to_beamer(&doc, sv_of(&base_dir), &latex, &err);
        else mepml_to_latex(&doc, sv_of(&base_dir), &latex);
        if (latex.len == 0) {
            fprintf(stderr, "mep-mepml: %s\n", str_cstr(&err));
            rc = 1;
            goto done;
        }
        if (opts.notice) {
            Str with = STR_INIT;
            mepml_convert_append_notice(MEPML_CONVERT_LATEX, &doc, sv_of(&opts.source), sv_of(&latex), &with);
            str_free(&latex);
            latex = with;
        }
    } else if (beamer) {
        fprintf(stderr, "mep-mepml: --beamer writes .tex or .pdf, not %s\n", out);
        rc = 2;
        goto done;
    }
    if (fout == MEPML_CONVERT_LATEX) {
        rc = write_text(out, sv_of(&latex)) ? 0 : 1;
        goto done;
    }
    if (fout == MEPML_CONVERT_PDF) {
        Str pdf = STR_INIT, tex = STR_INIT, tex_err = STR_INIT;
        path_absolute(SV(out), &pdf);
        replace_extension(sv_of(&pdf), ".tex", &tex);
        (void)write_text(str_cstr(&tex), sv_of(&latex));
        const StrView dir = parent_of(sv_of(&pdf));
        const bool ok = tex_compile_with(sv_of(&g_tex.engine), sv_of(&g_tex.command), sv_of(&g_tex.builtin_tool), sv_of(&tex), dir, dir, &tex_err);
        remove(str_cstr(&tex));
        if (!ok) {
            fprintf(stderr, "mep-mepml: PDF compile failed: %s\n", str_cstr(&tex_err));
            rc = 1;
        }
        str_free(&pdf);
        str_free(&tex);
        str_free(&tex_err);
        goto done;
    }
    if (!mepml_convert_can_export(fout)) {
        rc = usage();
        goto done;
    }
    if (!mepml_export_file(&doc, SV(out), sv_of(&base_dir), &err, opts.notice, sv_of(&opts.source))) {
        fprintf(stderr, "mep-mepml: %s\n", str_cstr(&err));
        rc = 1;
    }
done:
    mepml_document_free(&doc);
    strlist_free(&lines);
    str_free(&latex);
    str_free(&err);
    str_free(&out_abs);
    str_free(&base_dir);
    str_free(&in_abs);
    str_free(&opts.source);
    return rc;
}

// `build IN [FORMAT...]`: every format into the build directory, then the
// Post command once.
static int build(const char *in, StrList *formats, bool beamer, const ExportOpts *opts, const Str *out_dir, bool post) {
    if (mepml_convert_format_from_path(SV(in)) != MEPML_CONVERT_MEPML) {
        fprintf(stderr, "mep-mepml: build takes a .mepml, not %s\n", in);
        return 2;
    }
    StrList lines = STRLIST_INIT, outs = STRLIST_INIT;
    if (!read_lines(in, &lines)) {
        fprintf(stderr, "mep-mepml: cannot read %s\n", in);
        strlist_free(&lines);
        return 1;
    }
    Str in_abs = STR_INIT, err = STR_INIT;
    path_absolute(SV(in), &in_abs);
    MepmlDocument doc;
    mepml_document_init(&doc);
    StrView *lv = views_of(&lines);
    mepml_parse_for_export(sv_of(&in_abs), lv, lines.len, &kReader, NULL, 0, &doc);
    free(lv);
    int rc = 0;
    if (formats->len == 0) {
        Str f = STR_INIT;
        mepml_meta_value(&doc, SV("export"), &f);
        if (f.len > 0 && f.ptr[0] == '.') str_erase(&f, 0, 1);
        strlist_push(formats, f.len == 0 ? SV("html") : sv_of(&f));
        str_free(&f);
    }
    for (size_t i = 0; i < formats->len && rc == 0; i++) {
        Str f = STR_INIT;
        for (size_t k = 0; k < formats->items[i].len; k++) str_push(&f, (char)tolower((unsigned char)formats->items[i].ptr[k]));
        if (f.len > 0 && f.ptr[0] == '.') str_erase(&f, 0, 1);
        if (sv_eq_cstr(sv_of(&f), "markdown")) str_set(&f, SV("md"));
        else if (sv_eq_cstr(sv_of(&f), "latex")) str_set(&f, SV("tex"));
        else if (sv_eq_cstr(sv_of(&f), "text")) str_set(&f, SV("txt"));
        else if (sv_eq_cstr(sv_of(&f), "powerpoint")) str_set(&f, SV("pptx"));
        else if (sv_eq_cstr(sv_of(&f), "impress")) str_set(&f, SV("odp"));
        const bool deck = sv_eq_cstr(sv_of(&f), "beamer");
        if (deck) str_set(&f, SV("pdf"));
        Str out = STR_INIT;
        if (out_dir->len == 0) {
            mepml_export_path(&doc, SV(in), sv_of(&f), &out);
        } else {
            str_set(&out, sv_of(out_dir));
            path_append(&out, stem_of(SV(in)));
            str_push(&out, '.');
            str_append(&out, sv_of(&f));
        }
        if (!mepml_ensure_export_dir(sv_of(&out), &err)) {
            fprintf(stderr, "mep-mepml: %s\n", str_cstr(&err));
            rc = 1;
        } else {
            rc = convert(in, str_cstr(&out), beamer || deck, opts);
            if (rc == 0) {
                printf("  %s -> %s\n", in, str_cstr(&out));
                strlist_push(&outs, sv_of(&out));
            }
        }
        str_free(&out);
        str_free(&f);
    }
    if (rc == 0 && post && !mepml_run_post_command(&doc, SV(in), &outs, &err)) {
        fprintf(stderr, "mep-mepml: %s\n", str_cstr(&err));
        rc = 1;
    }
    mepml_document_free(&doc);
    strlist_free(&lines);
    strlist_free(&outs);
    str_free(&in_abs);
    str_free(&err);
    return rc;
}

static bool import_for_a11y(void *ctx, const char *path, const char *output_path, Str *text, Str *error) {
    (void)ctx;
    return a11y_import_with_mepml(NULL, path, output_path, text, error);
}

int main(int argc, char **argv) {
    // `a11y FILE [read|tree|check]`: the document as a screen reader meets
    // it -- how it reads, its structure, or what such a reader is missing
    // (exit 1 when that includes an error).
    if (argc >= 3 && strcmp(argv[1], "a11y") == 0) {
        const char *what = argc >= 4 ? argv[3] : "read";
        if (argc > 4 || (strcmp(what, "read") != 0 && strcmp(what, "tree") != 0 && strcmp(what, "check") != 0)) return usage();
        A11yDocument doc;
        a11y_document_init(&doc);
        Str err = STR_INIT;
        if (!a11y_from_file(argv[2], &doc, &err, import_for_a11y, NULL)) {
            fprintf(stderr, "mep-mepml: %s\n", str_cstr(&err));
            str_free(&err);
            a11y_document_free(&doc);
            return 1;
        }
        str_free(&err);
        Str report = STR_INIT;
        a11y_report(&doc, SV(what), &report);
        fputs(str_cstr(&report), stdout);
        str_free(&report);
        int rc = 0;
        if (strcmp(what, "check") == 0) {
            A11yIssues issues = {NULL, 0, 0};
            a11y_check(&doc, &issues);
            for (size_t i = 0; i < issues.len; i++)
                if (issues.items[i].severity == A11Y_ERROR) rc = 1;
            a11y_issues_free(&issues);
        }
        a11y_document_free(&doc);
        return rc;
    }
    if (argc >= 3 && (strcmp(argv[1], "tree") == 0 || strcmp(argv[1], "style") == 0)) {
        const int rc = inspect(argc, argv);
        return rc == 2 ? usage() : rc;
    }
    if (argc < 2) return usage();
    const char *cmd = argv[1];
    const bool is_build = strcmp(cmd, "build") == 0, is_run = strcmp(cmd, "run") == 0;
    if (strcmp(cmd, "convert") != 0 && !is_build && !is_run) return usage();
    bool beamer = false, run = is_run, post = true;
    ExportOpts opts = {true, STR_INIT};
    Str out_dir = STR_INIT;
    StrList run_args = STRLIST_INIT, files = STRLIST_INIT;
    g_tex.engine = str_from_cstr("builtin");
    g_tex.command = str_from_cstr("tectonic");
    g_tex.builtin_tool = str_from_cstr("mep-tex");  // beside this binary, when it is there
    const char *e = getenv("MEP_TEX_ENGINE");
    if (e && *e) str_set(&g_tex.engine, SV(e));
    const char *c = getenv("MEP_TEX_COMMAND");
    if (c && *c) str_set(&g_tex.command, SV(c));
    {
        Str self = STR_INIT;
        if (!self_path(&self)) path_absolute(SV(argv[0]), &self);
        Str tool = str_from(parent_of(sv_of(&self)));
        Str name = str_printf("mep-tex%s", kExeSuffix);
        path_append(&tool, sv_of(&name));
        if (path_exists(str_cstr(&tool))) str_set(&g_tex.builtin_tool, sv_of(&tool));
        str_free(&name);
        str_free(&tool);
        str_free(&self);
    }
    int rc = -1;
    // Options anywhere; the rest are the files (and build's formats).
    for (int i = 2; i < argc && rc < 0; ++i) {
        const char *a = argv[i];
        const bool has_value = i + 1 < argc;
        if (strcmp(a, "--beamer") == 0 && !run) beamer = true;
        else if (strcmp(a, "--no-notice") == 0 && !run) opts.notice = false;
        else if (strcmp(a, "--tex-engine") == 0 && has_value && !run) str_set(&g_tex.engine, SV(argv[++i]));
        else if (strcmp(a, "--tex-command") == 0 && has_value && !run) str_set(&g_tex.command, SV(argv[++i]));
        else if ((strcmp(a, "-d") == 0 || strcmp(a, "--out-dir") == 0) && has_value && is_build) str_set(&out_dir, SV(argv[++i]));
        else if (strcmp(a, "--no-post") == 0 && is_build) post = false;
        else if (strcmp(a, "--run") == 0) run = true;
        else if (strcmp(a, "--mep") == 0 && has_value) str_set(&g_mep, SV(argv[++i]));
        else if ((strcmp(a, "--timeout") == 0 || strcmp(a, "--report") == 0 || ((strcmp(a, "-o") == 0 || strcmp(a, "--output") == 0) && is_run)) && has_value) {
            strlist_push_cstr(&run_args, a);
            strlist_push_cstr(&run_args, argv[++i]);
        } else if (strcmp(a, "--write-errors") == 0 || strcmp(a, "--refresh-cache") == 0 || strcmp(a, "-q") == 0 || strcmp(a, "--quiet") == 0 ||
                   strcmp(a, "-v") == 0 || strcmp(a, "--verbose") == 0) {
            strlist_push_cstr(&run_args, a);
        } else if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            usage();
            rc = 0;
        } else if (strlen(a) > 1 && a[0] == '-') {
            fprintf(stderr, "mep-mepml: unknown option %s\n", a);
            rc = usage();
        } else {
            strlist_push_cstr(&files, a);
        }
    }
    if (rc >= 0) goto done;
    if (!sv_eq_cstr(sv_of(&g_tex.engine), "builtin") && !sv_eq_cstr(sv_of(&g_tex.engine), "system")) {
        rc = usage();
        goto done;
    }
    if (is_run) {
        if (files.len == 0) {
            rc = usage();
            goto done;
        }
        for (size_t i = 0; i < files.len; i++) strlist_push(&run_args, sv_of(&files.items[i]));
        rc = run_blocks(&run_args);
        goto done;
    }
    if (files.len == 0 || (!is_build && files.len != 2)) {
        rc = usage();
        goto done;
    }
    {
        // --run: the blocks first, in place; a failure still exports (the
        // failed blocks keep their previous results) but sets the exit status.
        int run_rc = 0;
        if (run) {
            if (mepml_convert_format_from_path(sv_of(&files.items[0])) != MEPML_CONVERT_MEPML) {
                fprintf(stderr, "mep-mepml: --run takes a .mepml, not %s\n", str_cstr(&files.items[0]));
                rc = 2;
                goto done;
            }
            strlist_push(&run_args, sv_of(&files.items[0]));
            run_rc = run_blocks(&run_args);
            if (run_rc == 2 || run_rc == 127) {
                rc = run_rc;
                goto done;
            }
        }
        int r;
        if (is_build) {
            StrList formats = STRLIST_INIT;
            for (size_t i = 1; i < files.len; i++) strlist_push(&formats, sv_of(&files.items[i]));
            r = build(str_cstr(&files.items[0]), &formats, beamer, &opts, &out_dir, post);
            strlist_free(&formats);
        } else {
            r = convert(str_cstr(&files.items[0]), str_cstr(&files.items[1]), beamer, &opts);
        }
        rc = r != 0 ? r : run_rc;
    }
done:
    strlist_free(&run_args);
    strlist_free(&files);
    str_free(&out_dir);
    str_free(&opts.source);
    str_free(&g_mep);
    str_free(&g_tex.engine);
    str_free(&g_tex.command);
    str_free(&g_tex.builtin_tool);
    return rc;
}
