// `mep-rust-lsp`: the wire half of mep's own Rust language server, and a
// command-line linter. Speaks LSP over stdio; every answer comes from
// rust_lsp.h's pure analysis functions.
//
//   mep-rust-lsp                    the language server on stdio
//   mep-rust-lsp --lint FILE...     diagnostics as path:line:col: severity: message [code];
//                                     exit 1 on any error or warning ('-' reads stdin)
//   mep-rust-lsp --doc NAME [--dir DIR] [--file FILE [--line N]]
//                                   Markdown docs of NAME (DataFrame, DataFrame::select,
//                                     Vec::push, println) from FILE, the Cargo workspace
//                                     at DIR and std; with --line (1-based) NAME's
//                                     occurrence on that line of FILE is resolved first
//   mep-rust-lsp --outline FILE     FILE's items: depth, kind, name, line, signature, summary
//   mep-rust-lsp --cargo-command [--verb run|build|test] FILE
//                                   the cargo command line for FILE (cd PKG && cargo run
//                                     --example NAME); exit 1 without a Cargo.toml
//   mep-rust-lsp --format FILE...   the files formatted (rust_format.h, the crate's edition
//                                     and rustfmt.toml)
//
// The workspace (initialize's workspaceFolders / rootUri: its Cargo workspace members and
// path dependencies) and MEP_RUST_PATH are indexed at initialize; a file opened from another
// Cargo workspace indexes that one; a saved file is indexed again.
//
// Single-threaded and synchronous; Content-Length framing via
// rpc_framing.h, full text sync, `positionEncoding: "utf-8"`.
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#include "rust_lsp.h"
#include "json.h"
#include "rpc_framing.h"

namespace {

std::vector<std::string> SplitLines(const std::string &text) {
    std::vector<std::string> lines;
    std::string cur;
    for (char c : text) {
        if (c == '\n') {
            if (!cur.empty() && cur.back() == '\r') cur.pop_back();
            lines.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty() && cur.back() == '\r') cur.pop_back();
    lines.push_back(cur);
    return lines;
}

std::string UriToPath(const std::string &uri) {
    if (uri.rfind("file://", 0) != 0) return std::string();
    std::string out;
    const std::string rest = uri.substr(7);
    for (size_t i = 0; i < rest.size(); i++) {
        if (rest[i] == '%' && i + 2 < rest.size() && std::isxdigit(static_cast<unsigned char>(rest[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(rest[i + 2]))) {
            out += static_cast<char>(std::stoi(rest.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else {
            out += rest[i];
        }
    }
    return out;
}

std::string PathToUri(const std::string &path) {
    static const char *kHex = "0123456789ABCDEF";
    std::string out = "file://";
    for (const char ch : path) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 15];
        }
    }
    return out;
}

std::string ReadFile(const std::string &path, bool *ok) {
    std::ifstream in(path, std::ios::binary);
    *ok = static_cast<bool>(in);
    if (!in) return std::string();
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

Json Position(int line, int character) {
    Json p = Json::Object();
    p["line"] = line;
    p["character"] = character;
    return p;
}

Json RangeOf(const RustLspRange &range) {
    Json r = Json::Object();
    r["start"] = Position(range.line, range.col);
    r["end"] = Position(range.end_line, range.end_col);
    return r;
}

Json EditsJson(const std::vector<RustLspTextEdit> &edits) {
    Json arr = Json::Array();
    for (const RustLspTextEdit &e : edits) {
        Json j = Json::Object();
        j["range"] = RangeOf(e.range);
        j["newText"] = e.new_text;
        arr.push_back(j);
    }
    return arr;
}

class RustLanguageServer {
public:
    void HandleMessage(const std::string &body) {
        Json msg;
        if (!Json::Parse(body, &msg)) return;
        const std::string method = msg.get("method").as_string();
        const Json &params = msg.get("params");
        const bool is_request = msg.contains("id");

        if (method == "initialize") {
            std::vector<std::string> roots;
            const Json &folders = params.get("workspaceFolders");
            if (folders.is_array()) {
                for (const Json &f : folders.items()) {
                    const std::string p = UriToPath(f.get("uri").as_string());
                    if (!p.empty()) roots.push_back(p);
                }
            }
            if (roots.empty()) {
                std::string p = UriToPath(params.get("rootUri").as_string());
                if (p.empty()) p = params.get("rootPath").as_string();
                if (!p.empty()) roots.push_back(p);
            }
            RustLspSetWorkspace(roots);
            Reply(msg.get("id"), Capabilities());
            return;
        }
        if (method == "shutdown") {
            shutting_down_ = true;
            Reply(msg.get("id"), Json());
            return;
        }
        if (method == "exit") {
            exit_code_ = shutting_down_ ? 0 : 1;
            running_ = false;
            return;
        }
        if (method == "textDocument/didSave") {
            const std::string path = UriToPath(UriOf(params));
            if (!path.empty()) RustLspIndexFile(path);
            return;
        }
        if (method == "initialized" || method == "workspace/didChangeConfiguration" || method == "$/setTrace") {
            return;
        }
        if (method == "textDocument/didOpen") {
            const std::string uri = UriOf(params);
            const std::string path = UriToPath(uri);
            if (!path.empty()) RustLspEnsureIndexed(path);
            Set(uri, params.get("textDocument").get("text").as_string());
            Publish(uri);
            return;
        }
        if (method == "textDocument/didChange") {
            const std::string uri = UriOf(params);
            const Json &changes = params.get("contentChanges");
            if (changes.is_array() && changes.size() > 0) Set(uri, changes.items().back().get("text").as_string());
            Publish(uri);
            return;
        }
        if (method == "textDocument/didClose") {
            const std::string uri = UriOf(params);
            docs_.erase(uri);
            Json note = Json::Object();
            note["uri"] = uri;
            note["diagnostics"] = Json::Array();
            Notify("textDocument/publishDiagnostics", note);
            return;
        }
        if (!is_request) return;

        if (method == "textDocument/completion") {
            Reply(msg.get("id"), Completion(params));
        } else if (method == "textDocument/hover") {
            Reply(msg.get("id"), HoverAt(params));
        } else if (method == "textDocument/documentSymbol") {
            Reply(msg.get("id"), Symbols(params));
        } else if (method == "textDocument/foldingRange") {
            Reply(msg.get("id"), Folds(params));
        } else if (method == "textDocument/definition") {
            Reply(msg.get("id"), Definition(params));
        } else if (method == "textDocument/references") {
            Reply(msg.get("id"), References(params));
        } else if (method == "textDocument/documentHighlight") {
            Reply(msg.get("id"), Highlights(params));
        } else if (method == "textDocument/signatureHelp") {
            Reply(msg.get("id"), SignatureHelp(params));
        } else if (method == "textDocument/prepareRename") {
            Reply(msg.get("id"), PrepareRename(params));
        } else if (method == "textDocument/rename") {
            std::string error;
            Json result = Rename(params, &error);
            if (!error.empty()) {
                ReplyError(msg.get("id"), -32803, error);
            } else {
                Reply(msg.get("id"), result);
            }
        } else if (method == "textDocument/formatting" || method == "textDocument/rangeFormatting") {
            std::string error;
            const std::vector<RustLspTextEdit> edits =
                RustLspFormat(Doc(UriOf(params)).lines, 100, &error, UriToPath(UriOf(params)));
            if (!error.empty()) {
                ReplyError(msg.get("id"), -32803, error);
            } else {
                Reply(msg.get("id"), EditsJson(edits));
            }
        } else if (method == "completionItem/resolve") {
            Reply(msg.get("id"), params);
        } else {
            ReplyError(msg.get("id"), -32601, "Unsupported method: " + method);
        }
    }

    bool running() const { return running_; }
    int exit_code() const { return exit_code_; }

private:
    struct OpenDoc {
        std::vector<std::string> lines;
        std::shared_ptr<const RustLspDocument> analysis;
    };
    std::map<std::string, OpenDoc> docs_;
    bool running_ = true;
    bool shutting_down_ = false;
    int exit_code_ = 1;

    static void Send(const Json &msg) {
        const std::string framed = FrameRpcMessage(msg.dump());
        std::fwrite(framed.data(), 1, framed.size(), stdout);
        std::fflush(stdout);
    }

    static void Reply(const Json &id, Json result) {
        Json msg = Json::Object();
        msg["jsonrpc"] = "2.0";
        msg["id"] = id;
        msg["result"] = std::move(result);
        Send(msg);
    }

    static void ReplyError(const Json &id, int code, const std::string &message) {
        Json err = Json::Object();
        err["code"] = code;
        err["message"] = message;
        Json msg = Json::Object();
        msg["jsonrpc"] = "2.0";
        msg["id"] = id;
        msg["error"] = std::move(err);
        Send(msg);
    }

    static void Notify(const std::string &method, Json params) {
        Json msg = Json::Object();
        msg["jsonrpc"] = "2.0";
        msg["method"] = method;
        msg["params"] = std::move(params);
        Send(msg);
    }

    static Json Capabilities() {
        Json sync = Json::Object();
        sync["openClose"] = true;
        sync["change"] = 1;
        sync["save"] = false;

        Json completion = Json::Object();
        completion["resolveProvider"] = false;
        Json completion_triggers = Json::Array();
        completion_triggers.push_back(".");
        completion["triggerCharacters"] = completion_triggers;

        Json signature = Json::Object();
        Json signature_triggers = Json::Array();
        for (const char *t : {"(", ","}) signature_triggers.push_back(t);
        signature["triggerCharacters"] = signature_triggers;

        Json rename = Json::Object();
        rename["prepareProvider"] = true;

        Json caps = Json::Object();
        caps["positionEncoding"] = "utf-8";
        caps["textDocumentSync"] = sync;
        caps["completionProvider"] = completion;
        caps["signatureHelpProvider"] = signature;
        caps["hoverProvider"] = true;
        caps["documentSymbolProvider"] = true;
        caps["foldingRangeProvider"] = true;
        caps["definitionProvider"] = true;
        caps["referencesProvider"] = true;
        caps["documentHighlightProvider"] = true;
        caps["renameProvider"] = rename;
        caps["documentFormattingProvider"] = true;
        caps["documentRangeFormattingProvider"] = true;

        Json info = Json::Object();
        info["name"] = "mep-rust-lsp";
        info["version"] = "1";

        Json result = Json::Object();
        result["capabilities"] = caps;
        result["serverInfo"] = info;
        return result;
    }

    void Set(const std::string &uri, const std::string &text) {
        OpenDoc &d = docs_[uri];
        d.lines = SplitLines(text);
        d.analysis = RustLspAnalyze(d.lines, UriToPath(uri));
    }

    const OpenDoc &Doc(const std::string &uri) {
        const auto it = docs_.find(uri);
        if (it != docs_.end()) return it->second;
        Set(uri, std::string());
        return docs_[uri];
    }
    const RustLspDocument &Analysis(const Json &params) { return *Doc(UriOf(params)).analysis; }

    static std::string UriOf(const Json &params) { return params.get("textDocument").get("uri").as_string(); }
    static int LineOf(const Json &params) { return params.get("position").get("line").as_int(); }
    static int ColOf(const Json &params) { return params.get("position").get("character").as_int(); }

    void Publish(const std::string &uri) {
        Json arr = Json::Array();
        for (const RustLspDiagnostic &d : RustLspDiagnostics(*Doc(uri).analysis)) {
            Json j = Json::Object();
            j["range"] = RangeOf(d.range);
            j["severity"] = static_cast<int>(d.severity);
            j["code"] = d.code;
            j["source"] = "rust";
            j["message"] = d.message;
            if (d.unnecessary || d.deprecated) {
                Json tags = Json::Array();
                if (d.unnecessary) tags.push_back(1);
                if (d.deprecated) tags.push_back(2);
                j["tags"] = tags;
            }
            arr.push_back(j);
        }
        Json note = Json::Object();
        note["uri"] = uri;
        note["diagnostics"] = arr;
        Notify("textDocument/publishDiagnostics", note);
    }

    Json Completion(const Json &params) {
        const int line = LineOf(params);
        const std::vector<RustLspCompletionItem> items = RustLspCompletions(Analysis(params), line, ColOf(params));
        Json arr = Json::Array();
        for (size_t i = 0; i < items.size(); i++) {
            const RustLspCompletionItem &it = items[i];
            Json j = Json::Object();
            j["label"] = it.label;
            j["kind"] = static_cast<int>(it.kind);
            j["insertText"] = it.insert_text;
            j["insertTextFormat"] = 1;
            if (!it.detail.empty()) j["detail"] = it.detail;
            if (!it.documentation.empty()) {
                Json doc = Json::Object();
                doc["kind"] = "markdown";
                doc["value"] = it.documentation;
                j["documentation"] = doc;
            }
            std::string sort_text = std::to_string(i);
            if (sort_text.size() < 4) sort_text.insert(0, 4 - sort_text.size(), '0');
            j["sortText"] = sort_text;
            Json range = Json::Object();
            range["start"] = Position(line, it.replace_start);
            range["end"] = Position(line, it.replace_end);
            Json edit = Json::Object();
            edit["range"] = range;
            edit["newText"] = it.insert_text;
            j["textEdit"] = edit;
            arr.push_back(j);
        }
        Json list = Json::Object();
        list["isIncomplete"] = false;
        list["items"] = arr;
        return list;
    }

    Json HoverAt(const Json &params) {
        const RustLspHoverInfo info = RustLspHover(Analysis(params), LineOf(params), ColOf(params));
        if (!info.found) return Json();
        Json contents = Json::Object();
        contents["kind"] = "markdown";
        contents["value"] = info.text;
        Json out = Json::Object();
        out["contents"] = contents;
        out["range"] = RangeOf(info.range);
        return out;
    }

    Json Symbols(const Json &params) {
        const std::vector<RustLspSymbol> syms = RustLspSymbols(Analysis(params));
        std::vector<Json> nodes(syms.size());
        for (size_t i = syms.size(); i-- > 0;) {
            const RustLspSymbol &s = syms[i];
            Json j = Json::Object();
            j["name"] = s.name;
            if (!s.detail.empty()) j["detail"] = s.detail;
            j["kind"] = static_cast<int>(s.kind);
            j["range"] = RangeOf(s.range);
            j["selectionRange"] = RangeOf(s.sel_range);
            if (!nodes[i].is_null()) j["children"] = nodes[i];
            if (s.parent >= 0 && static_cast<size_t>(s.parent) < nodes.size()) {
                nodes[static_cast<size_t>(s.parent)].push_back(j);
            } else {
                nodes[i] = j;
            }
        }
        Json arr = Json::Array();
        for (size_t i = 0; i < syms.size(); i++) {
            if (syms[i].parent < 0 && nodes[i].is_object()) arr.push_back(nodes[i]);
        }
        return arr;
    }

    Json Folds(const Json &params) {
        Json arr = Json::Array();
        for (const RustLspFold &f : RustLspFolds(Analysis(params))) {
            Json j = Json::Object();
            j["startLine"] = f.start_line;
            j["endLine"] = f.end_line;
            if (!f.kind.empty()) j["kind"] = f.kind;
            arr.push_back(j);
        }
        return arr;
    }

    Json Definition(const Json &params) {
        const std::string uri = UriOf(params);
        Json arr = Json::Array();
        for (const RustLspLocation &loc : RustLspDefinition(Analysis(params), LineOf(params), ColOf(params))) {
            Json j = Json::Object();
            j["uri"] = loc.path.empty() ? uri : PathToUri(loc.path);
            j["range"] = RangeOf(loc.range);
            arr.push_back(j);
        }
        if (arr.size() == 0) return Json();
        return arr;
    }

    Json References(const Json &params) {
        const std::string uri = UriOf(params);
        const bool include_declaration =
            !params.contains("context") || params.get("context").get("includeDeclaration").as_bool();
        Json arr = Json::Array();
        for (const RustLspReference &ref : RustLspReferences(Analysis(params), LineOf(params), ColOf(params))) {
            if (ref.is_definition && !include_declaration) continue;
            Json j = Json::Object();
            j["uri"] = uri;
            j["range"] = RangeOf(ref.range);
            arr.push_back(j);
        }
        return arr;
    }

    Json Highlights(const Json &params) {
        Json arr = Json::Array();
        for (const RustLspReference &ref : RustLspReferences(Analysis(params), LineOf(params), ColOf(params))) {
            Json j = Json::Object();
            j["range"] = RangeOf(ref.range);
            j["kind"] = ref.is_definition ? 3 : 2;
            arr.push_back(j);
        }
        return arr;
    }

    Json PrepareRename(const Json &params) {
        const RustLspRenameTarget t = RustLspPrepareRename(Analysis(params), LineOf(params), ColOf(params));
        if (!t.found) return Json();
        Json out = Json::Object();
        out["range"] = RangeOf(t.range);
        out["placeholder"] = t.placeholder;
        return out;
    }

    Json Rename(const Json &params, std::string *error) {
        const std::string uri = UriOf(params);
        const std::vector<RustLspTextEdit> edits =
            RustLspRename(Analysis(params), LineOf(params), ColOf(params), params.get("newName").as_string(), error);
        if (!error->empty()) return Json();
        Json changes = Json::Object();
        changes[uri] = EditsJson(edits);
        Json out = Json::Object();
        out["changes"] = changes;
        return out;
    }

    Json SignatureHelp(const Json &params) {
        const RustLspSignatureHelp sh = RustLspSignatureAt(Analysis(params), LineOf(params), ColOf(params));
        if (!sh.found) return Json();
        Json parameters = Json::Array();
        for (const std::string &param : sh.params) {
            Json p = Json::Object();
            p["label"] = param;
            parameters.push_back(p);
        }
        Json signature = Json::Object();
        signature["label"] = sh.label;
        if (!sh.documentation.empty()) {
            Json doc = Json::Object();
            doc["kind"] = "markdown";
            doc["value"] = sh.documentation;
            signature["documentation"] = doc;
        }
        signature["parameters"] = parameters;
        Json signatures = Json::Array();
        signatures.push_back(signature);
        Json out = Json::Object();
        out["signatures"] = signatures;
        out["activeSignature"] = 0;
        out["activeParameter"] = sh.active_param;
        return out;
    }
};

std::string ReadAll(const std::string &path, bool *ok) {
    if (path == "-") {
        *ok = true;
        return std::string(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>());
    }
    return ReadFile(path, ok);
}

int Doc(const std::vector<std::string> &args) {
    std::string name, dir, file;
    int line = -1;
    for (size_t i = 0; i < args.size(); i++) {
        if (args[i] == "--dir" && i + 1 < args.size()) {
            dir = args[++i];
        } else if (args[i] == "--file" && i + 1 < args.size()) {
            file = args[++i];
        } else if (args[i] == "--line" && i + 1 < args.size()) {
            line = std::atoi(args[++i].c_str()) - 1;
        } else if (name.empty()) {
            name = args[i];
        }
    }
    if (name.empty()) {
        std::fprintf(stderr, "usage: mep-rust-lsp --doc NAME [--dir DIR] [--file FILE [--line N]]\n");
        return 2;
    }
    if (!dir.empty()) RustLspSetWorkspace({dir});
    std::string out;
    if (!file.empty()) {
        bool ok = false;
        const std::string text = ReadFile(file, &ok);
        if (ok) {
            if (dir.empty()) RustLspEnsureIndexed(file);
            const auto doc = RustLspAnalyze(SplitLines(text), file);
            out = RustLspDocFor(name, doc.get(), line);
        }
    }
    if (out.empty()) out = RustLspDocFor(name, nullptr);
    if (out.empty()) {
        std::fprintf(stderr, "mep-rust-lsp: no documentation for %s\n", name.c_str());
        return 1;
    }
    std::printf("%s\n", out.c_str());
    return 0;
}

int Outline(const std::vector<std::string> &args) {
    if (args.empty()) {
        std::fprintf(stderr, "usage: mep-rust-lsp --outline FILE\n");
        return 2;
    }
    bool ok = false;
    const std::string text = ReadAll(args[0], &ok);
    if (!ok) {
        std::fprintf(stderr, "mep-rust-lsp: cannot read %s\n", args[0].c_str());
        return 2;
    }
    const auto doc = RustLspAnalyze(SplitLines(text), args[0] == "-" ? std::string() : args[0]);
    for (const RustLspOutlineRow &r : RustLspOutline(*doc)) {
        std::printf("%d\t%s\t%s\t%d\t%s\t%s\n", r.depth, r.kind.c_str(), r.name.c_str(), r.line + 1,
                    r.signature.c_str(), r.summary.c_str());
    }
    return 0;
}

int CargoCommand(const std::vector<std::string> &args) {
    std::string verb = "run", file;
    for (size_t i = 0; i < args.size(); i++) {
        if (args[i] == "--verb" && i + 1 < args.size()) {
            verb = args[++i];
        } else if (file.empty()) {
            file = args[i];
        }
    }
    if (file.empty()) {
        std::fprintf(stderr, "usage: mep-rust-lsp --cargo-command [--verb run|build|test] FILE\n");
        return 2;
    }
    const std::string cmd = RustLspCargoCommand(file, verb);
    if (cmd.empty()) {
        std::fprintf(stderr, "mep-rust-lsp: no Cargo.toml above %s\n", file.c_str());
        return 1;
    }
    std::printf("%s\n", cmd.c_str());
    return 0;
}

int FormatFiles(const std::vector<std::string> &args) {
    int status = 0;
    std::vector<std::string> files = args;
    if (files.empty()) files.emplace_back("-");
    for (const std::string &f : files) {
        bool ok = false;
        const std::string text = ReadAll(f, &ok);
        if (!ok) {
            std::fprintf(stderr, "mep-rust-lsp: cannot read %s\n", f.c_str());
            status = 2;
            continue;
        }
        std::vector<std::string> lines = SplitLines(text);
        std::string error;
        const std::vector<RustLspTextEdit> edits = RustLspFormat(lines, 100, &error, f == "-" ? std::string() : f);
        if (!error.empty()) {
            std::fprintf(stderr, "%s: %s\n", f.c_str(), error.c_str());
            status = 1;
            continue;
        }
        if (edits.empty()) {
            std::fwrite(text.data(), 1, text.size(), stdout);
            continue;
        }
        // Apply the one edit.
        const RustLspTextEdit &e = edits[0];
        std::string before, after;
        for (int i = 0; i < e.range.line; i++) before += lines[static_cast<size_t>(i)] + "\n";
        before += lines[static_cast<size_t>(e.range.line)].substr(0, static_cast<size_t>(e.range.col));
        after = lines[static_cast<size_t>(e.range.end_line)].substr(static_cast<size_t>(e.range.end_col));
        for (size_t i = static_cast<size_t>(e.range.end_line) + 1; i < lines.size(); i++) after += "\n" + lines[i];
        const std::string result = before + e.new_text + after;
        std::fwrite(result.data(), 1, result.size(), stdout);
    }
    return status;
}

int Lint(const std::vector<std::string> &paths) {
    bool failed = false;
    bool unreadable = false;
    for (const std::string &path : paths) {
        std::string text;
        if (path == "-") {
            text.assign(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>());
        } else {
            bool ok = false;
            text = ReadFile(path, &ok);
            if (!ok) {
                std::fprintf(stderr, "mep-rust-lsp: cannot read %s\n", path.c_str());
                unreadable = true;
                continue;
            }
        }
        const auto doc = RustLspAnalyze(SplitLines(text), path == "-" ? std::string() : path);
        for (const RustLspDiagnostic &d : RustLspDiagnostics(*doc)) {
            std::printf("%s\n", RustLspFormatDiagnostic(path, d).c_str());
            if (RustLspDiagnosticFails(d)) failed = true;
        }
    }
    if (unreadable) return 2;
    return failed ? 1 : 0;
}

}  // namespace

int main(int argc, char **argv) {
#if defined(_WIN32)
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    if (argc > 1) {
        const std::string first = argv[1];
        std::vector<std::string> rest;
        for (int i = 2; i < argc; i++) rest.emplace_back(argv[i]);
        if (first == "--lint") {
            if (rest.empty()) rest.emplace_back("-");
            return Lint(rest);
        }
        if (first == "--doc") return Doc(rest);
        if (first == "--outline") return Outline(rest);
        if (first == "--cargo-command") return CargoCommand(rest);
        if (first == "--format") return FormatFiles(rest);
        if (first == "--help" || first == "-h") {
            std::printf("usage: mep-rust-lsp                  run the language server on stdio\n"
                        "       mep-rust-lsp --lint FILE...   print diagnostics (FILE '-' reads stdin)\n"
                        "       mep-rust-lsp --doc NAME [--dir DIR] [--file FILE [--line N]]\n"
                        "                                     Markdown docs of NAME\n"
                        "       mep-rust-lsp --outline FILE   FILE's items, one per line\n"
                        "       mep-rust-lsp --cargo-command [--verb run|build|test] FILE\n"
                        "                                     the cargo command line for FILE\n"
                        "       mep-rust-lsp --format FILE... the files formatted\n");
            return 0;
        }
        if (first != "--stdio") {
            std::fprintf(stderr, "mep-rust-lsp: unknown argument %s (try --help)\n", first.c_str());
            return 2;
        }
    }
    RustLanguageServer server;
    std::string buffer;
    char chunk[4096];
    while (server.running()) {
#if defined(_WIN32)
        const int got = _read(_fileno(stdin), chunk, static_cast<unsigned int>(sizeof(chunk)));
#else
        const ssize_t got = read(STDIN_FILENO, chunk, sizeof(chunk));
        if (got < 0 && errno == EINTR) continue;
#endif
        if (got <= 0) break;
        buffer.append(chunk, static_cast<size_t>(got));
        if (!PumpRpcFrames(buffer, [&server](const std::string &body) { server.HandleMessage(body); })) break;
    }
    return server.exit_code();
}
