// The hand-written system routines of the engine (tex_engine_routines.h):
// what mep-tex.ch asks of the system that tex.web left to the Pascal
// run-time -- capacities, opening files by name through the resolver, the
// command line, TeX's own strings, the clock -- and the entry point that
// runs the translated program, with the engine's life cycle around it.

#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE  // gmtime_r, localtime_r (tex_time.h)
#endif

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/str.h"
#include "tex/tex_resolver.h"
#include "tex/tex_time.h"
#include "tex/tex_accessors.h"

static int32_t Cap(int64_t requested, int32_t dflt) { return requested > 0 ? (int32_t)requested : dflt; }

static bool IsAbsolute(StrView p) { return p.len > 0 && p.ptr[0] == '/'; }

// --- The engine ------------------------------------------------------------------------

TexEngine *tex_engine_new(void) {
    TexEngine *E = (TexEngine *)xcalloc(1, sizeof *E);
    tex_engine_options_init(&E->opt);
    E->resolver = NULL;
    strmap_init(&E->pool_string_cache_, sizeof(int32_t));
    E->max_mark_class_ = 0;
    tex_pdf_state_init(&E->pdf_);
    return E;
}

void tex_engine_free(TexEngine *E) {
    if (!E) return;
    tex_free_arrays(E);
    tex_engine_options_free(&E->opt);
    strmap_free(&E->pool_string_cache_);
    array_free(&E->class_marks_);
    tex_pdf_state_free(&E->pdf_);
    free(E);
}

TexEngineOptions *tex_engine_options(TexEngine *E) { return &E->opt; }

void tex_engine_set_resolver(TexEngine *E, TexResolver *r) { E->resolver = r; }

void tex_set_capacities(TexEngine *E) {
    // TeX Live's texmf.cnf values, so a document that fits there fits here.
    const TexEngineOptions *opt = &E->opt;
    E->mem_min = 0;  // mem_bot
    E->mem_top = Cap(opt->main_memory, 5000000) - 1;
    E->mem_max = E->mem_top;
    E->buf_size = Cap(opt->buf_size, 200000);
    E->error_line = Cap(opt->error_line, 79);
    E->half_error_line = Cap(opt->half_error_line, 50);
    E->max_print_line = Cap(opt->max_print_line, 79);
    E->stack_size = Cap(opt->stack_size, 10000);
    E->max_in_open = 15;
    E->font_mem_size = Cap(opt->font_mem_size, 8000000);
    E->param_size = 10000;
    E->nest_size = 500;
    E->max_strings = Cap(opt->max_strings, 500000);
    E->string_vacancies = 90000;
    E->pool_size = Cap(opt->pool_size, 6250000);
    E->save_size = Cap(opt->save_size, 100000);
    E->trie_size = Cap(opt->trie_size, 1000000);
    E->dvi_buf_size = 16384;
    E->file_name_size = 4096;
    E->ini_version = opt->ini;
}

int tex_run(TexEngine *E) {
    tex_set_capacities(E);
    tex_alloc_arrays(E);
    for (int k = 0; k < 256; k++) {
        const bool standard = k >= ' ' && k <= '~';
        const bool cp227 = k >= 128 || k == 9 || k == 10 || k == 11;
        TEX_AT(E, printable, k) = standard || (E->opt.printable_8bit && cp227);
    }
    tex_main_body(E);
    if (E->term_offset > 0) tex_alpha_write_ln(&E->term_out);  // the last line ends, as TeX Live's does
    tex_alpha_flush(&E->term_out);
    return E->history <= 1 ? 0 : 1;  // spotless or warning_issued
}

// --- The terminal, the command line, the pool ---------------------------------------------

void tex_open_terminal(TexEngine *E) {
    if (E->opt.quiet) tex_alpha_open_write(&E->term_out, "/dev/null");
    else tex_alpha_open_stdout(&E->term_out);
}

void tex_apply_option_interaction(TexEngine *E) {
    if (E->opt.interaction >= tc_batch_mode && E->opt.interaction <= tc_error_stop_mode)
        E->interaction = E->opt.interaction;
}

bool tex_open_option_fmt(TexEngine *E) {
    if (E->opt.format.len == 0) return false;
    Str name = str_from(str_view(&E->opt.format));
    str_append_cstr(&name, ".fmt");
    tex_set_current_file_name(E, str_view(&name));
    str_free(&name);
    return tex_w_open_in(E, &E->fmt_file);
}

// --- File names -------------------------------------------------------------------------------

Str tex_current_file_name(const TexEngine *E) {
    Str s = STR_INIT;
    str_reserve(&s, (size_t)E->name_length);
    for (int32_t k = 1; k <= E->name_length; k++) str_push(&s, (char)TEX_AT(E, name_of_file, k));
    return s;
}

void tex_set_current_file_name(TexEngine *E, StrView name) {
    const size_t cap = (size_t)E->file_name_size;
    const int32_t n = (int32_t)(name.len < cap ? name.len : cap);
    for (int32_t k = 1; k <= n; k++) TEX_AT(E, name_of_file, k) = (uint8_t)name.ptr[(size_t)(k - 1)];
    for (int32_t k = n + 1; k <= E->file_name_size && k <= E->name_length; k++) TEX_AT(E, name_of_file, k) = ' ';
    E->name_length = n;
}

// name_of_file found by the resolver as a file of `kind` (as given when there
// is no resolver); "" if not found
static Str resolve_current(TexEngine *E, int32_t kind) {
    Str name = tex_current_file_name(E);
    if (!E->resolver) return name;
    Str path = tex_resolver_find(E->resolver, str_view(&name), kind);
    str_free(&name);
    return path;
}

bool tex_open_alpha_in(TexEngine *E, TexAlphaFile *f, int32_t kind) {
    Str path = resolve_current(E, kind);
    const bool ok = path.len > 0 && tex_alpha_open_read(f, str_cstr(&path));
    if (ok) tex_set_current_file_name(E, str_view(&path));
    str_free(&path);
    return ok;
}

bool tex_open_byte_in(TexEngine *E, TexByteFile *f, int32_t kind) {
    Str path = resolve_current(E, kind);
    const bool ok = path.len > 0 && tex_byte_open_read(f, str_cstr(&path));
    if (ok) tex_set_current_file_name(E, str_view(&path));
    str_free(&path);
    return ok;
}

bool tex_open_word_in(TexEngine *E, TexWordFile *f, int32_t kind) {
    Str name = tex_current_file_name(E);
    Str path = STR_INIT;
    for (size_t i = 0; i < E->opt.format_dirs.len; i++) {
        Str p = str_from(str_view(&E->opt.format_dirs.items[i]));
        str_push(&p, '/');
        str_append(&p, str_view(&name));
        if (fs_is_file(str_cstr(&p))) {
            path = p;
            break;
        }
        str_free(&p);
    }
    if (path.len == 0 && E->resolver) {
        str_free(&path);
        path = tex_resolver_find(E->resolver, str_view(&name), kind);
    }
    if (path.len == 0) str_set(&path, str_view(&name));
    str_free(&name);
    const bool ok = tex_word_open_read(f, str_cstr(&path));
    if (ok) tex_set_current_file_name(E, str_view(&path));
    str_free(&path);
    return ok;
}

// Where a file TeX writes goes: as named if absolute, a format into the
// first format directory, anything else into the output directory.
static Str OutPath(const TexEngineOptions *opt, StrView name, bool is_format) {
    if (IsAbsolute(name)) return str_from(name);
    if (is_format && opt->format_dirs.len > 0 && !sv_eq_cstr(str_view(&opt->format_dirs.items[0]), ".")) {
        Str p = str_from(str_view(&opt->format_dirs.items[0]));
        str_push(&p, '/');
        str_append(&p, name);
        return p;
    }
    if (opt->output_dir.len > 0) {
        Str p = str_from(str_view(&opt->output_dir));
        str_push(&p, '/');
        str_append(&p, name);
        return p;
    }
    return str_from(name);
}

static Str out_path_current(TexEngine *E, bool is_format) {
    Str name = tex_current_file_name(E);
    Str path = OutPath(&E->opt, str_view(&name), is_format);
    str_free(&name);
    return path;
}

bool tex_open_alpha_out(TexEngine *E, TexAlphaFile *f) {
    Str path = out_path_current(E, false);
    const bool ok = tex_alpha_open_write(f, str_cstr(&path));
    if (ok) tex_set_current_file_name(E, str_view(&path));
    str_free(&path);
    return ok;
}

bool tex_open_byte_out(TexEngine *E, TexByteFile *f) {
    Str path = out_path_current(E, false);
    const bool ok = tex_byte_open_write(f, str_cstr(&path));
    if (ok) tex_set_current_file_name(E, str_view(&path));
    str_free(&path);
    return ok;
}

bool tex_open_word_out(TexEngine *E, TexWordFile *f) {
    Str path = out_path_current(E, true);
    const bool ok = tex_word_open_write(f, str_cstr(&path));
    if (ok) tex_set_current_file_name(E, str_view(&path));
    str_free(&path);
    return ok;
}

void tex_load_command_line(TexEngine *E) {
    E->last = E->first;
    const Str *line = &E->opt.first_line;
    for (size_t i = 0; i < line->len; i++) {
        if (E->last + 1 >= E->buf_size) break;
        TEX_AT(E, buffer, E->last++) = TEX_AT(E, xord, (unsigned char)line->ptr[i]);
    }
    while (E->last > E->first && TEX_AT(E, buffer, E->last - 1) == ' ') --E->last;
}

bool tex_load_pool_strings(TexEngine *E) {
    for (int i = 0; i < tex_pool_string_count; i++) {
        const char *s = tex_pool_strings[i];
        const size_t n = strlen(s);
        if ((size_t)E->pool_ptr + n + (size_t)E->string_vacancies > (size_t)E->pool_size) {
            tex_alpha_write_str(&E->term_out, "! You have to increase POOLSIZE.");
            tex_alpha_write_ln(&E->term_out);
            return false;
        }
        for (size_t j = 0; j < n; j++) TEX_AT(E, str_pool, E->pool_ptr++) = (uint8_t)s[j];
        tex_make_string(E);
    }
    return true;
}

void tex_system_date_and_time(TexEngine *E) {
    time_t now = time(NULL);
    int64_t epoch = E->opt.source_date_epoch;
    if (epoch < 0) {
        // As in TeX Live: SOURCE_DATE_EPOCH sets \time, \day, \month and
        // \year only when FORCE_SOURCE_DATE=1 asks for it.
        const char *force = getenv("FORCE_SOURCE_DATE");
        const char *e = getenv("SOURCE_DATE_EPOCH");
        if (force && strcmp(force, "1") == 0 && e && *e) epoch = atoll(e);
    }
    struct tm tmv;
    memset(&tmv, 0, sizeof tmv);
    if (epoch >= 0) {
        now = (time_t)epoch;
        tex_utc_time(now, &tmv);
    } else {
        tex_local_time(now, &tmv);
    }
    E->sys_time = tmv.tm_hour * 60 + tmv.tm_min;
    E->sys_day = tmv.tm_mday;
    E->sys_month = tmv.tm_mon + 1;
    E->sys_year = tmv.tm_year + 1900;
}
