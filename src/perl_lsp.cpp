// The analysis half of mep's own Perl language server: see perl_lsp.h.
//
// A document is parsed with the vendored tree-sitter-perl grammar; a walk
// of its statements gives the declarations (packages, subs, constants, the
// bases of each package) with their POD, and the assignments the receiver
// types come from. Declarations of the workspace's other Perl files and of
// MEP_PERL_PATH live in a process-wide index (the same walk, file by file;
// the trees are not kept), cheap enough to read a generated 76k-line
// binding at startup. Expressions around the cursor -- a receiver before
// `->`, a call's callee -- are read off the text, since the line being
// typed rarely parses.
#include "perl_lsp.h"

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

#if !defined(_WIN32)
#include <unistd.h>
#endif

#include "perl_format.h"
#include "pl_dialect.h"

extern "C" const TSLanguage *tree_sitter_perl(void);

namespace fs = std::filesystem;

namespace {

std::string Trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) a++;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) b--;
    return std::string(s.substr(a, b - a));
}

bool IsIdentChar(unsigned char c) { return std::isalnum(c) || c == '_' || c >= 0x80; }
bool IsIdentStart(unsigned char c) { return std::isalpha(c) || c == '_' || c >= 0x80; }

bool StartsWith(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.substr(0, p.size()) == p; }
bool EndsWith(std::string_view s, std::string_view p) {
    return s.size() >= p.size() && s.substr(s.size() - p.size()) == p;
}

// Collapses whitespace runs to one space.
std::string Collapse(std::string_view s) {
    std::string out;
    bool space = false;
    for (char c : s) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            space = !out.empty();
            continue;
        }
        if (space) out += ' ';
        space = false;
        out += c;
    }
    return out;
}

std::string LastSegment(const std::string &name) {
    const size_t p = name.rfind("::");
    return p == std::string::npos ? name : name.substr(p + 2);
}

std::string PackageOf(const std::string &qualified) {
    const size_t p = qualified.rfind("::");
    return p == std::string::npos ? std::string() : qualified.substr(0, p);
}

// A Perl package name: Word(::Word)*.
bool IsPackageName(std::string_view s) {
    if (s.empty() || !IsIdentStart(static_cast<unsigned char>(s[0]))) return false;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == ':') {
            if (i + 2 >= s.size() || s[i + 1] != ':') return false;
            i++;
            continue;
        }
        if (!IsIdentChar(static_cast<unsigned char>(s[i]))) return false;
    }
    return true;
}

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

std::string JoinLines(const std::vector<std::string> &lines) {
    std::string text;
    size_t n = 0;
    for (const auto &l : lines) n += l.size() + 1;
    text.reserve(n);
    for (size_t i = 0; i < lines.size(); i++) {
        text += lines[i];
        if (i + 1 < lines.size()) text += '\n';
    }
    return text;
}

// --- POD ------------------------------------------------------------------------------------

bool IsPodCode(char c) { return c != '\0' && std::strchr("BICLEFSXZ", c) != nullptr; }

// The inline formatting codes of a POD paragraph (B<> I<> C<> L<> E<> F<> S<> X<> Z<>), as Markdown
// (`plain` drops the emphasis: headings, titles).
std::string PodInline(std::string_view s, bool plain, bool in_code = false) {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        const char c = s[i];
        if (IsPodCode(c) && i + 1 < s.size() && s[i + 1] == '<') {
            size_t n = 0;
            while (i + 1 + n < s.size() && s[i + 1 + n] == '<') n++;
            size_t start = i + 1 + n, end = std::string_view::npos, after = 0;
            if (n >= 2) {
                // C<< text >>: ends at whitespace + n '>'
                const std::string closer = " " + std::string(n, '>');
                const size_t p = s.find(closer, start);
                if (p != std::string_view::npos) {
                    end = p;
                    after = p + closer.size();
                    while (start < end && s[start] == ' ') start++;
                }
            } else {
                int depth = 1;
                for (size_t j = start; j < s.size(); j++) {
                    if (s[j] == '<' && IsPodCode(s[j - 1])) {
                        depth++;
                    } else if (s[j] == '>' && --depth == 0) {
                        end = j;
                        after = j + 1;
                        break;
                    }
                }
            }
            if (end == std::string_view::npos) {
                out += c;
                continue;
            }
            const std::string_view inner = s.substr(start, end - start);
            switch (c) {
            case 'B': {
                const std::string t = PodInline(inner, plain, in_code);
                out += plain || in_code ? t : "**" + t + "**";
                break;
            }
            case 'I': {
                const std::string t = PodInline(inner, plain, in_code);
                out += plain || in_code ? t : "*" + t + "*";
                break;
            }
            case 'C':
            case 'F': {
                const std::string t = PodInline(inner, true, true);
                if (plain || in_code) out += t;
                else if (t.find('`') != std::string::npos) out += "`` " + t + " ``";
                else out += "`" + t + "`";
                break;
            }
            case 'L': {
                std::string t(inner);
                const size_t bar = t.find('|');
                if (bar != std::string::npos) {
                    t = t.substr(0, bar);
                } else {
                    const size_t slash = t.find('/');
                    if (slash != std::string::npos) {
                        std::string sec = t.substr(slash + 1);
                        if (sec.size() >= 2 && sec.front() == '"' && sec.back() == '"') sec = sec.substr(1, sec.size() - 2);
                        t = slash == 0 ? sec : sec + " in " + t.substr(0, slash);
                    }
                }
                out += PodInline(t, plain, in_code);
                break;
            }
            case 'E': {
                const std::string e(inner);
                if (e == "lt") out += '<';
                else if (e == "gt") out += '>';
                else if (e == "verbar") out += '|';
                else if (e == "sol") out += '/';
                else if (e == "quot") out += '"';
                else if (e == "amp") out += '&';
                else if (e == "apos") out += '\'';
                else if (e == "nbsp") out += ' ';
                else if (!e.empty() && std::isdigit(static_cast<unsigned char>(e[0]))) {
                    const bool hex = e.size() > 1 && e[0] == '0' && (e[1] == 'x' || e[1] == 'X');
                    const long v = std::strtol(e.c_str(), nullptr, hex ? 16 : 10);
                    if (v > 0 && v < 128) out += static_cast<char>(v);
                } else {
                    out += e;
                }
                break;
            }
            case 'S':
                out += PodInline(inner, plain, in_code);
                break;
            default:  // X<> Z<>
                break;
            }
            i = after - 1;
            continue;
        }
        out += c;
    }
    return out;
}

struct PodPara {
    enum Type { Command, Verbatim, Ordinary } type = Ordinary;
    std::string cmd;   // head1 over item ... (commands)
    std::string text;  // the rest of the paragraph
};

std::vector<PodPara> PodParagraphs(const std::string &pod) {
    std::vector<PodPara> out;
    std::istringstream in(pod);
    std::string line, cur;
    auto flush = [&]() {
        if (cur.empty()) return;
        PodPara p;
        if (cur[0] == '=') {
            p.type = PodPara::Command;
            size_t sp = 1;
            while (sp < cur.size() && IsIdentChar(static_cast<unsigned char>(cur[sp]))) sp++;
            p.cmd = cur.substr(1, sp - 1);
            p.text = Trim(cur.substr(sp));
        } else if (cur[0] == ' ' || cur[0] == '\t') {
            p.type = PodPara::Verbatim;
            p.text = cur;
        } else {
            p.text = cur;
        }
        out.push_back(p);
        cur.clear();
    };
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (Trim(line).empty()) {
            flush();
            continue;
        }
        if (!cur.empty()) cur += '\n';
        cur += line;
    }
    flush();
    return out;
}

std::string Dedent(const std::string &text) {
    std::vector<std::string> lines = SplitLines(text);
    size_t common = std::string::npos;
    for (const std::string &l : lines) {
        if (Trim(l).empty()) continue;
        size_t i = 0;
        while (i < l.size() && (l[i] == ' ' || l[i] == '\t')) i++;
        common = std::min(common, i);
    }
    if (common == std::string::npos) common = 0;
    std::string out;
    for (size_t k = 0; k < lines.size(); k++) {
        if (k) out += '\n';
        out += lines[k].size() > common ? lines[k].substr(common) : std::string();
    }
    while (!out.empty() && out.back() == '\n') out.pop_back();
    return out;
}

}  // namespace

std::string PerlLspPodToMarkdown(const std::string &pod) {
    std::string out;
    int list_depth = 0;
    bool skipping = false;  // =begin non-text ... =end
    std::string pending_verbatim;
    auto emit = [&](const std::string &block) {
        if (block.empty()) return;
        if (!out.empty()) out += "\n\n";
        out += block;
    };
    auto flush_verbatim = [&]() {
        if (pending_verbatim.empty()) return;
        std::string fence = "```perl\n" + Dedent(pending_verbatim) + "\n```";
        if (list_depth > 0) {
            std::string ind;
            std::istringstream in(fence);
            std::string l;
            bool first = true;
            while (std::getline(in, l)) {
                ind += (first ? "" : "\n") + std::string(static_cast<size_t>(list_depth) * 2, ' ') + l;
                first = false;
            }
            fence = ind;
        }
        emit(fence);
        pending_verbatim.clear();
    };
    for (const PodPara &p : PodParagraphs(pod)) {
        if (p.type != PodPara::Verbatim) flush_verbatim();
        if (p.type == PodPara::Command) {
            const std::string &c = p.cmd;
            if (c == "begin") {
                const std::string fmt = Trim(p.text);
                skipping = !(StartsWith(fmt, "text") || StartsWith(fmt, "markdown"));
                continue;
            }
            if (c == "end") {
                skipping = false;
                continue;
            }
            if (skipping) continue;
            if (StartsWith(c, "head") && c.size() == 5) {
                const int level = c[4] - '0';
                emit(std::string(static_cast<size_t>(std::max(1, std::min(level + 1, 6))), '#') + " " +
                     PodInline(Collapse(p.text), true));
                continue;
            }
            if (c == "over") {
                list_depth++;
                continue;
            }
            if (c == "back") {
                if (list_depth > 0) list_depth--;
                continue;
            }
            if (c == "item") {
                std::string t = Collapse(p.text);
                const std::string ind(static_cast<size_t>(std::max(0, list_depth - 1)) * 2, ' ');
                if (t == "*" || t.empty()) {
                    emit(ind + "-");
                } else if (t.size() > 1 && std::isdigit(static_cast<unsigned char>(t[0])) &&
                           (t.back() == '.' || t.back() == ')')) {
                    emit(ind + t);
                } else {
                    if (StartsWith(t, "* ")) t = t.substr(2);
                    emit(ind + "- " + PodInline(t, false));
                }
                continue;
            }
            continue;  // cut pod encoding for ...
        }
        if (skipping) continue;
        if (p.type == PodPara::Verbatim) {
            if (!pending_verbatim.empty()) pending_verbatim += "\n\n";
            pending_verbatim += p.text;
            continue;
        }
        std::string t = PodInline(Collapse(p.text), false);
        if (list_depth > 0) {
            // A paragraph right after a bare `=item *` joins it.
            if (!out.empty() && out.back() == '-' &&
                (out.size() == 1 || out[out.size() - 2] == ' ' || out[out.size() - 2] == '\n')) {
                out += " " + t;
                continue;
            }
            t = std::string(static_cast<size_t>(list_depth) * 2, ' ') + t;
        }
        emit(t);
    }
    flush_verbatim();
    return out;
}

namespace {

// The first sentence of a POD/comment text, plain.
std::string FirstSentence(const std::string &pod) {
    for (const PodPara &p : PodParagraphs(pod)) {
        if (p.type != PodPara::Ordinary) continue;
        std::string t = PodInline(Collapse(p.text), true);
        for (size_t i = 0; i + 1 < t.size(); i++) {
            if (t[i] == '.' && t[i + 1] == ' ') return t.substr(0, i + 1);
        }
        if (t.size() > 200) t = t.substr(0, 197) + "...";
        return t;
    }
    return std::string();
}

// The name a POD heading documents: `select`, `$df->select($x)`, `Datamunge::DataFrame->new(...)`,
// `C<read_csv($path)>` -> select / select / new / read_csv.
std::string HeadingName(const std::string &title) {
    std::string t = Trim(PodInline(title, true));
    const size_t arrow = t.rfind("->");
    if (arrow != std::string::npos) t = t.substr(arrow + 2);
    size_t i = 0;
    while (i < t.size() && (t[i] == '$' || t[i] == '&' || t[i] == ' ')) i++;
    size_t j = i;
    while (j < t.size() && (IsIdentChar(static_cast<unsigned char>(t[j])) || t[j] == ':')) j++;
    return LastSegment(t.substr(i, j - i));
}

// A package named after "Returns": "Returns Datamunge::DataFrame or undef." -> Datamunge::DataFrame.
std::string ReturnsPackage(const std::string &pod) {
    size_t p = 0;
    while ((p = pod.find("Returns ", p)) != std::string::npos) {
        if (p > 0 && IsIdentChar(static_cast<unsigned char>(pod[p - 1]))) {
            p += 8;
            continue;
        }
        size_t a = p + 8;
        // "Returns a L<Pkg>" / "Returns C<Pkg>" / "Returns a new Pkg"
        for (const char *skip : {"a ", "an ", "the ", "new ", "a new "}) {
            if (pod.compare(a, std::strlen(skip), skip) == 0) a += std::strlen(skip);
        }
        if (a + 1 < pod.size() && IsPodCode(pod[a]) && pod[a + 1] == '<') a += 2;
        std::string word;
        while (a < pod.size() && (IsIdentChar(static_cast<unsigned char>(pod[a])) || pod[a] == ':')) word += pod[a++];
        while (!word.empty() && word.back() == ':') word.pop_back();
        if (!word.empty() && std::isupper(static_cast<unsigned char>(word[0])) && IsPackageName(word)) return word;
        p += 8;
    }
    return std::string();
}

// The parameters of a usage line: `my $r = $df->select($cols);` with name select -> {$cols}.
std::vector<std::string> UsageParams(const std::string &pod, const std::string &name, bool *found) {
    *found = false;
    for (const PodPara &p : PodParagraphs(pod)) {
        if (p.type != PodPara::Verbatim) continue;
        std::istringstream in(p.text);
        std::string line;
        while (std::getline(in, line)) {
            size_t at = 0;
            while ((at = line.find(name + "(", at)) != std::string::npos) {
                if (at > 0 && IsIdentChar(static_cast<unsigned char>(line[at - 1]))) {
                    at++;
                    continue;
                }
                const size_t open = at + name.size();
                int depth = 0;
                size_t close = std::string::npos;
                for (size_t k = open; k < line.size(); k++) {
                    if (line[k] == '(' || line[k] == '[' || line[k] == '{') {
                        depth++;
                    } else if (line[k] == ')' || line[k] == ']' || line[k] == '}') {
                        if (--depth == 0) {
                            close = k;
                            break;
                        }
                    }
                }
                if (close == std::string::npos) break;
                std::vector<std::string> params;
                std::string cur;
                depth = 0;
                for (size_t k = open + 1; k < close; k++) {
                    const char c = line[k];
                    if (c == '(' || c == '[' || c == '{') depth++;
                    if (c == ')' || c == ']' || c == '}') depth--;
                    if (c == ',' && depth == 0) {
                        if (!Trim(cur).empty()) params.push_back(Trim(cur));
                        cur.clear();
                        continue;
                    }
                    cur += c;
                }
                if (!Trim(cur).empty()) params.push_back(Trim(cur));
                *found = true;
                return params;
            }
        }
    }
    return {};
}

// --- Declarations ---------------------------------------------------------------------------

enum class DK { Package, Sub, Constant };

const char *KindWord(DK k, bool is_class, bool is_method) {
    switch (k) {
    case DK::Package: return is_class ? "class" : "package";
    case DK::Sub: return is_method ? "method" : "sub";
    case DK::Constant: return "constant";
    }
    return "";
}

struct Decl {
    DK kind = DK::Sub;
    std::string name;       // simple name (packages: the full name)
    std::string container;  // subs and constants: the package
    std::string qualified;  // Pkg::name; packages: Pkg
    std::string signature;
    std::vector<std::string> params;  // without the invocant
    std::string pod;                  // the POD documenting it (raw)
    std::string comment;              // else the # comments above it
    std::string returns;              // a package its POD says it returns
    bool returns_self = false;        // a constructor, `return $self`, `bless`: the invocant's class
    bool is_method = false;           // `method`, or a first parameter $self/$class
    bool is_class = false;            // `class` (Corinna)
    std::vector<std::string> bases;   // packages
    PerlLspRange range, sel;
    int depth = 0;
    int parent = -1;
};

struct FileDecls {
    std::string path;
    std::string real;
    std::vector<Decl> decls;
    std::unordered_multimap<std::string, int> by_name;       // subs/constants by simple name; packages by full and last name
    std::unordered_multimap<std::string, int> by_container;  // subs/constants by package
    std::unordered_multimap<std::string, int> packages;      // package decls by full name
    std::vector<std::string> uses;                           // modules `use`d
    void BuildMaps() {
        by_name.clear();
        by_container.clear();
        packages.clear();
        for (size_t i = 0; i < decls.size(); i++) {
            const Decl &d = decls[i];
            const int k = static_cast<int>(i);
            if (d.kind == DK::Package) {
                packages.emplace(d.name, k);
                by_name.emplace(d.name, k);
                const std::string last = LastSegment(d.name);
                if (last != d.name) by_name.emplace(last, k);
            } else {
                by_name.emplace(d.name, k);
                by_container.emplace(d.container, k);
            }
        }
    }
};

std::string Text(TSNode n, const std::string &src) {
    const uint32_t a = ts_node_start_byte(n), b = ts_node_end_byte(n);
    if (b <= a || b > src.size()) return std::string();
    return src.substr(a, b - a);
}

PerlLspRange NodeRange(TSNode n) {
    const TSPoint a = ts_node_start_point(n), b = ts_node_end_point(n);
    return {static_cast<int>(a.row), static_cast<int>(a.column), static_cast<int>(b.row), static_cast<int>(b.column)};
}

bool Is(TSNode n, const char *type) { return !ts_node_is_null(n) && std::strcmp(ts_node_type(n), type) == 0; }

// The package names a `use parent ...` / `our @ISA = (...)` statement lists: quoted strings and
// qw() words (-norequire and friends left out).
std::vector<std::string> PackageWords(const std::string &text) {
    std::vector<std::string> out;
    auto add = [&](const std::string &w) {
        if (IsPackageName(w) && std::find(out.begin(), out.end(), w) == out.end()) out.push_back(w);
    };
    size_t i = 0;
    while (i < text.size()) {
        const char c = text[i];
        if (c == '\'' || c == '"') {
            const size_t e = text.find(c, i + 1);
            if (e == std::string::npos) break;
            add(Trim(text.substr(i + 1, e - i - 1)));
            i = e + 1;
            continue;
        }
        if (text.compare(i, 2, "qw") == 0 && (i == 0 || !IsIdentChar(static_cast<unsigned char>(text[i - 1])))) {
            size_t j = i + 2;
            while (j < text.size() && std::isspace(static_cast<unsigned char>(text[j]))) j++;
            if (j < text.size() && !IsIdentChar(static_cast<unsigned char>(text[j]))) {
                const char open = text[j];
                const char close = open == '(' ? ')' : open == '[' ? ']' : open == '{' ? '}' : open == '<' ? '>' : open;
                const size_t e = text.find(close, j + 1);
                if (e == std::string::npos) break;
                std::istringstream in(text.substr(j + 1, e - j - 1));
                std::string w;
                while (in >> w) add(w);
                i = e + 1;
                continue;
            }
        }
        i++;
    }
    return out;
}

struct PodBlock {
    std::string text;
};

class Extractor {
public:
    Extractor(const std::string &src, FileDecls *out) : src_(src), out_(out) {}

    void Run(TSNode root) {
        Block(root, "main", -1, 0);
        FillDocs();
    }

private:
    const std::string &src_;
    FileDecls *out_;
    std::vector<PodBlock> pods_;

    struct Heading {
        int level;          // 1..4 heads, 9 items
        std::string name;   // HeadingName
        std::string title;  // the raw title
        size_t pod;
        size_t start, end;  // byte offsets in the pod text: the section
    };
    std::vector<Heading> headings_;

    int AddPackage(const std::string &name, TSNode stmt, TSNode name_node, int depth, bool is_class) {
        Decl d;
        d.kind = DK::Package;
        d.name = name;
        d.qualified = name;
        d.is_class = is_class;
        d.signature = (is_class ? "class " : "package ") + name;
        d.range = NodeRange(stmt);
        d.sel = NodeRange(name_node);
        d.depth = depth;
        out_->decls.push_back(std::move(d));
        return static_cast<int>(out_->decls.size() - 1);
    }

    int FindPackageDecl(const std::string &name) const {
        for (size_t i = out_->decls.size(); i-- > 0;) {
            if (out_->decls[i].kind == DK::Package && out_->decls[i].name == name) return static_cast<int>(i);
        }
        return -1;
    }

    void AddBases(const std::string &pkg, const std::vector<std::string> &bases) {
        const int idx = FindPackageDecl(pkg);
        if (idx < 0) return;
        auto &v = out_->decls[static_cast<size_t>(idx)].bases;
        for (const std::string &b : bases) {
            if (b != pkg && b != "-norequire" && std::find(v.begin(), v.end(), b) == v.end()) v.push_back(b);
        }
    }

    // The parameters a sub unpacks: `my ($self, $x) = @_;`, `my $self = shift;`, a signature.
    void Params(TSNode sub, Decl *d) {
        std::vector<std::string> params;
        bool from_signature = false;
        const uint32_t count = ts_node_named_child_count(sub);
        TSNode body = ts_node_child_by_field_name(sub, "body", 4);
        for (uint32_t i = 0; i < count; i++) {
            TSNode c = ts_node_named_child(sub, i);
            if (Is(c, "signature")) {
                from_signature = true;
                const uint32_t pc = ts_node_named_child_count(c);
                for (uint32_t k = 0; k < pc; k++) {
                    const std::string t = Collapse(Text(ts_node_named_child(c, k), src_));
                    if (!t.empty()) params.push_back(t);
                }
            }
        }
        if (!from_signature && !ts_node_is_null(body)) {
            const uint32_t bc = ts_node_named_child_count(body);
            for (uint32_t i = 0; i < bc && i < 8; i++) {
                TSNode st = ts_node_named_child(body, i);
                if (Is(st, "comment")) continue;
                if (!Is(st, "expression_statement")) break;
                const std::string t = Collapse(Text(st, src_));
                // my ($a, $b) = @_;   my $a = shift;   my $a = shift || 1;
                if (StartsWith(t, "my (") && t.find(") = @_") != std::string::npos) {
                    const size_t close = t.find(')');
                    std::string cur;
                    for (char ch : t.substr(4, close - 4) + ",") {
                        if (ch == ',') {
                            if (!Trim(cur).empty()) params.push_back(Trim(cur));
                            cur.clear();
                        } else {
                            cur += ch;
                        }
                    }
                    break;
                }
                if (StartsWith(t, "my $") && t.find("= shift") != std::string::npos) {
                    size_t e = 3;
                    while (e < t.size() && t[e] != ' ' && t[e] != '=') e++;
                    params.push_back(t.substr(3, e - 3));
                    continue;
                }
                break;
            }
        }
        if (!params.empty()) {
            const std::string &p0 = params[0];
            if (p0 == "$self" || p0 == "$class" || p0 == "$this" || p0 == "$proto" || p0 == "$pkg") {
                d->is_method = true;
                params.erase(params.begin());
            }
        }
        if (params.empty() && !d->pod.empty()) {
            bool found = false;
            std::vector<std::string> usage = UsageParams(d->pod, d->name, &found);
            if (found) params = usage;
        }
        d->params = params;
    }

    void Sub(TSNode st, const std::string &pkg, int pkg_decl, int depth, const std::string &pod, const std::string &comment) {
        TSNode name = ts_node_child_by_field_name(st, "name", 4);
        if (ts_node_is_null(name)) return;
        Decl d;
        d.kind = DK::Sub;
        d.name = Text(name, src_);
        if (d.name.find("::") != std::string::npos) {
            // sub Other::Pkg::name { ... }
            d.container = PackageOf(d.name);
            d.name = LastSegment(d.name);
        } else {
            d.container = pkg;
        }
        d.qualified = d.container + "::" + d.name;
        d.pod = pod;
        d.comment = comment;
        const bool method_stmt = Is(st, "method_declaration_statement");
        d.is_method = method_stmt;
        d.range = NodeRange(st);
        d.sel = NodeRange(name);
        d.depth = depth;
        d.parent = pkg_decl >= 0 && out_->decls[static_cast<size_t>(pkg_decl)].name == d.container ? pkg_decl : -1;
        Params(st, &d);
        d.returns = ReturnsPackage(pod);
        TSNode body = ts_node_child_by_field_name(st, "body", 4);
        if (!ts_node_is_null(body) && ts_node_end_byte(body) - ts_node_start_byte(body) < 20000) {
            const std::string b = Text(body, src_);
            if (b.find("bless") != std::string::npos || b.find("return $self;") != std::string::npos ||
                b.find("return $self }") != std::string::npos) {
                d.returns_self = true;
            }
            if (d.returns.empty()) {
                // return Other::Pkg->new(...)
                size_t p = b.find("return ");
                while (p != std::string::npos) {
                    size_t a = p + 7;
                    std::string word;
                    while (a < b.size() && (IsIdentChar(static_cast<unsigned char>(b[a])) || b[a] == ':')) word += b[a++];
                    if (!word.empty() && std::isupper(static_cast<unsigned char>(word[0])) && b.compare(a, 5, "->new") == 0 &&
                        IsPackageName(word)) {
                        d.returns = word;
                        break;
                    }
                    p = b.find("return ", p + 7);
                }
            }
        }
        if (d.name == "new") d.returns_self = true;
        std::string sig = std::string(method_stmt ? "method " : "sub ") + d.name + "(";
        for (size_t i = 0; i < d.params.size(); i++) sig += (i ? ", " : "") + d.params[i];
        d.signature = sig + ")";
        out_->decls.push_back(std::move(d));
    }

    void Constants(TSNode st, const std::string &pkg, int pkg_decl, int depth, const std::string &pod,
                   const std::string &comment) {
        const std::string t = Text(st, src_);
        const size_t c = t.find("constant");
        if (c == std::string::npos) return;
        const std::string rest = t.substr(c + 8);
        std::vector<std::pair<std::string, size_t>> names;  // name, offset in t
        size_t i = 0;
        while (i < rest.size() && std::isspace(static_cast<unsigned char>(rest[i]))) i++;
        if (i < rest.size() && rest[i] == '{') {
            int dep = 0;
            for (size_t k = i; k < rest.size(); k++) {
                if (rest[k] == '{' || rest[k] == '[' || rest[k] == '(') {
                    dep++;
                } else if (rest[k] == '}' || rest[k] == ']' || rest[k] == ')') {
                    dep--;
                } else if (dep == 1 && IsIdentStart(static_cast<unsigned char>(rest[k])) &&
                           !IsIdentChar(static_cast<unsigned char>(rest[k - 1]))) {
                    size_t e = k;
                    while (e < rest.size() && IsIdentChar(static_cast<unsigned char>(rest[e]))) e++;
                    size_t f = e;
                    while (f < rest.size() && std::isspace(static_cast<unsigned char>(rest[f]))) f++;
                    if (rest.compare(f, 2, "=>") == 0) names.emplace_back(rest.substr(k, e - k), c + 8 + k);
                    k = e - 1;
                }
            }
        } else if (i < rest.size() && (rest[i] == '\'' || rest[i] == '"')) {
            const size_t e = rest.find(rest[i], i + 1);
            if (e != std::string::npos) names.emplace_back(rest.substr(i + 1, e - i - 1), c + 8 + i + 1);
        } else {
            size_t e = i;
            while (e < rest.size() && IsIdentChar(static_cast<unsigned char>(rest[e]))) e++;
            if (e > i) names.emplace_back(rest.substr(i, e - i), c + 8 + i);
        }
        const TSPoint start = ts_node_start_point(st);
        for (const auto &nm : names) {
            if (nm.first.empty()) continue;
            Decl d;
            d.kind = DK::Constant;
            d.name = nm.first;
            d.container = pkg;
            d.qualified = pkg + "::" + nm.first;
            d.pod = pod;
            d.comment = comment;
            d.signature = "use constant " + nm.first;
            d.range = NodeRange(st);
            int line = static_cast<int>(start.row), col = static_cast<int>(start.column);
            for (size_t k = 0; k < nm.second && k < t.size(); k++) {
                if (t[k] == '\n') {
                    line++;
                    col = 0;
                } else {
                    col++;
                }
            }
            d.sel = {line, col, line, col + static_cast<int>(nm.first.size())};
            d.depth = depth;
            d.parent = pkg_decl >= 0 && out_->decls[static_cast<size_t>(pkg_decl)].name == pkg ? pkg_decl : -1;
            out_->decls.push_back(std::move(d));
        }
    }

    // The statements of a block (or the file), in order; `pkg` is the package in force.
    void Block(TSNode block, std::string pkg, int pkg_decl, int depth) {
        const uint32_t count = ts_node_named_child_count(block);
        int pending_pod = -1;       // a POD block with no code since
        std::string comment;        // # lines right above
        int comment_end = -2;
        int awaiting_pkg_doc = -1;  // a package statement whose POD may follow
        int open_pkg = -1;          // the statement-form package whose range runs on
        int sub_depth = depth;
        int last_line = 0, last_col = 0;
        auto close_pkg = [&](int end_line, int end_col) {
            if (open_pkg < 0) return;
            PerlLspRange &r = out_->decls[static_cast<size_t>(open_pkg)].range;
            if (end_line > r.end_line || (end_line == r.end_line && end_col > r.end_col)) {
                r.end_line = end_line;
                r.end_col = end_col;
            }
            open_pkg = -1;
        };
        for (uint32_t i = 0; i < count; i++) {
            TSNode c = ts_node_named_child(block, i);
            const char *type = ts_node_type(c);
            const TSPoint sp = ts_node_start_point(c);
            if (std::strcmp(type, "pod") == 0) {
                pods_.push_back({Text(c, src_)});
                pending_pod = static_cast<int>(pods_.size() - 1);
                if (awaiting_pkg_doc >= 0) {
                    // POD right after `package X;` documents X unless it documents a sub (=head2 name).
                    Decl &pd = out_->decls[static_cast<size_t>(awaiting_pkg_doc)];
                    const std::string &t = pods_.back().text;
                    if (pd.pod.empty() && !StartsWith(t, "=head2") && !StartsWith(t, "=head3") && !StartsWith(t, "=item")) {
                        pd.pod = PackagePod(t, pd.name);
                    }
                    awaiting_pkg_doc = -1;
                }
                comment.clear();
                continue;
            }
            if (std::strcmp(type, "comment") == 0) {
                const std::string t = Text(c, src_);
                if (static_cast<int>(sp.row) != comment_end + 1) comment.clear();
                size_t k = 0;
                while (k < t.size() && t[k] == '#') k++;
                if (k < t.size() && t[k] == ' ') k++;
                if (!StartsWith(t, "#!")) comment += (comment.empty() ? "" : "\n") + Trim(t.substr(k));
                comment_end = static_cast<int>(sp.row);
                continue;
            }
            const TSPoint ep = ts_node_end_point(c);
            last_line = static_cast<int>(ep.row);
            last_col = static_cast<int>(ep.column);
            const bool comment_above = comment_end == static_cast<int>(sp.row) - 1 && !comment.empty();
            const std::string pod = pending_pod >= 0 ? pods_[static_cast<size_t>(pending_pod)].text : std::string();
            const std::string cmt = comment_above ? comment : std::string();
            if (std::strcmp(type, "package_statement") == 0 || std::strcmp(type, "class_statement") == 0) {
                TSNode name = ts_node_child_by_field_name(c, "name", 4);
                if (ts_node_is_null(name)) continue;
                const std::string pname = Text(name, src_);
                TSNode body{};
                bool has_block = false;
                for (uint32_t k = 0; k < ts_node_named_child_count(c); k++) {
                    if (Is(ts_node_named_child(c, k), "block")) {
                        body = ts_node_named_child(c, k);
                        has_block = true;
                    }
                }
                close_pkg(sp.row > 0 ? static_cast<int>(sp.row) - 1 : 0, 0);
                const bool is_class = std::strcmp(type, "class_statement") == 0;
                const int idx = AddPackage(pname, c, name, depth, is_class);
                if (!pod.empty()) out_->decls[static_cast<size_t>(idx)].pod = PackagePod(pod, pname);
                else if (!cmt.empty()) out_->decls[static_cast<size_t>(idx)].comment = cmt;
                if (is_class) {
                    // class Foo :isa(Bar)
                    const std::string t = Text(c, src_).substr(0, 400);
                    const size_t isa = t.find(":isa(");
                    if (isa != std::string::npos) {
                        const size_t e = t.find(')', isa);
                        if (e != std::string::npos) {
                            std::istringstream in(t.substr(isa + 5, e - isa - 5));
                            std::string w;
                            if (in >> w && IsPackageName(w)) out_->decls[static_cast<size_t>(idx)].bases.push_back(w);
                        }
                    }
                }
                if (has_block) {
                    Block(body, pname, idx, depth + 1);
                } else {
                    pkg = pname;
                    pkg_decl = idx;
                    open_pkg = idx;
                    awaiting_pkg_doc = out_->decls[static_cast<size_t>(idx)].pod.empty() ? idx : -1;
                    sub_depth = depth + 1;
                }
                pending_pod = -1;
                comment.clear();
                continue;
            }
            if (std::strcmp(type, "subroutine_declaration_statement") == 0 ||
                std::strcmp(type, "method_declaration_statement") == 0) {
                Sub(c, pkg, pkg_decl, pkg_decl >= 0 ? sub_depth : depth, pod, cmt);
                awaiting_pkg_doc = -1;
                pending_pod = -1;
                comment.clear();
                continue;
            }
            if (std::strcmp(type, "use_statement") == 0) {
                TSNode mod = ts_node_child_by_field_name(c, "module", 6);
                const std::string m = ts_node_is_null(mod) ? std::string() : Text(mod, src_);
                if (m == "parent" || m == "base") {
                    AddBases(pkg, PackageWords(Text(c, src_).substr(ts_node_end_byte(mod) - ts_node_start_byte(c))));
                } else if (m == "constant") {
                    Constants(c, pkg, pkg_decl, pkg_decl >= 0 ? sub_depth : depth, pod, cmt);
                } else if (!m.empty() && m != "strict" && m != "warnings" && m != "lib" && m != "utf8" && m != "feature" &&
                           m != "vars") {
                    if (std::find(out_->uses.begin(), out_->uses.end(), m) == out_->uses.end()) out_->uses.push_back(m);
                }
                pending_pod = -1;
                continue;
            }
            if (std::strcmp(type, "expression_statement") == 0) {
                if (ts_node_end_byte(c) - ts_node_start_byte(c) < 2000) {
                    const std::string t = Text(c, src_);
                    const size_t at = t.find("@ISA");
                    if (at != std::string::npos) AddBases(pkg, PackageWords(t.substr(at + 4)));
                }
                pending_pod = -1;
                continue;
            }
            if (std::strcmp(type, "block_statement") == 0) {
                // A bare `{ ... }` (its statements are its children): `{ package Foo; ... }`.
                Block(c, pkg, pkg_decl, depth);
            }
            pending_pod = -1;
        }
        close_pkg(last_line, last_col);
    }

    // A package's POD, up to a =head1 naming another package (one POD block may document several).
    static std::string PackagePod(std::string pod, const std::string &pkg) {
        // `=head1 Pkg` in a block documenting several packages: from there.
        const size_t own = pod.find("=head1 " + pkg + "\n");
        if (own != std::string::npos && (own == 0 || pod[own - 1] == '\n')) pod = pod.substr(own);
        size_t pos = 0;
        bool first_head = true;
        while ((pos = pod.find("=head1 ", pos)) != std::string::npos) {
            if (pos > 0 && pod[pos - 1] != '\n') {
                pos += 7;
                continue;
            }
            const size_t eol = pod.find('\n', pos);
            const std::string title = Trim(pod.substr(pos + 7, eol == std::string::npos ? std::string::npos : eol - pos - 7));
            if (!first_head && title.find("::") != std::string::npos && title != pkg && IsPackageName(title)) {
                return pod.substr(0, pos);
            }
            first_head = false;
            pos += 7;
        }
        return pod;
    }

    void BuildHeadings() {
        for (size_t pi = 0; pi < pods_.size(); pi++) {
            const std::string &t = pods_[pi].text;
            std::vector<Heading> hs;
            size_t pos = 0;
            while (pos < t.size()) {
                const size_t eol = t.find('\n', pos);
                const size_t e = eol == std::string::npos ? t.size() : eol;
                if (t[pos] == '=') {
                    const std::string line = t.substr(pos, e - pos);
                    int level = 0;
                    if (StartsWith(line, "=head") && line.size() > 6 && std::isdigit(static_cast<unsigned char>(line[5]))) {
                        level = line[5] - '0';
                    } else if (StartsWith(line, "=item")) {
                        level = 9;
                    } else if (StartsWith(line, "=back") || StartsWith(line, "=cut")) {
                        level = 10;
                    }
                    if (level) {
                        Heading h;
                        h.level = level;
                        h.title = level <= 9 ? Trim(line.substr(level == 9 ? 5 : 6)) : std::string();
                        h.name = level <= 9 ? HeadingName(h.title) : std::string();
                        h.pod = pi;
                        h.start = pos;
                        h.end = t.size();
                        hs.push_back(h);
                    }
                }
                pos = e + 1;
            }
            for (size_t k = 0; k < hs.size(); k++) {
                for (size_t m = k + 1; m < hs.size(); m++) {
                    const bool ends = hs[k].level == 9 ? hs[m].level >= 9 || hs[m].level <= 4 : hs[m].level <= hs[k].level;
                    if (ends) {
                        hs[k].end = hs[m].start;
                        break;
                    }
                }
                if (hs[k].level <= 9) headings_.push_back(hs[k]);
            }
        }
    }

    // Subs and packages without POD of their own: a `=head2 name` / `=item name` section anywhere.
    void FillDocs() {
        bool any_missing = false;
        for (const Decl &d : out_->decls) {
            if (d.pod.empty() && d.comment.empty()) any_missing = true;
        }
        if (!any_missing || pods_.empty()) return;
        BuildHeadings();
        std::unordered_multimap<std::string, size_t> by_name, by_title;
        for (size_t i = 0; i < headings_.size(); i++) {
            by_name.emplace(headings_[i].name, i);
            by_title.emplace(PodInline(headings_[i].title, true), i);
        }
        bool first_pkg = true;
        for (Decl &d : out_->decls) {
            if (!d.pod.empty() || !d.comment.empty()) {
                if (d.kind == DK::Package) first_pkg = false;
                continue;
            }
            if (d.kind == DK::Package) {
                auto it = by_title.find(d.name);
                if (it != by_title.end() && headings_[it->second].level == 1) {
                    const Heading &h = headings_[it->second];
                    d.pod = pods_[h.pod].text.substr(h.start, h.end - h.start);
                } else if (first_pkg) {
                    for (const Heading &h : headings_) {
                        if (h.level == 1 && (h.title == "NAME" || h.title == "DESCRIPTION" || h.title == "SYNOPSIS")) {
                            d.pod += pods_[h.pod].text.substr(h.start, h.end - h.start) + "\n";
                        }
                    }
                }
                first_pkg = false;
                continue;
            }
            auto range = by_name.equal_range(d.name);
            const Heading *best = nullptr;
            for (auto it = range.first; it != range.second; ++it) {
                const Heading &h = headings_[it->second];
                if (h.level < 2) continue;
                if (!best || it->second < static_cast<size_t>(best - headings_.data())) best = &h;
            }
            if (!best) continue;
            d.pod = pods_[best->pod].text.substr(best->start, best->end - best->start);
            if (d.returns.empty()) d.returns = ReturnsPackage(d.pod);
            if (d.params.empty()) {
                bool found = false;
                std::vector<std::string> usage = UsageParams(d.pod, d.name, &found);
                if (found) {
                    d.params = usage;
                    std::string sig = std::string(d.signature.rfind("method ", 0) == 0 ? "method " : "sub ") + d.name + "(";
                    for (size_t i = 0; i < d.params.size(); i++) sig += (i ? ", " : "") + d.params[i];
                    d.signature = sig + ")";
                }
            }
        }
    }
};

TSParser *Parser() {
    static TSParser *parser = [] {
        TSParser *p = ts_parser_new();
        ts_parser_set_language(p, tree_sitter_perl());
        return p;
    }();
    return parser;
}

std::shared_ptr<FileDecls> ExtractDecls(const std::string &path, const std::string &text, TSTree *tree) {
    auto fd = std::make_shared<FileDecls>();
    fd->path = path;
    if (tree) Extractor(text, fd.get()).Run(ts_tree_root_node(tree));
    fd->BuildMaps();
    return fd;
}

// --- The index ------------------------------------------------------------------------------

std::map<std::string, std::shared_ptr<FileDecls>> &IndexFiles() {
    static std::map<std::string, std::shared_ptr<FileDecls>> files;
    return files;
}

bool HasPerlExtension(const fs::path &p) {
    const std::string e = p.extension().string();
    return e == ".pm" || e == ".pl" || e == ".t" || e == ".psgi";
}

std::shared_ptr<FileDecls> ReadAndExtract(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return nullptr;
    std::stringstream ss;
    ss << in.rdbuf();
    const std::string text = ss.str();
    if (!EndsWith(path, ".pm") && std::strcmp(PlDialect(text), "perl") != 0) return nullptr;
    TSTree *tree = ts_parser_parse_string(Parser(), nullptr, text.data(), static_cast<uint32_t>(text.size()));
    auto fd = ExtractDecls(path, text, tree);
    if (tree) ts_tree_delete(tree);
    return fd;
}

// The Perl files under `dir`. Symlinked directories (a nix `result`), build output (build/, target/,
// blib/, a CMake build tree), node_modules and hidden directories are not entered, and the walk stops
// after `budget` entries or one second, so a workspace on a slow disk still opens quickly.
struct ScanBudget {
    long entries = 200000;
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
};

void ScanDir(const fs::path &dir, std::vector<std::string> *out, int depth, ScanBudget *budget) {
    if (depth > 14 || out->size() > 6000 || budget->entries <= 0 || std::chrono::steady_clock::now() > budget->deadline) {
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
            if (HasPerlExtension(e.path()) && e.is_regular_file(ec)) out->push_back(e.path().string());
            continue;
        }
        if (e.is_directory(ec)) {
            if (name == "build" || name == "target" || name == "node_modules" || name == "venv" || name == "_deps" ||
                name == "__pycache__" || name == "CMakeFiles" || name == "result" || name == "dist-newstyle" ||
                name == "_build" || name == "zig-out" || name == "zig-cache" || name == "obj" || name == "blib" ||
                name == "nytprof") {
                continue;
            }
            ScanDir(e.path(), out, depth + 1, budget);
        } else if (HasPerlExtension(e.path())) {
            out->push_back(e.path().string());
        }
    }
}

std::string Canonical(const std::string &path) {
    std::error_code ec;
    const fs::path abs = fs::absolute(path, ec);
    if (ec) return path;
    std::string s = abs.lexically_normal().string();
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}

std::string RealPath(const std::string &path) {
    std::error_code ec;
    const fs::path r = fs::canonical(path, ec);
    return ec ? path : r.string();
}

}  // namespace

// --- The document -----------------------------------------------------------------------------

class PerlLspDocument {
public:
    std::vector<std::string> lines;
    std::string text;
    std::string path;
    std::string real;
    TSTree *tree = nullptr;
    std::shared_ptr<FileDecls> decls;
    bool prolog = false;

    struct Assign {
        std::string var;  // with its sigil
        int line = 0, col = 0;
        std::string rhs;  // the right-hand side's text ("@_" for a parameter list)
        int list_index = -1;
        int scope_start = 0, scope_end = 1 << 30;  // the enclosing block's lines
    };
    std::vector<Assign> assigns;

    PerlLspDocument() = default;
    PerlLspDocument(const PerlLspDocument &) = delete;
    PerlLspDocument &operator=(const PerlLspDocument &) = delete;
    ~PerlLspDocument() {
        if (tree) ts_tree_delete(tree);
    }
};

namespace {

// A declaration somewhere: in the document or in the index.
struct Ref {
    const FileDecls *file = nullptr;
    int index = -1;
    const Decl &d() const { return file->decls[static_cast<size_t>(index)]; }
};

std::vector<const FileDecls *> Files(const PerlLspDocument *doc) {
    std::vector<const FileDecls *> out;
    if (doc) out.push_back(doc->decls.get());
    for (const auto &kv : IndexFiles()) {
        if (doc && !doc->real.empty() && kv.second->real == doc->real) continue;
        out.push_back(kv.second.get());
    }
    return out;
}

enum class Map { Name, Container, Package };

std::vector<Ref> Lookup(const std::vector<const FileDecls *> &files, Map which, const std::string &key) {
    std::vector<Ref> out;
    for (const FileDecls *f : files) {
        const auto &map = which == Map::Name ? f->by_name : which == Map::Container ? f->by_container : f->packages;
        auto range = map.equal_range(key);
        std::vector<int> idx;
        for (auto it = range.first; it != range.second; ++it) idx.push_back(it->second);
        std::sort(idx.begin(), idx.end());
        for (int i : idx) out.push_back({f, i});
    }
    return out;
}

bool KnownPackage(const std::vector<const FileDecls *> &files, const std::string &pkg) {
    for (const FileDecls *f : files) {
        if (f->packages.count(pkg)) return true;
    }
    return false;
}

// The bases of a package, from every file that declares it.
std::vector<std::string> BasesOf(const std::vector<const FileDecls *> &files, const std::string &pkg) {
    std::vector<std::string> out;
    for (const Ref &r : Lookup(files, Map::Package, pkg)) {
        for (const std::string &b : r.d().bases) {
            if (std::find(out.begin(), out.end(), b) == out.end()) out.push_back(b);
        }
    }
    return out;
}

// The subs of a class and its bases (most derived first; one per name).
std::vector<Ref> MembersOf(const std::vector<const FileDecls *> &files, const std::string &cls) {
    std::vector<Ref> out;
    std::set<std::string> seen_names, visited;
    std::vector<std::string> queue{cls};
    for (size_t qi = 0; qi < queue.size() && visited.size() < 24; qi++) {
        const std::string c = queue[qi];
        if (!visited.insert(c).second) continue;
        for (const Ref &m : Lookup(files, Map::Container, c)) {
            if (seen_names.insert(m.d().name).second) out.push_back(m);
        }
        for (const std::string &b : BasesOf(files, c)) queue.push_back(b);
    }
    return out;
}

std::vector<Ref> MembersNamed(const std::vector<const FileDecls *> &files, const std::string &cls, const std::string &name) {
    std::vector<Ref> out;
    std::set<std::string> visited;
    std::vector<std::string> queue{cls};
    for (size_t qi = 0; qi < queue.size() && visited.size() < 24; qi++) {
        const std::string c = queue[qi];
        if (!visited.insert(c).second) continue;
        for (const Ref &m : Lookup(files, Map::Container, c)) {
            if (m.d().name == name) out.push_back(m);
        }
        if (!out.empty()) return out;
        for (const std::string &b : BasesOf(files, c)) queue.push_back(b);
    }
    return out;
}

// The package in force at a line of the document.
std::string PackageAt(const PerlLspDocument &doc, int line) {
    std::string pkg = "main";
    int best_start = -1;
    for (const Decl &d : doc.decls->decls) {
        if (d.kind != DK::Package) continue;
        if (line >= d.range.line && line <= d.range.end_line && d.range.line >= best_start) {
            pkg = d.name;
            best_start = d.range.line;
        }
    }
    return pkg;
}

// The sub enclosing a line of the document.
const Decl *SubAt(const PerlLspDocument &doc, int line) {
    const Decl *best = nullptr;
    for (const Decl &d : doc.decls->decls) {
        if (d.kind != DK::Sub) continue;
        if (line >= d.range.line && line <= d.range.end_line && (!best || d.range.line >= best->range.line)) best = &d;
    }
    return best;
}

// --- Types of expressions ------------------------------------------------------------------------

struct Ctx {
    const PerlLspDocument *doc = nullptr;
    std::vector<const FileDecls *> files;
    int line = 0;
    std::string pkg;
};

Ctx CtxAt(const PerlLspDocument &doc, int line) {
    Ctx c;
    c.doc = &doc;
    c.files = Files(&doc);
    c.line = line;
    c.pkg = PackageAt(doc, line);
    return c;
}

std::string VarType(const Ctx &c, const std::string &var, int line, int col, int depth);

bool SameRef(const Ref &a, const Ref &b) { return a.file == b.file && a.index == b.index; }

// The subs a bare function name may mean: the current package's, the document's, the `use`d
// modules', then any.
std::vector<Ref> FunctionsNamed(const Ctx &c, const std::string &name_in) {
    std::string name = name_in;
    if (StartsWith(name, "&")) name = name.substr(1);
    std::vector<Ref> out;
    if (name.find("::") != std::string::npos) {
        const std::string pkg = PackageOf(name);
        for (const Ref &r : Lookup(c.files, Map::Container, pkg)) {
            if (r.d().name == LastSegment(name)) out.push_back(r);
        }
        return out;
    }
    std::vector<Ref> all;
    for (const Ref &r : Lookup(c.files, Map::Name, name)) {
        if (r.d().kind != DK::Package) all.push_back(r);
    }
    auto take = [&](const std::function<bool(const Ref &)> &pred) {
        for (const Ref &r : all) {
            if (!pred(r)) continue;
            if (std::find_if(out.begin(), out.end(), [&](const Ref &o) { return SameRef(o, r); }) == out.end()) {
                out.push_back(r);
            }
        }
    };
    take([&](const Ref &r) { return r.d().container == c.pkg; });
    if (c.doc) {
        take([&](const Ref &r) { return r.file == c.doc->decls.get(); });
        const std::vector<std::string> &uses = c.doc->decls->uses;
        take([&](const Ref &r) { return std::find(uses.begin(), uses.end(), r.d().container) != uses.end(); });
    }
    if (out.empty()) take([](const Ref &) { return true; });
    return out;
}

// The class a call of `m` on a `cls` receiver returns, "" when unknown.
std::string ReturnOf(const Ctx &c, const Decl &m, const std::string &receiver_cls) {
    if (!m.returns.empty() && (m.returns.find("::") != std::string::npos || KnownPackage(c.files, m.returns))) {
        return m.returns;
    }
    if (m.returns_self) return receiver_cls.empty() ? m.container : receiver_cls;
    return std::string();
}

// Splits `a->b(1)->c` at the top-level arrows.
std::vector<std::string> SplitChain(const std::string &s) {
    std::vector<std::string> out;
    std::string cur;
    int depth = 0;
    char quote = 0;
    for (size_t i = 0; i < s.size(); i++) {
        const char ch = s[i];
        if (quote) {
            cur += ch;
            if (ch == '\\' && i + 1 < s.size()) {
                cur += s[++i];
                continue;
            }
            if (ch == quote) quote = 0;
            continue;
        }
        if (ch == '"' || ch == '\'') {
            quote = ch;
            cur += ch;
            continue;
        }
        if (ch == '(' || ch == '[' || ch == '{') depth++;
        if (ch == ')' || ch == ']' || ch == '}') depth--;
        if (depth == 0 && ch == '-' && i + 1 < s.size() && s[i + 1] == '>') {
            out.push_back(Trim(cur));
            cur.clear();
            i++;
            continue;
        }
        cur += ch;
    }
    out.push_back(Trim(cur));
    return out;
}

// The class of an expression's value, from its text ("" when unknown).
std::string TypeOfText(const Ctx &c, std::string text, int line, int depth) {
    if (depth > 10) return std::string();
    text = Trim(text);
    while (!text.empty() && (text.back() == ';' || text.back() == ',')) text = Trim(text.substr(0, text.size() - 1));
    if (text.empty()) return std::string();
    const std::vector<std::string> segs = SplitChain(text);
    std::string cls;
    const std::string &s0 = segs[0];
    if (s0 == "__PACKAGE__" || s0 == "shift" || s0 == "shift()" || s0 == "shift(@_)" || s0 == "$_[0]" ||
        StartsWith(s0, "bless")) {
        cls = c.pkg == "main" ? std::string() : c.pkg;
    } else if (s0.size() > 1 && s0[0] == '(' && s0.back() == ')' && segs.size() == 1) {
        return TypeOfText(c, s0.substr(1, s0.size() - 2), line, depth + 1);
    } else if (s0.size() > 1 && s0[0] == '$' && IsIdentStart(static_cast<unsigned char>(s0[1]))) {
        size_t e = 1;
        while (e < s0.size() && (IsIdentChar(static_cast<unsigned char>(s0[e])) || s0[e] == ':')) e++;
        if (e != s0.size()) return std::string();  // $x{..} / $x[..]: an element, untyped
        cls = VarType(c, s0, line, 1 << 20, depth + 1);
    } else if (!s0.empty() && IsIdentStart(static_cast<unsigned char>(s0[0]))) {
        size_t e = 0;
        while (e < s0.size() && (IsIdentChar(static_cast<unsigned char>(s0[e])) || s0[e] == ':')) e++;
        const std::string word = s0.substr(0, e);
        const std::string rest = Trim(s0.substr(e));
        if (word == "my" || word == "our" || word == "local" || word == "state") return std::string();
        if (rest.empty() && segs.size() > 1) {
            cls = word;  // a class name: Pkg->method
        } else if (rest.empty() || rest[0] == '(' || rest[0] == '$' || rest[0] == '"' || rest[0] == '\'' ||
                   rest[0] == '[' || rest[0] == '{' || IsIdentStart(static_cast<unsigned char>(rest[0]))) {
            // a function call: f(...), Pkg::f(...), f $x
            for (const Ref &r : FunctionsNamed(c, word)) {
                if (r.d().kind != DK::Sub) continue;
                cls = ReturnOf(c, r.d(), std::string());
                if (!cls.empty()) break;
            }
        }
    } else {
        return std::string();
    }
    for (size_t k = 1; k < segs.size() && !cls.empty(); k++) {
        const std::string &seg = segs[k];
        if (seg.empty() || !IsIdentStart(static_cast<unsigned char>(seg[0]))) return std::string();
        size_t e = 0;
        while (e < seg.size() && (IsIdentChar(static_cast<unsigned char>(seg[e])) || seg[e] == ':')) e++;
        std::string name = seg.substr(0, e);
        std::string where = cls;
        if (StartsWith(name, "SUPER::")) {
            name = name.substr(7);
            const std::vector<std::string> bases = BasesOf(c.files, cls);
            if (bases.empty()) return std::string();
            where = bases[0];
        }
        const std::vector<Ref> ms = MembersNamed(c.files, where, name);
        if (ms.empty()) return std::string();
        cls = ReturnOf(c, ms[0].d(), cls);
    }
    return cls;
}

// The class of a variable at (line, col): its nearest assignment before, in scope.
std::string VarType(const Ctx &c, const std::string &var, int line, int col, int depth) {
    if (depth > 10 || !c.doc) return std::string();
    const PerlLspDocument::Assign *best = nullptr;
    for (const auto &a : c.doc->assigns) {
        if (a.var != var) continue;
        if (a.line > line || (a.line == line && a.col >= col)) continue;
        if (line < a.scope_start || line > a.scope_end) continue;
        if (!best || a.line > best->line || (a.line == best->line && a.col > best->col)) best = &a;
    }
    if (!best) return std::string();
    Ctx at = c;
    at.line = best->line;
    at.pkg = PackageAt(*c.doc, best->line);
    if (best->rhs == "@_") return best->list_index == 0 && at.pkg != "main" ? at.pkg : std::string();
    return TypeOfText(at, best->rhs, best->line, depth + 1);
}

void CollectAssigns(PerlLspDocument *doc) {
    if (!doc->tree) return;
    const std::string &src = doc->text;
    std::function<void(TSNode, int, int)> walk = [&](TSNode n, int s0, int s1) {
        const char *type = ts_node_type(n);
        if (std::strcmp(type, "pod") == 0 || std::strcmp(type, "heredoc_content") == 0 || std::strcmp(type, "comment") == 0) {
            return;
        }
        if (std::strcmp(type, "block") == 0 || std::strcmp(type, "block_statement") == 0) {
            s0 = static_cast<int>(ts_node_start_point(n).row);
            s1 = static_cast<int>(ts_node_end_point(n).row);
        }
        if (std::strcmp(type, "assignment_expression") == 0) {
            TSNode left = ts_node_child_by_field_name(n, "left", 4);
            TSNode right = ts_node_child_by_field_name(n, "right", 5);
            if (!ts_node_is_null(left) && !ts_node_is_null(right)) {
                const std::string rhs = Text(right, src);
                const bool params = Trim(rhs) == "@_";
                auto add = [&](TSNode var, int idx) {
                    if (idx >= 0 && !params) return;  // my ($a, $b) = (f(), g()): not tracked
                    PerlLspDocument::Assign a;
                    a.var = Text(var, src);
                    const TSPoint p = ts_node_start_point(var);
                    a.line = static_cast<int>(p.row);
                    a.col = static_cast<int>(p.column);
                    a.rhs = params ? std::string("@_") : rhs;
                    a.list_index = idx;
                    a.scope_start = s0;
                    a.scope_end = s1;
                    doc->assigns.push_back(std::move(a));
                };
                if (Is(left, "variable_declaration")) {
                    // my $x / my ($a, $b)
                    std::vector<TSNode> vars;
                    const uint32_t vc = ts_node_named_child_count(left);
                    for (uint32_t k = 0; k < vc; k++) {
                        TSNode v = ts_node_named_child(left, k);
                        if (Is(v, "scalar") || Is(v, "array") || Is(v, "hash")) vars.push_back(v);
                    }
                    const bool list = Text(left, src).find('(') != std::string::npos;
                    for (size_t k = 0; k < vars.size(); k++) add(vars[k], list ? static_cast<int>(k) : -1);
                } else if (Is(left, "scalar")) {
                    add(left, -1);
                }
            }
        }
        const uint32_t count = ts_node_named_child_count(n);
        for (uint32_t i = 0; i < count; i++) walk(ts_node_named_child(n, i), s0, s1);
    };
    walk(ts_tree_root_node(doc->tree), 0, 1 << 30);
}

// --- Text around the cursor ------------------------------------------------------------------------

// The start of the expression that ends at `end` in `s` (a receiver before `->`): identifiers,
// sigils, `::`, `->` and balanced brackets.
size_t ExprStart(const std::string &s, size_t end) {
    size_t i = end;
    while (i > 0) {
        const char ch = s[i - 1];
        if (ch == ')' || ch == ']' || ch == '}') {
            const char open = ch == ')' ? '(' : ch == ']' ? '[' : '{';
            int depth = 0;
            size_t j = i;
            bool matched = false;
            while (j > 0) {
                const char d = s[j - 1];
                j--;
                if (d == ch) {
                    depth++;
                } else if (d == open && --depth == 0) {
                    matched = true;
                    break;
                }
            }
            if (!matched) break;
            i = j;
            continue;
        }
        if (IsIdentChar(static_cast<unsigned char>(ch)) || ch == '$' || ch == ':') {
            i--;
            continue;
        }
        if (ch == '>' && i >= 2 && s[i - 2] == '-') {
            i -= 2;
            while (i > 0 && (s[i - 1] == ' ' || s[i - 1] == '\t')) i--;
            continue;
        }
        if (ch == ' ' || ch == '\t') {
            // whitespace before a `->` (a chain split across lines)
            size_t j = i;
            while (j > 0 && (s[j - 1] == ' ' || s[j - 1] == '\t')) j--;
            if (s.compare(i, 2, "->") == 0 && j > 0) {
                i = j;
                continue;
            }
            break;
        }
        break;
    }
    return i;
}

// Up to `max_lines` lines before `line` joined with the line's first `col` bytes.
std::string TextBefore(const PerlLspDocument &doc, int line, int col, int max_lines) {
    std::string s;
    for (int l = std::max(0, line - max_lines); l < line; l++) s += doc.lines[static_cast<size_t>(l)] + " ";
    const std::string &cur = doc.lines[static_cast<size_t>(line)];
    s += cur.substr(0, std::min(cur.size(), static_cast<size_t>(std::max(col, 0))));
    return s;
}

// The class of the receiver before the `->` at `arrow` in `s`.
std::string ReceiverType(const Ctx &c, const std::string &s, size_t arrow, bool *is_class_name) {
    *is_class_name = false;
    size_t end = arrow;
    while (end > 0 && (s[end - 1] == ' ' || s[end - 1] == '\t')) end--;
    const size_t start = ExprStart(s, end);
    const std::string recv = Trim(s.substr(start, end - start));
    if (recv.empty()) return std::string();
    if (IsPackageName(recv) && recv != "shift" && recv != "__PACKAGE__") {
        *is_class_name = true;
        return recv;
    }
    return TypeOfText(c, recv, c.line, 0);
}

// --- Markdown ----------------------------------------------------------------------------------

// The POD of a declaration without its leading heading (the signature says it already).
std::string DocBody(const Decl &d) {
    if (d.pod.empty()) return d.comment;
    std::string pod = d.pod;
    if (d.kind == DK::Package && StartsWith(pod, "=head1 " + d.name + "\n")) pod = pod.substr(8 + d.name.size());
    if (d.kind != DK::Package && (StartsWith(pod, "=head") || StartsWith(pod, "=item"))) {
        const size_t eol = pod.find('\n');
        const std::string title = pod.substr(0, eol);
        const size_t sp = title.find(' ');
        if (sp != std::string::npos && HeadingName(title.substr(sp + 1)) == d.name) {
            pod = eol == std::string::npos ? std::string() : pod.substr(eol + 1);
        }
    }
    return PerlLspPodToMarkdown(pod);
}

// The first sentence of a declaration's documentation.
std::string Summary(const Decl &d) { return FirstSentence(d.pod.empty() ? d.comment : d.pod); }

std::string DeclMarkdown(const std::vector<const FileDecls *> &files, const Decl &d) {
    std::string md = "```perl\n" + d.signature + "\n```";
    if (d.kind == DK::Package) {
        const std::vector<std::string> bases = BasesOf(files, d.name);
        if (!bases.empty()) {
            md += "\n\nInherits from ";
            for (size_t i = 0; i < bases.size(); i++) md += (i ? ", `" : "`") + bases[i] + "`";
            md += ".";
        }
    } else {
        md += "\n\n*" + (d.container.empty() ? std::string("main") : d.container) + "*";
    }
    const std::string body = DocBody(d);
    if (!body.empty()) md += "\n\n" + body;
    return md;
}

PerlLspKind CompletionKind(const Decl &d) {
    switch (d.kind) {
    case DK::Package: return PerlLspKind::Module;
    case DK::Constant: return PerlLspKind::Constant;
    case DK::Sub:
        return d.name == "new" ? PerlLspKind::Constructor : d.is_method ? PerlLspKind::Method : PerlLspKind::Function;
    }
    return PerlLspKind::Text;
}

PerlLspSymbolKind SymbolKind(const Decl &d) {
    switch (d.kind) {
    case DK::Package: return d.is_class ? PerlLspSymbolKind::Class : PerlLspSymbolKind::Package;
    case DK::Constant: return PerlLspSymbolKind::Constant;
    case DK::Sub:
        return d.name == "new" ? PerlLspSymbolKind::Constructor
               : d.is_method   ? PerlLspSymbolKind::Method
                               : PerlLspSymbolKind::Function;
    }
    return PerlLspSymbolKind::Function;
}

// --- Builtins -------------------------------------------------------------------------------------

struct Builtin {
    const char *name;
    const char *sig;
    const char *doc;
};

const Builtin kBuiltins[] = {
    {"abs", "abs VALUE", "The absolute value."},
    {"bless", "bless REF, CLASSNAME", "Makes REF an object of CLASSNAME and returns it."},
    {"chomp", "chomp VARIABLE", "Removes a trailing newline (the input record separator)."},
    {"chop", "chop VARIABLE", "Removes the last character."},
    {"close", "close FILEHANDLE", "Closes a file, pipe or socket."},
    {"defined", "defined EXPR", "Whether EXPR has a value other than undef."},
    {"delete", "delete EXPR", "Removes a hash element (or array element) and returns it."},
    {"die", "die LIST", "Raises an exception with LIST (or an object) as its message."},
    {"each", "each HASH", "The next key/value pair of HASH."},
    {"eval", "eval BLOCK", "Runs BLOCK, catching exceptions into $@."},
    {"exists", "exists EXPR", "Whether a hash key (or array element) exists."},
    {"exit", "exit EXPR", "Ends the program with status EXPR."},
    {"exp", "exp EXPR", "e to the power of EXPR."},
    {"grep", "grep BLOCK LIST", "The elements of LIST for which BLOCK is true ($_ is each one)."},
    {"hex", "hex EXPR", "A hexadecimal string's value."},
    {"index", "index STR, SUBSTR, POSITION", "The position of SUBSTR in STR, or -1."},
    {"int", "int EXPR", "The integer part of EXPR."},
    {"join", "join EXPR, LIST", "The strings of LIST joined with EXPR between them."},
    {"keys", "keys HASH", "The keys of HASH (or the indices of an array)."},
    {"lc", "lc EXPR", "EXPR in lower case."},
    {"length", "length EXPR", "The number of characters of EXPR."},
    {"log", "log EXPR", "The natural logarithm of EXPR."},
    {"map", "map BLOCK LIST", "BLOCK's values for each element of LIST ($_ is each one)."},
    {"oct", "oct EXPR", "An octal (or 0x/0b) string's value."},
    {"open", "open FILEHANDLE, MODE, EXPR", "Opens a file (or a pipe); returns false and sets $! on failure."},
    {"ord", "ord EXPR", "The code point of EXPR's first character."},
    {"pop", "pop ARRAY", "Removes and returns the last element of ARRAY."},
    {"print", "print FILEHANDLE LIST", "Prints LIST (to STDOUT, or the filehandle)."},
    {"printf", "printf FILEHANDLE FORMAT, LIST", "Prints LIST formatted by FORMAT."},
    {"push", "push ARRAY, LIST", "Appends LIST to ARRAY; returns the new length."},
    {"ref", "ref EXPR", "The kind of reference EXPR is (HASH, ARRAY, CODE, ...) or its class; '' when not a reference."},
    {"require", "require EXPR", "Loads a module (or file) at run time, or demands a Perl version."},
    {"return", "return LIST", "Returns LIST from the sub (or eval/do block)."},
    {"reverse", "reverse LIST", "LIST in reverse order (a reversed string in scalar context)."},
    {"say", "say FILEHANDLE LIST", "Prints LIST followed by a newline (use feature 'say')."},
    {"scalar", "scalar EXPR", "Evaluates EXPR in scalar context (an array's length)."},
    {"shift", "shift ARRAY", "Removes and returns the first element of ARRAY (@_ in a sub)."},
    {"sort", "sort BLOCK LIST", "LIST sorted (by BLOCK comparing $a and $b, else as strings)."},
    {"splice", "splice ARRAY, OFFSET, LENGTH, LIST", "Removes (and replaces) elements of ARRAY."},
    {"split", "split /PATTERN/, EXPR, LIMIT", "The fields of EXPR separated by PATTERN."},
    {"sprintf", "sprintf FORMAT, LIST", "LIST formatted by FORMAT as a string."},
    {"sqrt", "sqrt EXPR", "The square root of EXPR."},
    {"substr", "substr EXPR, OFFSET, LENGTH, REPLACEMENT", "A substring of EXPR (assignable)."},
    {"system", "system LIST", "Runs a command and waits; returns its status ($? too)."},
    {"uc", "uc EXPR", "EXPR in upper case."},
    {"ucfirst", "ucfirst EXPR", "EXPR with its first character in upper case."},
    {"undef", "undef EXPR", "Undefines EXPR; the undefined value."},
    {"unshift", "unshift ARRAY, LIST", "Prepends LIST to ARRAY; returns the new length."},
    {"values", "values HASH", "The values of HASH (or an array)."},
    {"wantarray", "wantarray", "Whether the sub was called in list context (undef in void)."},
    {"warn", "warn LIST", "Prints LIST to STDERR as a warning."},
};

const char *const kKeywords[] = {
    "if",     "elsif", "else",  "unless",  "while",   "until",       "for",      "foreach",  "last",     "next",
    "redo",   "sub",   "package", "use",   "no",      "my",          "our",      "local",    "state",    "do",
    "and",    "or",    "not",   "xor",     "eq",      "ne",          "lt",       "gt",       "le",       "ge",
    "cmp",    "qw",    "BEGIN", "END",     "strict",  "warnings",    "__PACKAGE__", "__FILE__", "__LINE__", "__END__",
    "__DATA__",
};

const Builtin *FindBuiltin(const std::string &name) {
    for (const Builtin &b : kBuiltins) {
        if (name == b.name) return &b;
    }
    return nullptr;
}

// --- The node under the cursor ----------------------------------------------------------------------

TSNode NodeAt(const PerlLspDocument &doc, int line, int col) {
    TSNode root = ts_tree_root_node(doc.tree);
    auto at = [&](int c) {
        const TSPoint p{static_cast<uint32_t>(line), static_cast<uint32_t>(std::max(c, 0))};
        return ts_node_named_descendant_for_point_range(root, p, p);
    };
    const std::string &l = doc.lines[static_cast<size_t>(line)];
    // Just past a word: the word.
    if ((col >= static_cast<int>(l.size()) || !IsIdentChar(static_cast<unsigned char>(l[static_cast<size_t>(col)]))) &&
        col > 0 && col <= static_cast<int>(l.size()) && IsIdentChar(static_cast<unsigned char>(l[static_cast<size_t>(col - 1)]))) {
        return at(col - 1);
    }
    return at(col);
}

// What a name node refers to.
enum class What { None, Method, Function, Package, Variable, DeclName };

struct Target {
    What what = What::None;
    TSNode node{};         // the name node
    std::string name;      // method/function/package name; a variable with its sigil key
    std::string receiver;  // methods: the receiver's class ("" when unknown)
    bool receiver_is_class = false;
};

// The variable a varname node names, as a key: `$x[0]` and `@x` are both @x.
std::string VarKey(TSNode name_node, const std::string &src) {
    TSNode v = ts_node_parent(name_node);
    if (ts_node_is_null(v)) return std::string();
    const std::string name = Text(name_node, src);
    const char *vt = ts_node_type(v);
    TSNode p = ts_node_parent(v);
    const char *pt = ts_node_is_null(p) ? "" : ts_node_type(p);
    if (std::strcmp(vt, "scalar") == 0) return "$" + name;
    if (std::strcmp(vt, "array") == 0 || std::strcmp(vt, "arraylen") == 0) return "@" + name;
    if (std::strcmp(vt, "hash") == 0) return "%" + name;
    if (std::strcmp(vt, "container_variable") == 0 || std::strcmp(vt, "slice_container_variable") == 0 ||
        std::strcmp(vt, "keyval_container_variable") == 0) {
        if (std::strstr(pt, "hash") || std::strcmp(vt, "keyval_container_variable") == 0) return "%" + name;
        return "@" + name;
    }
    return std::string();
}

Target TargetAt(const PerlLspDocument &doc, int line, int col) {
    Target t;
    if (!doc.tree || line < 0 || static_cast<size_t>(line) >= doc.lines.size()) return t;
    TSNode n = NodeAt(doc, line, col);
    if (ts_node_is_null(n)) return t;
    t.node = n;
    const std::string &src = doc.text;
    const char *type = ts_node_type(n);
    TSNode parent = ts_node_parent(n);
    const char *ptype = ts_node_is_null(parent) ? "" : ts_node_type(parent);
    if (std::strcmp(type, "method") == 0 && std::strcmp(ptype, "method_call_expression") == 0) {
        t.what = What::Method;
        t.name = Text(n, src);
        TSNode inv = ts_node_child_by_field_name(parent, "invocant", 8);
        if (!ts_node_is_null(inv)) {
            const std::string itext = Text(inv, src);
            if (Is(inv, "bareword") && IsPackageName(itext)) {
                t.receiver = itext;
                t.receiver_is_class = true;
            } else {
                t.receiver = TypeOfText(CtxAt(doc, line), itext, line, 0);
            }
        }
        return t;
    }
    if (std::strcmp(type, "function") == 0) {
        t.what = What::Function;
        t.name = Text(n, src);
        return t;
    }
    if (std::strcmp(type, "package") == 0) {
        t.what = What::Package;
        t.name = Text(n, src);
        return t;
    }
    if (std::strcmp(type, "varname") == 0) {
        t.name = VarKey(n, src);
        t.what = t.name.empty() ? What::None : What::Variable;
        return t;
    }
    if (std::strcmp(type, "bareword") == 0) {
        t.name = Text(n, src);
        if (std::strcmp(ptype, "subroutine_declaration_statement") == 0 ||
            std::strcmp(ptype, "method_declaration_statement") == 0) {
            t.what = What::DeclName;
            return t;
        }
        if (std::strcmp(ptype, "method_call_expression") == 0 || std::strcmp(ptype, "require_expression") == 0 ||
            KnownPackage(Files(&doc), t.name)) {
            t.what = What::Package;
            return t;
        }
        t.what = What::Function;
        return t;
    }
    return t;
}

std::vector<Ref> ResolveTarget(const PerlLspDocument &doc, const Target &t, int line) {
    std::vector<Ref> out;
    const Ctx c = CtxAt(doc, line);
    switch (t.what) {
    case What::Method:
        if (StartsWith(t.name, "SUPER::")) {
            // $class->SUPER::new: the current package's bases.
            for (const std::string &b : BasesOf(c.files, c.pkg)) {
                for (const Ref &r : MembersNamed(c.files, b, t.name.substr(7))) out.push_back(r);
                if (!out.empty()) break;
            }
            return out;
        }
        if (!t.receiver.empty()) {
            out = MembersNamed(c.files, t.receiver, t.name);
            if (!out.empty() || t.receiver_is_class) return out;
        }
        // Receiver unknown: the subs of that name.
        for (const Ref &r : Lookup(c.files, Map::Name, t.name)) {
            if (r.d().kind == DK::Sub) out.push_back(r);
            if (out.size() >= 8) break;
        }
        return out;
    case What::DeclName: {
        const TSPoint p = ts_node_start_point(t.node);
        for (size_t i = 0; i < doc.decls->decls.size(); i++) {
            const Decl &d = doc.decls->decls[i];
            if (d.sel.line == static_cast<int>(p.row) && d.sel.col == static_cast<int>(p.column)) {
                out.push_back({doc.decls.get(), static_cast<int>(i)});
                return out;
            }
        }
        [[fallthrough]];
    }
    case What::Function:
        for (const Ref &r : FunctionsNamed(c, t.name)) {
            out.push_back(r);
            if (out.size() >= 8) break;
        }
        if (out.empty()) out = Lookup(c.files, Map::Package, t.name);
        return out;
    case What::Package:
        return Lookup(c.files, Map::Package, t.name);
    default:
        return out;
    }
}

// The `my`/`our` declaring a variable, nearest before `line` in a block enclosing it.
bool VarDeclaration(const PerlLspDocument &doc, const std::string &key, int line, PerlLspRange *where) {
    bool found = false;
    int best_line = -1;
    std::function<void(TSNode)> walk = [&](TSNode n) {
        const char *type = ts_node_type(n);
        if (std::strcmp(type, "block") == 0 || std::strcmp(type, "block_statement") == 0) {
            if (line < static_cast<int>(ts_node_start_point(n).row) || line > static_cast<int>(ts_node_end_point(n).row)) return;
        }
        if (static_cast<int>(ts_node_start_point(n).row) > line) return;
        if (std::strcmp(type, "variable_declaration") == 0) {
            const uint32_t vc = ts_node_named_child_count(n);
            for (uint32_t k = 0; k < vc; k++) {
                TSNode v = ts_node_named_child(n, k);
                const uint32_t nc = ts_node_named_child_count(v);
                if (nc == 0) continue;
                TSNode name = ts_node_named_child(v, nc - 1);
                if (!Is(name, "varname") || VarKey(name, doc.text) != key) continue;
                const int row = static_cast<int>(ts_node_start_point(v).row);
                if (row >= best_line) {
                    best_line = row;
                    *where = NodeRange(v);
                    found = true;
                }
            }
        }
        const uint32_t count = ts_node_named_child_count(n);
        for (uint32_t i = 0; i < count; i++) walk(ts_node_named_child(n, i));
    };
    walk(ts_tree_root_node(doc.tree));
    return found;
}

}  // namespace

// --- Public API ---------------------------------------------------------------------------------

std::shared_ptr<const PerlLspDocument> PerlLspAnalyze(const std::vector<std::string> &lines, const std::string &path) {
    auto doc = std::make_shared<PerlLspDocument>();
    doc->lines = lines;
    if (doc->lines.empty()) doc->lines.emplace_back();
    doc->path = path.empty() ? std::string() : Canonical(path);
    doc->real = path.empty() ? std::string() : RealPath(doc->path);
    doc->text = JoinLines(doc->lines);
    doc->prolog = !EndsWith(path, ".pm") && std::strcmp(PlDialect(doc->text), "prolog") == 0;
    doc->tree = ts_parser_parse_string(Parser(), nullptr, doc->text.data(), static_cast<uint32_t>(doc->text.size()));
    doc->decls = ExtractDecls(doc->path, doc->text, doc->prolog ? nullptr : doc->tree);
    if (!doc->prolog) CollectAssigns(doc.get());
    return doc;
}

void PerlLspSetWorkspace(const std::vector<std::string> &roots) {
    auto &index = IndexFiles();
    index.clear();
    std::vector<std::string> all_roots;
    // MEP_PERL_PATH first: the binding a workspace uses is what completion needs most.
    if (const char *env = std::getenv("MEP_PERL_PATH")) {
        const std::string s = env;
        size_t start = 0;
        for (size_t i = 0; i <= s.size(); i++) {
            if (i == s.size() || s[i] == ':') {
                if (i > start) all_roots.push_back(s.substr(start, i - start));
                start = i + 1;
            }
        }
    }
    for (const std::string &r : roots) all_roots.push_back(r);
    std::vector<std::string> files;
    std::set<std::string> seen_roots, seen_real;
    ScanBudget budget;
    for (const std::string &r : all_roots) {
        if (r.empty()) continue;
        const std::string c = Canonical(r);
        if (!seen_roots.insert(RealPath(c)).second) continue;
        std::error_code ec;
        if (fs::is_directory(c, ec)) {
            ScanDir(c, &files, 0, &budget);
        } else if (fs::is_regular_file(c, ec)) {
            files.push_back(c);
        }
    }
    for (const std::string &f : files) {
        const std::string c = Canonical(f);
        const std::string real = RealPath(c);
        if (index.count(c) || !seen_real.insert(real).second) continue;
        auto fd = ReadAndExtract(c);
        if (!fd) continue;
        fd->path = c;
        fd->real = real;
        index[c] = fd;
    }
}

void PerlLspIndexFile(const std::string &path) {
    std::string c = Canonical(path);
    auto fd = ReadAndExtract(c);
    if (!fd) return;
    fd->real = RealPath(c);
    for (const auto &kv : IndexFiles()) {
        if (kv.second->real == fd->real) c = kv.first;
    }
    fd->path = c;
    IndexFiles()[c] = fd;
}

size_t PerlLspIndexSize() {
    size_t n = 0;
    for (const auto &kv : IndexFiles()) n += kv.second->decls.size();
    return n;
}

bool PerlLspIsProlog(const PerlLspDocument &doc) { return doc.prolog; }

std::string PerlLspDocFor(const std::string &name_in, const PerlLspDocument *doc) {
    std::string name = Trim(name_in);
    while (!name.empty() && (name.back() == ')' || name.back() == '(' || name.back() == ';')) name.pop_back();
    // $df->select, DataFrame->select, Pkg::Class::method
    std::string owner, member;
    const size_t arrow = name.rfind("->");
    if (arrow != std::string::npos) {
        owner = Trim(name.substr(0, arrow));
        member = Trim(name.substr(arrow + 2));
    } else {
        member = name;
    }
    if (!owner.empty() && owner[0] == '$') {
        // a variable: its type when the document says, else any sub of that name
        const int last = doc ? static_cast<int>(doc->lines.size()) - 1 : 0;
        owner = doc ? TypeOfText(CtxAt(*doc, last), owner, last + 1, 0) : std::string();
    }
    if (!member.empty() && (member[0] == '&' || member[0] == '$')) member = member.substr(1);
    if (member.empty()) return std::string();
    const std::vector<const FileDecls *> files = Files(doc);
    std::vector<Ref> hits;
    std::set<std::string> seen;
    auto add = [&](const Ref &r) {
        if (seen.insert(r.d().qualified + "\n" + r.d().signature).second) hits.push_back(r);
    };
    auto ends_with_parts = [](const std::string &q, const std::string &n) {
        if (q == n) return true;
        return q.size() > n.size() + 2 && EndsWith(q, n) && q.compare(q.size() - n.size() - 2, 2, "::") == 0;
    };
    if (!owner.empty()) {
        // a short or full package name
        std::vector<std::string> classes;
        if (KnownPackage(files, owner)) classes.push_back(owner);
        for (const Ref &r : Lookup(files, Map::Name, LastSegment(owner))) {
            if (r.d().kind == DK::Package && ends_with_parts(r.d().name, owner) &&
                std::find(classes.begin(), classes.end(), r.d().name) == classes.end()) {
                classes.push_back(r.d().name);
            }
        }
        for (const std::string &cls : classes) {
            for (const Ref &m : MembersNamed(files, cls, member)) add(m);
        }
    }
    if (hits.empty()) {
        // Pkg::name, a package, or a bare name.
        const std::string last = LastSegment(member);
        const std::string pkg = PackageOf(member);
        for (const Ref &r : Lookup(files, Map::Name, last)) {
            const Decl &d = r.d();
            if (d.kind == DK::Package) {
                if (ends_with_parts(d.name, member)) add(r);
            } else if (pkg.empty() || ends_with_parts(d.container, pkg)) {
                add(r);
            }
        }
    }
    std::stable_sort(hits.begin(), hits.end(), [](const Ref &a, const Ref &b) {
        return (a.d().kind == DK::Package ? 0 : 1) < (b.d().kind == DK::Package ? 0 : 1);
    });
    std::string out;
    int shown = 0;
    std::set<std::string> listed_pkgs;
    for (const Ref &r : hits) {
        const Decl &d = r.d();
        if (d.kind == DK::Package && !listed_pkgs.insert(d.name).second) continue;
        if (++shown > 20) break;
        if (!out.empty()) out += "\n\n---\n\n";
        out += "## " + d.qualified + "\n\n" + DeclMarkdown(files, d);
        if (d.kind == DK::Package) {
            std::string rows;
            for (const Ref &m : MembersOf(files, d.name)) {
                if (StartsWith(m.d().name, "_") || m.d().name == "DESTROY") continue;
                const std::string first = Summary(m.d());
                rows += "\n- `" + m.d().signature + "`" + (first.empty() ? "" : ": " + first);
            }
            if (!rows.empty()) out += "\n\n**Subs**\n" + rows;
        }
    }
    return out;
}

std::vector<PerlLspOutlineRow> PerlLspOutline(const PerlLspDocument &doc) {
    std::vector<PerlLspOutlineRow> rows;
    for (const Decl &d : doc.decls->decls) {
        PerlLspOutlineRow r;
        r.kind = KindWord(d.kind, d.is_class, d.is_method);
        r.name = d.name;
        r.qualified = d.qualified;
        r.signature = d.signature;
        r.summary = Summary(d);
        r.line = d.sel.line;
        r.depth = d.depth;
        rows.push_back(r);
    }
    return rows;
}

std::vector<PerlLspDiagnostic> PerlLspDiagnostics(const PerlLspDocument &doc) {
    std::vector<PerlLspDiagnostic> out;
    if (!doc.tree || doc.prolog) return out;
    std::function<void(TSNode, int)> walk = [&](TSNode n, int depth) {
        if (out.size() >= 100 || depth > 500) return;
        if (ts_node_is_missing(n)) {
            PerlLspDiagnostic d;
            const TSPoint p = ts_node_start_point(n);
            d.range = {static_cast<int>(p.row), static_cast<int>(p.column), static_cast<int>(p.row), static_cast<int>(p.column)};
            d.code = "missing";
            d.message = std::string("syntax error: missing `") + ts_node_type(n) + "`";
            out.push_back(d);
            return;
        }
        if (ts_node_is_error(n)) {
            PerlLspDiagnostic d;
            // An ERROR often swallows a whole sub; point at the token the brackets give away: a `;`
            // or a closer inside an open `(`/`[`, a mismatched closer, else the innermost opener
            // left unclosed at the end of the file.
            std::vector<TSNode> leaves, stack;
            std::function<void(TSNode)> collect = [&](TSNode x) {
                const uint32_t cc = ts_node_child_count(x);
                if (cc == 0) leaves.push_back(x);
                for (uint32_t i = 0; i < cc && leaves.size() < 20000; i++) collect(ts_node_child(x, i));
            };
            collect(n);
            TSNode culprit{};
            std::string why;
            std::set<uint32_t> c_for;  // the `(` of a C-style for, where `;` belongs
            for (size_t li = 0; li < leaves.size(); li++) {
                const TSNode leaf = leaves[li];
                const char *lt = ts_node_type(leaf);
                if (!std::strcmp(lt, "(") || !std::strcmp(lt, "[") || !std::strcmp(lt, "{")) {
                    if (li > 0 && (!std::strcmp(ts_node_type(leaves[li - 1]), "for") ||
                                   !std::strcmp(ts_node_type(leaves[li - 1]), "foreach"))) {
                        c_for.insert(ts_node_start_byte(leaf));
                    }
                    stack.push_back(leaf);
                    continue;
                }
                const bool closer = !std::strcmp(lt, ")") || !std::strcmp(lt, "]") || !std::strcmp(lt, "}");
                const char want = !std::strcmp(lt, ")") ? '(' : !std::strcmp(lt, "]") ? '[' : '{';
                if (closer) {
                    if (!stack.empty() && ts_node_type(stack.back())[0] == want) {
                        stack.pop_back();
                        continue;
                    }
                    culprit = leaf;
                    why = std::string("unexpected `") + lt + "`";
                    break;
                }
                if (!std::strcmp(lt, ";") && !stack.empty() && ts_node_type(stack.back())[0] != '{' &&
                    !c_for.count(ts_node_start_byte(stack.back()))) {
                    culprit = leaf;
                    why = std::string("unexpected `;` inside `") + ts_node_type(stack.back()) + "`";
                    break;
                }
            }
            if (ts_node_is_null(culprit) && !stack.empty() && ts_node_end_byte(n) >= doc.text.size()) {
                culprit = stack.back();
                why = std::string("unclosed `") + ts_node_type(culprit) + "`";
            }
            if (!ts_node_is_null(culprit)) {
                d.range = NodeRange(culprit);
                d.code = "syntax-error";
                d.message = "syntax error: " + why;
                out.push_back(d);
                return;
            }
            const TSPoint a = ts_node_start_point(n), b = ts_node_end_point(n);
            d.range = {static_cast<int>(a.row), static_cast<int>(a.column), static_cast<int>(b.row), static_cast<int>(b.column)};
            const std::string &l = doc.lines[std::min<size_t>(a.row, doc.lines.size() - 1)];
            if (d.range.end_line > d.range.line) {
                d.range.end_line = d.range.line;
                d.range.end_col = static_cast<int>(l.size());
            }
            d.code = "syntax-error";
            const std::string near = Trim(l.substr(std::min<size_t>(a.column, l.size()), 30));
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

std::vector<PerlLspDiagnostic> PerlLspPerlCheck(const std::string &path, const std::vector<std::string> &lines) {
    std::vector<PerlLspDiagnostic> out;
#if !defined(_WIN32)
    const char *on = std::getenv("MEP_PERL_CHECK");
    if (!on || std::string(on) != "1" || path.empty()) return out;
    std::string perl;
    if (const char *p = std::getenv("PATH")) {
        const std::string s = p;
        size_t start = 0;
        for (size_t i = 0; i <= s.size(); i++) {
            if (i == s.size() || s[i] == ':') {
                const std::string cand = s.substr(start, i - start) + "/perl";
                if (i > start && access(cand.c_str(), X_OK) == 0) {
                    perl = cand;
                    break;
                }
                start = i + 1;
            }
        }
    }
    if (perl.empty()) return out;
    auto quote = [](const std::string &s) {
        std::string q = "'";
        for (char ch : s) q += ch == '\'' ? std::string("'\\''") : std::string(1, ch);
        return q + "'";
    };
    const std::string cmd = quote(perl) + " -c " + quote(path) + " 2>&1";
    std::string result;
    if (FILE *p = popen(cmd.c_str(), "r")) {
        char buf[512];
        size_t got;
        while ((got = std::fread(buf, 1, sizeof buf, p)) > 0) result.append(buf, got);
        pclose(p);
    }
    // "syntax error at FILE line 3, near "..."" / "Global symbol ... at FILE line 4."
    std::istringstream in(result);
    std::string line;
    const std::string marker = " at " + path + " line ";
    while (std::getline(in, line)) {
        const size_t at = line.find(marker);
        if (at == std::string::npos) continue;
        const int ln = std::atoi(line.c_str() + at + marker.size()) - 1;
        if (ln < 0) continue;
        size_t rest = at + marker.size();
        while (rest < line.size() && std::isdigit(static_cast<unsigned char>(line[rest]))) rest++;
        std::string msg = line.substr(0, at) + line.substr(rest);
        while (!msg.empty() && (msg.back() == '.' || msg.back() == ' ')) msg.pop_back();
        PerlLspDiagnostic d;
        const int l = std::max(0, std::min(ln, static_cast<int>(lines.size()) - 1));
        d.range = {l, 0, l, lines.empty() ? 0 : static_cast<int>(lines[static_cast<size_t>(l)].size())};
        d.code = "perl-c";
        d.message = "perl -c: " + Trim(msg);
        out.push_back(d);
        break;
    }
#else
    (void)path;
    (void)lines;
#endif
    return out;
}

std::string PerlLspFormatDiagnostic(const std::string &path, const PerlLspDiagnostic &d) {
    const char *sev = d.severity == PerlLspSeverity::Error         ? "error"
                      : d.severity == PerlLspSeverity::Warning     ? "warning"
                      : d.severity == PerlLspSeverity::Information ? "info"
                                                                   : "hint";
    return path + ":" + std::to_string(d.range.line + 1) + ":" + std::to_string(d.range.col + 1) + ": " + sev + ": " +
           d.message + " [" + d.code + "]";
}

bool PerlLspDiagnosticFails(const PerlLspDiagnostic &d) {
    return d.severity == PerlLspSeverity::Error || d.severity == PerlLspSeverity::Warning;
}

std::vector<PerlLspCompletionItem> PerlLspCompletions(const PerlLspDocument &doc, int line, int col) {
    std::vector<PerlLspCompletionItem> out;
    if (doc.prolog || line < 0 || static_cast<size_t>(line) >= doc.lines.size()) return out;
    const std::string &l = doc.lines[static_cast<size_t>(line)];
    col = std::max(0, std::min(col, static_cast<int>(l.size())));
    int ws = col;
    while (ws > 0 && (IsIdentChar(static_cast<unsigned char>(l[static_cast<size_t>(ws - 1)])) || l[static_cast<size_t>(ws - 1)] == ':')) {
        ws--;
    }
    // `Pkg::` stays whole; a leading `:` (a ternary, a label) does not start a name.
    while (ws < col && l[static_cast<size_t>(ws)] == ':') ws++;
    const std::string prefix = l.substr(static_cast<size_t>(ws), static_cast<size_t>(col - ws));
    const char sigil = ws > 0 ? l[static_cast<size_t>(ws - 1)] : '\0';
    std::set<std::string> seen;
    auto push = [&](const std::string &label, PerlLspKind kind, const std::string &detail, const std::string &docs, int start,
                    const std::string &insert = std::string()) {
        if (!seen.insert(label).second) return;
        PerlLspCompletionItem it;
        it.label = label;
        it.insert_text = insert.empty() ? label : insert;
        it.kind = kind;
        it.detail = detail;
        it.documentation = docs;
        it.replace_start = start;
        it.replace_end = col;
        out.push_back(it);
    };
    auto prefix_ok = [](const std::string &label, const std::string &p) {
        return label.size() >= p.size() && label.compare(0, p.size(), p) == 0;
    };
    const Ctx c = CtxAt(doc, line);
    // After `->`: the receiver's methods.
    {
        int b = ws;
        while (b > 0 && (l[static_cast<size_t>(b - 1)] == ' ' || l[static_cast<size_t>(b - 1)] == '\t')) b--;
        // `->` at the start of a continuation line: the receiver is on the lines above.
        if (b >= 2 && l[static_cast<size_t>(b - 1)] == '>' && l[static_cast<size_t>(b - 2)] == '-' &&
            prefix.find(':') == std::string::npos) {
            const std::string before = TextBefore(doc, line, b - 2, 6);
            bool is_class = false;
            const std::string cls = ReceiverType(c, before, before.size(), &is_class);
            if (cls.empty()) return out;
            for (const Ref &m : MembersOf(c.files, cls)) {
                const Decl &d = m.d();
                if (d.kind != DK::Sub) continue;
                if (d.name == "DESTROY" || d.name == "import" || d.name == "unimport" || d.name == "AUTOLOAD") continue;
                if (StartsWith(d.name, "_") && !StartsWith(prefix, "_")) continue;
                if (!prefix_ok(d.name, prefix)) continue;
                push(d.name, CompletionKind(d), d.signature, DocBody(d), ws);
            }
            return out;
        }
    }
    // A variable after its sigil.
    if (sigil == '$' || sigil == '@' || sigil == '%') {
        std::set<std::string> names;
        std::function<void(TSNode)> walk = [&](TSNode n) {
            if (static_cast<int>(ts_node_start_point(n).row) > line) return;
            if (Is(n, "pod") || Is(n, "comment")) return;
            if (Is(n, "varname")) {
                const std::string key = VarKey(n, doc.text);
                const TSPoint p = ts_node_start_point(n);
                if (!key.empty() && !(static_cast<int>(p.row) == line && static_cast<int>(p.column) == ws)) names.insert(key);
                return;
            }
            const uint32_t count = ts_node_named_child_count(n);
            for (uint32_t i = 0; i < count; i++) walk(ts_node_named_child(n, i));
        };
        TSNode root = ts_tree_root_node(doc.tree);
        if (const Decl *sub = SubAt(doc, line)) {
            const TSPoint a{static_cast<uint32_t>(sub->range.line), static_cast<uint32_t>(sub->range.col)};
            const TSPoint z{static_cast<uint32_t>(sub->range.end_line), static_cast<uint32_t>(sub->range.end_col)};
            walk(ts_node_named_descendant_for_point_range(root, a, z));
            // file-scope variables too, unless the file is huge
            if (doc.lines.size() < 5000) {
                for (uint32_t i = 0; i < ts_node_named_child_count(root); i++) {
                    TSNode st = ts_node_named_child(root, i);
                    if (!Is(st, "subroutine_declaration_statement") && !Is(st, "package_statement")) walk(st);
                }
            }
        } else if (doc.lines.size() < 20000) {
            walk(root);
        }
        for (const char *special : {"$_", "@_", "@ARGV", "%ENV", "$0", "$@", "$!"}) names.insert(special);
        const int start = ws - 1;
        for (const std::string &v : names) {
            if (v.size() < 2) continue;
            const std::string bare = v.substr(1);
            if (!prefix_ok(bare, prefix)) continue;
            // `$` also reaches an element: $x[0] of @x, $h{k} of %h.
            if (v[0] != sigil && sigil != '$') continue;
            push(std::string(1, sigil) + bare, PerlLspKind::Variable, v[0] != sigil ? v : std::string(), "", start);
        }
        return out;
    }
    // Pkg::name
    if (prefix.find("::") != std::string::npos) {
        const std::string pkg = prefix.substr(0, prefix.rfind("::"));
        const std::string last = prefix.substr(prefix.rfind("::") + 2);
        std::set<std::string> pkgs;
        for (const FileDecls *f : c.files) {
            for (const auto &kv : f->packages) {
                if (prefix_ok(kv.first, prefix)) pkgs.insert(kv.first);
            }
        }
        for (const std::string &p : pkgs) {
            if (out.size() > 400) break;
            const Ref r = Lookup(c.files, Map::Package, p).front();
            push(p, PerlLspKind::Module, "package", FirstSentence(r.d().pod), ws);
        }
        for (const Ref &r : Lookup(c.files, Map::Container, pkg)) {
            const Decl &d = r.d();
            if (!prefix_ok(d.name, last) || StartsWith(d.name, "_")) continue;
            push(pkg + "::" + d.name, CompletionKind(d), d.signature, DocBody(d), ws);
        }
        return out;
    }
    if (prefix.empty()) return out;  // names complete once typing starts
    // Names: the document's subs, the `use`d modules' subs, packages, builtins, keywords.
    for (const Decl &d : doc.decls->decls) {
        if (d.kind == DK::Package || !prefix_ok(d.name, prefix)) continue;
        push(d.name, CompletionKind(d), d.signature, DocBody(d), ws);
    }
    for (const std::string &m : doc.decls->uses) {
        for (const Ref &r : Lookup(c.files, Map::Container, m)) {
            const Decl &d = r.d();
            if (StartsWith(d.name, "_") || d.name == "new" || !prefix_ok(d.name, prefix)) continue;
            push(d.name, CompletionKind(d), d.signature, DocBody(d), ws);
            if (out.size() > 400) break;
        }
    }
    {
        std::set<std::string> pkgs;
        for (const FileDecls *f : c.files) {
            for (const auto &kv : f->packages) {
                if (prefix_ok(kv.first, prefix)) pkgs.insert(kv.first);
            }
        }
        size_t n = 0;
        for (const std::string &p : pkgs) {
            if (++n > 200) break;
            push(p, PerlLspKind::Module, "package", FirstSentence(Lookup(c.files, Map::Package, p).front().d().pod), ws);
        }
    }
    for (const Builtin &b : kBuiltins) {
        if (prefix_ok(b.name, prefix)) push(b.name, PerlLspKind::Function, b.sig, b.doc, ws);
    }
    for (const char *k : kKeywords) {
        if (prefix_ok(k, prefix)) push(k, PerlLspKind::Keyword, "", "", ws);
    }
    return out;
}

PerlLspHoverInfo PerlLspHover(const PerlLspDocument &doc, int line, int col) {
    PerlLspHoverInfo info;
    if (doc.prolog) return info;
    const Target t = TargetAt(doc, line, col);
    if (t.what == What::None) return info;
    info.range = NodeRange(t.node);
    const std::vector<const FileDecls *> files = Files(&doc);
    if (t.what == What::Variable) {
        if (t.name[0] != '$') return info;
        const Ctx c = CtxAt(doc, line);
        // The type of its value here (a declaration's own line: what it is assigned).
        std::string ty = VarType(c, t.name, line, static_cast<int>(ts_node_start_point(t.node).column), 0);
        if (ty.empty()) ty = VarType(c, t.name, line, 1 << 20, 0);
        if (ty.empty()) return info;
        info.found = true;
        info.text = "```perl\n" + t.name + ": " + ty + "\n```";
        for (const Ref &r : Lookup(files, Map::Package, ty)) {
            const std::string first = FirstSentence(r.d().pod);
            if (!first.empty()) {
                info.text += "\n\n" + first;
                break;
            }
        }
        return info;
    }
    const std::vector<Ref> refs = ResolveTarget(doc, t, line);
    if (refs.empty()) {
        if (t.what == What::Function) {
            if (const Builtin *b = FindBuiltin(t.name)) {
                info.found = true;
                info.text = std::string("```perl\n") + b->sig + "\n```\n\n" + b->doc + "\n\n*Perl builtin* (`perldoc -f " + b->name + "`)";
            }
        }
        return info;
    }
    info.found = true;
    std::set<std::string> shown;
    for (const Ref &r : refs) {
        if (!shown.insert(r.d().qualified + r.d().signature).second) continue;
        if (!info.text.empty()) info.text += "\n\n---\n\n";
        info.text += DeclMarkdown(files, r.d());
        if (shown.size() >= 3) break;
    }
    return info;
}

PerlLspSignatureHelp PerlLspSignatureAt(const PerlLspDocument &doc, int line, int col) {
    PerlLspSignatureHelp sh;
    if (doc.prolog || line < 0 || static_cast<size_t>(line) >= doc.lines.size()) return sh;
    const std::string s = TextBefore(doc, line, col, 12);
    // Back to the unclosed `(`, counting top-level commas.
    int depth = 0, commas = 0;
    size_t open = std::string::npos;
    char quote = 0;
    for (size_t i = s.size(); i-- > 0;) {
        const char ch = s[i];
        if (quote) {
            if (ch == quote && (i == 0 || s[i - 1] != '\\')) quote = 0;
            continue;
        }
        if (ch == '"' || ch == '\'') {
            quote = ch;
            continue;
        }
        if (ch == ')' || ch == ']' || ch == '}') {
            depth++;
        } else if (ch == '(' || ch == '[' || ch == '{') {
            if (depth == 0) {
                if (ch == '(') open = i;
                break;
            }
            depth--;
        } else if (ch == ',' && depth == 0) {
            commas++;
        } else if (ch == ';' && depth == 0) {
            break;
        }
    }
    if (open == std::string::npos) return sh;
    size_t e = open;
    while (e > 0 && (s[e - 1] == ' ' || s[e - 1] == '\t')) e--;
    size_t b = e;
    while (b > 0 && (IsIdentChar(static_cast<unsigned char>(s[b - 1])) || s[b - 1] == ':')) b--;
    const std::string name = s.substr(b, e - b);
    if (name.empty()) return sh;
    const Ctx c = CtxAt(doc, line);
    std::vector<Ref> refs;
    size_t a = b;
    while (a > 0 && (s[a - 1] == ' ' || s[a - 1] == '\t')) a--;
    if (a >= 2 && s[a - 1] == '>' && s[a - 2] == '-') {
        bool is_class = false;
        const std::string cls = ReceiverType(c, s, a - 2, &is_class);
        if (!cls.empty()) refs = MembersNamed(c.files, cls, name);
        if (refs.empty() && !is_class) {
            for (const Ref &r : Lookup(c.files, Map::Name, name)) {
                if (r.d().kind == DK::Sub) {
                    refs.push_back(r);
                    break;
                }
            }
        }
    } else {
        for (const Ref &r : FunctionsNamed(c, name)) {
            if (r.d().kind == DK::Sub) {
                refs.push_back(r);
                break;
            }
        }
        if (refs.empty()) {
            if (const Builtin *bi = FindBuiltin(name)) {
                sh.found = true;
                sh.label = bi->sig;
                sh.documentation = bi->doc;
                sh.active_param = commas;
                return sh;
            }
        }
    }
    if (refs.empty()) return sh;
    const Decl &d = refs[0].d();
    sh.found = true;
    sh.label = d.name + "(";
    for (size_t i = 0; i < d.params.size(); i++) {
        if (i) sh.label += ", ";
        sh.params.push_back(d.params[i]);
        sh.label += d.params[i];
    }
    sh.label += ")";
    const std::string body = DocBody(d);
    sh.documentation = Summary(d);
    if (sh.documentation.empty()) sh.documentation = body.substr(0, std::min<size_t>(body.size(), 300));
    sh.active_param = d.params.empty() ? 0 : std::min(commas, static_cast<int>(d.params.size()) - 1);
    return sh;
}

std::vector<PerlLspLocation> PerlLspDefinition(const PerlLspDocument &doc, int line, int col) {
    std::vector<PerlLspLocation> out;
    if (doc.prolog) return out;
    const Target t = TargetAt(doc, line, col);
    if (t.what == What::None) return out;
    if (t.what == What::Variable) {
        PerlLspRange r;
        if (VarDeclaration(doc, t.name, line, &r)) out.push_back({"", r});
        return out;
    }
    for (const Ref &r : ResolveTarget(doc, t, line)) {
        PerlLspLocation loc;
        loc.path = r.file == doc.decls.get() ? std::string() : r.file->path;
        loc.range = r.d().sel;
        out.push_back(loc);
    }
    return out;
}

namespace {

// The occurrences of the symbol under the cursor in the document: a sub's calls and declaration
// document-wide, a variable's uses within its sub.
std::vector<PerlLspReference> Occurrences(const PerlLspDocument &doc, int line, int col, Target *target) {
    std::vector<PerlLspReference> out;
    const Target t = TargetAt(doc, line, col);
    *target = t;
    if (t.what == What::None || t.what == What::Package) return out;
    int s0 = 0, s1 = 1 << 30;
    if (t.what == What::Variable) {
        if (const Decl *sub = SubAt(doc, line)) {
            s0 = sub->range.line;
            s1 = sub->range.end_line;
        }
    }
    std::function<void(TSNode)> walk = [&](TSNode n) {
        const int row = static_cast<int>(ts_node_start_point(n).row);
        if (static_cast<int>(ts_node_end_point(n).row) < s0 || row > s1) return;
        const char *type = ts_node_type(n);
        if (std::strcmp(type, "pod") == 0 || std::strcmp(type, "comment") == 0) return;
        if (t.what == What::Variable) {
            if (std::strcmp(type, "varname") == 0 && VarKey(n, doc.text) == t.name) {
                TSNode v = ts_node_parent(n);
                TSNode p = ts_node_is_null(v) ? v : ts_node_parent(v);
                out.push_back({NodeRange(n), Is(p, "variable_declaration")});
            }
        } else if ((std::strcmp(type, "method") == 0 || std::strcmp(type, "function") == 0) && Text(n, doc.text) == t.name) {
            out.push_back({NodeRange(n), false});
        } else if (std::strcmp(type, "bareword") == 0 && Text(n, doc.text) == t.name) {
            TSNode p = ts_node_parent(n);
            if (Is(p, "subroutine_declaration_statement") || Is(p, "method_declaration_statement")) {
                out.push_back({NodeRange(n), true});
            }
        }
        const uint32_t count = ts_node_named_child_count(n);
        for (uint32_t i = 0; i < count; i++) walk(ts_node_named_child(n, i));
    };
    walk(ts_tree_root_node(doc.tree));
    return out;
}

bool ValidName(const std::string &s) {
    if (s.empty() || !IsIdentStart(static_cast<unsigned char>(s[0]))) return false;
    for (char ch : s) {
        if (!IsIdentChar(static_cast<unsigned char>(ch))) return false;
    }
    return true;
}

}  // namespace

std::vector<PerlLspReference> PerlLspReferences(const PerlLspDocument &doc, int line, int col) {
    if (doc.prolog || !doc.tree) return {};
    Target t;
    return Occurrences(doc, line, col, &t);
}

PerlLspRenameTarget PerlLspPrepareRename(const PerlLspDocument &doc, int line, int col) {
    PerlLspRenameTarget r;
    if (doc.prolog || !doc.tree) return r;
    Target t;
    if (Occurrences(doc, line, col, &t).empty()) return r;
    r.found = true;
    r.range = NodeRange(t.node);
    r.placeholder = Text(t.node, doc.text);
    return r;
}

std::vector<PerlLspTextEdit> PerlLspRename(const PerlLspDocument &doc, int line, int col, const std::string &new_name_in,
                                           std::string *error) {
    std::vector<PerlLspTextEdit> edits;
    if (doc.prolog || !doc.tree) {
        *error = "not a Perl document";
        return edits;
    }
    std::string new_name = new_name_in;
    if (!new_name.empty() && (new_name[0] == '$' || new_name[0] == '@' || new_name[0] == '%' || new_name[0] == '&')) {
        new_name = new_name.substr(1);
    }
    if (!ValidName(new_name)) {
        *error = "not a Perl name: " + new_name_in;
        return edits;
    }
    Target t;
    const std::vector<PerlLspReference> refs = Occurrences(doc, line, col, &t);
    if (refs.empty()) {
        *error = "nothing to rename here";
        return edits;
    }
    for (const PerlLspReference &r : refs) edits.push_back({r.range, new_name});
    return edits;
}

std::vector<PerlLspSymbol> PerlLspSymbols(const PerlLspDocument &doc) {
    std::vector<PerlLspSymbol> out;
    for (const Decl &d : doc.decls->decls) {
        PerlLspSymbol s;
        s.name = d.name;
        s.detail = d.kind == DK::Package ? std::string() : d.signature;
        s.kind = SymbolKind(d);
        s.range = d.range;
        s.sel_range = d.sel;
        s.parent = d.parent;
        out.push_back(s);
    }
    return out;
}

std::vector<PerlLspFold> PerlLspFolds(const PerlLspDocument &doc) {
    std::vector<PerlLspFold> out;
    if (!doc.tree || doc.prolog) return out;
    int comment_start = -1, comment_end = -2;
    int use_start = -1, use_end = -2;
    std::function<void(TSNode)> walk = [&](TSNode n) {
        const char *type = ts_node_type(n);
        const int a = static_cast<int>(ts_node_start_point(n).row);
        const int b = static_cast<int>(ts_node_end_point(n).row);
        if (std::strcmp(type, "comment") == 0) {
            if (a == comment_end + 1) {
                comment_end = a;
            } else {
                if (comment_start >= 0 && comment_end > comment_start) out.push_back({comment_start, comment_end, "comment"});
                comment_start = comment_end = a;
            }
            return;
        }
        if (std::strcmp(type, "use_statement") == 0 && b == a) {
            if (a == use_end + 1) {
                use_end = a;
            } else {
                if (use_start >= 0 && use_end > use_start) out.push_back({use_start, use_end, "imports"});
                use_start = use_end = a;
            }
        }
        if (std::strcmp(type, "pod") == 0) {
            const int end = b > a && ts_node_end_point(n).column == 0 ? b - 1 : b;
            if (end > a) out.push_back({a, end, "comment"});
            return;
        }
        if (std::strcmp(type, "heredoc_content") == 0) {
            if (b - 1 > a) out.push_back({a > 0 ? a - 1 : a, b - 1, ""});
            return;
        }
        if ((std::strcmp(type, "block") == 0 || std::strcmp(type, "anonymous_array_expression") == 0 ||
             std::strcmp(type, "anonymous_hash_expression") == 0 || std::strcmp(type, "list_expression") == 0) &&
            b - 1 > a) {
            out.push_back({a, b - 1, ""});
        }
        const uint32_t count = ts_node_named_child_count(n);
        for (uint32_t i = 0; i < count; i++) walk(ts_node_named_child(n, i));
    };
    walk(ts_tree_root_node(doc.tree));
    if (comment_start >= 0 && comment_end > comment_start) out.push_back({comment_start, comment_end, "comment"});
    if (use_start >= 0 && use_end > use_start) out.push_back({use_start, use_end, "imports"});
    std::sort(out.begin(), out.end(), [](const PerlLspFold &x, const PerlLspFold &y) {
        return x.start_line != y.start_line ? x.start_line < y.start_line : x.end_line > y.end_line;
    });
    std::vector<PerlLspFold> uniq;
    for (const PerlLspFold &f : out) {
        if (!uniq.empty() && uniq.back().start_line == f.start_line) continue;
        uniq.push_back(f);
    }
    return uniq;
}

std::vector<PerlLspTextEdit> PerlLspFormat(const std::vector<std::string> &lines, int indent, std::string *error,
                                           int first_line, int last_line) {
    std::vector<PerlLspTextEdit> edits;
    const std::string text = JoinLines(lines);
    if (std::strcmp(PlDialect(text), "perl") != 0) {
        *error = "this file reads as Prolog, not Perl: not formatted";
        return edits;
    }
    perlfmt::Options opts;
    if (indent > 0 && indent <= 16) opts.indent = indent;
    const perlfmt::Result r = perlfmt::Format(text, opts);
    if (!r.ok) {
        int line = r.error_line;
        std::string what = r.error;
        if (line > 0) {
            // The diagnostics point closer to the mistake than the ERROR node's start.
            const auto doc = PerlLspAnalyze(lines);
            const std::vector<PerlLspDiagnostic> diags = PerlLspDiagnostics(*doc);
            if (!diags.empty()) {
                line = diags[0].range.line + 1;
                what = diags[0].message + ": not formatted";
            }
        }
        *error = line > 0 ? "line " + std::to_string(line) + ": " + what : what;
        return edits;
    }
    std::vector<std::string> out = SplitLines(r.text);
    // The formatter ends the text with a newline; the editor's lines hold that last empty line
    // only when the input did.
    if (!out.empty() && out.back().empty() && !(!lines.empty() && lines.back().empty())) out.pop_back();
    const size_t common = std::min(out.size(), lines.size());
    for (size_t i = 0; i < common; i++) {
        if (first_line >= 0 && (static_cast<int>(i) < first_line || static_cast<int>(i) > last_line)) continue;
        std::string old = lines[i];
        if (!old.empty() && old.back() == '\r') old.pop_back();
        if (out[i] == old) continue;
        edits.push_back({{static_cast<int>(i), 0, static_cast<int>(i), static_cast<int>(lines[i].size())}, out[i]});
    }
    if (first_line < 0 && out.size() < lines.size() && !out.empty()) {
        // trailing blank lines dropped
        const int keep = static_cast<int>(out.size()) - 1;
        const int last = static_cast<int>(lines.size()) - 1;
        edits.push_back({{keep, static_cast<int>(lines[static_cast<size_t>(keep)].size()), last,
                          static_cast<int>(lines[static_cast<size_t>(last)].size())},
                         ""});
    }
    return edits;
}
