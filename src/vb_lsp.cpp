// The analysis half of mep's own Visual Basic language server: see vb_lsp.h.
//
// A document is parsed with the vendored tree-sitter-vb grammar, which gives
// the syntax errors, the folds and the declarations: namespaces, types and
// their members, each with its header line as written, its As type,
// parameters and XML doc comment. Declarations of the workspace's other .vb
// files and of MEP_VB_PATH live in a process-wide index (the same
// extraction, file by file). Everything about expressions -- what a name at
// the cursor refers to, the type of a receiver -- is worked out from the
// lexer's tokens of the lines around the cursor (vb_format.h's Lex), so it
// also works while the line being typed does not parse, and costs nothing
// for the rest of a large file.
#include "vb_lsp.h"

#include <tree_sitter/api.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>

#include "vb_format.h"
#include "platform_compat.h"

extern "C" const TSLanguage *tree_sitter_vb(void);

namespace fs = std::filesystem;

namespace {

using vbfmt::IEquals;
using vbfmt::Token;
using vbfmt::TokKind;

std::string Lower(std::string_view s) {
    std::string out(s);
    for (char &c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string Trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) a++;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) b--;
    return std::string(s.substr(a, b - a));
}

bool IsIdentChar(unsigned char c) { return std::isalnum(c) || c == '_' || c >= 0x80; }

bool StartsWithI(const std::string &s, const std::string &prefix) {
    return s.size() >= prefix.size() && IEquals(std::string_view(s).substr(0, prefix.size()), prefix);
}

// --- Declarations ---------------------------------------------------------------------------

enum class DK {
    Namespace, Class, Structure, Module, Interface, Enum, EnumMember, Sub, Function, Constructor, Property, Field,
    Const, Event, Delegate, Declare, Operator,
};

bool IsTypeKind(DK k) {
    return k == DK::Class || k == DK::Structure || k == DK::Module || k == DK::Interface || k == DK::Enum ||
           k == DK::Delegate;
}

bool IsMethodLike(DK k) {
    return k == DK::Sub || k == DK::Function || k == DK::Constructor || k == DK::Property || k == DK::Operator ||
           k == DK::Event;
}

const char *KindWord(DK k) {
    switch (k) {
    case DK::Namespace: return "namespace";
    case DK::Class: return "class";
    case DK::Structure: return "structure";
    case DK::Module: return "module";
    case DK::Interface: return "interface";
    case DK::Enum: return "enum";
    case DK::EnumMember: return "enum-member";
    case DK::Sub: return "sub";
    case DK::Function: return "function";
    case DK::Constructor: return "constructor";
    case DK::Property: return "property";
    case DK::Field: return "field";
    case DK::Const: return "const";
    case DK::Event: return "event";
    case DK::Delegate: return "delegate";
    case DK::Declare: return "declare";
    case DK::Operator: return "operator";
    }
    return "";
}

struct Param {
    std::string name, type, text;
};

struct Decl {
    std::string name;       // simple name (`New` for constructors)
    std::string qualified;  // Namespace.Type.Member
    std::string container;  // Namespace.Type
    DK container_kind = DK::Namespace;
    std::string signature;  // the header, whitespace collapsed
    std::string type;       // the As type (return type, field/property type); Enum: underlying
    std::vector<std::string> bases;  // Inherits / Implements
    std::vector<Param> params;
    std::string doc;  // the XML doc comment, ''' stripped
    DK kind = DK::Field;
    bool shared = false;
    VbLspRange range, sel;
    int parent = -1;
    int depth = 0;
};

struct FileDecls {
    std::string path;
    std::vector<Decl> decls;
    std::unordered_multimap<std::string, int> by_name;       // lower simple name
    std::unordered_multimap<std::string, int> by_container;  // lower container
    void BuildMaps() {
        by_name.clear();
        by_container.clear();
        for (size_t i = 0; i < decls.size(); i++) {
            by_name.emplace(Lower(decls[i].name), static_cast<int>(i));
            by_container.emplace(Lower(decls[i].container), static_cast<int>(i));
        }
    }
};

// Collapses whitespace; no space after `(` or before `)` / `,`.
std::string Collapse(std::string_view s) {
    std::string out;
    bool space = false;
    for (char c : s) {
        if (c == '\t' || c == '\n' || c == '\r' || c == ' ') {
            space = !out.empty();
            continue;
        }
        if (space && !(c == ')' || c == ',') && out.back() != '(') out += ' ';
        space = false;
        out += c;
    }
    return out;
}

class Extractor {
public:
    Extractor(const std::string &text, const std::vector<std::string> &lines, FileDecls *out)
        : text_(text), lines_(lines), out_(out) {}

    void Run(TSNode root) { WalkContainer(root, -1, "", DK::Namespace, 0); }

private:
    const std::string &text_;
    const std::vector<std::string> &lines_;
    FileDecls *out_;

    std::string Text(TSNode n) const {
        const uint32_t a = ts_node_start_byte(n), b = ts_node_end_byte(n);
        if (b <= a || b > text_.size()) return std::string();
        return text_.substr(a, b - a);
    }

    static VbLspRange RangeOf(TSNode n) {
        const TSPoint a = ts_node_start_point(n), b = ts_node_end_point(n);
        return {static_cast<int>(a.row), static_cast<int>(a.column), static_cast<int>(b.row), static_cast<int>(b.column)};
    }

    static std::string Type(TSNode n) { return ts_node_type(n); }

    static TSNode Field(TSNode n, const char *name) {
        return ts_node_child_by_field_name(n, name, static_cast<uint32_t>(std::strlen(name)));
    }

    static TSNode Child(TSNode n, const char *type) {
        const uint32_t count = ts_node_named_child_count(n);
        for (uint32_t i = 0; i < count; i++) {
            const TSNode c = ts_node_named_child(n, i);
            if (std::strcmp(ts_node_type(c), type) == 0) return c;
        }
        return TSNode{};
    }

    // The As clause's type (also of `As New T(...)`).
    std::string AsType(TSNode n) const {
        const TSNode as = Child(n, "as_clause");
        if (ts_node_is_null(as)) return std::string();
        TSNode t = Field(as, "type");
        if (ts_node_is_null(t)) {
            const TSNode ne = Child(as, "new_expression");
            if (!ts_node_is_null(ne)) t = Field(ne, "type");
        }
        return ts_node_is_null(t) ? std::string() : Collapse(Text(t));
    }

    // The first child of the declaration proper (after attribute blocks).
    static TSNode HeaderNode(TSNode n) {
        const uint32_t count = ts_node_child_count(n);
        for (uint32_t i = 0; i < count; i++) {
            const TSNode c = ts_node_child(n, i);
            const char *t = ts_node_type(c);
            if (std::strcmp(t, "attribute_block") == 0 || std::strcmp(t, "comment") == 0) continue;
            return c;
        }
        return n;
    }

    // The declaration's header: its logical first line (continuations and open brackets followed),
    // comments dropped, whitespace collapsed.
    std::string Header(TSNode n) const {
        const TSPoint start = ts_node_start_point(HeaderNode(n));
        size_t row = start.row;
        size_t col = start.column;
        std::string acc;
        int depth = 0;
        for (int k = 0; k < 8 && row < lines_.size(); k++, row++) {
            const std::string_view line = std::string_view(lines_[row]).substr(std::min(col, lines_[row].size()));
            col = 0;
            const std::vector<Token> toks = vbfmt::Lex(line);
            bool cont = false;
            size_t end = line.size();
            for (const Token &t : toks) {
                if (t.kind == TokKind::Comment) {
                    end = static_cast<size_t>(t.col);
                    break;
                }
                if (t.kind == TokKind::Continuation) {
                    end = static_cast<size_t>(t.col);
                    cont = true;
                    break;
                }
                if (t.kind == TokKind::Operator && (t.text == "(" || t.text == "{")) depth++;
                if (t.kind == TokKind::Operator && (t.text == ")" || t.text == "}")) depth--;
            }
            acc += std::string(line.substr(0, end));
            acc += ' ';
            if (!cont && depth <= 0) break;
        }
        return Collapse(acc);
    }

    // The ''' lines right above the node's first line.
    std::string DocAbove(TSNode n) const {
        int row = static_cast<int>(ts_node_start_point(n).row) - 1;
        std::vector<std::string> doc;
        while (row >= 0) {
            const std::string t = Trim(lines_[static_cast<size_t>(row)]);
            if (t.rfind("'''", 0) != 0) break;
            std::string rest = t.substr(3);
            if (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);
            doc.push_back(rest);
            row--;
        }
        std::string out;
        for (size_t i = doc.size(); i-- > 0;) {
            out += doc[i];
            out += '\n';
        }
        return out;
    }

    bool HasModifier(TSNode n, const char *word) const {
        const uint32_t count = ts_node_named_child_count(n);
        for (uint32_t i = 0; i < count; i++) {
            const TSNode c = ts_node_named_child(n, i);
            if (Type(c) == "modifier" && IEquals(Text(c), word)) return true;
        }
        return false;
    }

    std::vector<Param> Params(TSNode n) const {
        std::vector<Param> out;
        const TSNode list = Field(n, "parameters");
        if (ts_node_is_null(list)) return out;
        const uint32_t count = ts_node_named_child_count(list);
        for (uint32_t i = 0; i < count; i++) {
            const TSNode p = ts_node_named_child(list, i);
            if (Type(p) != "parameter") continue;
            Param param;
            const TSNode name = Field(p, "name");
            const TSNode type = Field(p, "type");
            if (!ts_node_is_null(name)) param.name = Text(name);
            if (!ts_node_is_null(type)) param.type = Collapse(Text(type));
            param.text = Collapse(Text(p));
            out.push_back(param);
        }
        return out;
    }

    int Push(Decl d, TSNode node, TSNode name_node, int parent, const std::string &container, DK container_kind,
             int depth) {
        if (d.name.size() > 2 && d.name.front() == '[' && d.name.back() == ']') d.name = d.name.substr(1, d.name.size() - 2);
        d.container = container;
        d.container_kind = container_kind;
        d.qualified = container.empty() ? d.name : container + "." + d.name;
        d.range = RangeOf(node);
        if (ts_node_is_null(name_node)) {
            const TSPoint p = ts_node_start_point(HeaderNode(node));
            d.sel = {static_cast<int>(p.row), static_cast<int>(p.column), static_cast<int>(p.row), static_cast<int>(p.column)};
        } else {
            d.sel = RangeOf(name_node);
        }
        d.parent = parent;
        d.depth = depth;
        if (d.doc.empty()) d.doc = DocAbove(node);
        out_->decls.push_back(std::move(d));
        return static_cast<int>(out_->decls.size()) - 1;
    }

    void WalkContainer(TSNode n, int parent, const std::string &container, DK container_kind, int depth) {
        const uint32_t count = ts_node_named_child_count(n);
        for (uint32_t i = 0; i < count; i++) Member(ts_node_named_child(n, i), parent, container, container_kind, depth);
    }

    void Member(TSNode n, int parent, const std::string &container, DK container_kind, int depth) {
        const std::string type = Type(n);
        if (type == "namespace_body" || type == "type_body" || type == "interface_body" || type == "enum_body" ||
            type == "ERROR") {
            // (Declarations after a syntax error are still worth finding.)
            WalkContainer(n, parent, container, container_kind, depth);
            return;
        }
        if (type == "namespace_block") {
            const TSNode name = Field(n, "name");
            std::string nm = ts_node_is_null(name) ? std::string() : Collapse(Text(name));
            if (StartsWithI(nm, "Global.")) nm = nm.substr(7);
            if (IEquals(nm, "Global")) nm.clear();
            Decl d;
            d.kind = DK::Namespace;
            d.name = nm;
            d.signature = "Namespace " + nm;
            const int me = nm.empty() ? parent : Push(d, n, name, parent, container, container_kind, depth);
            const std::string q = nm.empty() ? container : (container.empty() ? nm : container + "." + nm);
            const TSNode body = Field(n, "body");
            if (!ts_node_is_null(body)) WalkContainer(body, me, q, DK::Namespace, nm.empty() ? depth : depth + 1);
            return;
        }
        static const std::map<std::string, DK> kTypes = {{"class_block", DK::Class},
                                                         {"structure_block", DK::Structure},
                                                         {"module_block", DK::Module},
                                                         {"interface_block", DK::Interface},
                                                         {"enum_block", DK::Enum}};
        const auto tk = kTypes.find(type);
        if (tk != kTypes.end()) {
            const TSNode name = Field(n, "name");
            Decl d;
            d.kind = tk->second;
            d.name = ts_node_is_null(name) ? std::string() : Text(name);
            d.signature = Header(n);
            d.shared = true;
            if (d.kind == DK::Enum) d.type = AsType(n);
            const TSNode body = Field(n, "body");
            if (!ts_node_is_null(body)) {
                const uint32_t count = ts_node_named_child_count(body);
                for (uint32_t i = 0; i < count; i++) {
                    const TSNode c = ts_node_named_child(body, i);
                    const std::string ct = Type(c);
                    if (ct == "inherits_statement" || ct == "implements_statement") {
                        const uint32_t m = ts_node_named_child_count(c);
                        for (uint32_t j = 0; j < m; j++) d.bases.push_back(Collapse(Text(ts_node_named_child(c, j))));
                    }
                }
            }
            const int me = Push(d, n, name, parent, container, container_kind, depth);
            const std::string q = out_->decls[static_cast<size_t>(me)].qualified;
            if (!ts_node_is_null(body)) WalkContainer(body, me, q, tk->second, depth + 1);
            return;
        }
        if (type == "enum_member") {
            const TSNode name = Field(n, "name");
            Decl d;
            d.kind = DK::EnumMember;
            d.name = ts_node_is_null(name) ? std::string() : Text(name);
            d.signature = Collapse(Text(n));
            d.shared = true;
            if (parent >= 0) d.type = out_->decls[static_cast<size_t>(parent)].name;
            Push(d, n, name, parent, container, container_kind, depth);
            return;
        }
        if (type == "method_block" || type == "method_declaration" || type == "declare_statement" ||
            type == "delegate_declaration" || type == "operator_block") {
            const TSNode name = Field(n, "name");
            const TSNode kind = Field(n, "kind");
            Decl d;
            const bool is_function = !ts_node_is_null(kind) && IEquals(Text(kind), "Function");
            if (type == "operator_block") {
                d.kind = DK::Operator;
                const TSNode op = Field(n, "operator");
                d.name = "Operator " + (ts_node_is_null(op) ? std::string() : Text(op));
            } else if (type == "declare_statement") {
                d.kind = DK::Declare;
            } else if (type == "delegate_declaration") {
                d.kind = DK::Delegate;
            } else {
                d.kind = is_function ? DK::Function : DK::Sub;
            }
            if (d.name.empty()) d.name = ts_node_is_null(name) ? std::string("New") : Text(name);
            if (d.kind == DK::Sub && IEquals(d.name, "New")) d.kind = DK::Constructor;
            d.signature = Header(n);
            d.type = AsType(n);
            d.params = Params(n);
            d.shared = HasModifier(n, "Shared") || container_kind == DK::Module || d.kind == DK::Delegate;
            Push(d, n, name, parent, container, container_kind, depth);
            return;
        }
        if (type == "property_block" || type == "property_declaration" || type == "event_declaration" ||
            type == "event_block") {
            const TSNode name = Field(n, "name");
            Decl d;
            d.kind = type[0] == 'p' ? DK::Property : DK::Event;
            d.name = ts_node_is_null(name) ? std::string() : Text(name);
            d.signature = Header(n);
            d.type = AsType(n);
            d.params = Params(n);
            d.shared = HasModifier(n, "Shared") || container_kind == DK::Module;
            Push(d, n, name, parent, container, container_kind, depth);
            return;
        }
        if (type == "field_declaration") {
            const uint32_t hs = ts_node_start_byte(HeaderNode(n));
            uint32_t first_decl = ts_node_end_byte(n);
            const uint32_t count = ts_node_named_child_count(n);
            for (uint32_t i = 0; i < count; i++) {
                const TSNode c = ts_node_named_child(n, i);
                if (Type(c) == "variable_declarator") first_decl = std::min(first_decl, ts_node_start_byte(c));
            }
            const std::string mods = first_decl > hs ? Collapse(text_.substr(hs, first_decl - hs)) : std::string();
            const bool is_const = Lower(" " + mods + " ").find(" const ") != std::string::npos;
            const std::string doc = DocAbove(n);
            for (uint32_t i = 0; i < count; i++) {
                const TSNode c = ts_node_named_child(n, i);
                if (Type(c) != "variable_declarator") continue;
                const TSNode name = Field(c, "name");
                Decl d;
                d.kind = is_const ? DK::Const : DK::Field;
                d.name = ts_node_is_null(name) ? std::string() : Text(name);
                d.signature = Collapse(mods + " " + Text(c));
                d.type = AsType(c);
                if (d.type.empty()) {
                    // `Dim x = New T(...)`: the value's type.
                    const TSNode v = Field(c, "value");
                    if (!ts_node_is_null(v) && Type(v) == "new_expression") {
                        const TSNode t = Field(v, "type");
                        if (!ts_node_is_null(t)) d.type = Collapse(Text(t));
                    }
                }
                d.shared = HasModifier(n, "Shared") || is_const || container_kind == DK::Module;
                d.doc = doc;
                Push(d, n, name, parent, container, container_kind, depth);
            }
            return;
        }
    }
};

std::shared_ptr<FileDecls> ExtractDecls(const std::string &path, const std::string &text,
                                        const std::vector<std::string> &lines, TSNode root) {
    auto fd = std::make_shared<FileDecls>();
    fd->path = path;
    Extractor ex(text, lines, fd.get());
    ex.Run(root);
    fd->BuildMaps();
    return fd;
}

std::vector<std::string> SplitLines(const std::string &text) {
    std::vector<std::string> lines;
    size_t start = 0;
    for (size_t i = 0; i <= text.size(); i++) {
        if (i == text.size() || text[i] == '\n') {
            std::string l = text.substr(start, i - start);
            if (!l.empty() && l.back() == '\r') l.pop_back();
            lines.push_back(std::move(l));
            start = i + 1;
        }
    }
    return lines;
}

std::string JoinLines(const std::vector<std::string> &lines) {
    std::string out;
    size_t n = 0;
    for (const std::string &l : lines) n += l.size() + 1;
    out.reserve(n);
    for (size_t i = 0; i < lines.size(); i++) {
        if (i) out += '\n';
        out += lines[i];
    }
    return out;
}

TSParser *Parser() {
    static TSParser *parser = [] {
        TSParser *p = ts_parser_new();
        ts_parser_set_language(p, tree_sitter_vb());
        return p;
    }();
    return parser;
}

// --- The index ------------------------------------------------------------------------------

std::map<std::string, std::shared_ptr<FileDecls>> &IndexFiles() {
    static std::map<std::string, std::shared_ptr<FileDecls>> files;
    return files;
}

std::shared_ptr<FileDecls> ReadAndExtract(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return nullptr;
    std::stringstream ss;
    ss << in.rdbuf();
    const std::vector<std::string> lines = SplitLines(ss.str());
    const std::string text = JoinLines(lines);
    TSTree *tree = ts_parser_parse_string(Parser(), nullptr, text.data(), static_cast<uint32_t>(text.size()));
    if (!tree) return nullptr;
    auto fd = ExtractDecls(path, text, lines, ts_tree_root_node(tree));
    ts_tree_delete(tree);
    return fd;
}

// The .vb files under `dir`. Symlinked directories (a nix `result`, a venv's lib64), build output
// (bin/, obj/, build/, a CMake build tree) and package caches are not entered, and the walk stops
// after `budget` entries or two seconds, so a workspace on a slow disk still opens quickly.
struct ScanBudget {
    long entries = 100000;
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
};

void ScanDir(const fs::path &dir, std::vector<std::string> *out, int depth = 0, ScanBudget *budget = nullptr) {
    ScanBudget local_budget;
    if (!budget) budget = &local_budget;
    if (depth > 12 || out->size() > 4000 || budget->entries <= 0 || std::chrono::steady_clock::now() > budget->deadline) {
        return;
    }
    std::error_code ec;
    if (depth > 0 && fs::exists(dir / "CMakeCache.txt", ec)) return;
    fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
    if (ec) return;
    std::vector<fs::directory_entry> entries;
    for (const auto &e : it) {
        entries.push_back(e);
        if (--budget->entries <= 0) break;
    }
    std::sort(entries.begin(), entries.end(), [](const auto &a, const auto &b) { return a.path() < b.path(); });
    for (const auto &e : entries) {
        const std::string name = e.path().filename().string();
        if (name.empty() || name[0] == '.') continue;
        if (e.is_symlink(ec)) {
            if (e.path().extension() == ".vb" && e.is_regular_file(ec)) out->push_back(e.path().string());
            continue;
        }
        if (e.is_directory(ec)) {
            if (name == "bin" || name == "obj" || name == "build" || name == "node_modules" || name == "venv" ||
                name == "target" ||
                name == "_deps" || name == "__pycache__" || name == "CMakeFiles") {
                continue;
            }
            ScanDir(e.path(), out, depth + 1, budget);
        } else if (e.path().extension() == ".vb") {
            out->push_back(e.path().string());
        }
    }
}

// An absolute, normalized path; symlinks are kept, so a definition opens the file under the
// name the editor knows the workspace by.
std::string Canonical(const std::string &path) {
    std::error_code ec;
    const fs::path abs = fs::absolute(path, ec);
    if (ec) return path;
    std::string s = abs.lexically_normal().string();
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}

// --- XML doc comments to Markdown -----------------------------------------------------------

struct XmlNode {
    std::string tag;  // "" for text
    std::map<std::string, std::string> attrs;
    std::string text;
    std::vector<XmlNode> kids;
};

std::string Unescape(std::string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '&') {
            static const std::pair<const char *, const char *> kEnt[] = {
                {"&lt;", "<"}, {"&gt;", ">"}, {"&amp;", "&"}, {"&quot;", "\""}, {"&apos;", "'"}};
            bool done = false;
            for (const auto &e : kEnt) {
                const size_t n = std::strlen(e.first);
                if (s.compare(i, n, e.first) == 0) {
                    out += e.second;
                    i += n - 1;
                    done = true;
                    break;
                }
            }
            if (done) continue;
        }
        out += s[i];
    }
    return out;
}

XmlNode ParseXml(const std::string &s) {
    XmlNode root;
    root.tag = "#root";
    std::vector<XmlNode *> stack{&root};
    size_t i = 0;
    while (i < s.size()) {
        if (s[i] == '<') {
            const size_t close = s.find('>', i);
            if (close == std::string::npos) break;
            std::string inner = s.substr(i + 1, close - i - 1);
            i = close + 1;
            if (inner.empty() || inner[0] == '!' || inner[0] == '?') continue;
            if (inner[0] == '/') {
                const std::string tag = Lower(Trim(inner.substr(1)));
                for (size_t k = stack.size(); k-- > 1;) {
                    if (stack[k]->tag == tag) {
                        stack.resize(k);
                        break;
                    }
                }
                continue;
            }
            const bool self_closing = inner.back() == '/';
            if (self_closing) inner.pop_back();
            size_t p = 0;
            while (p < inner.size() && !std::isspace(static_cast<unsigned char>(inner[p]))) p++;
            XmlNode node;
            node.tag = Lower(inner.substr(0, p));
            while (p < inner.size()) {
                while (p < inner.size() && std::isspace(static_cast<unsigned char>(inner[p]))) p++;
                size_t q = p;
                while (q < inner.size() && inner[q] != '=' && !std::isspace(static_cast<unsigned char>(inner[q]))) q++;
                const std::string name = Lower(inner.substr(p, q - p));
                while (q < inner.size() && (inner[q] == '=' || std::isspace(static_cast<unsigned char>(inner[q])))) q++;
                if (q < inner.size() && (inner[q] == '"' || inner[q] == '\'')) {
                    const char quote = inner[q];
                    const size_t end = inner.find(quote, q + 1);
                    const std::string value =
                        inner.substr(q + 1, (end == std::string::npos ? inner.size() : end) - q - 1);
                    if (!name.empty()) node.attrs[name] = Unescape(value);
                    p = end == std::string::npos ? inner.size() : end + 1;
                } else {
                    p = q + 1;
                }
            }
            stack.back()->kids.push_back(std::move(node));
            if (!self_closing) stack.push_back(&stack.back()->kids.back());
            continue;
        }
        const size_t next = s.find('<', i);
        XmlNode t;
        t.text = Unescape(s.substr(i, (next == std::string::npos ? s.size() : next) - i));
        stack.back()->kids.push_back(std::move(t));
        i = next == std::string::npos ? s.size() : next;
    }
    return root;
}

std::string RawText(const XmlNode &n) {
    if (n.tag.empty()) return n.text;
    std::string out;
    for (const XmlNode &k : n.kids) out += RawText(k);
    return out;
}

std::string Dedent(const std::string &s) {
    std::vector<std::string> lines = SplitLines(s);
    while (!lines.empty() && Trim(lines.front()).empty()) lines.erase(lines.begin());
    while (!lines.empty() && Trim(lines.back()).empty()) lines.pop_back();
    size_t common = std::string::npos;
    for (const std::string &l : lines) {
        if (Trim(l).empty()) continue;
        size_t k = 0;
        while (k < l.size() && (l[k] == ' ' || l[k] == '\t')) k++;
        common = std::min(common, k);
    }
    if (common == std::string::npos) common = 0;
    std::string out;
    for (size_t i = 0; i < lines.size(); i++) {
        if (i) out += '\n';
        out += lines[i].size() >= common ? lines[i].substr(common) : Trim(lines[i]);
    }
    return out;
}

std::string CrefName(std::string cref) {
    if (cref.size() > 2 && cref[1] == ':') cref = cref.substr(2);  // T:, M:, P:...
    const size_t paren = cref.find('(');
    if (paren != std::string::npos) cref = cref.substr(0, paren);
    return cref;
}

// Inline Markdown of a node's children; paragraphs as blank lines, code as fences.
std::string Inline(const XmlNode &n) {
    std::string out;
    for (const XmlNode &k : n.kids) {
        if (k.tag.empty()) {
            std::string t;
            bool space = false;
            for (char c : k.text) {
                if (std::isspace(static_cast<unsigned char>(c))) {
                    space = true;
                    continue;
                }
                if (space) t += ' ';
                space = false;
                t += c;
            }
            if (space) t += ' ';
            out += t;
        } else if (k.tag == "c") {
            out += "`" + Trim(RawText(k)) + "`";
        } else if (k.tag == "code") {
            out += "\n\n```vb\n" + Dedent(RawText(k)) + "\n```\n\n";
        } else if (k.tag == "para" || k.tag == "p") {
            out += "\n\n" + Trim(Inline(k)) + "\n\n";
        } else if (k.tag == "br") {
            out += "\n";
        } else if (k.tag == "see" || k.tag == "seealso") {
            const auto href = k.attrs.find("href");
            const std::string label = Trim(Inline(k));
            if (href != k.attrs.end()) {
                out += "[" + (label.empty() ? href->second : label) + "](" + href->second + ")";
            } else if (k.attrs.count("cref")) {
                out += label.empty() ? "`" + CrefName(k.attrs.at("cref")) + "`" : label;
            } else if (k.attrs.count("langword")) {
                out += "`" + k.attrs.at("langword") + "`";
            } else {
                out += label;
            }
        } else if (k.tag == "paramref" || k.tag == "typeparamref") {
            const auto name = k.attrs.find("name");
            if (name != k.attrs.end()) out += "`" + name->second + "`";
        } else if (k.tag == "list") {
            out += "\n";
            for (const XmlNode &item : k.kids) {
                if (item.tag != "item" && item.tag != "listheader") continue;
                std::string term, desc;
                bool structured = false;
                for (const XmlNode &part : item.kids) {
                    if (part.tag == "term") term = Trim(Inline(part)), structured = true;
                    if (part.tag == "description") desc = Trim(Inline(part)), structured = true;
                }
                if (!structured) desc = Trim(Inline(item));
                out += "\n- " + (term.empty() ? desc : "**" + term + "**" + (desc.empty() ? "" : ": " + desc));
            }
            out += "\n\n";
        } else {
            out += Inline(k);
        }
    }
    return out;
}

std::string TidyMarkdown(const std::string &s) {
    // Trim each prose line's ends (not inside ``` fences); at most one blank line in a row.
    std::string out;
    bool fence = false;
    int blanks = 0;
    for (std::string l : SplitLines(s)) {
        const bool marker = l.rfind("```", 0) == 0;
        if (marker) fence = !fence;
        if (!fence && !marker) l = Trim(l);
        if (!fence && !marker && l.empty()) {
            if (++blanks > 1 || out.empty()) continue;
        } else {
            blanks = 0;
        }
        out += l + "\n";
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) out.pop_back();
    return out;
}

struct DocParts {
    std::string summary, remarks, returns, value, example;
    std::vector<std::pair<std::string, std::string>> params, typeparams, exceptions;
};

DocParts SplitDoc(const std::string &xml) {
    DocParts parts;
    if (Trim(xml).empty()) return parts;
    const XmlNode root = ParseXml(xml);
    bool any_tag = false;
    auto append = [](std::string *to, const std::string &md) {
        if (md.empty()) return;
        if (!to->empty()) *to += "\n\n";
        *to += md;
    };
    for (const XmlNode &k : root.kids) {
        if (k.tag.empty()) continue;
        any_tag = true;
        const std::string md = TidyMarkdown(Inline(k));
        auto attr = [&](const char *a) { return k.attrs.count(a) ? k.attrs.at(a) : std::string(); };
        if (k.tag == "summary") append(&parts.summary, md);
        else if (k.tag == "remarks") append(&parts.remarks, md);
        else if (k.tag == "returns") parts.returns = md;
        else if (k.tag == "value") parts.value = md;
        else if (k.tag == "example") append(&parts.example, md);
        else if (k.tag == "param") parts.params.emplace_back(attr("name"), md);
        else if (k.tag == "typeparam") parts.typeparams.emplace_back(attr("name"), md);
        else if (k.tag == "exception") parts.exceptions.emplace_back(CrefName(attr("cref")), md);
        else if (k.tag == "code") {
            XmlNode wrap;
            wrap.tag = "#wrap";
            wrap.kids.push_back(k);
            append(&parts.example, TidyMarkdown(Inline(wrap)));
        }
    }
    if (!any_tag) parts.summary = TidyMarkdown(Inline(root));  // plain ''' text
    return parts;
}

std::string RenderDoc(const std::string &xml) {
    const DocParts p = SplitDoc(xml);
    std::string out = p.summary;
    auto add = [&](const std::string &block) {
        if (block.empty()) return;
        if (!out.empty()) out += "\n\n";
        out += block;
    };
    add(p.remarks);
    if (!p.typeparams.empty()) {
        std::string b = "**Type parameters**\n";
        for (const auto &tp : p.typeparams) b += "\n- `" + tp.first + "`" + (tp.second.empty() ? "" : ": " + tp.second);
        add(b);
    }
    if (!p.params.empty()) {
        std::string b = "**Parameters**\n";
        for (const auto &pp : p.params) b += "\n- `" + pp.first + "`" + (pp.second.empty() ? "" : ": " + pp.second);
        add(b);
    }
    if (!p.value.empty()) add("**Value:** " + p.value);
    if (!p.returns.empty()) add("**Returns:** " + p.returns);
    if (!p.exceptions.empty()) {
        std::string b = "**Exceptions**\n";
        for (const auto &e : p.exceptions) b += "\n- `" + e.first + "`: " + e.second;
        add(b);
    }
    if (!p.example.empty()) add("**Example**\n\n" + p.example);
    return out;
}

std::string FirstSentence(const std::string &xml) {
    std::string s = SplitDoc(xml).summary;
    for (char &c : s) {
        if (c == '\n') c = ' ';
    }
    const size_t dot = s.find(". ");
    if (dot != std::string::npos) s = s.substr(0, dot + 1);
    return Trim(s);
}

}  // namespace

// --- The document -----------------------------------------------------------------------------

class VbLspDocument {
public:
    std::vector<std::string> lines;
    std::string text;
    std::string path;
    TSTree *tree = nullptr;
    std::shared_ptr<FileDecls> decls;
    mutable std::vector<std::vector<Token>> line_tokens;  // lazily lexed, per line
    mutable std::vector<char> lexed;

    VbLspDocument() = default;
    VbLspDocument(const VbLspDocument &) = delete;
    VbLspDocument &operator=(const VbLspDocument &) = delete;
    ~VbLspDocument() {
        if (tree) ts_tree_delete(tree);
    }

    // The line's tokens (views into `lines`), newlines dropped.
    const std::vector<Token> &Tokens(int line) const {
        static const std::vector<Token> kNone;
        if (line < 0 || static_cast<size_t>(line) >= lines.size()) return kNone;
        const size_t l = static_cast<size_t>(line);
        if (!lexed[l]) {
            std::vector<Token> toks = vbfmt::Lex(lines[l]);
            toks.erase(std::remove_if(toks.begin(), toks.end(), [](const Token &t) { return t.kind == TokKind::Newline; }),
                       toks.end());
            line_tokens[l] = std::move(toks);
            lexed[l] = 1;
        }
        return line_tokens[l];
    }
};

namespace {

// A declaration somewhere: in the document or in the index.
struct Ref {
    const FileDecls *file = nullptr;
    int index = -1;
    bool ok() const { return file && index >= 0; }
    const Decl &d() const { return file->decls[static_cast<size_t>(index)]; }
    bool operator==(const Ref &o) const { return file == o.file && index == o.index; }
};

// The searchable files: the document first, then every indexed file but the document's own.
std::vector<const FileDecls *> Files(const VbLspDocument &doc) {
    std::vector<const FileDecls *> out;
    out.push_back(doc.decls.get());
    for (const auto &kv : IndexFiles()) {
        if (!doc.path.empty() && kv.first == doc.path) continue;
        out.push_back(kv.second.get());
    }
    return out;
}

std::vector<Ref> Lookup(const std::vector<const FileDecls *> &files, bool by_container, const std::string &key_in) {
    std::vector<Ref> out;
    const std::string key = Lower(key_in);
    for (const FileDecls *f : files) {
        const auto &map = by_container ? f->by_container : f->by_name;
        auto range = map.equal_range(key);
        std::vector<int> idx;
        for (auto it = range.first; it != range.second; ++it) idx.push_back(it->second);
        std::sort(idx.begin(), idx.end());
        for (int i : idx) out.push_back({f, i});
    }
    return out;
}

std::vector<Ref> Named(const VbLspDocument &doc, const std::string &name) { return Lookup(Files(doc), false, name); }
std::vector<Ref> InContainer(const VbLspDocument &doc, const std::string &c) { return Lookup(Files(doc), true, c); }

// `Global.A.B.List(Of T)()` -> `A.B.List`.
std::string BareType(std::string t) {
    t = Trim(t);
    if (StartsWithI(t, "Global.")) t = t.substr(7);
    const size_t paren = t.find('(');
    if (paren != std::string::npos) t = t.substr(0, paren);
    while (!t.empty() && (t.back() == '?' || t.back() == ' ')) t.pop_back();
    return t;
}

bool EndsWithParts(const std::string &qualified, const std::string &name) {
    if (name.empty() || qualified.size() < name.size()) return false;
    if (!IEquals(std::string_view(qualified).substr(qualified.size() - name.size()), name)) return false;
    return qualified.size() == name.size() || qualified[qualified.size() - name.size() - 1] == '.';
}

Ref TypeNamed(const VbLspDocument &doc, const std::string &type_text) {
    const std::string bare = BareType(type_text);
    if (bare.empty()) return {};
    const size_t dot = bare.rfind('.');
    const std::string simple = dot == std::string::npos ? bare : bare.substr(dot + 1);
    Ref fallback;
    for (const Ref &r : Named(doc, simple)) {
        if (!IsTypeKind(r.d().kind)) continue;
        if (EndsWithParts(r.d().qualified, bare)) return r;
        if (!fallback.ok()) fallback = r;
    }
    return fallback;
}

// Members of a type, its partial parts elsewhere and its bases (Inherits / Implements).
std::vector<Ref> MembersOf(const VbLspDocument &doc, const Ref &type, int depth = 0) {
    std::vector<Ref> out;
    if (!type.ok() || depth > 6) return out;
    out = InContainer(doc, type.d().qualified);
    std::set<std::string> seen_base;
    for (const std::string &b : type.d().bases) {
        const Ref base = TypeNamed(doc, b);
        if (!base.ok() || base == type || !seen_base.insert(base.d().qualified).second) continue;
        for (const Ref &m : MembersOf(doc, base, depth + 1)) {
            if (m.d().kind == DK::Constructor) continue;
            out.push_back(m);
        }
    }
    return out;
}

std::vector<Ref> MembersNamed(const VbLspDocument &doc, const Ref &type, const std::string &name) {
    std::vector<Ref> out;
    for (const Ref &m : MembersOf(doc, type)) {
        if (IEquals(m.d().name, name)) out.push_back(m);
    }
    return out;
}

// The innermost declaration (of the wanted kinds) of the document whose range holds `line`.
Ref Enclosing(const VbLspDocument &doc, int line, bool (*want)(DK)) {
    Ref best;
    const FileDecls *f = doc.decls.get();
    for (size_t i = 0; i < f->decls.size(); i++) {
        const Decl &d = f->decls[i];
        if (line < d.range.line || line > d.range.end_line) continue;
        if (want && !want(d.kind)) continue;
        if (!best.ok() || d.range.line >= best.d().range.line) best = {f, static_cast<int>(i)};
    }
    return best;
}

bool IsTypeWithMembers(DK k) { return k == DK::Class || k == DK::Structure || k == DK::Module || k == DK::Interface; }

// --- Expressions ------------------------------------------------------------------------------

struct Seg {
    std::string name;
    bool call = false;
    bool is_new = false;  // `New T(...)`: name is the type
};

bool IsOp(const Token &t, const char *op) { return t.kind == TokKind::Operator && t.text == op; }
bool IsKw(const Token &t, const char *kw) { return t.kind == TokKind::Keyword && IEquals(t.text, kw); }
bool IsName(const Token &t) {
    return t.kind == TokKind::Identifier || IsKw(t, "Me") || IsKw(t, "MyBase") || IsKw(t, "MyClass") ||
           IsKw(t, "Global");
}
bool IsDot(const Token &t) { return IsOp(t, ".") || IsOp(t, "?.") || IsOp(t, "!"); }

std::string NameText(const Token &t) {
    std::string s(t.text);
    if (s.size() >= 2 && s.front() == '[' && s.back() == ']') s = s.substr(1, s.size() - 2);
    return s;
}

// The index of the `(` matching the `)` at `close`, or -1.
int MatchOpen(const std::vector<Token> &toks, int close) {
    int depth = 0;
    for (int k = close; k >= 0; k--) {
        if (IsOp(toks[static_cast<size_t>(k)], ")")) depth++;
        if (IsOp(toks[static_cast<size_t>(k)], "(") && --depth == 0) return k;
    }
    return -1;
}

// The member-access chain ending with toks[end] (a name): `a.b(1).c` -> a, b(), c.
std::vector<Seg> ChainBackward(const std::vector<Token> &toks, int end) {
    std::vector<Seg> segs;
    int i = end;
    bool call = false;
    while (i >= 0 && IsName(toks[static_cast<size_t>(i)])) {
        Seg s;
        s.name = NameText(toks[static_cast<size_t>(i)]);
        s.call = call;
        segs.insert(segs.begin(), s);
        int j = i - 1;
        if (j >= 0 && IsKw(toks[static_cast<size_t>(j)], "New")) {
            segs.front().is_new = true;
            break;
        }
        if (j < 0 || !IsDot(toks[static_cast<size_t>(j)])) break;
        j--;
        call = false;
        if (j >= 0 && IsOp(toks[static_cast<size_t>(j)], ")")) {
            const int k = MatchOpen(toks, j);
            if (k <= 0) break;
            j = k - 1;
            call = true;
        }
        i = j;
    }
    // `New A.B.T(...)`: the whole dotted name is the type.
    if (segs.size() > 1 && segs.front().is_new) {
        bool plain = true;
        std::string type;
        for (size_t k = 0; k < segs.size(); k++) {
            if (k + 1 < segs.size() && segs[k + 1].call) plain = false;
            type += (k ? "." : "") + segs[k].name;
        }
        if (plain) {
            Seg merged;
            merged.name = type;
            merged.is_new = true;
            merged.call = segs.back().call;
            segs.assign(1, merged);
        }
    }
    return segs;
}

// The chain an expression's tokens form, start to end: `New T(...)`, `a.b(...).c`; `CType(x, T)` sets
// `cast_type`. Empty when the expression is anything else.
std::vector<Seg> ChainForward(const std::vector<Token> &toks, std::string *cast_type) {
    std::vector<Seg> segs;
    const size_t to = toks.size();
    size_t i = 0;
    if (to == 0) return segs;
    auto skip_parens = [&](size_t k) -> size_t {  // k at "(": past the matching ")"
        int depth = 0;
        for (; k < to; k++) {
            if (IsOp(toks[k], "(") || IsOp(toks[k], "{")) depth++;
            if ((IsOp(toks[k], ")") || IsOp(toks[k], "}")) && --depth == 0) return k + 1;
        }
        return to + 1;
    };
    if ((IsKw(toks[0], "CType") || IsKw(toks[0], "DirectCast") || IsKw(toks[0], "TryCast")) && to > 1 &&
        IsOp(toks[1], "(")) {
        const size_t end = std::min(skip_parens(1), to);
        int depth = 0;
        size_t comma = 0;
        for (size_t k = 1; k < end; k++) {
            if (IsOp(toks[k], "(")) depth++;
            if (IsOp(toks[k], ")")) depth--;
            if (depth == 1 && IsOp(toks[k], ",")) comma = k;
        }
        if (comma && cast_type) {
            std::string t;
            for (size_t k = comma + 1; k + 1 < end; k++) {
                t += std::string(toks[k].text);
                if (IsKw(toks[k], "Of")) t += ' ';
            }
            *cast_type = t;
        }
        return segs;
    }
    if (IsKw(toks[0], "New")) {
        i = 1;
        std::string type;
        while (i < to && (IsName(toks[i]) || IsOp(toks[i], "."))) type += std::string(toks[i++].text);
        if (type.empty()) return {};
        Seg s;
        s.name = type;
        s.is_new = true;
        segs.push_back(s);
        while (i < to && IsOp(toks[i], "(")) i = skip_parens(i);  // (Of ...) and the arguments
        if (i >= to) return segs;
        if (toks[i].kind == TokKind::Identifier && (IEquals(toks[i].text, "From") || IEquals(toks[i].text, "With"))) return segs;
        if (IsKw(toks[i], "With")) return segs;
        if (!IsDot(toks[i])) return {};
        i++;
    }
    while (i < to) {
        if (!IsName(toks[i])) return {};
        Seg s;
        s.name = NameText(toks[i]);
        i++;
        if (i < to && IsOp(toks[i], "(")) {
            s.call = true;
            i = skip_parens(i);
        }
        segs.push_back(s);
        if (i >= to) break;
        if (IsDot(toks[i])) {
            i++;
            continue;
        }
        return {};
    }
    return segs;
}

struct Local {
    bool found = false;
    std::string name;
    std::string type;         // declared As type
    std::vector<Token> init;  // the initializer's tokens (when no As type)
    int line = 0, col = 0;
    bool parameter = false;
    std::string param_text;
};

// Declarators of the statement starting at toks[s] (Dim / Static / Const / Using / For [Each] /
// Catch), each reported through `found`.
void Declarators(const std::vector<Token> &toks, size_t s, int line,
                 const std::function<void(const Local &)> &found) {
    size_t i = s;
    if (i >= toks.size()) return;
    const Token &kw = toks[i];
    const bool decl_stmt = IsKw(kw, "Dim") || IsKw(kw, "Static") || IsKw(kw, "Const") || IsKw(kw, "Using");
    const bool for_stmt = IsKw(kw, "For");
    const bool catch_stmt = IsKw(kw, "Catch");
    if (!decl_stmt && !for_stmt && !catch_stmt) return;
    i++;
    if (for_stmt && i < toks.size() && IsKw(toks[i], "Each")) i++;
    while (i < toks.size() && IsName(toks[i])) {
        const Token &nm = toks[i];
        i++;
        if (i < toks.size() && IsOp(toks[i], "(")) {  // array bounds: Dim a(3) As T
            int depth = 0;
            for (; i < toks.size(); i++) {
                if (IsOp(toks[i], "(")) depth++;
                if (IsOp(toks[i], ")") && --depth == 0) {
                    i++;
                    break;
                }
            }
        }
        if (i < toks.size() && IsOp(toks[i], "?")) i++;
        Local here;
        here.found = true;
        here.name = NameText(nm);
        here.line = line;
        here.col = nm.col;
        auto stop = [&](const Token &t) {
            return IsOp(t, ",") || IsOp(t, "=") || IsOp(t, ":") || IsKw(t, "In") || IsKw(t, "To") ||
                   (t.kind == TokKind::Identifier && IEquals(t.text, "From")) || IsKw(t, "With") ||
                   t.kind == TokKind::Comment || t.kind == TokKind::Continuation;
        };
        if (i < toks.size() && IsKw(toks[i], "As")) {
            i++;
            if (i < toks.size() && IsKw(toks[i], "New")) i++;
            std::string type;
            int depth = 0;
            for (; i < toks.size(); i++) {
                const Token &t = toks[i];
                if (depth == 0 && stop(t)) break;
                if (IsOp(t, "(") || IsOp(t, "{")) depth++;
                if (IsOp(t, ")") || IsOp(t, "}")) depth--;
                type += std::string(t.text);
                if (IsKw(t, "Of")) type += ' ';
            }
            // `As New T(args)`: the arguments are not part of the type.
            here.type = type;
            if (!type.empty() && type.back() == ')') {
                const size_t of = Lower(type).find("(of ");
                const size_t paren = type.find('(');
                if (paren != std::string::npos && paren != of) here.type = type.substr(0, paren);
            }
        }
        if (i < toks.size() && IsOp(toks[i], "=")) {
            i++;
            int depth = 0;
            for (; i < toks.size(); i++) {
                const Token &t = toks[i];
                if (depth == 0 && (IsOp(t, ",") || IsOp(t, ":") || t.kind == TokKind::Comment ||
                                   t.kind == TokKind::Continuation || (for_stmt && IsKw(t, "To")))) {
                    break;
                }
                if (IsOp(t, "(") || IsOp(t, "{")) depth++;
                if (IsOp(t, ")") || IsOp(t, "}")) depth--;
                here.init.push_back(t);
            }
        }
        found(here);
        if (decl_stmt && i < toks.size() && IsOp(toks[i], ",")) {
            i++;
            continue;
        }
        break;
    }
}

// The local variable (or parameter) `name` visible at `line`: the nearest declaration above it
// in the enclosing member, else the member's parameters.
Local FindLocal(const VbLspDocument &doc, int line, const std::string &name) {
    Local best;
    const Ref member = Enclosing(doc, line, IsMethodLike);
    const int from = member.ok() ? member.d().range.line + 1 : std::max(0, line - 2000);
    for (int l = line; l >= from && !best.found; l--) {
        const std::vector<Token> &toks = doc.Tokens(l);
        for (size_t s = 0; s < toks.size(); s++) {
            if (s > 0 && !IsOp(toks[s - 1], ":")) continue;
            Declarators(toks, s, l, [&](const Local &here) {
                if (IEquals(here.name, name)) best = here;
            });
        }
    }
    if (best.found || !member.ok()) return best;
    for (const Param &p : member.d().params) {
        if (!IEquals(p.name, name)) continue;
        best.found = true;
        best.parameter = true;
        best.name = p.name;
        best.type = p.type;
        best.param_text = p.text;
        best.line = member.d().sel.line;
        best.col = member.d().sel.col;
        for (int l = member.d().sel.line; l <= member.d().sel.line + 8 && l < static_cast<int>(doc.lines.size()); l++) {
            for (const Token &t : doc.Tokens(l)) {
                if (IsName(t) && IEquals(NameText(t), name) && (l > member.d().sel.line || t.col > member.d().sel.col)) {
                    best.line = l;
                    best.col = t.col;
                    return best;
                }
            }
        }
        return best;
    }
    return best;
}

// The type of a value, as far as declarations say.
struct TypeCtx {
    Ref type;                // a type declaration
    std::string type_text;   // its name as written (also when not declared anywhere)
    bool is_static = false;  // the type itself (`DataFrame.`), not an instance
    std::string ns;          // a namespace (`Datamunge.`)
    bool is_ns = false;
};

struct Resolved {
    Ref decl;       // what the last segment names (when a declaration)
    Local local;    // ... or a local variable / parameter
    TypeCtx value;  // the type of its value
    bool ok = false;
};

TypeCtx TypeOfDecl(const VbLspDocument &doc, const Ref &r) {
    TypeCtx c;
    const Decl &d = r.d();
    if (IsTypeKind(d.kind)) {
        c.type = r;
        c.type_text = d.name;
        c.is_static = true;
        return c;
    }
    if (d.kind == DK::Namespace) {
        c.is_ns = true;
        c.ns = d.qualified;
        return c;
    }
    if ((d.kind == DK::EnumMember || d.kind == DK::Constructor) && d.parent >= 0) {
        c.type = {r.file, d.parent};
        c.type_text = c.type.d().name;
        return c;
    }
    c.type_text = d.type;
    if (!d.type.empty()) c.type = TypeNamed(doc, d.type);
    return c;
}

Resolved ResolveChain(const VbLspDocument &doc, int line, const std::vector<Seg> &segs, int depth);

TypeCtx TypeOfLocal(const VbLspDocument &doc, const Local &loc, int depth) {
    TypeCtx c;
    if (!loc.type.empty()) {
        c.type_text = loc.type;
        c.type = TypeNamed(doc, loc.type);
        return c;
    }
    if (loc.init.empty() || depth > 8) return c;
    std::string cast;
    const std::vector<Seg> segs = ChainForward(loc.init, &cast);
    if (!cast.empty()) {
        c.type_text = cast;
        c.type = TypeNamed(doc, cast);
        return c;
    }
    if (segs.empty()) {
        if (loc.init.size() == 1) {  // literals
            const Token &t = loc.init[0];
            if (t.kind == TokKind::String) {
                c.type_text = t.text[0] == '#' ? "Date" : (t.text.back() == 'c' || t.text.back() == 'C') ? "Char" : "String";
            } else if (t.kind == TokKind::Number) {
                c.type_text = t.text.find('.') != std::string_view::npos ? "Double" : "Integer";
            } else if (IsKw(t, "True") || IsKw(t, "False")) {
                c.type_text = "Boolean";
            }
        }
        return c;
    }
    const Resolved r = ResolveChain(doc, loc.line, segs, depth + 1);
    if (!r.ok) return c;
    TypeCtx v = r.value;
    if (segs.size() == 1 && segs[0].is_new) v.is_static = false;
    if (v.is_static && !(segs.back().is_new)) return v;  // `Dim t = SomeType` is unusual; keep it as is
    v.is_static = false;
    return v;
}

Resolved ResolveChain(const VbLspDocument &doc, int line, const std::vector<Seg> &segs, int depth) {
    Resolved res;
    if (segs.empty() || depth > 10) return res;
    TypeCtx cur;
    const Seg &s0 = segs[0];
    const Ref enclosing_type = Enclosing(doc, line, IsTypeWithMembers);
    if (s0.is_new) {
        const Ref t = TypeNamed(doc, s0.name);
        cur.type = t;
        cur.type_text = s0.name;
        res.decl = t;
        if (t.ok()) {
            const std::vector<Ref> ctors = MembersNamed(doc, t, "New");
            if (!ctors.empty()) res.decl = ctors[0];
        }
    } else if (IEquals(s0.name, "Me") || IEquals(s0.name, "MyClass")) {
        cur.type = enclosing_type;
        if (enclosing_type.ok()) cur.type_text = enclosing_type.d().name;
    } else if (IEquals(s0.name, "MyBase")) {
        if (enclosing_type.ok() && !enclosing_type.d().bases.empty()) {
            cur.type_text = enclosing_type.d().bases[0];
            cur.type = TypeNamed(doc, cur.type_text);
        }
    } else if (IEquals(s0.name, "Global")) {
        cur.is_ns = true;
    } else {
        const Local loc = FindLocal(doc, line, s0.name);
        if (loc.found) {
            res.local = loc;
            cur = TypeOfLocal(doc, loc, depth);
        } else {
            // A member of the enclosing type (or its bases), a type, a module member, a namespace.
            Ref hit;
            if (enclosing_type.ok()) {
                const std::vector<Ref> ms = MembersNamed(doc, enclosing_type, s0.name);
                if (!ms.empty()) hit = ms[0];
            }
            if (!hit.ok()) {
                const std::vector<Ref> named = Named(doc, s0.name);
                for (const Ref &r : named) {
                    if (IsTypeKind(r.d().kind)) {
                        hit = r;
                        break;
                    }
                }
                for (size_t k = 0; !hit.ok() && k < named.size(); k++) {
                    if (named[k].d().container_kind == DK::Module) hit = named[k];
                }
                for (size_t k = 0; !hit.ok() && k < named.size(); k++) {
                    if (named[k].d().kind == DK::Namespace && named[k].d().container.empty()) hit = named[k];
                }
            }
            if (hit.ok()) {
                res.decl = hit;
                cur = TypeOfDecl(doc, hit);
            } else {
                // The first part of a dotted namespace: `Datamunge` of `Namespace Datamunge.Plot`.
                for (const FileDecls *f : Files(doc)) {
                    for (const Decl &d : f->decls) {
                        if (d.kind == DK::Namespace &&
                            StartsWithI(d.qualified + ".", s0.name + ".")) {
                            cur.is_ns = true;
                            cur.ns = d.qualified.substr(0, s0.name.size());
                            break;
                        }
                    }
                    if (cur.is_ns) break;
                }
                if (!cur.is_ns) return res;
            }
        }
    }
    for (size_t k = 1; k < segs.size(); k++) {
        const Seg &s = segs[k];
        res.local = Local();
        Ref hit;
        if (cur.type.ok()) {
            const std::vector<Ref> ms = MembersNamed(doc, cur.type, s.name);
            if (!ms.empty()) hit = ms[0];
        } else if (cur.is_ns) {
            for (const Ref &r : InContainer(doc, cur.ns)) {
                if (IEquals(r.d().name, s.name)) {
                    hit = r;
                    break;
                }
            }
            if (!hit.ok()) {
                const std::string q = cur.ns.empty() ? s.name : cur.ns + "." + s.name;
                bool deeper = false;
                for (const FileDecls *f : Files(doc)) {
                    for (const Decl &d : f->decls) {
                        if (d.kind == DK::Namespace && StartsWithI(d.qualified + ".", q + ".")) {
                            deeper = true;
                            break;
                        }
                    }
                    if (deeper) break;
                }
                if (deeper) {
                    cur = TypeCtx();
                    cur.is_ns = true;
                    cur.ns = q;
                    res.decl = Ref();
                    continue;
                }
            }
        }
        if (!hit.ok()) return Resolved();
        res.decl = hit;
        cur = TypeOfDecl(doc, hit);
    }
    res.value = cur;
    res.ok = res.decl.ok() || res.local.found || cur.type.ok() || cur.is_ns || !cur.type_text.empty();
    return res;
}

// --- Presentation ---------------------------------------------------------------------------------

std::string DeclMarkdown(const Decl &d) {
    std::string md = "```vb\n" + d.signature + "\n```";
    if (!d.container.empty() && d.kind != DK::Namespace) {
        md += "\n\n" + std::string(KindWord(d.kind)) + " in `" + d.container + "`";
    }
    const std::string doc = RenderDoc(d.doc);
    if (!doc.empty()) md += "\n\n" + doc;
    return md;
}

std::string ParamDoc(const Decl &member, const std::string &name) {
    for (const auto &p : SplitDoc(member.doc).params) {
        if (IEquals(p.first, name)) return p.second;
    }
    return std::string();
}

int TokenAt(const std::vector<Token> &toks, int col) {
    for (size_t i = 0; i < toks.size(); i++) {
        const Token &t = toks[i];
        const int end = t.col + static_cast<int>(t.text.size());
        if (col < t.col || col > end) continue;
        if (col == end && i + 1 < toks.size() && toks[i + 1].col == col && IsName(toks[i + 1])) {
            return static_cast<int>(i + 1);
        }
        if (col == end && !(IsName(t) || t.kind == TokKind::Keyword)) continue;
        return static_cast<int>(i);
    }
    return -1;
}

// What the name at (line, col) refers to.
struct AtCursor {
    Resolved r;
    int tok = -1;
    std::vector<Seg> segs;
};

AtCursor ResolveAt(const VbLspDocument &doc, int line, int col) {
    AtCursor at;
    const std::vector<Token> &toks = doc.Tokens(line);
    at.tok = TokenAt(toks, col);
    if (at.tok < 0 || !IsName(toks[static_cast<size_t>(at.tok)])) return at;
    const Token &t = toks[static_cast<size_t>(at.tok)];
    // A declaration's own name.
    const FileDecls *f = doc.decls.get();
    auto range = f->by_name.equal_range(Lower(NameText(t)));
    for (auto it = range.first; it != range.second; ++it) {
        const Decl &d = f->decls[static_cast<size_t>(it->second)];
        if (d.sel.line == line && d.sel.col == t.col) {
            at.r.decl = {f, it->second};
            at.r.ok = true;
            return at;
        }
    }
    at.segs = ChainBackward(toks, at.tok);
    if (at.segs.empty()) return at;
    if (at.tok + 1 < static_cast<int>(toks.size()) && IsOp(toks[static_cast<size_t>(at.tok + 1)], "(")) {
        at.segs.back().call = true;
    }
    // A `.Name` of a With block or an object initializer: the receiver is not written here.
    if (at.segs.size() == 1 && !at.segs[0].is_new && at.tok > 0 && IsDot(toks[static_cast<size_t>(at.tok - 1)])) return at;
    at.r = ResolveChain(doc, line, at.segs, 0);
    return at;
}

const char *const kKeywords[] = {
    "AddHandler", "AddressOf", "AndAlso", "As", "Boolean", "ByRef", "ByVal", "Byte", "Case", "Catch", "Char",
    "Class", "Const", "Continue", "CType", "Date", "Decimal", "Declare", "Delegate", "Dim", "DirectCast", "Do",
    "Double", "Each", "Else", "ElseIf", "End", "Enum", "Event", "Exit", "False", "Finally", "For", "Friend",
    "Function", "Get", "GetType", "Handles", "If", "Implements", "Imports", "In", "Inherits", "Integer",
    "Interface", "Is", "IsNot", "Like", "Long", "Loop", "Me", "Mod", "Module", "MustInherit", "MustOverride",
    "MyBase", "NameOf", "Namespace", "New", "Next", "Not", "Nothing", "NotInheritable", "Object", "Of",
    "Optional", "OrElse", "Overloads", "Overridable", "Overrides", "ParamArray", "Partial", "Private",
    "Property", "Protected", "Public", "RaiseEvent", "ReadOnly", "ReDim", "Return", "Select", "Set", "Shadows",
    "Shared", "Short", "Single", "Static", "Step", "String", "Structure", "Sub", "SyncLock", "Then", "Throw",
    "To", "True", "Try", "TryCast", "TypeOf", "Using", "When", "While", "With", "WithEvents", "WriteOnly",
    "Async", "Await", "Iterator", "Yield", "From", "Where", "Order", "By", "Group", "Into", "Aggregate",
};

VbLspKind CompletionKind(DK k) {
    switch (k) {
    case DK::Namespace: return VbLspKind::Module;
    case DK::Class: return VbLspKind::Class;
    case DK::Structure: return VbLspKind::Struct;
    case DK::Module: return VbLspKind::Module;
    case DK::Interface: return VbLspKind::Interface;
    case DK::Enum: return VbLspKind::Enum;
    case DK::EnumMember: return VbLspKind::EnumMember;
    case DK::Sub:
    case DK::Function:
    case DK::Declare:
    case DK::Operator: return VbLspKind::Method;
    case DK::Constructor: return VbLspKind::Constructor;
    case DK::Property: return VbLspKind::Property;
    case DK::Field: return VbLspKind::Field;
    case DK::Const: return VbLspKind::Constant;
    case DK::Event: return VbLspKind::Event;
    case DK::Delegate: return VbLspKind::Class;
    }
    return VbLspKind::Text;
}

VbLspSymbolKind SymbolKind(DK k) {
    switch (k) {
    case DK::Namespace: return VbLspSymbolKind::Namespace;
    case DK::Class: return VbLspSymbolKind::Class;
    case DK::Structure: return VbLspSymbolKind::Struct;
    case DK::Module: return VbLspSymbolKind::Module;
    case DK::Interface: return VbLspSymbolKind::Interface;
    case DK::Enum: return VbLspSymbolKind::Enum;
    case DK::EnumMember: return VbLspSymbolKind::EnumMember;
    case DK::Sub:
    case DK::Function:
    case DK::Declare: return VbLspSymbolKind::Method;
    case DK::Operator: return VbLspSymbolKind::Operator;
    case DK::Constructor: return VbLspSymbolKind::Constructor;
    case DK::Property: return VbLspSymbolKind::Property;
    case DK::Field: return VbLspSymbolKind::Field;
    case DK::Const: return VbLspSymbolKind::Constant;
    case DK::Event: return VbLspSymbolKind::Event;
    case DK::Delegate: return VbLspSymbolKind::Class;
    }
    return VbLspSymbolKind::Variable;
}

}  // namespace

// --- Public API ---------------------------------------------------------------------------------

std::shared_ptr<const VbLspDocument> VbLspAnalyze(const std::vector<std::string> &lines, const std::string &path) {
    auto doc = std::make_shared<VbLspDocument>();
    doc->lines = lines;
    if (doc->lines.empty()) doc->lines.emplace_back();
    for (std::string &l : doc->lines) {
        if (!l.empty() && l.back() == '\r') l.pop_back();
    }
    doc->text = JoinLines(doc->lines);
    doc->path = path.empty() ? std::string() : Canonical(path);
    doc->line_tokens.assign(doc->lines.size(), {});
    doc->lexed.assign(doc->lines.size(), 0);
    doc->tree = ts_parser_parse_string(Parser(), nullptr, doc->text.data(), static_cast<uint32_t>(doc->text.size()));
    if (doc->tree) {
        doc->decls = ExtractDecls(doc->path, doc->text, doc->lines, ts_tree_root_node(doc->tree));
    } else {
        doc->decls = std::make_shared<FileDecls>();
    }
    return doc;
}

void VbLspSetWorkspace(const std::vector<std::string> &roots) {
    auto &index = IndexFiles();
    index.clear();
    std::vector<std::string> all_roots = roots;
    if (const char *env = std::getenv("MEP_VB_PATH")) {
        const std::string s = env;
        size_t start = 0;
        for (size_t i = 0; i <= s.size(); i++) {
            if (i == s.size() || s[i] == ':') {
                if (i > start) all_roots.push_back(s.substr(start, i - start));
                start = i + 1;
            }
        }
    }
    std::vector<std::string> files;
    std::set<std::string> seen_roots;
    for (const std::string &r : all_roots) {
        if (r.empty()) continue;
        const std::string c = Canonical(r);
        if (!seen_roots.insert(c).second) continue;
        std::error_code ec;
        if (fs::is_directory(c, ec)) {
            ScanDir(c, &files);
        } else if (fs::is_regular_file(c, ec)) {
            files.push_back(c);
        }
    }
    for (const std::string &f : files) {
        const std::string c = Canonical(f);
        if (index.count(c)) continue;
        auto fd = ReadAndExtract(c);
        if (!fd) continue;
        fd->path = c;
        index[c] = fd;
    }
}

void VbLspIndexFile(const std::string &path) {
    const std::string c = Canonical(path);
    auto fd = ReadAndExtract(c);
    if (!fd) return;
    fd->path = c;
    IndexFiles()[c] = fd;
}

size_t VbLspIndexSize() {
    size_t n = 0;
    for (const auto &kv : IndexFiles()) n += kv.second->decls.size();
    return n;
}

std::string VbLspDocFor(const std::string &name_in, const VbLspDocument *doc) {
    std::string name = Trim(name_in);
    if (StartsWithI(name, "Global.")) name = name.substr(7);
    const size_t paren = name.find('(');
    if (paren != std::string::npos) name = name.substr(0, paren);
    if (name.empty()) return std::string();
    std::vector<const FileDecls *> files;
    if (doc) files.push_back(doc->decls.get());
    for (const auto &kv : IndexFiles()) {
        if (doc && !doc->path.empty() && kv.first == doc->path) continue;
        files.push_back(kv.second.get());
    }
    const size_t dot = name.rfind('.');
    const std::string simple = dot == std::string::npos ? name : name.substr(dot + 1);
    std::vector<Ref> hits;
    std::set<std::string> seen;
    for (const Ref &r : Lookup(files, false, simple)) {
        const Decl &d = r.d();
        if (!EndsWithParts(d.qualified, name)) continue;
        if (!seen.insert(Lower(d.qualified) + "\n" + d.signature).second) continue;
        hits.push_back(r);
    }
    std::stable_sort(hits.begin(), hits.end(), [](const Ref &a, const Ref &b) {
        const bool ta = IsTypeKind(a.d().kind) || a.d().kind == DK::Namespace;
        const bool tb = IsTypeKind(b.d().kind) || b.d().kind == DK::Namespace;
        return ta && !tb;
    });
    std::string out;
    int shown = 0;
    std::set<std::string> listed;  // namespaces are listed once, however many blocks open them
    for (const Ref &r : hits) {
        const Decl &d = r.d();
        if (d.kind == DK::Namespace && !listed.insert(Lower(d.qualified)).second) continue;
        if (++shown > 20) break;
        if (!out.empty()) out += "\n\n---\n\n";
        out += "## " + d.qualified + "\n\n" + DeclMarkdown(d);
        if (IsTypeKind(d.kind) || d.kind == DK::Namespace) {
            std::vector<std::pair<std::string, std::string>> rows;
            std::set<std::string> member_seen;
            for (const Ref &m : Lookup(files, true, d.qualified)) {
                if (!member_seen.insert(m.d().signature).second) continue;
                rows.emplace_back(m.d().signature, FirstSentence(m.d().doc));
            }
            if (!rows.empty()) {
                out += "\n\n**Members**\n";
                for (const auto &row : rows) out += "\n- `" + row.first + "`" + (row.second.empty() ? "" : ": " + row.second);
            }
        }
    }
    return out;
}

std::vector<VbLspOutlineRow> VbLspOutline(const VbLspDocument &doc) {
    std::vector<VbLspOutlineRow> rows;
    for (const Decl &d : doc.decls->decls) {
        VbLspOutlineRow r;
        r.kind = KindWord(d.kind);
        r.name = d.name;
        r.qualified = d.qualified;
        r.signature = d.signature;
        r.summary = FirstSentence(d.doc);
        r.line = d.sel.line;
        r.depth = d.depth;
        rows.push_back(r);
    }
    return rows;
}

std::vector<VbLspDiagnostic> VbLspDiagnostics(const VbLspDocument &doc) {
    std::vector<VbLspDiagnostic> out;
    if (!doc.tree) return out;
    std::function<void(TSNode, int)> walk = [&](TSNode n, int depth) {
        if (out.size() >= 100 || depth > 500) return;
        if (ts_node_is_missing(n)) {
            VbLspDiagnostic d;
            const TSPoint p = ts_node_start_point(n);
            d.range = {static_cast<int>(p.row), static_cast<int>(p.column), static_cast<int>(p.row),
                       static_cast<int>(p.column)};
            d.code = "missing";
            d.message = std::string("syntax error: missing ") + ts_node_type(n);
            out.push_back(d);
            return;
        }
        if (ts_node_is_error(n)) {
            VbLspDiagnostic d;
            const TSPoint a = ts_node_start_point(n), b = ts_node_end_point(n);
            d.range = {static_cast<int>(a.row), static_cast<int>(a.column), static_cast<int>(b.row),
                       static_cast<int>(b.column)};
            const std::string &l = doc.lines[std::min<size_t>(a.row, doc.lines.size() - 1)];
            if (d.range.end_line > d.range.line) {  // underline the first line only
                d.range.end_line = d.range.line;
                d.range.end_col = static_cast<int>(l.size());
            }
            d.code = "syntax-error";
            std::string near = Trim(l.substr(std::min<size_t>(a.column, l.size()), 30));
            d.message = near.empty() ? "syntax error" : "syntax error near `" + near + "`";
            out.push_back(d);
            return;
        }
        if (!ts_node_has_error(n)) return;
        const uint32_t count = ts_node_child_count(n);
        for (uint32_t i = 0; i < count; i++) walk(ts_node_child(n, i), depth + 1);
    };
    walk(ts_tree_root_node(doc.tree), 0);
    return out;
}

std::string VbLspFormatDiagnostic(const std::string &path, const VbLspDiagnostic &d) {
    const char *sev = d.severity == VbLspSeverity::Error         ? "error"
                      : d.severity == VbLspSeverity::Warning     ? "warning"
                      : d.severity == VbLspSeverity::Information ? "info"
                                                                 : "hint";
    return path + ":" + std::to_string(d.range.line + 1) + ":" + std::to_string(d.range.col + 1) + ": " + sev + ": " +
           d.message + " [" + d.code + "]";
}

bool VbLspDiagnosticFails(const VbLspDiagnostic &d) {
    return d.severity == VbLspSeverity::Error || d.severity == VbLspSeverity::Warning;
}

std::vector<VbLspCompletionItem> VbLspCompletions(const VbLspDocument &doc, int line, int col) {
    std::vector<VbLspCompletionItem> items;
    if (line < 0 || static_cast<size_t>(line) >= doc.lines.size()) return items;
    const std::string &text = doc.lines[static_cast<size_t>(line)];
    col = std::max(0, std::min<int>(col, static_cast<int>(text.size())));
    int start = col;
    while (start > 0 && IsIdentChar(static_cast<unsigned char>(text[static_cast<size_t>(start - 1)]))) start--;
    const std::string prefix = text.substr(static_cast<size_t>(start), static_cast<size_t>(col - start));
    for (const Token &t : doc.Tokens(line)) {  // in a comment or a string: nothing
        const int end = t.col + static_cast<int>(t.text.size());
        if (t.kind == TokKind::Comment && t.col < col) return items;
        if (t.kind == TokKind::String && t.col < col && col < end) return items;
    }
    std::set<std::string> seen;
    auto add = [&](const std::string &label, VbLspKind kind, const std::string &detail, const std::string &doc_md) {
        if (label.empty() || !StartsWithI(label, prefix)) return;
        if (!seen.insert(Lower(label)).second) return;
        VbLspCompletionItem it;
        it.label = label;
        it.insert_text = label;
        it.kind = kind;
        it.detail = detail;
        it.documentation = doc_md;
        it.replace_start = start;
        it.replace_end = col;
        items.push_back(std::move(it));
    };
    auto add_decl = [&](const Decl &d) {
        if (d.kind == DK::Constructor || d.kind == DK::Operator) return;
        add(d.name, CompletionKind(d.kind), d.signature, RenderDoc(d.doc));
    };
    if (start > 0 && (text[static_cast<size_t>(start - 1)] == '.' || text[static_cast<size_t>(start - 1)] == '!')) {
        // Members of the receiver.
        std::vector<Token> before = vbfmt::Lex(std::string_view(text).substr(0, static_cast<size_t>(start - 1)));
        before.erase(std::remove_if(before.begin(), before.end(),
                                    [](const Token &t) { return t.kind == TokKind::Newline; }),
                     before.end());
        if (before.empty()) return items;
        std::vector<Seg> segs;
        if (IsOp(before.back(), ")")) {
            const int k = MatchOpen(before, static_cast<int>(before.size()) - 1);
            if (k <= 0 || !IsName(before[static_cast<size_t>(k - 1)])) return items;
            segs = ChainBackward(before, k - 1);
            if (!segs.empty()) segs.back().call = true;
        } else if (IsName(before.back())) {
            segs = ChainBackward(before, static_cast<int>(before.size()) - 1);
        }
        if (segs.empty()) return items;
        const Resolved r = ResolveChain(doc, line, segs, 0);
        if (r.value.type.ok()) {
            const DK tk = r.value.type.d().kind;
            for (const Ref &m : MembersOf(doc, r.value.type)) {
                // `Type.` lists shared members, nested types and enum members; an instance its members.
                if (r.value.is_static && tk != DK::Module && !m.d().shared) continue;
                add_decl(m.d());
            }
        } else if (r.value.is_ns) {
            const std::string ns = r.value.ns;
            for (const Ref &m : InContainer(doc, ns)) add_decl(m.d());
            for (const FileDecls *f : Files(doc)) {  // deeper namespace parts
                for (const Decl &d : f->decls) {
                    if (d.kind != DK::Namespace) continue;
                    if (!ns.empty() && !StartsWithI(d.qualified, ns + ".")) continue;
                    const std::string rest = ns.empty() ? d.qualified : d.qualified.substr(ns.size() + 1);
                    add(rest.substr(0, rest.find('.')), VbLspKind::Module, "Namespace", "");
                }
            }
        }
        return items;
    }
    // Locals and parameters above, in the enclosing member.
    const Ref member = Enclosing(doc, line, IsMethodLike);
    if (member.ok()) {
        for (const Param &p : member.d().params) add(p.name, VbLspKind::Variable, p.text, "");
        for (int l = line; l > member.d().range.line; l--) {
            const std::vector<Token> &toks = doc.Tokens(l);
            for (size_t s = 0; s < toks.size(); s++) {
                if (s > 0 && !IsOp(toks[s - 1], ":")) continue;
                Declarators(toks, s, l, [&](const Local &loc) {
                    if (l == line && loc.col <= col && col <= loc.col + static_cast<int>(loc.name.size())) return;
                    add(loc.name, VbLspKind::Variable, loc.type.empty() ? "Dim " + loc.name : "Dim " + loc.name + " As " + loc.type, "");
                });
            }
        }
    }
    // Members of the enclosing type.
    const Ref type = Enclosing(doc, line, IsTypeWithMembers);
    if (type.ok()) {
        for (const Ref &m : MembersOf(doc, type)) add_decl(m.d());
    }
    // Types, module members and namespaces everywhere.
    for (const FileDecls *f : Files(doc)) {
        for (const Decl &d : f->decls) {
            if (IsTypeKind(d.kind) || d.container_kind == DK::Module) add_decl(d);
            if (d.kind == DK::Namespace) add(d.qualified.substr(0, d.qualified.find('.')), VbLspKind::Module, "Namespace", "");
        }
        if (items.size() > 2000) break;
    }
    if (!prefix.empty()) {
        for (const char *k : kKeywords) add(k, VbLspKind::Keyword, "keyword", "");
        // Words of the document near the cursor.
        const int lo = std::max(0, line - 3000);
        const int hi = std::min<int>(static_cast<int>(doc.lines.size()) - 1, line + 3000);
        for (int l = lo; l <= hi && items.size() < 3000; l++) {
            for (const Token &t : doc.Tokens(l)) {
                if (t.kind != TokKind::Identifier || (l == line && t.col == start)) continue;
                add(NameText(t), VbLspKind::Text, "", "");
            }
        }
    }
    return items;
}

VbLspHoverInfo VbLspHover(const VbLspDocument &doc, int line, int col) {
    VbLspHoverInfo info;
    if (line < 0 || static_cast<size_t>(line) >= doc.lines.size()) return info;
    const AtCursor at = ResolveAt(doc, line, col);
    if (at.tok < 0) return info;
    const Token &t = doc.Tokens(line)[static_cast<size_t>(at.tok)];
    info.range = {line, t.col, line, t.col + static_cast<int>(t.text.size())};
    if (!at.r.ok) return info;
    if (at.r.local.found) {
        const Local &loc = at.r.local;
        std::string type = loc.type;
        if (type.empty()) type = at.r.value.type.ok() ? at.r.value.type.d().name : at.r.value.type_text;
        std::string md;
        if (loc.parameter) {
            md = "```vb\n(parameter) " + loc.param_text + "\n```";
            const Ref member = Enclosing(doc, line, IsMethodLike);
            if (member.ok()) {
                const std::string pd = ParamDoc(member.d(), loc.name);
                if (!pd.empty()) md += "\n\n" + pd;
            }
        } else {
            md = "```vb\nDim " + loc.name + (type.empty() ? "" : " As " + type) + "\n```";
        }
        if (at.r.value.type.ok()) {
            const std::string summary = FirstSentence(at.r.value.type.d().doc);
            md += "\n\n`" + at.r.value.type.d().qualified + "`" + (summary.empty() ? "" : ": " + summary);
        }
        info.text = md;
        info.found = true;
        return info;
    }
    if (at.r.decl.ok()) {
        const Decl &d = at.r.decl.d();
        info.text = DeclMarkdown(d);
        if (IsMethodLike(d.kind) || d.kind == DK::Declare) {
            int overloads = 0;
            for (const Ref &r : InContainer(doc, d.container)) {
                if (IEquals(r.d().name, d.name) && r.d().signature != d.signature) overloads++;
            }
            if (overloads > 0) {
                info.text += "\n\n(+" + std::to_string(overloads) + " overload" + (overloads > 1 ? "s" : "") + ")";
            }
        }
        info.found = true;
        return info;
    }
    if (at.r.value.is_ns) {
        info.text = "```vb\nNamespace " + at.r.value.ns + "\n```";
        info.found = true;
    }
    return info;
}

VbLspSignatureHelp VbLspSignatureAt(const VbLspDocument &doc, int line, int col) {
    VbLspSignatureHelp sh;
    if (line < 0 || static_cast<size_t>(line) >= doc.lines.size()) return sh;
    // The tokens before the cursor: this line's and up to 10 lines' above (multi-line calls).
    std::vector<Token> toks;
    std::vector<int> tok_line;
    for (int l = std::max(0, line - 10); l <= line; l++) {
        for (const Token &t : doc.Tokens(l)) {
            if (l == line && t.col >= col) break;
            if (t.kind == TokKind::Comment || t.kind == TokKind::Continuation) continue;
            toks.push_back(t);
            tok_line.push_back(l);
        }
    }
    int depth = 0, commas = 0, open = -1;
    for (int i = static_cast<int>(toks.size()) - 1; i >= 0; i--) {
        const Token &t = toks[static_cast<size_t>(i)];
        if (IsOp(t, ")") || IsOp(t, "}")) {
            depth++;
        } else if (IsOp(t, "{")) {
            if (depth == 0) return sh;
            depth--;
        } else if (IsOp(t, "(")) {
            if (depth == 0) {
                open = i;
                break;
            }
            depth--;
        } else if (IsOp(t, ",") && depth == 0) {
            commas++;
        }
    }
    if (open <= 0 || !IsName(toks[static_cast<size_t>(open - 1)])) return sh;
    // The callee's chain, from the tokens of its own line.
    const int name_line = tok_line[static_cast<size_t>(open - 1)];
    std::vector<Token> line_toks;
    int offset = -1;
    for (size_t i = 0; i < toks.size(); i++) {
        if (tok_line[i] != name_line) continue;
        if (offset < 0) offset = static_cast<int>(i);
        line_toks.push_back(toks[i]);
    }
    std::vector<Seg> segs = ChainBackward(line_toks, open - 1 - offset);
    if (segs.empty()) return sh;
    segs.back().call = true;
    const Resolved r = ResolveChain(doc, name_line, segs, 0);
    std::vector<Ref> candidates;
    if (segs.size() == 1 && segs[0].is_new) {
        if (r.value.type.ok()) candidates = MembersNamed(doc, r.value.type, "New");
    } else if (r.decl.ok()) {
        const Decl &d = r.decl.d();
        if (!(IsMethodLike(d.kind) || d.kind == DK::Declare || d.kind == DK::Delegate)) return sh;
        for (const Ref &c : InContainer(doc, d.container)) {
            if (IEquals(c.d().name, d.name) && (IsMethodLike(c.d().kind) || c.d().kind == DK::Declare)) {
                candidates.push_back(c);
            }
        }
        if (candidates.empty()) candidates.push_back(r.decl);
    }
    if (candidates.empty()) return sh;
    Ref pick = candidates[0];
    for (const Ref &c : candidates) {
        if (static_cast<int>(c.d().params.size()) > commas) {
            pick = c;
            break;
        }
    }
    const Decl &d = pick.d();
    const std::string type_name = d.container.substr(d.container.rfind('.') == std::string::npos ? 0 : d.container.rfind('.') + 1);
    std::string label = (d.kind == DK::Constructor ? "New " + type_name : d.name) + "(";
    for (size_t i = 0; i < d.params.size(); i++) {
        if (i) label += ", ";
        sh.params.push_back(d.params[i].text);
        label += d.params[i].text;
    }
    label += ")";
    if (!d.type.empty()) label += " As " + d.type;
    sh.label = label;
    sh.active_param = std::min<int>(commas, std::max<int>(0, static_cast<int>(d.params.size()) - 1));
    std::string docmd = SplitDoc(d.doc).summary;
    if (commas < static_cast<int>(d.params.size())) {
        const std::string &pname = d.params[static_cast<size_t>(commas)].name;
        const std::string pd = ParamDoc(d, pname);
        if (!pd.empty()) docmd += (docmd.empty() ? "" : "\n\n") + std::string("`") + pname + "`: " + pd;
    }
    sh.documentation = docmd;
    sh.found = true;
    return sh;
}

std::vector<VbLspLocation> VbLspDefinition(const VbLspDocument &doc, int line, int col) {
    std::vector<VbLspLocation> out;
    const AtCursor at = ResolveAt(doc, line, col);
    if (!at.r.ok) return out;
    if (at.r.local.found) {
        const Local &loc = at.r.local;
        out.push_back({"", {loc.line, loc.col, loc.line, loc.col + static_cast<int>(loc.name.size())}});
        return out;
    }
    if (at.r.decl.ok()) {
        const Ref &r = at.r.decl;
        out.push_back({r.file == doc.decls.get() ? std::string() : r.file->path, r.d().sel});
    }
    return out;
}

std::vector<VbLspReference> VbLspReferences(const VbLspDocument &doc, int line, int col) {
    std::vector<VbLspReference> out;
    const std::vector<Token> &toks = doc.Tokens(line);
    const int tok = TokenAt(toks, col);
    if (tok < 0 || toks[static_cast<size_t>(tok)].kind != TokKind::Identifier) return out;
    const std::string name = NameText(toks[static_cast<size_t>(tok)]);
    std::set<std::pair<int, int>> defs;
    auto range = doc.decls->by_name.equal_range(Lower(name));
    for (auto it = range.first; it != range.second; ++it) {
        const Decl &d = doc.decls->decls[static_cast<size_t>(it->second)];
        defs.insert({d.sel.line, d.sel.col});
    }
    // A local: only within its member; anything else: the whole document.
    int lo = 0, hi = static_cast<int>(doc.lines.size()) - 1;
    const bool member_access = tok > 0 && IsDot(toks[static_cast<size_t>(tok - 1)]);
    const Local loc = member_access ? Local() : FindLocal(doc, line, name);
    if (loc.found) {
        defs.insert({loc.line, loc.col});
        const Ref member = Enclosing(doc, line, IsMethodLike);
        if (member.ok()) {
            lo = member.d().range.line;
            hi = member.d().range.end_line;
        }
    }
    for (int l = lo; l <= hi; l++) {
        const std::vector<Token> &lt = doc.Tokens(l);
        for (size_t i = 0; i < lt.size(); i++) {
            const Token &t = lt[i];
            if (t.kind != TokKind::Identifier || !IEquals(NameText(t), name)) continue;
            if (loc.found && i > 0 && IsDot(lt[i - 1])) continue;  // x.Name is not the local Name
            VbLspReference r;
            r.range = {l, t.col, l, t.col + static_cast<int>(t.text.size())};
            r.is_definition = defs.count({l, t.col}) > 0;
            out.push_back(r);
        }
    }
    return out;
}

VbLspRenameTarget VbLspPrepareRename(const VbLspDocument &doc, int line, int col) {
    VbLspRenameTarget t;
    const std::vector<Token> &toks = doc.Tokens(line);
    const int tok = TokenAt(toks, col);
    if (tok < 0 || toks[static_cast<size_t>(tok)].kind != TokKind::Identifier) return t;
    const Token &k = toks[static_cast<size_t>(tok)];
    t.found = true;
    t.range = {line, k.col, line, k.col + static_cast<int>(k.text.size())};
    t.placeholder = NameText(k);
    return t;
}

std::vector<VbLspTextEdit> VbLspRename(const VbLspDocument &doc, int line, int col, const std::string &new_name,
                                       std::string *error) {
    std::vector<VbLspTextEdit> edits;
    bool valid = !new_name.empty() && (std::isalpha(static_cast<unsigned char>(new_name[0])) || new_name[0] == '_');
    for (char c : new_name) valid = valid && IsIdentChar(static_cast<unsigned char>(c));
    if (!valid) {
        *error = "not a Visual Basic identifier: " + new_name;
        return edits;
    }
    if (vbfmt::ReservedKeyword(new_name)) {
        *error = new_name + " is a reserved keyword (write [" + new_name + "] to use it as a name)";
        return edits;
    }
    for (const VbLspReference &r : VbLspReferences(doc, line, col)) {
        bool escaped = false;
        for (const Token &t : doc.Tokens(r.range.line)) {
            if (t.col == r.range.col) escaped = !t.text.empty() && t.text[0] == '[';
        }
        edits.push_back({r.range, escaped ? "[" + new_name + "]" : new_name});
    }
    if (edits.empty()) *error = "nothing to rename here";
    return edits;
}

std::vector<VbLspSymbol> VbLspSymbols(const VbLspDocument &doc) {
    std::vector<VbLspSymbol> out;
    for (const Decl &d : doc.decls->decls) {
        VbLspSymbol s;
        s.name = d.name;
        s.detail = d.signature;
        s.kind = SymbolKind(d.kind);
        s.range = d.range;
        s.sel_range = d.sel;
        s.parent = d.parent;
        out.push_back(s);
    }
    return out;
}

std::vector<VbLspFold> VbLspFolds(const VbLspDocument &doc) {
    std::vector<VbLspFold> out;
    if (doc.tree) {
        static const std::set<std::string> kBlocks = {
            "namespace_block", "class_block", "structure_block", "module_block", "interface_block", "enum_block",
            "method_block", "property_block", "accessor_block", "event_block", "operator_block", "if_block",
            "select_block", "case_clause", "for_block", "for_each_block", "while_block", "do_block", "try_block",
            "using_block", "with_block", "synclock_block", "lambda_expression", "collection_initializer",
            "object_initializer"};
        std::function<void(TSNode, int)> walk = [&](TSNode n, int depth) {
            if (depth > 300) return;
            const TSPoint a = ts_node_start_point(n), b = ts_node_end_point(n);
            if (b.row <= a.row) return;
            if (kBlocks.count(ts_node_type(n))) {
                int end = static_cast<int>(b.row);
                if (b.column == 0) end--;
                // Keep the closing `End ...` line visible.
                if (end - 1 > static_cast<int>(a.row)) out.push_back({static_cast<int>(a.row), end - 1, ""});
            }
            const uint32_t count = ts_node_named_child_count(n);
            for (uint32_t i = 0; i < count; i++) walk(ts_node_named_child(n, i), depth + 1);
        };
        walk(ts_tree_root_node(doc.tree), 0);
    }
    // Comment runs and #Region ... #End Region.
    std::vector<int> regions;
    int run_start = -1;
    const int n = static_cast<int>(doc.lines.size());
    for (int l = 0; l <= n; l++) {
        const std::string t = l < n ? Trim(doc.lines[static_cast<size_t>(l)]) : std::string();
        const bool comment = !t.empty() && (t[0] == '\'' || StartsWithI(t, "REM "));
        if (comment && run_start < 0) run_start = l;
        if (!comment && run_start >= 0) {
            if (l - 1 > run_start) out.push_back({run_start, l - 1, "comment"});
            run_start = -1;
        }
        if (StartsWithI(t, "#Region")) regions.push_back(l);
        if (StartsWithI(t, "#End Region") && !regions.empty()) {
            out.push_back({regions.back(), l, "region"});
            regions.pop_back();
        }
    }
    std::sort(out.begin(), out.end(), [](const VbLspFold &a, const VbLspFold &b) {
        return a.start_line != b.start_line ? a.start_line < b.start_line : a.end_line > b.end_line;
    });
    return out;
}

std::vector<VbLspTextEdit> VbLspFormat(const std::vector<std::string> &lines, int indent, std::string *error,
                                       int first_line, int last_line) {
    std::vector<VbLspTextEdit> edits;
    const std::string text = JoinLines(lines);
    vbfmt::Options opts;
    if (indent > 0 && indent <= 16) opts.indent = indent;
    const vbfmt::Result r = vbfmt::Format(text, opts);
    if (!r.ok) {
        *error = r.error_line > 0 ? "line " + std::to_string(r.error_line) + ": " + r.error : r.error;
        return edits;
    }
    const std::vector<std::string> out = SplitLines(r.text);
    if (out.size() != lines.size()) {
        *error = "the formatter changed the number of lines";
        return edits;
    }
    for (size_t i = 0; i < lines.size(); i++) {
        if (first_line >= 0 && (static_cast<int>(i) < first_line || static_cast<int>(i) > last_line)) continue;
        std::string old = lines[i];
        if (!old.empty() && old.back() == '\r') old.pop_back();
        if (out[i] == old) continue;
        edits.push_back({{static_cast<int>(i), 0, static_cast<int>(i), static_cast<int>(old.size())}, out[i]});
    }
    return edits;
}

std::string VbLspRunProject(const std::string &file, const std::string &cache_dir, std::string *error) {
    std::error_code ec;
    const fs::path abs = fs::path(Canonical(file));
    if (!fs::is_regular_file(abs, ec)) {
        *error = "no such file: " + file;
        return std::string();
    }
    for (fs::path dir = abs.parent_path(); !dir.empty(); dir = dir.parent_path()) {
        std::vector<fs::path> projects;
        fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
        if (!ec) {
            for (const auto &e : it) {
                if (e.path().extension() == ".vbproj") projects.push_back(e.path());
            }
        }
        ec.clear();
        if (!projects.empty()) {
            std::sort(projects.begin(), projects.end());
            return projects[0].string();
        }
        if (dir == dir.parent_path()) break;
    }
    // No project: one that compiles just this file, for the SDK on PATH.
    std::string tfm = "net8.0";
#if defined(_WIN32)
    FILE *p = popen("dotnet --version 2>NUL", "r");
#else
    FILE *p = popen("dotnet --version 2>/dev/null", "r");
#endif
    if (p) {
        char buf[64] = {0};
        if (std::fgets(buf, sizeof(buf), p)) {
            const int major = std::atoi(buf);
            if (major >= 5 && major < 100) tfm = "net" + std::to_string(major) + ".0";
        }
        pclose(p);
    }
    char hex[32];
    std::snprintf(hex, sizeof(hex), "%016zx", std::hash<std::string>{}(abs.string()));
    const fs::path dir = fs::path(cache_dir) / (abs.stem().string() + "-" + hex);
    fs::create_directories(dir, ec);
    if (ec) {
        *error = "cannot create " + dir.string() + ": " + ec.message();
        return std::string();
    }
    std::string escaped;
    for (char c : abs.string()) {
        if (c == '&') escaped += "&amp;";
        else if (c == '<') escaped += "&lt;";
        else if (c == '"') escaped += "&quot;";
        else escaped += c;
    }
    const std::string content =
        "<Project Sdk=\"Microsoft.NET.Sdk\">\n"
        "  <!-- Generated by mep-vb-lsp (run-project): an Exe of the one file below. -->\n"
        "  <PropertyGroup>\n"
        "    <OutputType>Exe</OutputType>\n"
        "    <TargetFramework>" + tfm + "</TargetFramework>\n"
        "    <RootNamespace></RootNamespace>\n"
        "    <EnableDefaultCompileItems>false</EnableDefaultCompileItems>\n"
        "  </PropertyGroup>\n"
        "  <ItemGroup>\n"
        "    <Compile Include=\"" + escaped + "\" />\n"
        "  </ItemGroup>\n"
        "</Project>\n";
    const fs::path proj = dir / (abs.stem().string() + ".vbproj");
    std::string old;
    {
        std::ifstream in(proj, std::ios::binary);
        if (in) {
            std::stringstream ss;
            ss << in.rdbuf();
            old = ss.str();
        }
    }
    if (old != content) {
        std::ofstream o(proj, std::ios::binary);
        o << content;
        if (!o) {
            *error = "cannot write " + proj.string();
            return std::string();
        }
    }
    return proj.string();
}
