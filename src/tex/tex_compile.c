#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE  // popen/pclose under -std=c17; must precede every system header
#endif

#include "tex/tex_compile.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#if defined(_WIN32)
// The CRT spells the POSIX pipe functions with an underscore.
#define popen _popen
#define pclose _pclose
#endif
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/sort.h"
#include "pdf_crypt.h"
#include "tex/gen/tex_consts.h"
#include "tex/tex_backend.h"
#include "tex/tex_bundle.h"
#include "tex/tex_resolver.h"
#include "tex/tex_runtime.h"

// Bumped when what a format holds changes in a way the engine's own
// checks would not catch.
static const char kFormatLayout[] = "mep-tex-fmt-1";

static Str read_file(StrView path) {
    Str p = str_from(path);
    Str out = STR_INIT;
    if (!fs_read_file(str_cstr(&p), &out)) str_clear(&out);
    str_free(&p);
    return out;
}

static bool is_dir(StrView p) {
    if (p.len == 0) return false;
    Str s = str_from(p);
    const bool r = fs_is_dir(str_cstr(&s));
    str_free(&s);
    return r;
}

static bool is_file(StrView p) {
    if (p.len == 0) return false;
    Str s = str_from(p);
    const bool r = fs_is_file(str_cstr(&s));
    str_free(&s);
    return r;
}

static Str cat2(StrView a, const char *b) {
    Str s = str_from(a);
    str_append_cstr(&s, b);
    return s;
}

// The next line of `*rest` (as std::getline cuts it): false at the end.
static bool next_line(StrView *rest, StrView *line) {
    if (rest->len == 0) return false;
    const size_t nl = sv_find_char(*rest, '\n', 0);
    if (nl == SV_NPOS) {
        *line = *rest;
        *rest = sv_tail(*rest, rest->len);
    } else {
        *line = sv_sub(*rest, 0, nl);
        *rest = sv_tail(*rest, nl + 1);
    }
    return true;
}

// The non-empty fields of a ':'-separated list, appended to `out`.
static void split_path(StrView s, StrList *out) {
    StrView rest = s, field;
    while (rest.len > 0) {
        const size_t c = sv_find_char(rest, ':', 0);
        if (c == SV_NPOS) {
            field = rest;
            rest = sv_tail(rest, rest.len);
        } else {
            field = sv_sub(rest, 0, c);
            rest = sv_tail(rest, c + 1);
        }
        if (field.len > 0) strlist_push(out, field);
    }
}

static Str run_capture(const char *cmd) {
    Str out = STR_INIT;
    FILE *p = popen(cmd, "r");
    if (!p) return out;
    char buf[512];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, p)) > 0) str_append_n(&out, buf, n);
    pclose(p);
    while (out.len > 0 && (out.ptr[out.len - 1] == '\n' || out.ptr[out.len - 1] == '\r')) str_truncate(&out, out.len - 1);
    return out;
}

// The format's .ini file: what INITEX reads to make it.
static const char *ini_for(StrView format) {
    if (sv_eq_cstr(format, "pdflatex")) return "pdflatex.ini";
    if (sv_eq_cstr(format, "pdftex")) return "pdfetex.ini";
    return "";
}

static const char *canonical_format(StrView name) {
    if (sv_eq_cstr(name, "pdflatex") || sv_eq_cstr(name, "latex")) return "pdflatex";
    if (sv_eq_cstr(name, "pdftex") || sv_eq_cstr(name, "pdfetex") || sv_eq_cstr(name, "etex") ||
        sv_eq_cstr(name, "tex") || sv_eq_cstr(name, "plain"))
        return "pdftex";
    return "";
}

static Str first_error_line(StrView log_path) {
    Str text = read_file(log_path);
    Str out = STR_INIT;
    StrView rest = str_view(&text), line;
    while (next_line(&rest, &line)) {
        if (sv_starts_with(line, SV_LIT("! "))) {
            out = str_from(sv_tail(line, 2));
            break;
        }
    }
    str_free(&text);
    return out;
}

// The files whose change means another pass: LaTeX's auxiliary files.
// An .aux that only says how many pages there are does not count.
static void aux_state(StrView base, unsigned char md5[16]) {
    static const char *const kExts[] = {".aux", ".toc", ".lof", ".lot", ".out", ".nav", ".snm", ".bbl"};
    Str state = STR_INIT;
    for (size_t k = 0; k < sizeof kExts / sizeof kExts[0]; k++) {
        Str path = cat2(base, kExts[k]);
        Str text = read_file(str_view(&path));
        str_free(&path);
        if (strcmp(kExts[k], ".aux") == 0) {
            Str kept = STR_INIT;
            StrView rest = str_view(&text), line;
            while (next_line(&rest, &line)) {
                if (sv_eq_cstr(line, "\\relax ") || sv_eq_cstr(line, "\\relax") ||
                    sv_starts_with(line, SV_LIT("\\gdef \\@abspage@last")))
                    continue;
                str_append(&kept, line);
                str_push(&kept, '\n');
            }
            str_free(&text);
            text = kept;
        }
        str_append_cstr(&state, kExts[k]);
        str_push(&state, '\n');
        str_append(&state, str_view(&text));
        str_free(&text);
    }
    pdfcrypt_md5(str_view(&state), md5);
    str_free(&state);
}

static Str exe_identity(void) {
    Str exe = tex_self_exe_path();
    if (exe.len > 0) {
        Str s = tex_file_stamp(str_view(&exe));
        str_free(&exe);
        return s;
    }
    str_free(&exe);
    return str_from_cstr(__DATE__ " " __TIME__);
}

static bool is_sep(char c) {
#if defined(_WIN32)
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

// std::filesystem's stem: the file name without its last extension ("." and ".." as they are).
static StrView path_stem(StrView p) {
    size_t b = p.len;
    while (b > 0 && !is_sep(p.ptr[b - 1])) b--;
    const StrView name = sv_tail(p, b);
    if (sv_eq_cstr(name, ".") || sv_eq_cstr(name, "..")) return name;
    const size_t dot = sv_rfind_char(name, '.');
    if (dot == SV_NPOS || dot == 0) return name;
    return sv_sub(name, 0, dot);
}

// std::filesystem's parent_path: everything before the last name, without trailing separators.
static StrView parent_path(StrView p) {
    size_t pos = p.len;
    while (pos > 0 && p.ptr[pos - 1] != '/') pos--;
    if (pos == 0) return sv_make(p.ptr, 0);
    size_t end = pos - 1;
    while (end > 0 && p.ptr[end - 1] == '/') end--;
    if (end == 0) return sv_make(p.ptr, 1);  // the root
    return sv_make(p.ptr, end);
}

void tex_compile_options_init(TexCompileOptions *o) {
    memset(o, 0, sizeof *o);
    o->max_passes = 4;
}

void tex_compile_options_free(TexCompileOptions *o) {
    str_free(&o->tex);
    str_free(&o->outdir);
    str_free(&o->format);
    strlist_free(&o->trees);
    str_free(&o->packages);
    strlist_free(&o->dirs);
    str_free(&o->cache_dir);
}

static void add_tree(StrList *trees, StrView t) {
    if (!is_dir(t)) return;
    for (size_t k = 0; k < trees->len; k++) {
        if (sv_eq(str_view(&trees->items[k]), t)) return;
    }
    strlist_push(trees, t);
}

void tex_discover_trees(StrList *trees) {
    StrList found = STRLIST_INIT;
    const char *env = getenv("MEP_TEX_TREES");
    if (env && *env) {
        StrList parts = STRLIST_INIT;
        split_path(sv_from_cstr(env), &parts);
        for (size_t k = 0; k < parts.len; k++) add_tree(&found, str_view(&parts.items[k]));
        strlist_free(&parts);
        goto done;
    }
    // An installed TeX Live says where its trees are. The generated files
    // (language.dat, pdftex.map) are in the VAR trees, so they come first.
    {
        Str have = run_capture("command -v kpsewhich 2>/dev/null");
        const bool kpse = have.len > 0;
        str_free(&have);
        if (kpse) {
            static const char *const kVars[] = {"TEXMFHOME",      "TEXMFVAR",   "TEXMFCONFIG", "TEXMFSYSVAR",
                                                "TEXMFSYSCONFIG", "TEXMFLOCAL", "TEXMFDIST"};
            for (size_t k = 0; k < sizeof kVars / sizeof kVars[0]; k++) {
                Str cmd = str_printf("kpsewhich -var-value=%s 2>/dev/null", kVars[k]);
                Str v = run_capture(str_cstr(&cmd));
                StrList parts = STRLIST_INIT;
                split_path(str_view(&v), &parts);
                for (size_t j = 0; j < parts.len; j++) add_tree(&found, str_view(&parts.items[j]));
                strlist_free(&parts);
                str_free(&v);
                str_free(&cmd);
            }
            if (found.len > 0) goto done;
        }
    }
    // The usual places: Debian/Ubuntu, Fedora/Arch, a TeX Live install.
    add_tree(&found, SV_LIT("/var/lib/texmf"));
    add_tree(&found, SV_LIT("/usr/share/texlive/texmf-dist"));
    add_tree(&found, SV_LIT("/usr/share/texmf-dist"));
    add_tree(&found, SV_LIT("/usr/share/texmf"));
    {
        static const char *const kRoots[] = {"/usr/local/texlive", "/opt/texlive"};
        for (size_t r = 0; r < 2; r++) {
            StrList names = STRLIST_INIT;
            fs_list_dir(kRoots[r], &names);  // sorted: the newest year is the last that starts with a digit
            const Str *year = NULL;
            for (size_t k = 0; k < names.len; k++) {
                const Str *n = &names.items[k];
                if (n->len > 0 && n->ptr[0] >= '0' && n->ptr[0] <= '9') year = n;
            }
            if (year) {
                Str a = str_printf("%s/%s/texmf-var", kRoots[r], str_cstr(year));
                Str b = str_printf("%s/%s/texmf-dist", kRoots[r], str_cstr(year));
                add_tree(&found, str_view(&a));
                add_tree(&found, str_view(&b));
                str_free(&a);
                str_free(&b);
            }
            strlist_free(&names);
        }
    }
done:
    for (size_t k = 0; k < found.len; k++) strlist_push(trees, str_view(&found.items[k]));
    strlist_free(&found);
}

Str tex_default_cache_dir(void) {
    const char *x = getenv("XDG_CACHE_HOME");
    if (x && *x) return str_printf("%s/mep/tex", x);
    const char *h = getenv("HOME");
    if (h && *h) return str_printf("%s/.cache/mep/tex", h);
    Str t = STR_INIT;
    fs_temp_dir(&t);
    if (t.len > 0 && !is_sep(t.ptr[t.len - 1])) str_push(&t, '/');
    str_append_cstr(&t, "mep-tex-cache");
    return t;
}

Str tex_format_for_document(StrView text) {
    if (sv_starts_with(text, SV_LIT("%&"))) {
        size_t e = 2;
        while (e < text.len && text.ptr[e] != ' ' && text.ptr[e] != '\n' && text.ptr[e] != '\r') e++;
        const char *f = canonical_format(sv_sub(text, 2, e - 2));
        if (*f) return str_from_cstr(f);
    }
    // \documentclass outside a comment, near the top
    StrView rest = sv_sub(text, 0, (size_t)1 << 16), line;
    while (next_line(&rest, &line)) {
        const size_t pct = sv_find_char(line, '%', 0);
        const StrView code = pct == SV_NPOS ? line : sv_sub(line, 0, pct);
        if (sv_find(code, SV_LIT("\\documentclass"), 0) != SV_NPOS ||
            sv_find(code, SV_LIT("\\documentstyle"), 0) != SV_NPOS)
            return str_from_cstr("pdflatex");
    }
    return str_from_cstr("pdftex");
}

bool tex_trees_for(StrView packages_in, StrView cache_dir, bool verbose, StrList *trees, Str *err) {
    Str packages = str_from(packages_in);
    if (packages.len == 0) {
        const char *e = getenv("MEP_TEX_PACKAGES");
        str_set(&packages, e && *e ? sv_from_cstr(e) : SV_LIT("bundle"));
    }
    const StrView pk = str_view(&packages);
    if (!sv_eq_cstr(pk, "bundle") && !sv_eq_cstr(pk, "bundle+system") && !sv_eq_cstr(pk, "system")) {
        str_set(err, SV_LIT("unknown package source `"));
        str_append(err, pk);
        str_append_cstr(err, "' (bundle, bundle+system or system)");
        str_free(&packages);
        return false;
    }
    Str bundle_tree = STR_INIT;
    if (!sv_eq_cstr(pk, "system")) {
        Str bundle = tex_find_bundle();
        if (bundle.len > 0) {
            bundle_tree = tex_unpack_bundle(str_view(&bundle), cache_dir, verbose, err);
            if (bundle_tree.len == 0) {
                str_free(&bundle);
                str_free(&packages);
                return false;
            }
        }
        str_free(&bundle);
    }
    // bundle+system: the system's files first -- what it has installed is
    // why it was asked for -- and the bundle for the rest.
    StrList found = STRLIST_INIT;
    if (!sv_eq_cstr(pk, "bundle") || bundle_tree.len == 0) tex_discover_trees(&found);
    if (bundle_tree.len > 0) strlist_push(&found, str_view(&bundle_tree));
    if (found.len == 0) {
        str_set(err, sv_eq_cstr(pk, "system")
                         ? SV_LIT("no TeX installation found: install TeX Live, or name trees with --tree DIR or "
                                  "MEP_TEX_TREES (or set tex_packages to bundle in :MepSettings)")
                         : SV_LIT("mep's TeX bundle (tex-bundle.mtb) is not installed and no TeX installation was "
                                  "found (build it with `just tex-bundle`, or set tex_engine to system in "
                                  ":MepSettings)"));
        str_free(&bundle_tree);
        str_free(&packages);
        return false;
    }
    if (verbose && !sv_eq_cstr(pk, "system") && bundle_tree.len == 0)
        fprintf(stderr, "mep-tex: no TeX bundle installed; using the system's TeX trees\n");
    for (size_t k = 0; k < found.len; k++) strlist_push(trees, str_view(&found.items[k]));
    strlist_free(&found);
    str_free(&bundle_tree);
    str_free(&packages);
    return true;
}

typedef struct OldFormat {
    int64_t time;
    Str path;
} OldFormat;

// Newest first; equal times by path, the later first (std::sort of the pairs, reversed).
static int old_format_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const OldFormat *x = (const OldFormat *)a, *y = (const OldFormat *)b;
    if (x->time != y->time) return x->time > y->time ? -1 : 1;
    return -sv_cmp(str_view(&x->path), str_view(&y->path));
}

Str tex_ensure_format(StrView format, const StrList *trees, StrView cache_dir, bool rebuild, bool verbose, Str *err) {
    Str none = STR_INIT;
    const char *ini = ini_for(format);
    if (!*ini) {
        str_set(err, SV_LIT("unknown format `"));
        str_append(err, format);
        str_append_cstr(err, "' (mep-tex makes pdflatex and pdftex)");
        return none;
    }
    TexResolver resolver;
    tex_resolver_init(&resolver);
    for (size_t k = 0; k < trees->len; k++) tex_resolver_add_tree(&resolver, str_view(&trees->items[k]));
    Str ini_path = tex_resolver_find(&resolver, sv_from_cstr(ini), TEX_RESOLVE_TEX);
    if (ini_path.len == 0) {
        str_free(&ini_path);
        tex_resolver_free(&resolver);
        str_set(err, SV_LIT("cannot find "));
        str_append_cstr(err, ini);
        str_append_cstr(err, " in the TeX trees");
        return none;
    }
    // The cache key: the engine build, the format, and the trees as they are now.
    Str key = str_from_cstr(kFormatLayout);
    str_push(&key, '\n');
    {
        Str id = exe_identity();
        str_append(&key, str_view(&id));
        str_free(&id);
    }
    str_push(&key, '\n');
    str_append(&key, format);
    str_push(&key, '\n');
    {
        Str s = tex_file_stamp(str_view(&ini_path));
        str_append(&key, str_view(&s));
        str_free(&s);
    }
    str_push(&key, '\n');
    for (size_t k = 0; k < trees->len; k++) {
        Str ls = cat2(str_view(&trees->items[k]), "/ls-R");
        Str s = is_file(str_view(&ls)) ? tex_file_stamp(str_view(&ls)) : tex_file_stamp(str_view(&trees->items[k]));
        str_append(&key, str_view(&s));
        str_push(&key, '\n');
        str_free(&s);
        str_free(&ls);
    }
    static const char *const kKeyFiles[] = {"latex.ltx", "pdftexconfig.tex", "language.dat", "plain.tex"};
    for (size_t k = 0; k < 4; k++) {
        Str p = tex_resolver_find(&resolver, sv_from_cstr(kKeyFiles[k]), TEX_RESOLVE_TEX);
        if (p.len > 0) {
            Str s = tex_file_stamp(str_view(&p));
            str_append(&key, str_view(&s));
            str_push(&key, '\n');
            str_free(&s);
        }
        str_free(&p);
    }
    unsigned char md5[16];
    pdfcrypt_md5(str_view(&key), md5);
    str_free(&key);
    Str hex = tex_hex(md5, sizeof md5);
    str_truncate(&hex, 16);
    Str dir = str_from(cache_dir);
    str_append_cstr(&dir, "/formats/");
    str_append(&dir, format);
    str_push(&dir, '-');
    str_append(&dir, str_view(&hex));
    str_free(&hex);
    Str fmt = str_from(str_view(&dir));
    str_push(&fmt, '/');
    str_append(&fmt, format);
    str_append_cstr(&fmt, ".fmt");
    if (!rebuild && is_file(str_view(&fmt))) goto found;
    if (rebuild) fs_remove_all(str_cstr(&dir));

    {
        // Made in a directory of its own, then moved into place whole, so a
        // half-made format is never found and two builds do not collide.
        Str tmp = str_from(str_view(&dir));
        str_appendf(&tmp, ".tmp%ld", tex_process_id());
        fs_remove_all(str_cstr(&tmp));
        if (!fs_mkdir_p(str_cstr(&tmp))) {
            str_set(err, SV_LIT("cannot make "));
            str_append(err, str_view(&tmp));
            str_append_cstr(err, ": ");
            str_append_cstr(err, strerror(errno));
            str_free(&tmp);
            goto fail;
        }
        if (verbose)
            fprintf(stderr, "mep-tex: making the %.*s format (once; it is cached in %s)\n", (int)format.len,
                    format.ptr, str_cstr(&dir));
        {
            TexEngine *engine = tex_engine_new();
            TexEngineOptions *o = tex_engine_options(engine);
            o->ini = true;
            str_set(&o->first_line, sv_from_cstr(ini));
            strlist_push(&o->format_dirs, str_view(&tmp));
            str_set(&o->output_dir, str_view(&tmp));
            o->interaction = tc_batch_mode;
            o->quiet = true;
            tex_engine_set_resolver(engine, &resolver);
            tex_run(engine);
            tex_engine_free(engine);
        }
        const StrView ini_stem = path_stem(sv_from_cstr(ini));
        Str made = str_from(str_view(&tmp));
        str_push(&made, '/');
        str_append(&made, ini_stem);
        str_append_cstr(&made, ".fmt");
        if (!is_file(str_view(&made))) {
            Str log = str_from(str_view(&tmp));
            str_push(&log, '/');
            str_append(&log, ini_stem);
            str_append_cstr(&log, ".log");
            Str why = first_error_line(str_view(&log));
            str_set(err, SV_LIT("making the "));
            str_append(err, format);
            str_append_cstr(err, " format failed");
            if (why.len > 0) {
                str_append_cstr(err, ": ");
                str_append(err, str_view(&why));
            }
            str_append_cstr(err, " (see ");
            str_append(err, str_view(&log));
            str_append_cstr(err, ")");
            str_free(&why);
            str_free(&log);
            str_free(&made);
            str_free(&tmp);
            goto fail;
        }
        Str want = str_from(str_view(&tmp));
        str_push(&want, '/');
        str_append(&want, format);
        str_append_cstr(&want, ".fmt");
        if (!sv_eq(str_view(&made), str_view(&want))) fs_rename(str_cstr(&made), str_cstr(&want));
        str_free(&want);
        str_free(&made);
        const bool moved = fs_rename(str_cstr(&tmp), str_cstr(&dir));
        if (moved) {
            // Old formats of this name (an older mep-tex, a changed tree)
            // are dead weight: keep the newest few, for other tree sets.
            Str formats = str_from(cache_dir);
            str_append_cstr(&formats, "/formats");
            StrList names = STRLIST_INIT;
            ARRAY(OldFormat) old = ARRAY_INIT;
            if (fs_list_dir(str_cstr(&formats), &names)) {
                const StrView mine = sv_tail(str_view(&dir), formats.len + 1);
                for (size_t k = 0; k < names.len; k++) {
                    const StrView n = str_view(&names.items[k]);
                    if (n.len > format.len && sv_starts_with(n, format) && n.ptr[format.len] == '-' &&
                        !sv_eq(n, mine) && sv_find(n, SV_LIT(".tmp"), 0) == SV_NPOS) {
                        OldFormat f;
                        f.path = str_from(str_view(&formats));
                        str_push(&f.path, '/');
                        str_append(&f.path, n);
                        f.time = INT64_MIN;
                        const bool ok = fs_mtime_ns(str_cstr(&f.path), &f.time);
                        array_push(&old, f);
                        if (!ok) break;  // as the directory walk stopped at an error
                    }
                }
            }
            sort_stable(old.items, old.len, sizeof *old.items, old_format_cmp, NULL);
            for (size_t k = 2; k < old.len; k++) fs_remove_all(str_cstr(&old.items[k].path));
            for (size_t k = 0; k < old.len; k++) str_free(&old.items[k].path);
            array_free(&old);
            strlist_free(&names);
            str_free(&formats);
        } else {
            // another build got there first: use its format
            fs_remove_all(str_cstr(&tmp));
            if (!is_file(str_view(&fmt))) {
                str_set(err, SV_LIT("cannot store the format in "));
                str_append(err, str_view(&dir));
                str_free(&tmp);
                goto fail;
            }
        }
        str_free(&tmp);
    }
found:
    str_free(&fmt);
    str_free(&ini_path);
    tex_resolver_free(&resolver);
    return dir;
fail:
    str_free(&fmt);
    str_free(&dir);
    str_free(&ini_path);
    tex_resolver_free(&resolver);
    return none;
}

int tex_compile_document(const TexCompileOptions *opt, Str *err) {
    if (!is_file(str_view(&opt->tex))) {
        str_set(err, SV_LIT("no such file: "));
        str_append(err, str_view(&opt->tex));
        return 1;
    }
    int status = 1;
    Str tex = tex_absolute_path(str_view(&opt->tex));
    Str texdir = str_from(parent_path(str_view(&tex)));
    Str outdir = opt->outdir.len == 0 ? str_from(str_view(&texdir)) : tex_absolute_path(str_view(&opt->outdir));
    fs_mkdir_p(str_cstr(&outdir));

    Str cache = opt->cache_dir.len == 0 ? tex_default_cache_dir() : str_from(str_view(&opt->cache_dir));
    StrList trees = STRLIST_INIT;
    Str format = STR_INIT, fmt_dir = STR_INIT;
    TexResolver resolver;
    tex_resolver_init(&resolver);
    if (opt->trees.len > 0) {
        for (size_t k = 0; k < opt->trees.len; k++) strlist_push(&trees, str_view(&opt->trees.items[k]));
    } else if (!tex_trees_for(str_view(&opt->packages), str_view(&cache), opt->verbose, &trees, err)) {
        goto out;
    }
    if (opt->format.len == 0) {
        Str text = read_file(str_view(&tex));
        format = tex_format_for_document(str_view(&text));
        str_free(&text);
    } else {
        format = str_from_cstr(canonical_format(str_view(&opt->format)));
    }
    if (format.len == 0) {
        str_set(err, SV_LIT("unknown format `"));
        str_append(err, str_view(&opt->format));
        str_append_cstr(err, "' (mep-tex makes pdflatex and pdftex)");
        goto out;
    }
    fmt_dir = tex_ensure_format(str_view(&format), &trees, str_view(&cache), opt->rebuild_format, opt->verbose, err);
    if (fmt_dir.len == 0) goto out;

    // Files the document reads: its aux files first (as pdfTeX looks in
    // its output directory), then its own directory, then the trees.
    tex_resolver_add_dir(&resolver, str_view(&outdir));
    if (!sv_eq(str_view(&texdir), str_view(&outdir))) tex_resolver_add_dir(&resolver, str_view(&texdir));
    for (size_t k = 0; k < opt->dirs.len; k++) tex_resolver_add_dir(&resolver, str_view(&opt->dirs.items[k]));
    for (size_t k = 0; k < trees.len; k++) tex_resolver_add_tree(&resolver, str_view(&trees.items[k]));

    {
        // TeX reads the first line's file name itself; quoted, it may hold spaces
        Str first_line = STR_INIT;
        if (sv_find_char(str_view(&tex), ' ', 0) == SV_NPOS) {
            first_line = str_from(str_view(&tex));
        } else {
            str_push(&first_line, '"');
            str_append(&first_line, str_view(&tex));
            str_push(&first_line, '"');
        }
        Str base = str_from(str_view(&outdir));
        str_push(&base, '/');
        str_append(&base, path_stem(str_view(&tex)));
        Str pdf = cat2(str_view(&base), ".pdf");
        Str log = cat2(str_view(&base), ".log");
        fs_remove(str_cstr(&pdf));
        const int passes = opt->max_passes > 1 ? opt->max_passes : 1;
        for (int pass = 1; pass <= passes; pass++) {
            unsigned char before[16], after[16];
            aux_state(str_view(&base), before);
            {
                TexEngine *engine = tex_engine_new();
                TexEngineOptions *o = tex_engine_options(engine);
                str_set(&o->format, str_view(&format));
                strlist_push(&o->format_dirs, str_view(&fmt_dir));
                str_set(&o->output_dir, str_view(&outdir));
                str_set(&o->first_line, str_view(&first_line));
                o->interaction = tc_nonstop_mode;
                tex_engine_set_resolver(engine, &resolver);
                status = tex_run(engine);
                tex_engine_free(engine);
            }
            fflush(stdout);
            // an error that still left a PDF (a missing character, say) is
            // reported by the exit status, but the passes go on: otherwise the
            // PDF keeps what a rerun would remove (the extra page LaTeX adds
            // for its last-page hook, wrong references)
            if (status != 0 && !is_file(str_view(&pdf))) break;
            aux_state(str_view(&base), after);
            const bool changed = memcmp(before, after, sizeof before) != 0;
            Str log_text = read_file(str_view(&log));
            const bool asked = tex_log_wants_rerun(str_view(&log_text));
            str_free(&log_text);
            if (!changed && !asked) break;
            if (pass < opt->max_passes && opt->verbose)
                fprintf(stderr, "mep-tex: running again (%s)\n",
                        asked ? "the log asks for it" : "auxiliary files changed");
        }
        if (status == 0 && !is_file(str_view(&pdf))) {
            str_set(err, SV_LIT("no PDF was written (the document made no pages?)"));
            status = 1;
        }
        str_free(&first_line);
        str_free(&base);
        str_free(&pdf);
        str_free(&log);
    }
out:
    tex_resolver_free(&resolver);
    str_free(&fmt_dir);
    str_free(&format);
    strlist_free(&trees);
    str_free(&cache);
    str_free(&outdir);
    str_free(&texdir);
    str_free(&tex);
    return status;
}
