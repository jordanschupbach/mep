// Projects the Bash analysis API into LSP results for the native server.
#include "bash_lsp_server.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "bash_lsp.h"
#include "base/cxx_shim.h"

namespace {

// --- JSON shorthands --------------------------------------------------

/** @brief Builds an LSP Position object. */
Json Position(int line, int character) {
    Json p = Json::Object();
    p["line"] = line;
    p["character"] = character;
    return p;
}

/** @brief Builds an LSP Range object from an analysis range. */
Json RangeOf(const BashRange &range) {
    Json r = Json::Object();
    r["start"] = Position(range.line, range.col);
    r["end"] = Position(range.end_line, range.end_col);
    return r;
}

/** @brief Builds an LSP Range object spanning whole lines. */
Json RangeLines(int start_line, int end_line, int end_col) {
    Json r = Json::Object();
    r["start"] = Position(start_line, 0);
    r["end"] = Position(end_line, end_col);
    return r;
}

class BashAnalysis {
public:
    explicit BashAnalysis(const StrList *lines)
        : lines_(lines ? mepc::to_std(*lines) : std::vector<std::string>{std::string()}) {}

    /** @brief The directories of $PATH, for completing command names. */
    static const std::vector<std::string> &PathDirs() {
        static const std::vector<std::string> dirs = [] {
            std::vector<std::string> out;
            const char *path = std::getenv("PATH");
            std::string cur;
            for (const char *p = path ? path : ""; ; p++) {
                if (*p == ':' || *p == 0) {
                    if (!cur.empty()) out.push_back(cur);
                    cur.clear();
                    if (*p == 0) break;
                } else {
                    cur += *p;
                }
            }
            return out;
        }();
        return dirs;
    }

    /** @brief The document URI a request names. */
    static std::string UriOf(const Json &params) { return params.get("textDocument").get("uri").as_string(); }
    /** @brief The 0-based line a request's position names. */
    static int LineOf(const Json &params) { return params.get("position").get("line").as_int(); }
    /** @brief The 0-based byte column a request's position names. */
    static int ColOf(const Json &params) { return params.get("position").get("character").as_int(); }

    /** @brief Answers `textDocument/completion`. */
    Json Completion(const Json &params) const {
        const int line = LineOf(params);
        const std::vector<BashLspCompletionItem> items =
            BashLspCompletions(lines_, line, ColOf(params), PathDirs());
        Json arr = Json::Array();
        for (size_t i = 0; i < items.size(); i++) {
            const BashLspCompletionItem &it = items[i];
            Json j = Json::Object();
            j["label"] = it.label;
            j["kind"] = static_cast<int>(it.kind);
            j["insertText"] = it.insert_text;
            j["insertTextFormat"] = 1;  // PlainText: never a snippet
            if (!it.detail.empty()) j["detail"] = it.detail;
            if (!it.documentation.empty()) j["documentation"] = it.documentation;
            // The order this server produced is the useful one (the file's
            // own names first, then bash's); a zero-padded sortText
            // preserves it against a client that would sort alphabetically.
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

    /** @brief Answers `textDocument/hover`. */
    Json HoverAt(const Json &params) const {
        const BashLspHoverInfo info = BashLspHover(lines_, LineOf(params), ColOf(params));
        if (!info.found) return Json();
        Json contents = Json::Object();
        contents["kind"] = "plaintext";
        contents["value"] = info.text;
        Json out = Json::Object();
        out["contents"] = contents;
        out["range"] = RangeOf(info.range);
        return out;
    }

    /** @brief Answers `textDocument/documentSymbol` with a nested DocumentSymbol tree. */
    Json Symbols() const {
        const std::vector<std::string> &lines = lines_;
        const std::vector<BashLspSymbol> syms = BashLspSymbols(lines);
        // Built leaf-last so a parent's `children` array is complete by
        // the time the parent itself is serialized.
        std::vector<Json> nodes(syms.size());
        for (size_t i = syms.size(); i-- > 0;) {
            const BashLspSymbol &s = syms[i];
            Json j = Json::Object();
            j["name"] = s.name;
            if (!s.detail.empty()) j["detail"] = s.detail;
            j["kind"] = static_cast<int>(s.kind);
            const size_t end_line = static_cast<size_t>(s.range.end_line) < lines.size()
                                        ? static_cast<size_t>(s.range.end_line)
                                        : lines.size() - 1;
            j["range"] = RangeLines(s.range.line, static_cast<int>(end_line),
                                    static_cast<int>(lines[end_line].size()));
            j["selectionRange"] = RangeOf(s.sel_range);
            if (!nodes[i].is_null()) j["children"] = nodes[i];
            if (s.parent >= 0 && static_cast<size_t>(s.parent) < nodes.size()) {
                nodes[static_cast<size_t>(s.parent)].push_back(j);
            } else {
                nodes[i] = j;  // a root: hold it here until the final pass
            }
        }
        Json arr = Json::Array();
        for (size_t i = 0; i < syms.size(); i++) {
            if (syms[i].parent < 0 && nodes[i].is_object()) arr.push_back(nodes[i]);
        }
        return arr;
    }

    /** @brief Answers `textDocument/foldingRange`. */
    Json Folds() const {
        Json arr = Json::Array();
        for (const BashLspFold &f : BashLspFolds(lines_)) {
            Json j = Json::Object();
            j["startLine"] = f.start_line;
            j["endLine"] = f.end_line;
            if (!f.kind.empty()) j["kind"] = f.kind;
            arr.push_back(j);
        }
        return arr;
    }

    /** @brief Answers `textDocument/definition`. */
    Json Definition(const Json &params) const {
        const std::string uri = UriOf(params);
        const BashLspLocation loc = BashLspDefinition(lines_, LineOf(params), ColOf(params));
        if (!loc.found) return Json();
        Json j = Json::Object();
        j["uri"] = uri;
        j["range"] = RangeOf(loc.range);
        return j;
    }

    /** @brief Answers `textDocument/references`. */
    Json References(const Json &params) const {
        const std::string uri = UriOf(params);
        // LSP defaults to including the declaration; only an explicit
        // `includeDeclaration: false` drops it.
        const bool include_declaration =
            !params.contains("context") || params.get("context").get("includeDeclaration").as_bool();
        Json arr = Json::Array();
        for (const BashLspReference &ref : BashLspReferences(lines_, LineOf(params), ColOf(params))) {
            if (ref.is_definition && !include_declaration) continue;
            Json j = Json::Object();
            j["uri"] = uri;
            j["range"] = RangeOf(ref.range);
            arr.push_back(j);
        }
        return arr;
    }

    /** @brief Answers `textDocument/documentHighlight`, reusing the same occurrence list as references. */
    Json Highlights(const Json &params) const {
        Json arr = Json::Array();
        for (const BashLspReference &ref : BashLspReferences(lines_, LineOf(params), ColOf(params))) {
            Json j = Json::Object();
            j["range"] = RangeOf(ref.range);
            j["kind"] = ref.is_write ? 3 : 2;  // DocumentHighlightKind.Write / .Read
            arr.push_back(j);
        }
        return arr;
    }

    /** @brief Answers `textDocument/prepareRename`. */
    Json PrepareRename(const Json &params) const {
        const BashLspRenameTarget t = BashLspPrepareRename(lines_, LineOf(params), ColOf(params));
        if (!t.found) return Json();
        Json out = Json::Object();
        out["range"] = RangeOf(t.range);
        out["placeholder"] = t.placeholder;
        return out;
    }

    /** @brief Answers `textDocument/rename` with a WorkspaceEdit over this one document. */
    Json Rename(const Json &params, std::string *error) const {
        const std::string uri = UriOf(params);
        const std::vector<BashLspTextEdit> edits = BashLspRename(
            lines_, LineOf(params), ColOf(params), params.get("newName").as_string(), error);
        if (!error->empty()) return Json();
        Json arr = Json::Array();
        for (const BashLspTextEdit &e : edits) {
            Json j = Json::Object();
            j["range"] = RangeOf(e.range);
            j["newText"] = e.new_text;
            arr.push_back(j);
        }
        Json changes = Json::Object();
        changes[uri] = arr;
        Json out = Json::Object();
        out["changes"] = changes;
        return out;
    }

    /** @brief Answers `textDocument/formatting` with mep's Bash formatter; the client's tab settings are the
     *         indent unit for a script that has no indented code to take one from. */
    Json Formatting(const Json &params) const {
        const Json &opts = params.get("options");
        std::string unit;
        if (opts.get("insertSpaces").as_bool(false)) {
            const int n = opts.get("tabSize").as_int(4);
            unit = std::string(static_cast<size_t>(n > 0 && n <= 16 ? n : 4), ' ');
        }
        Json arr = Json::Array();
        for (const BashLspTextEdit &e : BashLspFormat(lines_, unit)) {
            Json j = Json::Object();
            j["range"] = RangeOf(e.range);
            j["newText"] = e.new_text;
            arr.push_back(j);
        }
        return arr;
    }

    /** @brief Answers `textDocument/signatureHelp`. */
    Json SignatureHelp(const Json &params) const {
        const BashLspSignature sig = BashLspSignatureHelp(lines_, LineOf(params), ColOf(params));
        if (!sig.found) return Json();
        Json parameters = Json::Array();
        for (const std::string &param : sig.params) {
            Json p = Json::Object();
            p["label"] = param;
            parameters.push_back(p);
        }
        Json signature = Json::Object();
        signature["label"] = sig.label;
        if (!sig.documentation.empty()) signature["documentation"] = sig.documentation;
        signature["parameters"] = parameters;
        if (sig.active_param >= 0) signature["activeParameter"] = sig.active_param;
        Json signatures = Json::Array();
        signatures.push_back(signature);
        Json out = Json::Object();
        out["signatures"] = signatures;
        out["activeSignature"] = 0;
        if (sig.active_param >= 0) out["activeParameter"] = sig.active_param;
        return out;
    }

private:
    std::vector<std::string> lines_;
};

}  // namespace

void bash_server_analyze(BashServerRequest request, const StrList *lines, const JsonValue *params,
                         JsonValue *result, Str *error) {
    const BashAnalysis analysis(lines);
    const Json arguments = params ? Json::FromC(*params) : Json();
    Json reply;
    switch (request) {
        case BASH_SERVER_COMPLETION: reply = analysis.Completion(arguments); break;
        case BASH_SERVER_HOVER: reply = analysis.HoverAt(arguments); break;
        case BASH_SERVER_SYMBOLS: reply = analysis.Symbols(); break;
        case BASH_SERVER_FOLDS: reply = analysis.Folds(); break;
        case BASH_SERVER_DEFINITION: reply = analysis.Definition(arguments); break;
        case BASH_SERVER_REFERENCES: reply = analysis.References(arguments); break;
        case BASH_SERVER_HIGHLIGHTS: reply = analysis.Highlights(arguments); break;
        case BASH_SERVER_SIGNATURE: reply = analysis.SignatureHelp(arguments); break;
        case BASH_SERVER_PREPARE_RENAME: reply = analysis.PrepareRename(arguments); break;
        case BASH_SERVER_RENAME: {
            std::string reason;
            reply = analysis.Rename(arguments, &reason);
            str_set(error, mepc::sv(reason));
            break;
        }
        case BASH_SERVER_FORMATTING: reply = analysis.Formatting(arguments); break;
    }
    reply.FillC(result);
}

void bash_server_diagnostics(const StrList *lines, JsonValue *result) {
    const auto input = lines ? mepc::to_std(*lines) : std::vector<std::string>{std::string()};
    Json diagnostics = Json::Array();
    for (const BashLspDiagnostic &d : BashLspDiagnostics(input)) {
        Json entry = Json::Object();
        entry["range"] = RangeOf(d.range);
        entry["severity"] = static_cast<int>(d.severity);
        entry["code"] = d.code;
        entry["source"] = "bash";
        entry["message"] = d.message;
        diagnostics.push_back(entry);
    }
    diagnostics.FillC(result);
}

bool bash_server_print_lint(const char *path, const StrList *lines) {
    bool failed = false;
    for (const BashLspDiagnostic &diagnostic : BashLspDiagnostics(mepc::to_std(*lines))) {
        std::printf("%s\n", BashLspFormatDiagnostic(path, diagnostic).c_str());
        if (BashLspDiagnosticFails(diagnostic)) failed = true;
    }
    return failed;
}
