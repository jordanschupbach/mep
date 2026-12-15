#include "base/mem.h"
#include "cpp_frontend.h"
#include "cpp_pp_include.h"

void cpp_frontend_parse(CppFrontendResult *out, const StrView *lines, size_t count, const CppFrontendOptions *options) {
    const CppFrontendOptions defaults = {0};
    if (!options) options = &defaults;
    *out = (CppFrontendResult){.line_count = count};
    out->lex = cpp_lex(lines, count, true, true);
    CppPpDriver *pp = &out->preprocessed;
    cpp_pp_run_lexed(pp, &out->lex, count, options->defines, options->define_count, true);
    for (size_t i = 0; i < pp->directives.len; i++) {
        const CppPpDirective *d = &pp->directives.items[i];
        if (!d->active || d->kind != CPP_PP_INCLUDE) continue;
        CppFrontendInclude include = {
            .line = d->start.line,
            .col = d->start.col,
            .path_end = d->end.col,
            .path_col = d->body_start == d->next ? d->start.col : out->lex.tokens.items[d->body_start].start.col,
            .header = str_view(&d->header),
            .angled = d->angled,
        };
        if (options->resolve_includes) {
            include.resolved = cpp_pp_resolve_include(include.header, include.angled, options->doc_dir,
                                                      options->include_dirs, options->include_count);
        }
        array_push(&out->includes, include);
    }
    out->brace_depth = xmalloc(xmul(count, sizeof *out->brace_depth));
    cpp_parse_tree_preprocessed(&out->parsed, pp->tokens.items, pp->tokens.len, out->brace_depth, count);
    out->truncated = pp->truncated || out->parsed.truncated;
}

void cpp_frontend_free(CppFrontendResult *result) {
    cpp_parse_tree_free(&result->parsed);
    for (size_t i = 0; i < result->includes.len; i++) str_free(&result->includes.items[i].resolved);
    array_free(&result->includes);
    cpp_pp_driver_free(&result->preprocessed);
    cpp_lex_free(&result->lex);
    free(result->brace_depth);
    *result = (CppFrontendResult){0};
}
