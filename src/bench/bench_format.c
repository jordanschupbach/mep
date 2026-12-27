// The formatters the editor runs in-process. The others are measured through
// their language servers (tools/bench_lsp.py's `formatting`).
#include "bench/fixtures.h"
#include "bench/register.h"

#include "cpp_format.h"
#include "haskell_format.h"
#include "maxima_format_c.h"
#include "python_format.h"
#include "r_format.h"

#include <stdio.h>

typedef struct FormatWork {
    Str text;
    int language;
    bool ok;
    Str error;
} FormatWork;

enum { FORMAT_PYTHON, FORMAT_CPP, FORMAT_R, FORMAT_MAXIMA, FORMAT_HASKELL };

static void keep(FormatWork *work, bool ok, const Str *error) {
    work->ok = ok;
    if (!ok) str_set(&work->error, str_view(error));
}

static void format_work(void *context) {
    FormatWork *work = context;
    const StrView source = str_view(&work->text);
    if (work->language == FORMAT_PYTHON) {
        PythonFormatResult r = python_format(source, python_format_defaults());
        keep(work, r.ok, &r.error);
        python_format_result_free(&r);
    } else if (work->language == FORMAT_CPP) {
        CppFormatOptions options = CPP_FORMAT_OPTIONS_DEFAULT;
        CppFormatResult r = cpp_format(source, options);
        keep(work, r.ok, &r.error);
        str_free(&r.text);
        str_free(&r.error);
    } else if (work->language == FORMAT_R) {
        RFFormatOptions options = {80, 2};
        RFFormatResult r = r_format(source, &options);
        keep(work, r.ok, &r.error);
        str_free(&r.text);
        str_free(&r.error);
    } else if (work->language == FORMAT_MAXIMA) {
        MxFormatOptions options = {80, 2};
        MxFormatResult r = {0};
        mx_format(source, &options, &r);
        keep(work, r.ok, &r.error);
        mx_format_result_free(&r);
    } else {
        HaskellFormatResult r = haskell_format(source);
        keep(work, r.ok, &r.error);
        haskell_format_free(&r);
    }
}

static const struct {
    const char *id, *path;
} languages[] = {
    [FORMAT_PYTHON] = {"format/python", "src/bench/data/sample.py.txt"},
    [FORMAT_CPP] = {"format/cpp", "examples/language/cpp_example.cpp"},
    [FORMAT_R] = {"format/r", "examples/language/r_example.r"},
    [FORMAT_MAXIMA] = {"format/maxima", "examples/language/maxima_example.mac"},
    [FORMAT_HASKELL] = {"format/haskell", "examples/language/haskell_example.hs"},
};

static void bench_format(void *context) {
    BenchSession *session = context;
    for (int i = 0; i < (int)(sizeof languages / sizeof languages[0]); i++) {
        if (strcmp(session->entry, languages[i].id) != 0) continue;
        Str path = bench_repo_path(sv_from_cstr(languages[i].path));
        Str once = bench_read_file_or_empty(str_cstr(&path));
        FormatWork work = {.language = i};
        long long lines = 0;
        for (size_t j = 0; j < once.len; j++) lines += once.ptr[j] == '\n';
        // A Haskell file has one module header, so it is measured as it is.
        const long long copies = i == FORMAT_HASKELL || !lines ? 1 : (2000 + lines - 1) / lines;
        for (long long c = 0; c < copies; c++) {
            str_append(&work.text, str_view(&once));
            if (work.text.len && work.text.ptr[work.text.len - 1] != '\n') str_push(&work.text, '\n');
        }
        format_work(&work);
        if (work.ok) bench_measure(session, "format", lines * copies, format_work, &work);
        else fprintf(stderr, "%s: %s; not measured\n", languages[i].id, str_cstr(&work.error));
        str_free(&work.error);
        str_free(&work.text);
        str_free(&once);
        str_free(&path);
    }
}

void bench_register_format(BenchSession *session) {
    for (size_t i = 0; i < sizeof languages / sizeof languages[0]; i++)
        bench_add(session, languages[i].id, bench_format, session);
}
