#include "a11y_file.h"

#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>

#include "a11y_html.h"
#include "a11y_pdf.h"
#include "base/fs.h"
#include "base/mem.h"
#include "mepml_a11y.h"
#include "mepml_import.h"

static bool path_error(Str *error, const char *prefix, const char *path) {
    if (error) {
        str_set(error, sv_from_cstr(prefix));
        str_append_cstr(error, path);
    }
    return false;
}

bool a11y_from_pdf_bytes(const unsigned char *data, size_t len, A11yDocument *out, Str *error) {
    PdfDocument pdf;
    pdf_document_init(&pdf);
    pdf_document_load(&pdf, data, len);
    const bool readable = pdf_document_page_count(&pdf) != 0;
    if (readable) {
        a11y_document_init(out);
        a11y_from_pdf(data, len, &pdf, out);
    } else if (error) {
        str_set(error, SV_LIT("not a readable PDF"));
    }
    pdf_document_free(&pdf);
    return readable;
}

static void split_lines(StrView source, bool strip_cr, StrList *lines) {
    while (source.len) {
        const size_t end = sv_find_char(source, '\n', 0);
        StrView line = end == SV_NPOS ? source : sv_sub(source, 0, end);
        if (strip_cr && line.len && line.ptr[line.len - 1] == '\r') --line.len;
        strlist_push(lines, line);
        if (end == SV_NPOS) break;
        source = sv_sub(source, end + 1, source.len - end - 1);
    }
}

static bool read_import(void *context, StrView path, StrList *lines) {
    (void)context;
    Str name = STR_INIT, source = STR_INIT;
    str_set(&name, path);
    const bool ok = fs_read_file(name.ptr, &source);
    if (ok) split_lines(str_view(&source), true, lines);
    str_free(&source);
    str_free(&name);
    return ok;
}

static Str absolute_path(const char *path) {
    Str cwd = STR_INIT;
#ifdef _WIN32
    (void)fs_windows_full_path(path, &cwd);
    return cwd;
#else
    const StrView name = sv_from_cstr(path);
    if (path_is_absolute(name)) str_set(&cwd, name);
    else if (fs_cwd(&cwd)) {
        Str full = path_join(str_view(&cwd), name);
        str_free(&cwd);
        return full;
    }
    return cwd;
#endif
}

static void from_mepml(StrView source, const char *path, MepmlConvertFormat format,
                       A11yDocument *out) {
    const bool with_imports = format == MEPML_CONVERT_MEPML;
    StrList lines = STRLIST_INIT;
    split_lines(source, with_imports, &lines);
    StrView *views = xcalloc(lines.len, sizeof(*views));
    for (size_t i = 0; i < lines.len; ++i) views[i] = str_view(&lines.items[i]);
    MepmlDocument parsed;
    mepml_document_init(&parsed);
    if (with_imports) {
        Str full = absolute_path(path);
        const MepmlReader reader = {read_import, NULL};
        mepml_parse_with_imports(str_view(&full), views, lines.len, &reader, &parsed);
        str_free(&full);
    } else {
        mepml_parse(views, lines.len, false, &parsed);
    }
    mepml_accessibility(&parsed, out);
    str_set(&out->format, sv_from_cstr(mepml_convert_format_extension(format)));
    mepml_document_free(&parsed);
    free(views);
    strlist_free(&lines);
}

// Converters may write extracted media beside the output path. Give each
// conversion a directory created exclusively by this invocation.
static bool import_source(A11yImportFileFn *import_file, void *context, const char *path,
                          Str *text, Str *error) {
    Str temp = STR_INIT;
    fs_temp_dir(&temp);
    for (int attempt = 0; attempt < 8; ++attempt) {
        uint64_t nonce;
        if (!os_random_bytes(&nonce, sizeof(nonce))) break;
        Str name = str_printf("mep-a11y-%016" PRIx64, nonce);
        Str dir = path_join(str_view(&temp), str_view(&name));
        str_free(&name);
        const bool created = fs_mkdir(str_cstr(&dir));
        const int mkdir_error = errno;
        if (!created) {
            str_free(&dir);
            if (mkdir_error == EEXIST) continue;
            break;
        }
        Str output = path_join(str_view(&dir), SV_LIT("import.mepml"));
        Str problem = STR_INIT;
        const bool ok = import_file(context, path, str_cstr(&output), text, &problem);
        fs_remove_all(str_cstr(&dir));
        str_free(&output);
        str_free(&dir);
        str_free(&temp);
        if (!ok && problem.len) {
            if (error) str_set(error, str_view(&problem));
            str_free(&problem);
            return false;
        }
        str_free(&problem);
        return ok || path_error(error, "cannot read ", path);
    }
    str_free(&temp);
    return path_error(error, "cannot create temporary import directory for ", path);
}

bool a11y_from_file(const char *path, A11yDocument *out, Str *error,
                    A11yImportFileFn *import_file, void *context) {
    const MepmlConvertFormat format = mepml_convert_format_from_path(sv_from_cstr(path));
    if (format == MEPML_CONVERT_PDF || format == MEPML_CONVERT_HTML || format == MEPML_CONVERT_MEPML) {
        Str bytes = STR_INIT;
        if (!fs_read_file(path, &bytes)) {
            str_free(&bytes);
            return path_error(error, "cannot read ", path);
        }
        bool ok = true;
        if (format == MEPML_CONVERT_PDF) {
            ok = a11y_from_pdf_bytes((const unsigned char *)bytes.ptr, bytes.len, out, error);
        } else if (format == MEPML_CONVERT_HTML) {
            a11y_from_html(str_view(&bytes), out);
        } else {
            from_mepml(str_view(&bytes), path, format, out);
        }
        str_free(&bytes);
        return ok;
    }
    if (import_file && mepml_convert_can_import(format)) {
        Str text = STR_INIT;
        const bool ok = import_source(import_file, context, path, &text, error);
        if (ok) from_mepml(str_view(&text), path, format, out);
        str_free(&text);
        return ok;
    }
    return path_error(error, "no accessibility reader for ", path);
}

bool a11y_import_with_mepml(void *context, const char *path, const char *output_path, Str *text, Str *error) {
    (void)context;
    Str converted = STR_INIT, err = STR_INIT;
    const bool ok = mepml_import_file(path, sv_from_cstr(output_path), &converted, &err);
    if (ok) str_set(text, str_view(&converted));
    else if (error) str_set(error, str_view(&err));
    str_free(&converted);
    str_free(&err);
    return ok;
}
