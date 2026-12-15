#include "cpp_lsp_server_analysis.h"

#include "cpp_lsp_completion.h"
#include "cpp_lsp_hover.h"
#include "cpp_lsp_navigation.h"
#include "cpp_lsp_responses.h"
#include "cpp_lsp_signature.h"
#include "rpc_json.h"

typedef ARRAY(StrView) ViewList;

static void borrow_strings(ViewList *out, const StrList *strings) {
    if (!strings) return;
    array_reserve(out, strings->len);
    for (size_t i = 0; i < strings->len; ++i) {
        array_push(out, str_view(&strings->items[i]));
    }
}

static void borrow_document(ViewList *out, const StrList *document) {
    borrow_strings(out, document);
    if (!document) array_push(out, SV_LIT(""));
}

static CppIndexOptions index_options(const CppServerOptions *options, CppIndexHeaderCache *cache,
                                     const ViewList *dirs, const ViewList *defines) {
    CppIndexOptions result = {
        .header_cache = cache,
        .parent_path = cpp_lsp_compile_path_parent,
        .visit_macros = cpp_index_visit_macros_compat,
    };
    if (options) {
        result.frontend = (CppFrontendOptions){
            str_view(&options->doc_dir), dirs->items, dirs->len, defines->items, defines->len,
            options->check_files && options->doc_dir.len != 0,
        };
        result.file_name = str_view(&options->file_name);
        result.check_files = options->check_files;
    }
    return result;
}

void cpp_lsp_server_publish(const CppServerOptions *options, CppIndexHeaderCache *cache,
                            StrView uri, const StrList *document) {
    ViewList lines = {0}, dirs = {0}, defines = {0};
    borrow_document(&lines, document);
    borrow_strings(&dirs, &options->include_dirs);
    borrow_strings(&defines, options->defines);
    const CppIndexOptions settings = index_options(options, cache, &dirs, &defines);
    CppIndexData index = {0};
    cpp_index_build(&index, lines.items, lines.len, &settings);
    CppDiagnosticRecords diagnostics = cpp_lsp_collect_index_diagnostics(
        &index, lines.items, lines.len, options->max_line_length,
        settings.frontend.resolve_includes, dirs.len != 0);
    cpp_lsp_publish_diagnostics(uri, &diagnostics);
    cpp_lsp_free_diagnostics(&diagnostics);
    cpp_index_free(&index);
    array_free(&defines);
    array_free(&dirs);
    array_free(&lines);
}

static CppCompletionResponseItem read_completion(const void *entries, size_t i) {
    const CppIndexCompletion *item = &((const CppIndexCompletion *)entries)[i];
    const StrView label = str_view(&item->label);
    return (CppCompletionResponseItem){label, label, str_view(&item->detail), str_view(&item->documentation),
                                       (int)item->kind, item->replace_start, item->replace_end};
}

static JsonValue indexed_response(const CppIndexData *index, const CppIndexOptions *options,
                                  const ViewList *lines, CppLspMethod method, CppLspRequest req) {
    JsonValue out = {0};
    switch (method) {
        case CPP_LSP_COMPLETION: {
            CppIndexCompletions items = {0};
            if (req.line >= 0 && (size_t)req.line < lines->len) {
                items = cpp_index_complete_at(index, lines->items[req.line], req.line, req.col, options);
            }
            out = cpp_lsp_completion_response(items.items, items.len, req.line, read_completion);
            cpp_index_free_completions(&items);
            break;
        }
        case CPP_LSP_HOVER: {
            CppIndexHover hover = cpp_index_hover_at(index, lines->items, lines->len, req.line, req.col,
                                                     cpp_lsp_compile_path_filename);
            if (hover.found) {
                out = cpp_lsp_hover_response(str_view(&hover.text), hover.line, hover.col_start, hover.col_end);
            }
            str_free(&hover.text);
            break;
        }
        case CPP_LSP_DEFINITION: {
            const CppIndexLocation loc = cpp_index_definition_at(index, lines->items, lines->len, req.line, req.col);
            if (loc.found) out = cpp_lsp_definition_response(req.uri, loc.path, (CppPos){loc.line, loc.col});
            break;
        }
        case CPP_LSP_SIGNATURE: {
            CppIndexSignature sig = cpp_index_signature_at(index, lines->items, lines->len, req.line, req.col);
            if (sig.found) {
                ViewList params = {0}, docs = {0};
                borrow_strings(&params, &sig.params);
                borrow_strings(&docs, &sig.param_docs);
                out = cpp_lsp_signature_response(str_view(&sig.label), str_view(&sig.documentation),
                                                 params.items, params.len, docs.items, docs.len, sig.active_param);
                array_free(&params);
                array_free(&docs);
            }
            cpp_index_free_signature(&sig);
            break;
        }
        default:
            break;
    }
    return out;
}

void cpp_lsp_server_analyze(const CppServerOptions *options, CppIndexHeaderCache *cache,
                            const JsonValue *id, CppLspMethod method, CppLspRequest request, const StrList *document) {
    ViewList lines = {0}, dirs = {0}, defines = {0};
    borrow_document(&lines, document);
    if (options) {
        borrow_strings(&dirs, &options->include_dirs);
        borrow_strings(&defines, options->defines);
    }
    const CppIndexOptions settings = index_options(options, cache, &dirs, &defines);
    CppIndexData index = {0};
    cpp_index_build(&index, lines.items, lines.len, &settings);
    switch (method) {
        case CPP_LSP_REFERENCES:
        case CPP_LSP_HIGHLIGHTS:
        case CPP_LSP_PREPARE_RENAME:
        case CPP_LSP_RENAME: {
            CppLspRefResult refs = {0};
            if (request.line >= 0 && (size_t)request.line < lines.len) {
                refs = cpp_index_references_at(&index, lines.items[request.line], request.line, request.col,
                                               cpp_lsp_compile_path_filename);
            }
            cpp_lsp_reply_references(id, method, request, &refs);
            cpp_lsp_reference_result_free(&refs);
            break;
        }
        case CPP_LSP_COMPLETION:
        case CPP_LSP_HOVER:
        case CPP_LSP_DEFINITION:
        case CPP_LSP_SIGNATURE:
            rpc_json_reply(id, indexed_response(&index, &settings, &lines, method, request));
            break;
        default:
            break;
    }
    cpp_index_free(&index);
    array_free(&defines);
    array_free(&dirs);
    array_free(&lines);
}
