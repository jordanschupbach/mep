#include "csharp_lsp_server.h"
#include "csharp_lsp_server_responses.h"
#include "csharp_lsp_features.h"
#include "lsp_documents.h"
#include "lsp_uri.h"

#include "base/fs.h"
#include "rpc_stdio.h"
#include "rpc_json.h"

#include <stdio.h>
#include <limits.h>
#include <string.h>

Str cs_lsp_path_uri(StrView path) {
    Str uri = str_from(SV_LIT("file://"));
    str_append(&uri, path);
    return uri;
}

static void read_stdin(Str* input) {
    char chunk[4096];
    size_t length;
    while ((length = fread(chunk, 1, sizeof(chunk), stdin)) != 0) str_append_n(input, chunk, length);
}

static int lint_paths(int count, char** paths) {
    bool failed = false;
    bool unreadable = false;
    for (int i = 0; i < count || i == 0; ++i) {
        const char* path = count ? paths[i] : "-";
        Str input = STR_INIT;
        bool ok = true;
        if (strcmp(path, "-") == 0) read_stdin(&input);
        else ok = fs_read_file(path, &input);
        if (ok) {
            Str output = STR_INIT;
            failed |= cs_lsp_lint_source(path, str_view(&input), &output);
            fwrite(str_cstr(&output), 1, output.len, stdout);
            str_free(&output);
        } else {
            fprintf(stderr, "mep-csharp-lsp: cannot read %s\n", path);
            unreadable = true;
        }
        str_free(&input);
    }
    if (unreadable) return 2;
    return failed ? 1 : 0;
}

int main(int argc, char** argv) {
    rpc_stdio_set_binary();
    if (argc > 1) {
        const char* first = argv[1];
        if (strcmp(first, "--lint") == 0) return lint_paths(argc - 2, argv + 2);
        if (strcmp(first, "--help") == 0 || strcmp(first, "-h") == 0) {
            fputs("usage: mep-csharp-lsp                 run the language server on stdio\n"
                  "       mep-csharp-lsp --lint FILE...  print diagnostics (FILE '-' reads stdin)\n", stdout);
            return 0;
        }
        if (strcmp(first, "--stdio") != 0) {
            fprintf(stderr, "mep-csharp-lsp: unknown argument %s (try --help)\n", first);
            return 2;
        }
    }
    return cs_lsp_run_stdio();
}

CsLspServerMethod cs_lsp_server_route(CsLspServerState* state, StrView method, bool request) {
    if (sv_eq_cstr(method, "shutdown")) {
        state->shutting_down = true;
        return CS_LSP_SERVER_SHUTDOWN;
    }
    if (sv_eq_cstr(method, "exit")) {
        state->exit_code = state->shutting_down ? 0 : 1;
        state->running = false;
        return CS_LSP_SERVER_IGNORE;
    }
    static const struct {
        const char* name;
        CsLspServerMethod action;
        bool requires_request;
    } routes[] = {
        {"initialize", CS_LSP_SERVER_INITIALIZE, false},
        {"initialized", CS_LSP_SERVER_IGNORE, false},
        {"workspace/didChangeConfiguration", CS_LSP_SERVER_IGNORE, false},
        {"$/setTrace", CS_LSP_SERVER_IGNORE, false},
        {"textDocument/didSave", CS_LSP_SERVER_SAVE, false},
        {"textDocument/didOpen", CS_LSP_SERVER_OPEN, false},
        {"textDocument/didChange", CS_LSP_SERVER_CHANGE, false},
        {"textDocument/didClose", CS_LSP_SERVER_CLOSE, false},
        {"textDocument/completion", CS_LSP_SERVER_COMPLETION, true},
        {"textDocument/hover", CS_LSP_SERVER_HOVER, true},
        {"textDocument/documentSymbol", CS_LSP_SERVER_SYMBOLS, true},
        {"textDocument/foldingRange", CS_LSP_SERVER_FOLDS, true},
        {"textDocument/definition", CS_LSP_SERVER_DEFINITION, true},
        {"textDocument/references", CS_LSP_SERVER_REFERENCES, true},
        {"textDocument/documentHighlight", CS_LSP_SERVER_HIGHLIGHTS, true},
        {"textDocument/signatureHelp", CS_LSP_SERVER_SIGNATURE, true},
        {"textDocument/prepareRename", CS_LSP_SERVER_PREPARE_RENAME, true},
        {"textDocument/rename", CS_LSP_SERVER_RENAME, true},
        {"textDocument/formatting", CS_LSP_SERVER_FORMAT, true},
        {"completionItem/resolve", CS_LSP_SERVER_RESOLVE, true},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        if (sv_eq_cstr(method, routes[i].name)) {
            return routes[i].requires_request && !request ? CS_LSP_SERVER_IGNORE : routes[i].action;
        }
    }
    return request ? CS_LSP_SERVER_UNSUPPORTED : CS_LSP_SERVER_IGNORE;
}

static bool skip_workspace_entry(StrView name) {
    return !name.len || name.ptr[0] == '.' || sv_eq_cstr(name, "node_modules") ||
           sv_eq_cstr(name, "bin") || sv_eq_cstr(name, "obj") || sv_eq_cstr(name, "packages");
}

void cs_lsp_index_workspace(StrView root, void (*add_file)(void*, StrView, StrView), void* context) {
    size_t budget = 20000;
    StrList pending = STRLIST_INIT;
    strlist_push(&pending, root);
    Str path = STR_INIT;
    Str source = STR_INIT;
    while (pending.len && budget) {
        Str directory = pending.items[--pending.len];
        StrList entries = STRLIST_INIT;
        fs_list_dir_native_order(str_cstr(&directory), &entries, SIZE_MAX);
        for (size_t i = 0; i < entries.len; ++i) {
            StrView name = str_view(&entries.items[i]);
            if (skip_workspace_entry(name)) continue;
            str_truncate(&path, 0);
            str_append(&path, str_view(&directory));
            str_append_cstr(&path, "/");
            str_append(&path, name);
            if (fs_is_dir(str_cstr(&path))) {
                strlist_push(&pending, str_view(&path));
                continue;
            }
            uint64_t bytes;
            if (!budget || !sv_ends_with(name, SV_LIT(".cs")) ||
                !fs_file_size(str_cstr(&path), &bytes) || bytes > 4 * 1024 * 1024) continue;
            --budget;
            str_truncate(&source, 0);
            fs_read_file(str_cstr(&path), &source);
            add_file(context, str_view(&path), str_view(&source));
        }
        strlist_free(&entries);
        str_free(&directory);
    }
    str_free(&source);
    str_free(&path);
    strlist_free(&pending);
}

void cs_lsp_reply_capabilities(const JsonValue* id) {
    JsonValue result = {0};
    JsonValue* caps = json_object_set(&result, SV_LIT("capabilities"));
    json_set_string(json_object_set(caps, SV_LIT("positionEncoding")), SV_LIT("utf-8"));
    JsonValue* sync = json_object_set(caps, SV_LIT("textDocumentSync"));
    json_set_bool(json_object_set(sync, SV_LIT("openClose")), true);
    json_set_number(json_object_set(sync, SV_LIT("change")), 1);
    JsonValue* completion = json_object_set(caps, SV_LIT("completionProvider"));
    json_set_bool(json_object_set(completion, SV_LIT("resolveProvider")), false);
    JsonValue* triggers = json_object_set(completion, SV_LIT("triggerCharacters"));
    json_set_string(json_array_push(triggers), SV_LIT("."));
    JsonValue* signature = json_object_set(caps, SV_LIT("signatureHelpProvider"));
    triggers = json_object_set(signature, SV_LIT("triggerCharacters"));
    json_set_string(json_array_push(triggers), SV_LIT("("));
    json_set_string(json_array_push(triggers), SV_LIT(","));
    static const char* const providers[] = {
        "hoverProvider", "documentSymbolProvider", "foldingRangeProvider", "definitionProvider",
        "referencesProvider", "documentHighlightProvider"
    };
    for (size_t i = 0; i < sizeof(providers) / sizeof(providers[0]); ++i) {
        json_set_bool(json_object_set(caps, sv_from_cstr(providers[i])), true);
    }
    JsonValue* rename = json_object_set(caps, SV_LIT("renameProvider"));
    json_set_bool(json_object_set(rename, SV_LIT("prepareProvider")), true);
    json_set_bool(json_object_set(caps, SV_LIT("documentFormattingProvider")), true);
    JsonValue* info = json_object_set(&result, SV_LIT("serverInfo"));
    json_set_string(json_object_set(info, SV_LIT("name")), SV_LIT("mep-csharp-lsp"));
    json_set_string(json_object_set(info, SV_LIT("version")), SV_LIT("1"));
    rpc_json_reply(id, result);
}

static const JsonValue* member(const JsonValue* object, StrView key) {
    return object ? json_object_get(object, key) : NULL;
}

static StrView string(const JsonValue* value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : SV_LIT("");
}

static int integer(const JsonValue* value) {
    if (!value || value->type != JSON_NUMBER) return 0;
    double number = value->number;
    return number >= INT_MIN && number <= INT_MAX ? (int)number : 0;
}

CsLspServerParams cs_lsp_server_params(const JsonValue* params) {
    const JsonValue* document = member(params, SV_LIT("textDocument"));
    const JsonValue* position = member(params, SV_LIT("position"));
    const JsonValue* changes = member(params, SV_LIT("contentChanges"));
    const JsonValue* context = member(params, SV_LIT("context"));
    const JsonValue* include = member(context, SV_LIT("includeDeclaration"));
    CsLspServerParams result = {
        .root = string(member(params, SV_LIT("rootUri"))),
        .uri = string(member(document, SV_LIT("uri"))),
        .document_text = string(member(document, SV_LIT("text"))),
        .new_name = string(member(params, SV_LIT("newName"))),
        .line = integer(member(position, SV_LIT("line"))),
        .column = integer(member(position, SV_LIT("character"))),
        .include_declaration = !context || (include && include->type == JSON_BOOL && include->boolean),
    };
    if (!result.root.len) result.root = string(member(params, SV_LIT("rootPath")));
    if (changes && changes->type == JSON_ARRAY && changes->len) {
        result.has_change = true;
        result.change_text = string(member(&changes->items[changes->len - 1], SV_LIT("text")));
    }
    return result;
}

void cs_lsp_reply_passthrough(const JsonValue* id, const JsonValue* params) {
    JsonValue result = {0};
    if (params) json_copy(&result, params);
    rpc_json_reply(id, result);
}

typedef struct {
    LspDocuments docs;
    CsLspServerState state;
    void* project;
} CSharpServer;

static void index_workspace_file(void* project, StrView path, StrView text) {
    StrList lines = lsp_document_lines(text);
    cs_lsp_index_document(project, path, &lines);
    strlist_free(&lines);
}

static void index_document(CSharpServer* server, StrView uri) {
    Str path = lsp_uri_to_path(uri);
    cs_lsp_index_document(cs_lsp_project_storage(server->project), str_view(&path), lsp_documents_get(&server->docs, uri));
    str_free(&path);
}

static void dispatch(void* data, StrView method, const JsonValue* id, const JsonValue* input) {
    CSharpServer* server = data;
    CsLspServerParams params = cs_lsp_server_params(input);
    CsLspServerMethod route = cs_lsp_server_route(&server->state, method, id != NULL);
    switch (route) {
        case CS_LSP_SERVER_INITIALIZE:
            cs_lsp_reply_capabilities(id);
            if (params.root.len) {
                Str root = lsp_uri_to_path(params.root);
                cs_lsp_index_workspace(str_view(&root), index_workspace_file, cs_lsp_project_storage(server->project));
                str_free(&root);
            }
            return;
        case CS_LSP_SERVER_SHUTDOWN:
            rpc_json_reply(id, (JsonValue){0});
            return;
        case CS_LSP_SERVER_IGNORE:
            return;
        case CS_LSP_SERVER_SAVE:
            index_document(server, params.uri);
            return;
        case CS_LSP_SERVER_OPEN:
            lsp_documents_set(&server->docs, params.uri, params.document_text);
            index_document(server, params.uri);
            cs_lsp_publish_document_diagnostics(params.uri, lsp_documents_get(&server->docs, params.uri));
            return;
        case CS_LSP_SERVER_CHANGE:
            if (params.has_change) {
                lsp_documents_set(&server->docs, params.uri, params.change_text);
                index_document(server, params.uri);
            }
            cs_lsp_publish_document_diagnostics(params.uri, lsp_documents_get(&server->docs, params.uri));
            return;
        case CS_LSP_SERVER_CLOSE: {
            lsp_documents_remove(&server->docs, params.uri);
            JsonValue empty = {0};
            json_set_array(&empty);
            cs_lsp_publish_diagnostics(params.uri, empty);
            return;
        }
        case CS_LSP_SERVER_COMPLETION:
            rpc_json_reply(id, cs_lsp_completion_result(server->project, lsp_documents_get(&server->docs, params.uri),
                                                        params.line, params.column));
            return;
        case CS_LSP_SERVER_SIGNATURE:
            rpc_json_reply(id, cs_lsp_signatures_result(server->project, lsp_documents_get(&server->docs, params.uri),
                                                        params.line, params.column));
            return;
        case CS_LSP_SERVER_HOVER:
            rpc_json_reply(id, cs_lsp_hover_result(server->project, lsp_documents_get(&server->docs, params.uri),
                                                   params.line, params.column));
            return;
        case CS_LSP_SERVER_DEFINITION:
            rpc_json_reply(id, cs_lsp_definition_result(server->project, lsp_documents_get(&server->docs, params.uri),
                                                         &params));
            return;
        case CS_LSP_SERVER_SYMBOLS:
            rpc_json_reply(id, cs_lsp_document_symbols(lsp_documents_get(&server->docs, params.uri)));
            return;
        case CS_LSP_SERVER_FOLDS:
            rpc_json_reply(id, cs_lsp_folding_ranges(lsp_documents_get(&server->docs, params.uri)));
            return;
        case CS_LSP_SERVER_REFERENCES:
        case CS_LSP_SERVER_HIGHLIGHTS:
        case CS_LSP_SERVER_PREPARE_RENAME:
        case CS_LSP_SERVER_RENAME:
            cs_lsp_reply_occurrences(id, route, &params, lsp_documents_get(&server->docs, params.uri));
            return;
        case CS_LSP_SERVER_FORMAT:
            rpc_json_reply(id, cs_lsp_formatting(lsp_documents_get(&server->docs, params.uri)));
            return;
        case CS_LSP_SERVER_RESOLVE:
            cs_lsp_reply_passthrough(id, input);
            return;
        case CS_LSP_SERVER_UNSUPPORTED: {
            Str error = str_from(SV_LIT("Unsupported method: "));
            str_append(&error, method);
            rpc_json_reply_error(id, -32601, str_view(&error));
            str_free(&error);
            return;
        }
    }
}

static void receive(void* context, StrView message) {
    rpc_json_receive(message, context, dispatch);
}

static bool server_running(void* context) {
    return ((CSharpServer*)context)->state.running;
}

int cs_lsp_run_stdio(void) {
    CSharpServer server = {.state = {true, false, 1}, .project = cs_lsp_project_create()};
    lsp_documents_init(&server.docs);
    rpc_stdio_run(&server, server_running, receive);
    lsp_documents_free(&server.docs);
    cs_lsp_project_free(server.project);
    return server.state.exit_code;
}
