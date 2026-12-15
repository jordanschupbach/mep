#include "tcl_lsp_wire.h"

#include "base/fs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void append_env_paths(StrList *dirs) {
    const char *env = getenv("TCLLIBPATH");
    if (env) {
        Str part = {0};
        int depth = 0;
        for (const char *p = env;; ++p) {
            const char c = *p;
            if (c == '{' && depth++ == 0) continue;
            if (c == '}' && --depth == 0) continue;
            if (!c || (depth == 0 && (c == ' ' || c == '\t' || c == '\n'))) {
                if (part.len) strlist_push(dirs, str_view(&part));
                str_clear(&part);
                if (!c) break;
            } else {
                str_push(&part, c);
            }
        }
        str_free(&part);
    }
    env = getenv("MEP_TCL_PATH");
    if (!env) return;
#ifdef _WIN32
    const char separator = ';';
#else
    const char separator = ':';
#endif
    const char *start = env;
    for (const char *p = env;; ++p) {
        if (*p == separator || !*p) {
            if (p != start) strlist_push(dirs, sv_make(start, (size_t)(p - start)));
            if (!*p) break;
            start = p + 1;
        }
    }
}

static const JsonValue *member(const JsonValue *value, const char *key) {
    return value ? json_object_get(value, sv_from_cstr(key)) : NULL;
}

static void append_uri_path(StrList *dirs, const JsonValue *value) {
    Str path = {0};
    tcl_lsp_wire_uri_path(value && value->type == JSON_STRING ? str_view(&value->string) : (StrView){0}, &path);
    strlist_push(dirs, str_view(&path));
    str_free(&path);
}

void tcl_lsp_wire_initialize(const JsonValue *params) {
    StrList dirs = {0};
    const JsonValue *folders = member(params, "workspaceFolders");
    if (folders && folders->type == JSON_ARRAY)
        for (size_t i = 0; i < folders->len; ++i) append_uri_path(&dirs, member(&folders->items[i], "uri"));
    const JsonValue *root = member(params, "rootUri");
    if (!dirs.len && root && root->type == JSON_STRING) append_uri_path(&dirs, root);
    append_env_paths(&dirs);
    tcl_lsp_wire_set_paths(&dirs);
    strlist_free(&dirs);
}

static bool contains(const StrList *list, StrView item) {
    for (size_t i = 0; i < list->len; ++i)
        if (sv_eq(str_view(&list->items[i]), item)) return true;
    return false;
}

static bool lookup_doc(StrView name, const StrList *files, Str *out) {
    Str builtin = {0};
    tcl_lsp_wire_builtin_doc(name, &builtin);
    const char *space = memchr(name.ptr, ' ', name.len);
    bool found;
    if (space && !builtin.len) {
        const size_t split = (size_t)(space - name.ptr);
        found = tcl_lsp_wire_proc_doc(sv_make(name.ptr, split),
                                      sv_make(space + 1, name.len - split - 1), files, out);
    } else {
        found = tcl_lsp_wire_proc_doc(name, (StrView){0}, files, out) ||
                tcl_lsp_wire_class_doc(name, files, out);
        if (!found && builtin.len) {
            str_set(out, str_view(&builtin));
            found = true;
        }
    }
    str_free(&builtin);
    return found;
}

int tcl_lsp_cli_doc(int count, char **args) {
    Str name = {0};
    StrList dirs = {0}, files = {0}, discovered = {0};
    for (int i = 0; i < count; ++i) {
        const char *arg = args[i];
        if ((!strcmp(arg, "-L") || !strcmp(arg, "--path")) && i + 1 < count)
            strlist_push_cstr(&dirs, args[++i]);
        else if (!strcmp(arg, "--file") && i + 1 < count)
            strlist_push_cstr(&files, args[++i]);
        else if (!name.len)
            str_set(&name, sv_from_cstr(arg));
        else if (!memchr(name.ptr, ' ', name.len) && *arg && *arg != '-') {
            str_push(&name, ' ');
            str_append_cstr(&name, arg);
        }
    }
    int status = 2;
    if (!name.len) {
        fputs("mep-tcl-lsp: --doc needs a NAME\n", stderr);
    } else {
        append_env_paths(&dirs);
        strlist_push_cstr(&dirs, ".");
        tcl_lsp_wire_files(&dirs, &discovered);
        for (size_t i = 0; i < discovered.len; ++i) {
            const StrView path = str_view(&discovered.items[i]);
            if (!contains(&files, path)) strlist_push(&files, path);
        }
        Str output = {0};
        status = lookup_doc(str_view(&name), &files, &output) ? 0 : 1;
        if (!status) fputs(str_cstr(&output), stdout);
        str_free(&output);
    }
    strlist_free(&discovered);
    strlist_free(&files);
    strlist_free(&dirs);
    str_free(&name);
    return status;
}

static void append_names(Str *out, const char *prefix, const StrList *names) {
    if (!names->len) return;
    str_append_cstr(out, prefix);
    for (size_t i = 0; i < names->len; ++i) {
        str_push(out, ' ');
        str_append(out, str_view(&names->items[i]));
    }
}

static void append_origin(Str *out, StrView path, int line) {
    str_append_cstr(out, "\nfrom ");
    str_append(out, path);
    str_appendf(out, ":%d\n", line + 1);
}

void tcl_wire_proc_doc(Str *out, bool method, StrView name, StrView params, StrView doc,
                       StrView path, int line) {
    str_append_cstr(out, method ? "method " : "proc ");
    str_append(out, name);
    str_append_cstr(out, " {");
    str_append(out, params);
    str_append_cstr(out, "}\n\n");
    str_append(out, doc.len ? doc : SV_LIT("(no doc comment)\n"));
    append_origin(out, path, line);
}

void tcl_wire_class_doc(Str *out, StrView name, const StrList *supers, const StrList *methods,
                        StrView doc, StrView path, int line) {
    str_append_cstr(out, "oo::class create ");
    str_append(out, name);
    str_push(out, '\n');
    if (supers->len) {
        append_names(out, "superclass", supers);
        str_push(out, '\n');
    }
    str_push(out, '\n');
    str_append(out, doc.len ? doc : SV_LIT("(no doc comment)\n"));
    if (methods->len) {
        append_names(out, "\nmethods:", methods);
        str_push(out, '\n');
    }
    append_origin(out, path, line);
}

static void read_stdin(Str *out) {
    char buffer[4096];
    size_t count;
    while ((count = fread(buffer, 1, sizeof(buffer), stdin)) != 0)
        str_append_n(out, buffer, count);
}

int tcl_lsp_cli_lint(int count, char **paths) {
    char stdin_path[] = "-";
    char *default_paths[] = {stdin_path};
    if (!count) {
        paths = default_paths;
        count = 1;
    }
    int status = 0;
    for (int i = 0; i < count; ++i) {
        const char *path = paths[i];
        Str text = {0};
        if (!strcmp(path, "-")) read_stdin(&text);
        else if (!fs_read_file(path, &text)) {
            fprintf(stderr, "mep-tcl-lsp: cannot read %s\n", path);
            str_free(&text);
            status = 2;
            continue;
        }
        TclLspWireDocument *doc = tcl_lsp_wire_document_new(sv_from_cstr(path), str_view(&text));
        Str output = {0};
        const bool failed = tcl_lsp_wire_lint(doc, sv_from_cstr(path), &output);
        if (output.len) fwrite(output.ptr, 1, output.len, stdout);
        if (failed && !status) status = 1;
        str_free(&output);
        tcl_lsp_wire_document_free(doc);
        str_free(&text);
    }
    return status;
}

int tcl_lsp_cli_exercise(int count, char **paths) {
    for (int i = 0; i < count; ++i) {
        Str text = {0};
        if (fs_read_file(paths[i], &text)) {
            TclLspWireDocument *doc = tcl_lsp_wire_document_new((StrView){0}, str_view(&text));
            tcl_lsp_wire_exercise(doc, -1, 0);
            for (size_t line = 0; line < tcl_lsp_wire_line_count(doc); line += 7) {
                const int length = tcl_lsp_wire_line_size(doc, line);
                for (int col = 0; col <= length; col += 9) tcl_lsp_wire_exercise(doc, (int)line, col);
            }
            tcl_lsp_wire_document_free(doc);
        }
        str_free(&text);
    }
    return 0;
}

int tcl_lsp_cli_parse_report(const char *path) {
    Str source = {0}, output = {0};
    const bool ok = fs_read_file(path, &source);
    if (ok) {
        tcl_lsp_wire_parse_report(str_view(&source), &output);
        fputs(str_cstr(&output), stdout);
    }
    str_free(&output);
    str_free(&source);
    return ok ? 0 : 2;
}
