#include "c_lsp_include.h"

#include "base/fs.h"
#include "c_lsp_vocab.h"

StrList c_lsp_include_roots(StrView directory) {
    StrList roots = {0};
    for (int up = 0; up < 5 && directory.len; ++up) {
        strlist_push(&roots, directory);
        Str include = path_join(directory, SV_LIT("include"));
        Str src = path_join(directory, SV_LIT("src"));
        strlist_push(&roots, str_view(&include));
        strlist_push(&roots, str_view(&src));
        str_free(&src);
        str_free(&include);

        Str git = path_join(directory, SV_LIT(".git"));
        bool repository = fs_exists(str_cstr(&git));
        str_free(&git);
        if (repository) break;

        StrView parent, filename;
        path_split_parent(directory, &parent, &filename);
        if (parent.len == directory.len) break;
        directory = parent;
    }
    return roots;
}

Str c_lsp_resolve_include(const StrList *roots, StrView header) {
    for (size_t i = 0; i < roots->len; ++i) {
        Str candidate = path_join(str_view(&roots->items[i]), header);
        if (fs_kind(str_cstr(&candidate), true) == FS_FILE) {
            Str canonical = {0};
            if (!fs_realpath(str_cstr(&candidate), &canonical)) {
                str_free(&canonical);
                return candidate;
            }
            str_free(&candidate);
            return canonical;
        }
        str_free(&candidate);
    }
    return (Str){0};
}

static void read_header_frontend(CAstFrontend *frontend, StrView text) {
    ARRAY(StrView) lines = ARRAY_INIT;
    size_t start = 0;
    for (;;) {
        size_t newline = sv_find_char(text, '\n', start);
        size_t end = newline == SV_NPOS ? text.len : newline;
        if (newline != SV_NPOS && end > start && text.ptr[end - 1] == '\r') --end;
        array_push(&lines, sv_sub(text, start, end - start));
        if (newline == SV_NPOS) break;
        start = newline + 1;
    }
    c_ast_frontend_read(frontend, lines.items, lines.len);
    array_free(&lines);
}

static void queue_nested(const CAstFrontend *frontend, const StrList *roots, StrList *queue,
                         StrMap *seen, bool follow, bool *opaque) {
    for (size_t i = 0; i < frontend->directives.len; ++i) {
        const CAstDirective *d = &frontend->directives.items[i].parsed;
        if (d->kind != C_AST_PP_INCLUDE) continue;
        if (!d->header.len || (d->angled && !c_lsp_knows_header(d->header))) {
            *opaque = true;
            continue;
        }
        if (d->angled) continue;
        Str nested = c_lsp_resolve_include(roots, d->header);
        if (!nested.len) {
            *opaque = true;
        } else if (follow) {
            StrView path = str_view(&nested);
            bool added;
            strmap_put(seen, path, &added);
            if (added) strlist_push(queue, path);
        }
        str_free(&nested);
    }
}

CLspIncludes c_lsp_collect_includes(const CLspIncludeDirective *directives, size_t count,
                                    StrView directory, void *context, CLspVisitHeader visit) {
    CLspIncludes result = {0};
    strmap_init(&result.resolved, sizeof(Str));
    StrList roots = {0};
    StrList queue = {0};
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    if (directory.len) {
        for (size_t i = 0; i < count; ++i) {
            StrView header = directives[i].header;
            if (!header.len) continue;
            if (!roots.len) roots = c_lsp_include_roots(directory);
            Str path = c_lsp_resolve_include(&roots, header);
            if (path.len) {
                Str *slot = strmap_put(&result.resolved, header, NULL);
                str_free(slot);
                *slot = path;
                strlist_push(&queue, str_view(slot));
                strmap_put(&seen, str_view(slot), NULL);
            } else {
                str_free(&path);
            }
        }
    }

    for (size_t i = 0; i < count; ++i) {
        CLspIncludeDirective d = directives[i];
        if (!d.header.len || (!strmap_has(&result.resolved, d.header) &&
                              !(d.angled && c_lsp_knows_header(d.header)))) result.opaque = true;
    }

    // Read at most twenty headers, including a single level of nested includes.
    const size_t first_level = queue.len;
    for (size_t i = 0; i < queue.len && i < 20; ++i) {
        StrView path = str_view(&queue.items[i]);
        Str contents = {0};
        if (fs_read_file_limit(path.ptr, &contents, 1u << 20)) {
            CAstFrontend frontend;
            read_header_frontend(&frontend, str_view(&contents));
            queue_nested(&frontend, &roots, &queue, &seen, i < first_level, &result.opaque);
            visit(context, path, &frontend);
            c_ast_frontend_free(&frontend);
        }
        str_free(&contents);
    }
    strmap_free(&seen);
    strlist_free(&queue);
    strlist_free(&roots);
    return result;
}

StrView c_lsp_resolved_include(const CLspIncludes *includes, StrView header) {
    const Str *path = strmap_get(&includes->resolved, header);
    return path ? str_view(path) : SV_LIT("");
}

void c_lsp_includes_free(CLspIncludes *includes) {
    for (size_t i = 0; i < strmap_len(&includes->resolved); ++i)
        str_free(strmap_value_at(&includes->resolved, i));
    strmap_free(&includes->resolved);
}
