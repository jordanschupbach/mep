// The analysis half of mep's own Prolog language server (prolog_lsp.h).
#include "prolog_lsp.h"

#include <tree_sitter/api.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "pl_dialect.h"
#include "prolog_lsp_builtins.h"

extern "C" const TSLanguage *tree_sitter_prolog(void);

namespace fs = std::filesystem;

namespace {

// --- Small helpers ----------------------------------------------------------------------------

std::string Trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) a++;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) b--;
    return std::string(s.substr(a, b - a));
}

std::string Collapse(std::string_view s) {
    std::string out;
    bool space = false;
    for (char c : s) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            space = !out.empty();
            continue;
        }
        if (space) out += ' ';
        space = false;
        out += c;
    }
    return out;
}

bool StartsWith(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.substr(0, p.size()) == p; }
bool EndsWith(std::string_view s, std::string_view p) {
    return s.size() >= p.size() && s.substr(s.size() - p.size()) == p;
}

bool LowerStartsWith(std::string_view s, std::string_view p) {
    if (s.size() < p.size()) return false;
    for (size_t i = 0; i < p.size(); i++) {
        if (std::tolower(static_cast<unsigned char>(s[i])) != std::tolower(static_cast<unsigned char>(p[i]))) return false;
    }
    return true;
}

bool IsAlnum(unsigned char c) { return std::isalnum(c) || c == '_' || c >= 0x80; }

std::string Code(const std::string &s) {
    if (s.find('`') == std::string::npos) return "`" + s + "`";
    return "`` " + s + " ``";
}

// An atom as written ('it''s', '$x', foo) -> its name.
std::string Unquote(std::string_view s) {
    if (s.size() < 2 || s.front() != '\'' || s.back() != '\'') return std::string(s);
    std::string out;
    for (size_t i = 1; i + 1 < s.size(); i++) {
        const char c = s[i];
        if (c == '\'' && i + 2 < s.size() && s[i + 1] == '\'') {
            out += '\'';
            i++;
        } else if (c == '\\' && i + 2 < s.size()) {
            const char e = s[++i];
            switch (e) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case '\n': break;
                default: out += e; break;
            }
        } else {
            out += c;
        }
    }
    return out;
}

bool IsSolo(std::string_view s) { return s == "!" || s == ";" || s == "[]" || s == "{}" || s == ","; }
bool IsGraphic(unsigned char c) { return c != 0 && std::strchr("#$&*+-./:<=>?@^~\\", c) != nullptr; }

// Whether `name` is an atom that needs no quotes: foo_Bar1, a symbol-char atom (=..), or a solo one.
bool PlainAtom(std::string_view name) {
    if (name.empty()) return false;
    if (IsSolo(name)) return true;
    if (std::islower(static_cast<unsigned char>(name[0]))) {
        for (char c : name) {
            if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_')) return false;
        }
        return true;
    }
    for (char c : name) {
        if (!IsGraphic(static_cast<unsigned char>(c))) return false;
    }
    return true;
}

std::string QuoteAtom(const std::string &name) {
    if (PlainAtom(name)) return name;
    std::string out = "'";
    for (char c : name) {
        if (c == '\'') out += "''";
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else out += c;
    }
    return out + "'";
}

std::string KeyOf(const std::string &name, int arity) { return name + "/" + std::to_string(arity); }

// name/arity as Prolog writes it: name//N for a grammar rule (whose predicate arity is N+2).
std::string Indicator(const std::string &name, int arity, bool dcg) {
    return dcg ? QuoteAtom(name) + "//" + std::to_string(arity - 2) : QuoteAtom(name) + "/" + std::to_string(arity);
}

// --- PlDoc ------------------------------------------------------------------------------------

// A mode line (`name(+A, -B:type) is det`, `name(?X)//`, `name`) -> its name and arity (a grammar
// rule's +2). False for an operator mode (`+X = +Y`) or anything else.
bool ParseMode(std::string_view m, std::string *name, int *arity, bool *dcg) {
    m = std::string_view(m.data(), m.size());
    while (!m.empty() && std::isspace(static_cast<unsigned char>(m.front()))) m.remove_prefix(1);
    size_t i = 0;
    // A module qualifier: lists:append(...).
    std::string n;
    auto read_name = [&](size_t at, size_t *end) -> std::string {
        if (at < m.size() && m[at] == '\'') {
            size_t j = at + 1;
            while (j < m.size()) {
                if (m[j] == '\'' && j + 1 < m.size() && m[j + 1] == '\'') {
                    j += 2;
                    continue;
                }
                if (m[j] == '\'') break;
                j++;
            }
            if (j >= m.size()) return std::string();
            *end = j + 1;
            return Unquote(m.substr(at, j + 1 - at));
        }
        if (at < m.size() && std::islower(static_cast<unsigned char>(m[at]))) {
            size_t j = at;
            while (j < m.size() && (std::isalnum(static_cast<unsigned char>(m[j])) || m[j] == '_')) j++;
            *end = j;
            return std::string(m.substr(at, j - at));
        }
        return std::string();
    };
    size_t end = 0;
    n = read_name(0, &end);
    if (n.empty()) return false;
    i = end;
    if (i < m.size() && m[i] == ':' && i + 1 < m.size() && m[i + 1] != '-') {
        size_t e2 = 0;
        const std::string n2 = read_name(i + 1, &e2);
        if (!n2.empty()) {
            n = n2;
            i = e2;
        }
    }
    int args = 0;
    if (i < m.size() && m[i] == '(') {
        int depth = 0;
        args = 1;
        bool closed = false;
        char quote = 0;
        for (; i < m.size(); i++) {
            const char c = m[i];
            if (quote) {
                if (c == quote) quote = 0;
                continue;
            }
            if (c == '\'' || c == '"' || c == '`') {
                // 0'c is a character code, not a quote.
                if (c == '\'' && i > 0 && m[i - 1] == '0') {
                    i++;
                    continue;
                }
                quote = c;
            } else if (c == '(' || c == '[' || c == '{') {
                depth++;
            } else if (c == ')' || c == ']' || c == '}') {
                if (--depth == 0) {
                    closed = true;
                    i++;
                    break;
                }
            } else if (c == ',' && depth == 1) {
                args++;
            }
        }
        if (!closed) return false;
        if (args == 1) {
            // name() has no arguments.
            const size_t open = m.find('(');
            if (Trim(m.substr(open + 1, i - open - 2)).empty()) args = 0;
        }
    } else if (i < m.size() && !std::isspace(static_cast<unsigned char>(m[i])) && m[i] != '/' && m[i] != '.') {
        return false;
    }
    std::string_view rest = m.substr(std::min(i, m.size()));
    while (!rest.empty() && rest.front() == ' ') rest.remove_prefix(1);
    *dcg = StartsWith(rest, "//");
    if (!*dcg && !rest.empty() && !StartsWith(rest, "is ") && !StartsWith(rest, "is\t") && rest != "." &&
        !StartsWith(rest, "as ") && !StartsWith(rest, "%")) {
        return false;
    }
    *name = n;
    *arity = args + (*dcg ? 2 : 0);
    return true;
}

// A mode line as shown: whitespace collapsed, without the full stop.
std::string ModeText(const std::string &m) {
    std::string s = Collapse(m);
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s;
}

struct DocBlock {
    std::vector<std::string> modes;  // the mode lines, whitespace collapsed
    std::string body;                // the comment text after them, `%` and common indentation removed
    int start_line = 0, end_line = 0;
    bool structured = false;  // %! / %% / /** */: PlDoc proper
    bool module_doc = false;  // /** <module> Title
    std::string title;        // a module doc's title line
};

// Removes the indentation every non-blank line shares.
std::string Dedent(const std::vector<std::string> &lines) {
    size_t common = std::string::npos;
    for (const std::string &l : lines) {
        size_t i = 0;
        while (i < l.size() && (l[i] == ' ' || l[i] == '\t')) i++;
        if (i == l.size()) continue;
        common = std::min(common, i);
    }
    if (common == std::string::npos) common = 0;
    std::string out;
    for (const std::string &l : lines) {
        std::string t = l.size() > common ? l.substr(common) : Trim(l);
        while (!t.empty() && std::isspace(static_cast<unsigned char>(t.back()))) t.pop_back();
        out += t + "\n";
    }
    while (!out.empty() && (out.back() == '\n')) out.pop_back();
    while (!out.empty() && out.front() == '\n') out.erase(0, 1);
    return out;
}

bool BalancedParens(std::string_view s) {
    int depth = 0;
    char quote = 0;
    for (size_t i = 0; i < s.size(); i++) {
        const char c = s[i];
        if (quote) {
            if (c == quote) quote = 0;
            continue;
        }
        if (c == '\'' && i > 0 && s[i - 1] == '0') continue;
        if (c == '\'' || c == '"') quote = c;
        else if (c == '(' || c == '[' || c == '{') depth++;
        else if (c == ')' || c == ']' || c == '}') depth--;
    }
    return depth <= 0;
}

// The comment blocks of a file: runs of `%` lines at column 0 and /* */ blocks starting at column 0.
std::vector<DocBlock> ScanDocBlocks(const std::vector<std::string_view> &lines) {
    std::vector<DocBlock> out;
    const int n = static_cast<int>(lines.size());
    for (int i = 0; i < n; i++) {
        std::string_view l = lines[static_cast<size_t>(i)];
        if (StartsWith(l, "/*")) {
            DocBlock b;
            b.start_line = i;
            std::vector<std::string> body;
            const bool pldoc = StartsWith(l, "/**") && !StartsWith(l, "/***");
            std::string_view first = l.substr(pldoc ? 3 : 2);
            int j = i;
            bool closed = false;
            {
                const size_t c = first.find("*/");
                if (c != std::string_view::npos) {
                    first = first.substr(0, c);
                    closed = true;
                }
            }
            body.emplace_back(first);
            while (!closed && ++j < n) {
                std::string_view t = lines[static_cast<size_t>(j)];
                const size_t c = t.find("*/");
                if (c != std::string_view::npos) {
                    t = t.substr(0, c);
                    closed = true;
                }
                // ` * text` continuation stars.
                std::string s(t);
                const std::string tt = Trim(s);
                if (StartsWith(tt, "* ") || tt == "*") {
                    const size_t star = s.find('*');
                    s = s.substr(0, star) + " " + s.substr(star + 1);
                }
                body.push_back(s);
            }
            b.end_line = std::min(j, n - 1);
            i = b.end_line;
            if (!pldoc) {
                b.body = Dedent(body);
                out.push_back(b);
                continue;
            }
            b.structured = true;
            const std::string head = Trim(body[0]);
            if (StartsWith(head, "<module>")) {
                b.module_doc = true;
                b.title = Trim(head.substr(8));
                body.erase(body.begin());
                b.body = Dedent(body);
                out.push_back(b);
                continue;
            }
            // Leading mode lines up to the first blank line.
            size_t k = 0;
            while (k < body.size() && Trim(body[k]).empty()) k++;
            std::vector<std::string> modes;
            size_t m = k;
            for (; m < body.size(); m++) {
                std::string t = Trim(body[m]);
                if (t.empty()) break;
                std::string nm;
                int ar = 0;
                bool dcg = false;
                while (!BalancedParens(t) && m + 1 < body.size()) t += " " + Trim(body[++m]);
                if (!ParseMode(t, &nm, &ar, &dcg)) break;
                modes.push_back(ModeText(t));
            }
            if (!modes.empty()) {
                b.modes = modes;
                body.erase(body.begin(), body.begin() + static_cast<long>(m));
            }
            b.body = Dedent(body);
            out.push_back(b);
            continue;
        }
        if (l.empty() || l[0] != '%') continue;
        DocBlock b;
        b.start_line = i;
        int j = i;
        while (j + 1 < n && !lines[static_cast<size_t>(j + 1)].empty() && lines[static_cast<size_t>(j + 1)][0] == '%') j++;
        b.end_line = j;
        std::vector<std::string> body;
        int k = i;
        const bool pldoc = StartsWith(l, "%!") || (StartsWith(l, "%%") && !StartsWith(l, "%%%"));
        if (pldoc) {
            b.structured = true;
            while (k <= j) {
                std::string_view t = lines[static_cast<size_t>(k)];
                if (!(StartsWith(t, "%!") || (StartsWith(t, "%%") && !StartsWith(t, "%%%")))) break;
                std::string mode = Trim(t.substr(2));
                while (!BalancedParens(mode) && k + 1 <= j) mode += " " + Trim(lines[static_cast<size_t>(++k)].substr(1));
                if (!mode.empty()) b.modes.push_back(ModeText(mode));
                k++;
            }
        }
        for (; k <= j; k++) body.emplace_back(lines[static_cast<size_t>(k)].substr(1));
        b.body = Dedent(body);
        out.push_back(b);
        i = j;
    }
    return out;
}

// Inline PlDoc -> Markdown: PlDoc already writes `code`, *bold* and _italic_; name/arity stays.
std::string InlinePlDoc(const std::string &s) { return s; }

struct TagLine {
    std::string tag, text;
};

std::string RenderPlDoc(const std::string &raw) {
    std::string out;
    std::vector<TagLine> tags;
    std::istringstream in(raw);
    std::string line;
    bool code = false;
    std::string para;
    auto flush = [&]() {
        if (!para.empty()) {
            if (!out.empty()) out += "\n\n";
            out += para;
            para.clear();
        }
    };
    while (std::getline(in, line)) {
        const std::string t = Trim(line);
        if (t == "==" || StartsWith(t, "```")) {
            if (!code) {
                flush();
                if (!out.empty()) out += "\n\n";
                out += "```prolog";
                code = true;
            } else {
                out += "\n```";
                code = false;
            }
            continue;
        }
        if (code) {
            out += "\n" + line;
            continue;
        }
        if (!t.empty() && t[0] == '@' && t.size() > 1 && std::isalpha(static_cast<unsigned char>(t[1]))) {
            flush();
            size_t e = 1;
            while (e < t.size() && std::isalpha(static_cast<unsigned char>(t[e]))) e++;
            tags.push_back({t.substr(1, e - 1), Trim(t.substr(e))});
            continue;
        }
        if (!tags.empty() && !t.empty() && para.empty() && out.size() >= 0 && !line.empty() &&
            std::isspace(static_cast<unsigned char>(line[0]))) {
            tags.back().text += " " + t;
            continue;
        }
        if (t.empty()) {
            flush();
            if (!tags.empty()) tags.push_back({"", ""});
            continue;
        }
        if (!tags.empty() && !tags.back().tag.empty() && para.empty()) {
            // A tag's text continues on unindented lines too, up to a blank line.
            tags.back().text += " " + t;
            continue;
        }
        const bool item = StartsWith(t, "- ") || StartsWith(t, "* ") ||
                          (t.size() > 2 && std::isdigit(static_cast<unsigned char>(t[0])) && t.find(". ") < 4);
        if (item) {
            if (!para.empty()) para += "\n";
            para += t;
        } else {
            if (!para.empty()) para += (para.find('\n') != std::string::npos || StartsWith(para, "- ") ? "\n" : " ");
            para += t;
        }
    }
    if (code) out += "\n```";
    flush();
    std::string args, throws, see, other;
    for (const TagLine &tl : tags) {
        if (tl.tag.empty()) continue;
        if (tl.tag == "arg" || tl.tag == "param") {
            std::string name = tl.text, text;
            const size_t sp = tl.text.find(' ');
            if (sp != std::string::npos) {
                name = tl.text.substr(0, sp);
                text = Trim(tl.text.substr(sp + 1));
            }
            args += "- " + Code(name) + (text.empty() ? "" : " — " + InlinePlDoc(text)) + "\n";
        } else if (tl.tag == "throws" || tl.tag == "error") {
            throws += "- " + InlinePlDoc(tl.text) + "\n";
        } else if (tl.tag == "see") {
            see += "- " + InlinePlDoc(tl.text) + "\n";
        } else {
            other += "*@" + tl.tag + "* " + InlinePlDoc(tl.text) + "\n\n";
        }
    }
    auto section = [&](const char *title, std::string body) {
        if (body.empty()) return;
        while (!body.empty() && body.back() == '\n') body.pop_back();
        if (!out.empty()) out += "\n\n";
        out += std::string("**") + title + "**\n\n" + body;
    };
    section("Arguments", args);
    section("Throws", throws);
    section("See also", see);
    while (!other.empty() && other.back() == '\n') other.pop_back();
    if (!other.empty()) out += (out.empty() ? "" : "\n\n") + other;
    return out;
}

std::string FirstSentence(const std::string &raw) {
    std::string s;
    std::istringstream in(raw);
    std::string line;
    while (std::getline(in, line)) {
        const std::string t = Trim(line);
        if (t.empty()) {
            if (!s.empty()) break;
            continue;
        }
        if (t == "==" || t[0] == '@') break;
        s += (s.empty() ? "" : " ") + t;
    }
    for (size_t i = 0; i + 1 < s.size(); i++) {
        if (s[i] == '.' && s[i + 1] == ' ') return s.substr(0, i + 1);
    }
    if (s.size() > 200) s = s.substr(0, 200) + "…";
    return s;
}

// The @arg text of argument `name` in a raw PlDoc body.
std::string ArgDoc(const std::string &raw, const std::string &name) {
    std::istringstream in(raw);
    std::string line, found;
    bool in_tag = false;
    while (std::getline(in, line)) {
        const std::string t = Trim(line);
        if (in_tag) {
            if (t.empty() || t[0] == '@') break;
            found += " " + t;
            continue;
        }
        if (StartsWith(t, "@arg ") || StartsWith(t, "@param ")) {
            std::string rest = Trim(t.substr(t.find(' ') + 1));
            const size_t sp = rest.find(' ');
            const std::string n = sp == std::string::npos ? rest : rest.substr(0, sp);
            if (n == name) {
                found = sp == std::string::npos ? "" : Trim(rest.substr(sp + 1));
                in_tag = true;
            }
        }
    }
    return found;
}

// --- The tree ------------------------------------------------------------------------------------

struct Tree {
    std::string_view text;
    std::string_view Text(TSNode n) const {
        const uint32_t a = ts_node_start_byte(n), b = ts_node_end_byte(n);
        if (a >= text.size() || b <= a) return std::string_view();
        return text.substr(a, std::min<size_t>(b, text.size()) - a);
    }
};

bool Is(TSNode n, const char *type) { return !ts_node_is_null(n) && std::strcmp(ts_node_type(n), type) == 0; }

// The node's children, through a cursor (ts_node_child is linear in the index).
std::vector<TSNode> Children(TSNode n) {
    std::vector<TSNode> out;
    if (ts_node_is_null(n)) return out;
    TSTreeCursor c = ts_tree_cursor_new(n);
    if (ts_tree_cursor_goto_first_child(&c)) {
        do {
            out.push_back(ts_tree_cursor_current_node(&c));
        } while (ts_tree_cursor_goto_next_sibling(&c));
    }
    ts_tree_cursor_delete(&c);
    return out;
}

// Named children that are not comments.
std::vector<TSNode> Terms(TSNode n) {
    std::vector<TSNode> out;
    for (TSNode c : Children(n)) {
        if (ts_node_is_named(c) && !Is(c, "comment")) out.push_back(c);
    }
    return out;
}

// An operator_notation's operator text and operands ("" and the inner term for `( T )`).
struct OpView {
    std::string op;
    bool prefix = false;
    bool paren = false;
    TSNode left{}, right{};  // right is the only operand of a prefix operator and of `( T )`
};

OpView ViewOp(const Tree &t, TSNode n) {
    OpView v;
    const TSNode op = ts_node_child_by_field_name(n, "operator", 8);
    std::vector<TSNode> terms;
    bool first_open = false;
    const std::vector<TSNode> kids = Children(n);
    for (size_t i = 0; i < kids.size(); i++) {
        const TSNode c = kids[i];
        if (i == 0 && Is(c, "open")) first_open = true;
        if (!ts_node_is_null(op) && ts_node_eq(c, op)) continue;
        if (!ts_node_is_named(c) || Is(c, "comment") || Is(c, "open") || Is(c, "close")) continue;
        terms.push_back(c);
    }
    if (first_open) {
        v.paren = true;
        if (!terms.empty()) v.right = terms[0];
        return v;
    }
    if (ts_node_is_null(op)) return v;
    v.op = std::string(t.Text(op));
    if (terms.size() == 1) {
        v.prefix = true;
        v.right = terms[0];
    } else if (terms.size() >= 2) {
        v.left = terms[0];
        v.right = terms[1];
    }
    return v;
}

// The arguments of a functional_notation.
std::vector<TSNode> Args(TSNode f) {
    std::vector<TSNode> out;
    for (TSNode c : Children(f)) {
        if (!Is(c, "arg_list")) continue;
        for (TSNode a : Children(c)) {
            if (ts_node_is_named(a) && !Is(a, "arg_list_separator") && !Is(a, "comment")) out.push_back(a);
        }
    }
    return out;
}

TSNode FunctorAtom(TSNode f) { return ts_node_child_by_field_name(f, "function", 8); }

// The name of an atom node: unquoted; [] and {} as written.
std::string AtomName(const Tree &t, TSNode a) { return Unquote(t.Text(a)); }

bool IsNeck(const std::string &op) { return op == ":-" || op == "-->" || op == "=>" || op == "==>"; }
bool IsDcgNeck(const std::string &op) { return op == "-->" || op == "==>"; }
bool IsControl(const std::string &op) {
    return op == "," || op == ";" || op == "|" || op == "->" || op == "*->" || op == "\\+";
}

// A callable term's functor: the name, arity and name node of an atom or functional_notation;
// false for anything else.
bool Callable(const Tree &t, TSNode n, std::string *name, int *arity, TSNode *name_node) {
    if (Is(n, "atom")) {
        *name = AtomName(t, n);
        *arity = 0;
        *name_node = n;
        return true;
    }
    if (Is(n, "functional_notation")) {
        const TSNode a = FunctorAtom(n);
        if (ts_node_is_null(a)) return false;
        *name = AtomName(t, a);
        *arity = static_cast<int>(Args(n).size());
        *name_node = a;
        return true;
    }
    return false;
}

// A clause's parts: its head (Module:Head unwrapped into `qual`), body (null for a fact) and neck.
struct ClauseView {
    TSNode head{}, body{};
    std::string neck;  // "" for a fact
    std::string qual;  // Module of a Module:Head clause
    TSNode term{};
};

ClauseView ViewClause(const Tree &t, TSNode clause) {
    ClauseView cv;
    const std::vector<TSNode> terms = Terms(clause);
    for (TSNode c : terms) {
        if (Is(c, "end") || Is(c, "directive_head")) continue;
        cv.term = c;
        break;
    }
    if (ts_node_is_null(cv.term)) return cv;
    TSNode h = cv.term;
    if (Is(h, "operator_notation")) {
        const OpView v = ViewOp(t, h);
        if (!v.prefix && !v.paren && IsNeck(v.op)) {
            cv.neck = v.op;
            h = v.left;
            cv.body = v.right;
        }
    }
    // Head, PushBack --> ... and Head, Guard => ...
    if (!ts_node_is_null(h) && Is(h, "operator_notation") && !cv.neck.empty()) {
        const OpView v = ViewOp(t, h);
        if (!v.prefix && !v.paren && v.op == ",") h = v.left;
    }
    if (!ts_node_is_null(h) && Is(h, "operator_notation")) {
        const OpView v = ViewOp(t, h);
        if (!v.prefix && !v.paren && v.op == ":" && Is(v.left, "atom")) {
            cv.qual = AtomName(t, v.left);
            h = v.right;
        }
    }
    cv.head = h;
    return cv;
}

// --- Occurrences of predicates -------------------------------------------------------------------

struct Occ {
    TSNode name_node{};
    std::string name;
    int arity = 0;
    std::string qual;
    bool head = false;  // a clause head
    bool pi = false;    // a name/arity indicator
};

// Goal and closure arguments of meta-predicates: the arguments a call adds to argument `index`
// (0 for a plain goal), -1 when it is no goal. Compound goals have their arity anyway; this
// matters for atoms (`forall(member(X, L), check)`) and closures (`maplist(show, Xs)`).
int MetaExtra(const std::string &name, int arity, size_t index) {
    if (index != 0) {
        if (index == 1 && ((name == "findall" && (arity == 3 || arity == 4)) || name == "forall" ||
                           (name == "aggregate_all" && arity == 3) || name == "with_output_to" ||
                           name == "call_cleanup" || name == "setup_call_cleanup" || name == "bagof" ||
                           name == "setof")) {
            return 0;
        }
        if (index == 2 && ((name == "catch" && arity == 3) || name == "setup_call_cleanup")) return 0;
        return -1;
    }
    if ((name == "once" || name == "ignore" || name == "forall" || name == "catch" || name == "time" ||
         name == "initialization" || name == "call_cleanup" || name == "setup_call_cleanup" || name == "not" ||
         name == "thread_create") &&
        arity >= 1) {
        return 0;
    }
    if (name == "call" && arity >= 1) return arity - 1;
    if (name == "maplist" && arity >= 2) return arity - 1;
    if (name == "foldl" && arity >= 4) return arity - 1;
    if ((name == "include" || name == "exclude" || name == "partition") && arity == 3) return 1;
    if (name == "partition" && arity == 4) return 1;
    if (name == "partition" && arity == 6) return 2;
    if (name == "convlist" && arity == 3) return 2;
    if ((name == "phrase") && (arity == 2 || arity == 3)) return 2;
    if (name == "call_dcg" && arity == 3) return 2;
    return -1;
}

// Walks a term, calling `fn` for every callable occurrence: clause heads, body goals (with a grammar
// rule's +2 in a DCG body), closures passed to maplist/call/..., `name/arity` and `name//arity`
// indicators; other atoms and compounds as arity-N terms. Context passes down, so no parent lookups.
class OccWalker {
public:
    OccWalker(const Tree &t, const std::function<void(const Occ &)> &fn) : t_(t), fn_(fn) {}

    void TopLevel(TSNode item) {
        if (Is(item, "clause_term")) {
            const ClauseView cv = ViewClause(t_, item);
            if (ts_node_is_null(cv.term)) return;
            if (cv.neck.empty()) {
                Head(cv.head, cv.qual, false);
                return;
            }
            // The head side: the head itself, then the pushback/guard and the qualifier.
            WalkHeadSide(cv.term, cv);
            Term(cv.body, IsDcgNeck(cv.neck) ? kDcgBody : kBody, 0, "");
        } else if (Is(item, "directive_term")) {
            for (TSNode c : Terms(item)) {
                if (Is(c, "directive_head") || Is(c, "end")) continue;
                Term(c, kBody, 0, "");
            }
        } else {
            Term(item, kData, 0, "");
        }
    }

private:
    enum Role { kData, kBody, kDcgBody };
    const Tree &t_;
    const std::function<void(const Occ &)> &fn_;

    void Emit(TSNode name_node, const std::string &name, int arity, const std::string &qual, bool head, bool pi) {
        Occ o;
        o.name_node = name_node;
        o.name = name;
        o.arity = arity;
        o.qual = qual;
        o.head = head;
        o.pi = pi;
        fn_(o);
    }

    void Head(TSNode h, const std::string &qual, bool dcg) {
        std::string name;
        int arity = 0;
        TSNode nn{};
        if (ts_node_is_null(h) || !Callable(t_, h, &name, &arity, &nn)) {
            if (!ts_node_is_null(h)) Term(h, kData, 0, "");
            return;
        }
        Emit(nn, name, arity + (dcg ? 2 : 0), qual, true, false);
        for (TSNode a : Args(h)) Term(a, kData, 0, "");
    }

    void WalkHeadSide(TSNode term, const ClauseView &cv) {
        // term is `Head :- Body`; its left is Head, `Head, Extra` or `M:Head`.
        const OpView v = ViewOp(t_, term);
        TSNode left = v.left;
        if (Is(left, "operator_notation")) {
            const OpView lv = ViewOp(t_, left);
            if (!lv.prefix && !lv.paren && lv.op == "," && !ts_node_is_null(lv.right)) {
                Term(lv.right, IsDcgNeck(cv.neck) ? kDcgBody : kBody, 0, "");
            }
        }
        Head(cv.head, cv.qual, IsDcgNeck(cv.neck));
    }

    void Term(TSNode n, Role role, int extra, const std::string &qual) {
        if (ts_node_is_null(n)) return;
        const char *type = ts_node_type(n);
        if (std::strcmp(type, "atom") == 0) {
            if (role == kData && extra < 0) return;
            const std::string name = AtomName(t_, n);
            if (name == "[]" || name == "{}") return;
            const int add = (role == kDcgBody ? 2 : 0) + std::max(extra, 0);
            Emit(n, name, add, qual, false, false);
            return;
        }
        if (std::strcmp(type, "functional_notation") == 0) {
            const TSNode a = FunctorAtom(n);
            const std::vector<TSNode> args = Args(n);
            const std::string name = ts_node_is_null(a) ? std::string() : AtomName(t_, a);
            const int arity = static_cast<int>(args.size());
            if (!ts_node_is_null(a)) {
                const int add = (role == kDcgBody ? 2 : 0) + std::max(extra, 0);
                Emit(a, name, arity + add, qual, false, false);
            }
            // call//N, phrase//: their goal arguments; control goals (findall, forall, \+ ...) are
            // ordinary terms whose arguments are walked as data with their own arities.
            for (size_t i = 0; i < args.size(); i++) {
                const int x = MetaExtra(name, arity, i);
                const TSNode arg = args[i];
                if (x == 0) {
                    Term(arg, kBody, 0, "");
                } else if (x > 0 && (Is(arg, "atom") || Is(arg, "functional_notation"))) {
                    Term(arg, kData, x, "");
                } else {
                    Term(arg, kData, -1, "");
                }
            }
            return;
        }
        if (std::strcmp(type, "operator_notation") == 0) {
            const OpView v = ViewOp(t_, n);
            if (v.paren) {
                Term(v.right, role, extra, qual);
                return;
            }
            if (!v.prefix && (v.op == "/" || v.op == "//") && Is(v.left, "atom") && Is(v.right, "integer")) {
                const std::string ar = std::string(t_.Text(v.right));
                const int arity = std::atoi(ar.c_str()) + (v.op == "//" ? 2 : 0);
                Emit(v.left, AtomName(t_, v.left), arity, qual, false, true);
                return;
            }
            if (!v.prefix && v.op == ":" && Is(v.left, "atom")) {
                Term(v.right, role, extra, AtomName(t_, v.left));
                return;
            }
            if ((role == kBody || role == kDcgBody) && IsControl(v.op)) {
                if (!ts_node_is_null(v.left)) Term(v.left, role, 0, "");
                Term(v.right, role, 0, "");
                return;
            }
            if (!ts_node_is_null(v.left)) Term(v.left, kData, -1, "");
            Term(v.right, kData, -1, "");
            return;
        }
        if (std::strcmp(type, "curly_bracketed_notation") == 0) {
            // {Goal} in a grammar body is a plain goal.
            for (TSNode c : Terms(n)) {
                if (Is(c, "open_curly") || Is(c, "close_curly")) continue;
                Term(c, role == kDcgBody ? kBody : kData, role == kDcgBody ? 0 : -1, "");
            }
            return;
        }
        if (std::strcmp(type, "variable_term") == 0 || std::strcmp(type, "integer") == 0 ||
            std::strcmp(type, "float_number") == 0 || std::strcmp(type, "double_quoted_list_notation") == 0) {
            return;
        }
        // Lists, dicts and the rest: data.
        for (TSNode c : Terms(n)) Term(c, kData, -1, "");
    }
};

// --- Declarations ----------------------------------------------------------------------------------

struct Pred {
    std::string name;
    int arity = 0;  // as called: a grammar rule's +2
    bool dcg = false;
    std::string qual;      // Module of Module:Head clauses
    int line = 0, col = 0, end_col = 0;  // the first clause's head name
    int end_line = 0;                    // the last clause's last line
    std::vector<int> clause_lines;
    std::vector<std::pair<int, int>> clause_spans;  // each clause's first and last line
    std::string head;                    // the first clause's head, whitespace collapsed
    int doc_block = -1;                  // index into FileDecls::blocks
    bool exported = false;
    std::string declared;                // dynamic, discontiguous, multifile, table, ...
    std::string Key() const { return (qual.empty() ? std::string() : qual + ":") + KeyOf(name, arity); }
};

struct Import {
    std::string kind;  // use_module ensure_loaded consult include reexport autoload
    std::string spec;  // as written
    std::string lib;   // lists for library(lists), dcg/basics for library(dcg/basics)
    std::string path;  // a relative or absolute file path otherwise
    int line = 0, col = 0, end_col = 0;  // the spec
    bool some = false;  // use_module/2 with an import list
    std::set<std::string> only;
};

struct Directive {
    std::string kind;  // module use_module initialization dynamic ... (the functor or prefix operator)
    std::string text;  // collapsed, shortened
    int line = 0, end_line = 0, col = 0;
};

struct FileDecls {
    std::string path, real;
    std::string module;
    int module_line = -1;
    std::vector<std::string> exports;  // keys name/arity (a grammar rule's +2)
    std::unordered_set<std::string> export_set;
    std::vector<Pred> preds;
    std::unordered_map<std::string, int> by_key;  // name/arity (unqualified clauses only) -> pred
    std::unordered_map<std::string, std::vector<int>> by_name;
    std::vector<Import> imports;
    std::vector<Directive> directives;
    std::vector<DocBlock> blocks;
    std::unordered_map<std::string, int> block_by_key;
    std::set<std::string> discontiguous;
    std::string module_doc, module_title;
    std::vector<std::pair<std::string, int>> order;  // top-level clause keys in order, with their line

    const Pred *Find(const std::string &key) const {
        const auto it = by_key.find(key);
        return it == by_key.end() ? nullptr : &preds[static_cast<size_t>(it->second)];
    }
};

std::vector<std::string_view> SplitViews(std::string_view text) {
    std::vector<std::string_view> out;
    size_t start = 0;
    for (size_t i = 0; i <= text.size(); i++) {
        if (i == text.size() || text[i] == '\n') {
            std::string_view l = text.substr(start, i - start);
            if (!l.empty() && l.back() == '\r') l.remove_suffix(1);
            out.push_back(l);
            start = i + 1;
        }
    }
    return out;
}

// A PI term (name/arity, name//arity) -> its key.
bool PiKey(const Tree &t, TSNode n, std::string *key, std::string *name, int *arity) {
    if (!Is(n, "operator_notation")) return false;
    const OpView v = ViewOp(t, n);
    if (v.prefix || v.paren || (v.op != "/" && v.op != "//") || !Is(v.left, "atom") || !Is(v.right, "integer")) {
        return false;
    }
    *name = AtomName(t, v.left);
    *arity = std::atoi(std::string(t.Text(v.right)).c_str()) + (v.op == "//" ? 2 : 0);
    *key = KeyOf(*name, *arity);
    return true;
}

// The elements of a list term ([a, b|T] -> a, b).
std::vector<TSNode> ListItems(TSNode list) {
    std::vector<TSNode> out;
    if (!Is(list, "list_notation")) return out;
    for (TSNode c : Children(list)) {
        if (!ts_node_is_named(c) || Is(c, "open_list") || Is(c, "close_list") || Is(c, "list_notation_separator") ||
            Is(c, "comment")) {
            continue;
        }
        out.push_back(c);
    }
    return out;
}

// The items of a comma term (a, b, c).
void CommaItems(const Tree &t, TSNode n, std::vector<TSNode> *out) {
    if (Is(n, "operator_notation")) {
        const OpView v = ViewOp(t, n);
        if (v.paren) {
            CommaItems(t, v.right, out);
            return;
        }
        if (!v.prefix && v.op == ",") {
            CommaItems(t, v.left, out);
            CommaItems(t, v.right, out);
            return;
        }
    }
    if (Is(n, "list_notation")) {
        for (TSNode c : ListItems(n)) CommaItems(t, c, out);
        return;
    }
    out->push_back(n);
}

const std::set<std::string> &DeclOps() {
    static const std::set<std::string> s = {"dynamic", "discontiguous", "multifile", "table", "public",
                                            "thread_local", "module_transparent", "meta_predicate", "volatile"};
    return s;
}

class Extractor {
public:
    Extractor(std::string_view text, TSNode root, FileDecls *fd) : text_(text), fd_(fd) {
        t_.text = text;
        root_ = root;
    }

    void Run() {
        const std::vector<std::string_view> lines = SplitViews(text_);
        fd_->blocks = ScanDocBlocks(lines);
        for (size_t i = 0; i < fd_->blocks.size(); i++) {
            const DocBlock &b = fd_->blocks[i];
            if (b.module_doc && fd_->module_doc.empty()) {
                fd_->module_doc = b.body;
                fd_->module_title = b.title;
            }
            for (const std::string &m : b.modes) {
                std::string name;
                int arity = 0;
                bool dcg = false;
                if (ParseMode(m, &name, &arity, &dcg)) fd_->block_by_key.emplace(KeyOf(name, arity), static_cast<int>(i));
            }
        }
        // block end line -> block, for the comment right above a clause.
        for (size_t i = 0; i < fd_->blocks.size(); i++) block_end_[fd_->blocks[i].end_line] = static_cast<int>(i);
        lines_ = &lines;
        TSTreeCursor c = ts_tree_cursor_new(root_);
        if (ts_tree_cursor_goto_first_child(&c)) {
            do {
                const TSNode n = ts_tree_cursor_current_node(&c);
                if (Is(n, "clause_term")) Clause(n);
                else if (Is(n, "directive_term")) DirectiveItem(n);
            } while (ts_tree_cursor_goto_next_sibling(&c));
        }
        ts_tree_cursor_delete(&c);
        for (const std::string &k : fd_->exports) {
            const auto it = fd_->by_key.find(k);
            if (it != fd_->by_key.end()) fd_->preds[static_cast<size_t>(it->second)].exported = true;
        }
        for (size_t i = 0; i < fd_->preds.size(); i++) {
            Pred &p = fd_->preds[i];
            if (p.qual.empty()) fd_->by_name[p.name].push_back(static_cast<int>(i));
            const auto it = fd_->block_by_key.find(KeyOf(p.name, p.arity));
            if (it != fd_->block_by_key.end()) {
                p.doc_block = it->second;
                continue;
            }
            p.doc_block = AdjacentBlock(p.clause_lines.empty() ? p.line : p.clause_lines[0], p.name);
        }
        lines_ = nullptr;
    }

private:
    std::string_view text_;
    FileDecls *fd_;
    Tree t_;
    TSNode root_{};
    std::map<int, int> block_end_;
    const std::vector<std::string_view> *lines_ = nullptr;

    // The comment block ending right above `line` (past one-line directives such as meta_predicate),
    // unless it is PlDoc for other predicates.
    int AdjacentBlock(int line, const std::string &name) {
        int l = line - 1;
        for (int skipped = 0; lines_ && l >= 0 && skipped < 4; skipped++) {
            const std::string_view t = (*lines_)[static_cast<size_t>(l)];
            if (StartsWith(t, ":-") && EndsWith(Trim(t), ".")) {
                l--;
                continue;
            }
            break;
        }
        const auto it = block_end_.find(l);
        if (it == block_end_.end()) return -1;
        const DocBlock &b = fd_->blocks[static_cast<size_t>(it->second)];
        if (b.module_doc) return -1;
        // A section rule (`% ------- runtime`) is no documentation.
        if (!b.structured && (StartsWith(b.body, "---") || StartsWith(b.body, "===") || StartsWith(b.body, "%%%"))) {
            return -1;
        }
        if (!b.modes.empty()) {
            for (const std::string &m : b.modes) {
                std::string n;
                int a = 0;
                bool d = false;
                if (ParseMode(m, &n, &a, &d) && n == name) return it->second;
            }
            return -1;
        }
        return it->second;
    }

    std::string Shorten(std::string_view s, size_t max = 160) {
        std::string c = Collapse(s);
        if (c.size() > max) {
            size_t cut = max;
            while (cut > 0 && (static_cast<unsigned char>(c[cut]) & 0xC0) == 0x80) cut--;
            c = c.substr(0, cut) + "…";
        }
        return c;
    }

    void Clause(TSNode n) {
        const ClauseView cv = ViewClause(t_, n);
        std::string name;
        int arity = 0;
        TSNode nn{};
        if (ts_node_is_null(cv.head) || !Callable(t_, cv.head, &name, &arity, &nn)) return;
        const bool dcg = IsDcgNeck(cv.neck);
        if (dcg) arity += 2;
        const std::string key = (cv.qual.empty() ? std::string() : cv.qual + ":") + KeyOf(name, arity);
        const TSPoint s = ts_node_start_point(nn), e = ts_node_end_point(nn);
        const int first = static_cast<int>(ts_node_start_point(n).row);
        const int last = static_cast<int>(ts_node_end_point(n).row);
        fd_->order.emplace_back(key, first);
        int idx;
        const auto it = keys_.find(key);
        if (it == keys_.end()) {
            Pred p;
            p.name = name;
            p.arity = arity;
            p.dcg = dcg;
            p.qual = cv.qual;
            p.line = static_cast<int>(s.row);
            p.col = static_cast<int>(s.column);
            p.end_col = e.row == s.row ? static_cast<int>(e.column) : p.col;
            p.head = Shorten(t_.Text(cv.head));
            idx = static_cast<int>(fd_->preds.size());
            fd_->preds.push_back(p);
            keys_[key] = idx;
            if (cv.qual.empty()) fd_->by_key[key] = idx;
        } else {
            idx = it->second;
        }
        Pred &p = fd_->preds[static_cast<size_t>(idx)];
        p.clause_lines.push_back(first);
        p.clause_spans.emplace_back(first, last);
        p.end_line = std::max(p.end_line, last);
    }

    void DirectiveItem(TSNode n) {
        TSNode body{};
        for (TSNode c : Terms(n)) {
            if (Is(c, "directive_head") || Is(c, "end")) continue;
            body = c;
            break;
        }
        if (ts_node_is_null(body)) return;
        Directive d;
        d.line = static_cast<int>(ts_node_start_point(n).row);
        d.end_line = static_cast<int>(ts_node_end_point(n).row);
        d.text = ":- " + Shorten(t_.Text(body), 120) + ".";
        std::string name;
        int arity = 0;
        TSNode nn{};
        if (Is(body, "operator_notation")) {
            const OpView v = ViewOp(t_, body);
            if (v.prefix && DeclOps().count(v.op)) {
                d.kind = v.op;
                Declare(v.op, v.right);
            } else {
                d.kind = "directive";
            }
        } else if (Is(body, "list_notation")) {
            d.kind = "consult";
            for (TSNode item : ListItems(body)) AddImport("consult", item);
        } else if (Callable(t_, body, &name, &arity, &nn)) {
            d.kind = name;
            const std::vector<TSNode> args = Args(body);
            if (name == "module" && arity >= 1 && fd_->module.empty()) {
                if (Is(args[0], "atom")) fd_->module = AtomName(t_, args[0]);
                fd_->module_line = d.line;
                if (args.size() >= 2) {
                    for (TSNode item : ListItems(args[1])) {
                        std::string key, nm;
                        int ar = 0;
                        if (PiKey(t_, item, &key, &nm, &ar)) {
                            fd_->exports.push_back(key);
                            fd_->export_set.insert(key);
                        }
                    }
                }
                d.text = ":- module(" + fd_->module + ", [...]).";
            } else if ((name == "use_module" || name == "ensure_loaded" || name == "consult" || name == "include" ||
                        name == "reexport" || name == "autoload" || name == "load_files") &&
                       arity >= 1) {
                std::vector<TSNode> specs;
                if (Is(args[0], "list_notation")) {
                    specs = ListItems(args[0]);
                } else {
                    specs.push_back(args[0]);
                }
                for (TSNode s : specs) {
                    AddImport(name, s);
                    if (args.size() >= 2 && (name == "use_module" || name == "autoload" || name == "reexport") &&
                        !fd_->imports.empty()) {
                        Import &im = fd_->imports.back();
                        im.some = true;
                        for (TSNode item : ListItems(args[1])) {
                            std::string key, nm;
                            int ar = 0;
                            if (PiKey(t_, item, &key, &nm, &ar)) im.only.insert(key);
                        }
                    }
                }
            } else if (DeclOps().count(name) && arity >= 1) {
                for (TSNode a : args) Declare(name, a);
            }
        } else {
            d.kind = "directive";
        }
        fd_->directives.push_back(d);
    }

    void Declare(const std::string &what, TSNode spec) {
        std::vector<TSNode> items;
        CommaItems(t_, spec, &items);
        for (TSNode it : items) {
            std::string key, name;
            int arity = 0;
            TSNode nn{};
            if (PiKey(t_, it, &key, &name, &arity)) {
                if (what == "discontiguous") fd_->discontiguous.insert(key);
                declared_[key] = what;
            } else if (what == "meta_predicate" && Callable(t_, it, &name, &arity, &nn)) {
                declared_[KeyOf(name, arity)] = what;
            }
        }
    }

    void AddImport(const std::string &kind, TSNode spec) {
        Import im;
        im.kind = kind;
        im.spec = Collapse(t_.Text(spec));
        const TSPoint s = ts_node_start_point(spec), e = ts_node_end_point(spec);
        im.line = static_cast<int>(s.row);
        im.col = static_cast<int>(s.column);
        im.end_col = e.row == s.row ? static_cast<int>(e.column) : im.col;
        if (Is(spec, "functional_notation")) {
            const TSNode a = FunctorAtom(spec);
            const std::vector<TSNode> args = Args(spec);
            if (!ts_node_is_null(a) && AtomName(t_, a) == "library" && args.size() == 1) {
                std::string lib;
                Flatten(args[0], &lib);
                im.lib = lib;
            }
        } else if (Is(spec, "atom") || Is(spec, "double_quoted_list_notation")) {
            std::string p = std::string(t_.Text(spec));
            if (Is(spec, "atom")) {
                p = Unquote(p);
            } else if (p.size() >= 2) {
                p = p.substr(1, p.size() - 2);
            }
            im.path = p;
        } else if (Is(spec, "operator_notation")) {
            // foo/bar relative path written as a term.
            std::string p;
            Flatten(spec, &p);
            im.path = p;
        }
        if (im.lib.empty() && im.path.empty()) return;
        fd_->imports.push_back(im);
    }

    // a/b/c terms -> "a/b/c".
    void Flatten(TSNode n, std::string *out) {
        if (Is(n, "operator_notation")) {
            const OpView v = ViewOp(t_, n);
            if (!v.prefix && v.op == "/") {
                Flatten(v.left, out);
                *out += "/";
                Flatten(v.right, out);
                return;
            }
        }
        *out += Unquote(t_.Text(n));
    }

public:
    std::unordered_map<std::string, int> keys_;
    std::unordered_map<std::string, std::string> declared_;
};

}  // namespace

// --- Parsing and the index --------------------------------------------------------------------

namespace {

TSParser *Parser() {
    static TSParser *parser = [] {
        TSParser *p = ts_parser_new();
        ts_parser_set_language(p, tree_sitter_prolog());
        return p;
    }();
    return parser;
}

std::shared_ptr<FileDecls> ExtractDecls(const std::string &path, std::string_view text, TSTree *tree = nullptr) {
    auto fd = std::make_shared<FileDecls>();
    fd->path = path;
    TSTree *own = nullptr;
    if (!tree) {
        own = ts_parser_parse_string(Parser(), nullptr, text.data(), static_cast<uint32_t>(text.size()));
        tree = own;
    }
    Extractor ex(text, ts_tree_root_node(tree), fd.get());
    ex.Run();
    for (Pred &p : fd->preds) {
        const auto it = ex.declared_.find(KeyOf(p.name, p.arity));
        if (it != ex.declared_.end()) p.declared = it->second;
    }
    if (own) ts_tree_delete(own);
    return fd;
}

std::map<std::string, std::shared_ptr<FileDecls>> &IndexFiles() {
    static std::map<std::string, std::shared_ptr<FileDecls>> files;
    return files;
}

std::string ReadText(const std::string &path, bool *ok) {
    std::ifstream in(path, std::ios::binary);
    *ok = static_cast<bool>(in);
    if (!in) return std::string();
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

std::shared_ptr<FileDecls> ReadAndExtract(const std::string &path) {
    bool ok = false;
    const std::string text = ReadText(path, &ok);
    if (!ok) return nullptr;
    if (EndsWith(path, ".pl") && std::strcmp(PlDialect(text), "prolog") != 0) return nullptr;
    return ExtractDecls(path, text);
}

bool IsPrologExt(const fs::path &p) {
    const std::string e = p.extension().string();
    return e == ".pl" || e == ".pro" || e == ".prolog" || e == ".plt";
}

struct ScanBudget {
    long entries = 200000;
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
};

void ScanDir(const fs::path &dir, std::vector<std::string> *out, int depth, ScanBudget *budget) {
    if (depth > 14 || out->size() > 6000 || budget->entries <= 0 ||
        std::chrono::steady_clock::now() > budget->deadline) {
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
            if (IsPrologExt(e.path()) && e.is_regular_file(ec)) out->push_back(e.path().string());
            continue;
        }
        if (e.is_directory(ec)) {
            if (name == "build" || name == "target" || name == "node_modules" || name == "venv" || name == "_deps" ||
                name == "__pycache__" || name == "CMakeFiles" || name == "result" || name == "dist" ||
                name == "_build" || name == "bin" || name == "obj") {
                continue;
            }
            ScanDir(e.path(), out, depth + 1, budget);
        } else if (IsPrologExt(e.path())) {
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

std::vector<std::string> SplitPathList(const char *env) {
    std::vector<std::string> out;
    if (!env) return out;
    const std::string s = env;
    size_t start = 0;
    for (size_t i = 0; i <= s.size(); i++) {
        if (i == s.size() || s[i] == ':') {
            if (i > start) out.push_back(s.substr(start, i - start));
            start = i + 1;
        }
    }
    return out;
}

std::string FindOnPath(const std::string &exe) {
#if defined(_WIN32)
    (void)exe;
    return std::string();
#else
    const char *path = std::getenv("PATH");
    if (!path) return std::string();
    for (const std::string &dir : SplitPathList(path)) {
        const std::string cand = dir + "/" + exe;
        if (access(cand.c_str(), X_OK) == 0) return cand;
    }
    return std::string();
#endif
}

std::string Swipl() {
    if (const char *env = std::getenv("MEP_PROLOG_SWIPL")) {
        if (*env) return env;
    }
    return FindOnPath("swipl");
}

// SWI-Prolog's library directory (its home's library/), from `swipl --dump-runtime-variables`, once.
const std::string &SwiplLibraryDir() {
    static const std::string dir = []() -> std::string {
#if defined(_WIN32)
        return std::string();
#else
        const std::string swipl = Swipl();
        if (swipl.empty()) return std::string();
        const std::string cmd = "'" + swipl + "' --dump-runtime-variables 2>/dev/null";
        std::string out;
        if (FILE *p = popen(cmd.c_str(), "r")) {
            char buf[512];
            size_t got;
            while ((got = std::fread(buf, 1, sizeof buf, p)) > 0) out.append(buf, got);
            pclose(p);
        }
        const size_t at = out.find("PLBASE=\"");
        if (at == std::string::npos) return std::string();
        const size_t end = out.find('"', at + 8);
        const std::string lib = out.substr(at + 8, end - at - 8) + "/library";
        std::error_code ec;
        return fs::is_directory(lib, ec) ? lib : std::string();
#endif
    }();
    return dir;
}

// SWI-Prolog's library modules: module name -> file, from the first lines of each library file.
const std::map<std::string, std::string> &SwiplLibraryModules() {
    static const std::map<std::string, std::string> mods = [] {
        std::map<std::string, std::string> m;
        const std::string &lib = SwiplLibraryDir();
        if (lib.empty()) return m;
        std::error_code ec;
        for (fs::recursive_directory_iterator it(lib, fs::directory_options::skip_permission_denied, ec), end;
             it != end && !ec; it.increment(ec)) {
            if (it.depth() > 2) {
                it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file(ec) || it->path().extension() != ".pl") continue;
            std::ifstream in(it->path());
            std::string head(4096, '\0');
            in.read(&head[0], static_cast<std::streamsize>(head.size()));
            head.resize(static_cast<size_t>(in.gcount()));
            const size_t at = head.find(":- module(");
            if (at == std::string::npos) continue;
            size_t i = at + 10;
            while (i < head.size() && std::isspace(static_cast<unsigned char>(head[i]))) i++;
            size_t j = i;
            while (j < head.size() && (std::isalnum(static_cast<unsigned char>(head[j])) || head[j] == '_')) j++;
            if (j > i) m.emplace(head.substr(i, j - i), it->path().string());
        }
        return m;
    }();
    return mods;
}

// Parsed SWI-Prolog library files, on demand.
std::shared_ptr<FileDecls> LibraryFile(const std::string &path) {
    static std::map<std::string, std::shared_ptr<FileDecls>> cache;
    const auto it = cache.find(path);
    if (it != cache.end()) return it->second;
    auto fd = ReadAndExtract(path);
    if (fd) fd->real = RealPath(path);
    cache[path] = fd;
    return fd;
}

// --- Built-ins ---

struct BuiltinIndex {
    std::unordered_map<std::string, std::vector<const PrologBuiltin *>> by_key;   // name/arity (DCG +2)
    std::unordered_map<std::string, std::vector<const PrologBuiltin *>> by_name;
    std::map<std::string, std::vector<const PrologBuiltin *>> by_module;
};

int BuiltinArity(const PrologBuiltin &b) { return b.arity + (b.dcg ? 2 : 0); }

const BuiltinIndex &Builtins() {
    static const BuiltinIndex idx = [] {
        BuiltinIndex b;
        for (size_t i = 0; i < kPrologBuiltinCount; i++) {
            const PrologBuiltin &e = kPrologBuiltins[i];
            b.by_key[KeyOf(e.name, BuiltinArity(e))].push_back(&e);
            b.by_name[e.name].push_back(&e);
            b.by_module[e.module].push_back(&e);
        }
        return b;
    }();
    return idx;
}

// library(dcg/basics) -> dcg_basics-like module names the builtins table uses.
bool LibraryMatchesModule(const std::string &lib, const std::string &module) {
    if (lib == module) return true;
    std::string flat = lib;
    std::replace(flat.begin(), flat.end(), '/', '_');
    if (flat == module) return true;
    const size_t slash = lib.rfind('/');
    const std::string last = slash == std::string::npos ? lib : lib.substr(slash + 1);
    if (last == module) return true;
    // A few libraries whose module is named differently.
    static const std::map<std::string, std::string> renamed = {
        {"readutil", "read_util"}, {"option", "swi_option"}, {"main", "prolog_main"},
        {"debug", "prolog_debug"}, {"filesex", "files_ex"},  {"statistics", "prolog_statistics"},
        {"listing", "prolog_listing"}, {"pprint", "prolog_pretty_print"}, {"prolog_stack", "prolog_stack"},
    };
    const auto it = renamed.find(lib);
    return it != renamed.end() && it->second == module;
}

}  // namespace

// --- The document -----------------------------------------------------------------------------

class PrologLspDocument {
public:
    std::vector<std::string> lines;
    std::string text;
    std::string path;
    std::string real;
    std::vector<size_t> line_start;
    TSTree *tree = nullptr;
    std::shared_ptr<FileDecls> decls;

    PrologLspDocument() = default;
    PrologLspDocument(const PrologLspDocument &) = delete;
    PrologLspDocument &operator=(const PrologLspDocument &) = delete;
    ~PrologLspDocument() {
        if (tree) ts_tree_delete(tree);
    }
};

namespace {

std::string JoinLines(const std::vector<std::string> &lines) {
    std::string out;
    size_t total = 0;
    for (const std::string &l : lines) total += l.size() + 1;
    out.reserve(total);
    for (size_t i = 0; i < lines.size(); i++) {
        out += lines[i];
        if (i + 1 < lines.size()) out += '\n';
    }
    return out;
}

Tree TreeOf(const PrologLspDocument &doc) {
    Tree t;
    t.text = doc.text;
    return t;
}

PrologLspRange RangeOf(TSNode n) {
    const TSPoint a = ts_node_start_point(n), b = ts_node_end_point(n);
    return {static_cast<int>(a.row), static_cast<int>(a.column), static_cast<int>(b.row), static_cast<int>(b.column)};
}

size_t OffsetOf(const PrologLspDocument &doc, int line, int col) {
    if (line < 0) return 0;
    if (static_cast<size_t>(line) >= doc.line_start.size()) return doc.text.size();
    const size_t start = doc.line_start[static_cast<size_t>(line)];
    const size_t len = doc.lines[static_cast<size_t>(line)].size();
    return start + std::min<size_t>(static_cast<size_t>(std::max(col, 0)), len);
}

// The top-level clause or directive at a byte offset (null when between them).
TSNode TopLevelAt(const PrologLspDocument &doc, size_t offset) {
    const TSNode root = ts_tree_root_node(doc.tree);
    TSNode n = ts_node_first_child_for_byte(root, static_cast<uint32_t>(offset));
    if (ts_node_is_null(n)) {
        // Past the last item: the last child, if the offset touches its end.
        const uint32_t count = ts_node_child_count(root);
        if (count == 0) return n;
        n = ts_node_child(root, count - 1);
    }
    if (ts_node_start_byte(n) > offset) {
        const TSNode prev = ts_node_prev_sibling(n);
        if (!ts_node_is_null(prev) && ts_node_end_byte(prev) >= offset) return prev;
        return TSNode{};
    }
    return n;
}

// The smallest node at the position (its end inclusive, so a word's end counts).
TSNode NodeAt(const PrologLspDocument &doc, int line, int col) {
    const TSNode root = ts_tree_root_node(doc.tree);
    TSPoint p{static_cast<uint32_t>(line), static_cast<uint32_t>(col)};
    TSNode n = ts_node_descendant_for_point_range(root, p, p);
    const std::string &text = doc.lines[static_cast<size_t>(line)];
    const unsigned char at = static_cast<size_t>(col) < text.size() ? static_cast<unsigned char>(text[static_cast<size_t>(col)]) : ' ';
    // At a word's end: prefer the token that ends here.
    if (col > 0 && (ts_node_is_null(n) || Is(n, "source_file") || !IsAlnum(at))) {
        TSPoint q{static_cast<uint32_t>(line), static_cast<uint32_t>(col - 1)};
        const TSNode m = ts_node_descendant_for_point_range(root, q, q);
        if (!ts_node_is_null(m) && (Is(m, "atom") || Is(m, "variable_term"))) return m;
        if (!ts_node_is_null(m) && !ts_node_is_named(m)) {
            const TSNode parent = ts_node_parent(m);
            if (Is(parent, "atom")) return parent;
        }
    }
    if (!ts_node_is_null(n) && !ts_node_is_named(n)) {
        const TSNode parent = ts_node_parent(n);
        if (Is(parent, "atom")) return parent;
    }
    return n;
}

// The occurrence (predicate use) whose name node covers the position.
bool OccAt(const PrologLspDocument &doc, int line, int col, Occ *out) {
    const TSNode node = NodeAt(doc, line, col);
    if (ts_node_is_null(node) || !Is(node, "atom")) return false;
    const TSNode item = TopLevelAt(doc, ts_node_start_byte(node));
    if (ts_node_is_null(item)) return false;
    const Tree t = TreeOf(doc);
    bool found = false;
    std::function<void(const Occ &)> fn = [&](const Occ &o) {
        if (!found && ts_node_eq(o.name_node, node)) {
            *out = o;
            found = true;
        }
    };
    OccWalker(t, fn).TopLevel(item);
    return found;
}

// All the variable_term nodes of a top-level item.
void Variables(TSNode n, std::vector<TSNode> *out) {
    if (Is(n, "variable_term")) {
        out->push_back(n);
        return;
    }
    TSTreeCursor c = ts_tree_cursor_new(n);
    if (ts_tree_cursor_goto_first_child(&c)) {
        do {
            Variables(ts_tree_cursor_current_node(&c), out);
        } while (ts_tree_cursor_goto_next_sibling(&c));
    }
    ts_tree_cursor_delete(&c);
}

// --- Lookup ---

struct Ref {
    const FileDecls *file = nullptr;
    int index = -1;
    const Pred &p() const { return file->preds[static_cast<size_t>(index)]; }
};

std::vector<const FileDecls *> IndexList(const PrologLspDocument *doc) {
    std::vector<const FileDecls *> out;
    if (doc) out.push_back(doc->decls.get());
    for (const auto &kv : IndexFiles()) {
        if (doc && !doc->real.empty() && kv.second->real == doc->real) continue;
        out.push_back(kv.second.get());
    }
    return out;
}

// The files an import names: a module in the index (library(datamunge) -> the file whose module is
// datamunge, or whose name is datamunge.pl), a relative path from the document's directory, or a
// file of SWI-Prolog's library.
std::vector<const FileDecls *> ImportFiles(const PrologLspDocument *doc, const Import &im, bool library_too) {
    std::vector<const FileDecls *> out;
    if (!im.lib.empty()) {
        const size_t slash = im.lib.rfind('/');
        const std::string last = slash == std::string::npos ? im.lib : im.lib.substr(slash + 1);
        for (const auto &kv : IndexFiles()) {
            const FileDecls *f = kv.second.get();
            const std::string stem = fs::path(f->path).stem().string();
            const std::string want = "/" + im.lib;
            const std::string noext = f->path.substr(0, f->path.size() - fs::path(f->path).extension().string().size());
            if (EndsWith(noext, want) || (f->module == last && stem == last)) out.push_back(f);
        }
        if (out.empty() && library_too) {
            const std::string &lib = SwiplLibraryDir();
            if (!lib.empty()) {
                const std::string file = lib + "/" + im.lib + ".pl";
                std::error_code ec;
                if (fs::is_regular_file(file, ec)) {
                    const auto fd = LibraryFile(file);
                    if (fd) out.push_back(fd.get());
                }
            }
        }
        return out;
    }
    if (!im.path.empty() && doc) {
        fs::path base = doc->path.empty() ? fs::current_path() : fs::path(doc->path).parent_path();
        fs::path p = fs::path(im.path).is_absolute() ? fs::path(im.path) : base / im.path;
        std::vector<std::string> cands = {p.string()};
        for (const char *ext : {".pl", ".pro", ".prolog"}) cands.push_back(p.string() + ext);
        for (const std::string &c : cands) {
            const std::string canon = Canonical(c);
            const auto it = IndexFiles().find(canon);
            if (it != IndexFiles().end()) {
                out.push_back(it->second.get());
                return out;
            }
            std::error_code ec;
            if (fs::is_regular_file(canon, ec)) {
                PrologLspIndexFile(canon);
                const auto jt = IndexFiles().find(canon);
                if (jt != IndexFiles().end()) out.push_back(jt->second.get());
                return out;
            }
        }
    }
    return out;
}

bool ImportBrings(const Import &im, const std::string &key) { return !im.some || im.only.count(key) > 0; }

struct Target {
    std::vector<Ref> refs;
    std::vector<const PrologBuiltin *> builtins;
    std::string module;  // a module name, for `module:` hovers
};

// The predicates a name/arity (optionally module-qualified) means from `doc`: its own clauses,
// what its imports export, any indexed module that exports it, SWI-Prolog's built-ins.
Target Resolve(const PrologLspDocument *doc, const std::string &name, int arity, const std::string &qual) {
    Target t;
    const std::string key = KeyOf(name, arity);
    auto add_file = [&](const FileDecls *f, bool exported_only) {
        const auto it = f->by_key.find(key);
        if (it == f->by_key.end()) return false;
        if (exported_only && !f->module.empty() && !f->export_set.count(key)) return false;
        for (const Ref &r : t.refs) {
            if (r.file == f && r.index == it->second) return true;
        }
        t.refs.push_back({f, it->second});
        return true;
    };
    if (!qual.empty()) {
        for (const FileDecls *f : IndexList(doc)) {
            if (f->module == qual) add_file(f, false);
        }
        // Qualified clauses (`prolog:message(...)`) of the document and the index.
        for (const FileDecls *f : IndexList(doc)) {
            for (size_t i = 0; i < f->preds.size(); i++) {
                const Pred &p = f->preds[i];
                if (p.qual == qual && p.name == name && p.arity == arity) t.refs.push_back({f, static_cast<int>(i)});
            }
        }
        const auto mods = SwiplLibraryModules().find(qual);
        if (t.refs.empty() && mods != SwiplLibraryModules().end()) {
            const auto fd = LibraryFile(mods->second);
            if (fd) add_file(fd.get(), false);
        }
        const auto bt = Builtins().by_key.find(key);
        if (bt != Builtins().by_key.end()) {
            for (const PrologBuiltin *b : bt->second) {
                if (b->module == qual || qual == "system" || qual == "user") t.builtins.push_back(b);
            }
        }
        return t;
    }
    if (doc) {
        add_file(doc->decls.get(), false);
        if (!t.refs.empty()) return t;
        for (const Import &im : doc->decls->imports) {
            if (!ImportBrings(im, key)) continue;
            for (const FileDecls *f : ImportFiles(doc, im, false)) add_file(f, im.kind == "use_module" || im.kind == "autoload" || im.kind == "reexport");
        }
        if (!t.refs.empty()) return t;
    }
    const auto bt = Builtins().by_key.find(key);
    if (bt != Builtins().by_key.end()) t.builtins = bt->second;
    if (!t.builtins.empty()) return t;
    for (const FileDecls *f : IndexList(doc)) {
        if (doc && f == doc->decls.get()) continue;
        add_file(f, true);
        if (t.refs.size() >= 8) break;
    }
    return t;
}

// --- Markdown ---

std::vector<std::string> ModesFor(const FileDecls &f, const Pred &p) {
    std::vector<std::string> out;
    if (p.doc_block < 0) return out;
    const DocBlock &b = f.blocks[static_cast<size_t>(p.doc_block)];
    // The block's mode lines for this predicate first, then its other arities.
    for (const std::string &m : b.modes) {
        std::string name;
        int arity = 0;
        bool dcg = false;
        if (ParseMode(m, &name, &arity, &dcg) && name == p.name && arity == p.arity) out.push_back(m);
    }
    for (const std::string &m : b.modes) {
        std::string name;
        int arity = 0;
        bool dcg = false;
        if (ParseMode(m, &name, &arity, &dcg) && name == p.name && arity != p.arity) out.push_back(m);
    }
    return out;
}

std::string DocOf(const FileDecls &f, const Pred &p) {
    if (p.doc_block < 0) return std::string();
    return f.blocks[static_cast<size_t>(p.doc_block)].body;
}

std::string PredSignature(const FileDecls &f, const Pred &p) {
    const std::vector<std::string> modes = ModesFor(f, p);
    if (!modes.empty()) return modes[0];
    return p.head + (p.dcg ? " //" : "");
}

std::string PredMarkdown(const FileDecls &f, const Pred &p) {
    std::vector<std::string> modes = ModesFor(f, p);
    if (modes.empty()) modes.push_back(p.head + (p.dcg ? " //" : ""));
    std::string s = "```prolog\n";
    for (size_t i = 0; i < modes.size() && i < 8; i++) s += modes[i] + "\n";
    s += "```";
    const std::string doc = DocOf(f, p);
    if (!doc.empty()) s += "\n\n" + RenderPlDoc(doc);
    std::string where = Indicator(p.name, p.arity, p.dcg);
    if (!p.qual.empty()) where = QuoteAtom(p.qual) + ":" + where;
    else if (!f.module.empty()) where = QuoteAtom(f.module) + ":" + where;
    std::string notes;
    if (!p.declared.empty() && p.declared != "meta_predicate") notes += ", " + p.declared;
    if (p.clause_lines.size() > 1) notes += ", " + std::to_string(p.clause_lines.size()) + " clauses";
    if (!f.module.empty() && p.qual.empty() && !f.export_set.count(KeyOf(p.name, p.arity))) notes += ", not exported";
    s += "\n\n*" + where + "*" + notes;
    return s;
}

std::string BuiltinMarkdown(const PrologBuiltin &b) {
    std::string head = b.head[0] ? std::string(b.head) : Indicator(b.name, BuiltinArity(b), b.dcg);
    std::string s = "```prolog\n" + head + "\n```";
    if (b.summary[0]) s += "\n\n" + std::string(b.summary);
    const std::string mod = b.module;
    s += "\n\n*" + Indicator(b.name, BuiltinArity(b), b.dcg) + ", " +
         (mod == "system" ? std::string("SWI-Prolog built-in") : "SWI-Prolog library(" + mod + ")") + "*";
    return s;
}

std::string ModuleMarkdown(const PrologLspDocument *doc, const std::string &module) {
    std::string s = "```prolog\n:- module(" + QuoteAtom(module) + ", ...).\n```";
    for (const FileDecls *f : IndexList(doc)) {
        if (f->module != module) continue;
        if (!f->module_title.empty()) s += "\n\n**" + f->module_title + "**";
        if (!f->module_doc.empty()) s += "\n\n" + RenderPlDoc(f->module_doc);
        s += "\n\n*" + std::to_string(f->exports.size()) + " exported predicates, " + fs::path(f->path).filename().string() + "*";
        return s;
    }
    for (const auto &kv : Builtins().by_module) {
        if (kv.first == "system" || !LibraryMatchesModule(module, kv.first)) continue;
        s = "```prolog\n:- use_module(library(" + module + ")).\n```\n\n*SWI-Prolog library (module " + kv.first + "), " +
            std::to_string(kv.second.size()) + " predicates known to mep-prolog-lsp*";
        return s;
    }
    return std::string();
}

std::string TargetMarkdown(const Target &t, int limit) {
    std::string out;
    int shown = 0;
    for (const Ref &r : t.refs) {
        if (shown >= limit) break;
        if (!out.empty()) out += "\n\n---\n\n";
        out += PredMarkdown(*r.file, r.p());
        shown++;
    }
    for (const PrologBuiltin *b : t.builtins) {
        if (shown >= limit) break;
        if (!out.empty()) out += "\n\n---\n\n";
        out += BuiltinMarkdown(*b);
        shown++;
    }
    return out;
}

// --- Completion helpers ---

PrologLspKind PredKind(const Pred &p) { return p.dcg ? PrologLspKind::Method : PrologLspKind::Function; }

// The argument labels of a mode line or head: `name(+A, -B:t) is det` -> spans of `+A`, `-B:t`.
std::vector<std::pair<int, int>> ArgSpans(const std::string &label) {
    std::vector<std::pair<int, int>> out;
    const size_t open = label.find('(');
    if (open == std::string::npos) return out;
    int depth = 0;
    size_t start = open + 1;
    char quote = 0;
    for (size_t i = open; i < label.size(); i++) {
        const char c = label[i];
        if (quote) {
            if (c == quote) quote = 0;
            continue;
        }
        if (c == '\'' && i > 0 && label[i - 1] == '0') continue;
        if (c == '\'' || c == '"') {
            quote = c;
        } else if (c == '(' || c == '[' || c == '{') {
            depth++;
        } else if (c == ')' || c == ']' || c == '}') {
            if (--depth == 0) {
                size_t a = start, b = i;
                while (a < b && label[a] == ' ') a++;
                while (b > a && label[b - 1] == ' ') b--;
                if (b > a) out.emplace_back(static_cast<int>(a), static_cast<int>(b));
                break;
            }
        } else if (c == ',' && depth == 1) {
            size_t a = start, b = i;
            while (a < b && label[a] == ' ') a++;
            while (b > a && label[b - 1] == ' ') b--;
            out.emplace_back(static_cast<int>(a), static_cast<int>(b));
            start = i + 1;
        }
    }
    return out;
}

// An argument's name in a mode line: `+Polynomial:polynomial` -> Polynomial.
std::string ArgName(std::string a) {
    while (!a.empty() && (a[0] == '+' || a[0] == '-' || a[0] == '?' || a[0] == '@' || a[0] == ':' || a[0] == '!' ||
                          a[0] == '*' || std::isdigit(static_cast<unsigned char>(a[0])))) {
        a.erase(0, 1);
    }
    const size_t colon = a.find(':');
    if (colon != std::string::npos) a = a.substr(0, colon);
    return Trim(a);
}

// A scan of the text before the cursor: the innermost open `name(` and the argument index in it.
struct CallContext {
    bool found = false;
    std::string name;
    std::string qual;
    int arg = 0;
};

CallContext CallAt(const PrologLspDocument &doc, int line, int col) {
    CallContext cc;
    const size_t offset = OffsetOf(doc, line, col);
    // Start at the top-level item holding the cursor, else the line after the previous full stop.
    size_t start = 0;
    const TSNode item = TopLevelAt(doc, offset == 0 ? 0 : offset - 1);
    if (!ts_node_is_null(item) && ts_node_start_byte(item) <= offset) {
        start = ts_node_start_byte(item);
    } else {
        int l = line;
        while (l > 0) {
            const std::string t = Trim(doc.lines[static_cast<size_t>(l - 1)]);
            if (t.empty() || t.back() == '.') break;
            l--;
        }
        start = doc.line_start[static_cast<size_t>(std::max(l, 0))];
        if (line - l > 200) start = doc.line_start[static_cast<size_t>(line)];
    }
    struct Frame {
        char open;
        std::string name, qual;
        int commas;
    };
    std::vector<Frame> stack;
    const std::string &s = doc.text;
    for (size_t i = start; i < offset && i < s.size(); i++) {
        const char c = s[i];
        if (c == '%') {
            while (i < offset && s[i] != '\n') i++;
            continue;
        }
        if (c == '/' && i + 1 < s.size() && s[i + 1] == '*') {
            const size_t e = s.find("*/", i + 2);
            if (e == std::string::npos || e >= offset) return cc;
            i = e + 1;
            continue;
        }
        if (c == '0' && i + 1 < s.size() && s[i + 1] == '\'' && (i == 0 || !IsAlnum(static_cast<unsigned char>(s[i - 1])))) {
            i += 2;
            if (i < s.size() && s[i] == '\\') i++;
            continue;
        }
        if (c == '\'' || c == '"' || c == '`') {
            size_t j = i + 1;
            while (j < offset) {
                if (s[j] == '\\') {
                    j += 2;
                    continue;
                }
                if (s[j] == c) {
                    if (j + 1 < s.size() && s[j + 1] == c) {
                        j += 2;
                        continue;
                    }
                    break;
                }
                j++;
            }
            if (j >= offset) return cc;  // inside a quoted item
            // A quoted functor: 'name'( ...
            i = j;
            continue;
        }
        if (c == '(' || c == '[' || c == '{') {
            Frame f{c, "", "", 0};
            if (c == '(' && i > start) {
                size_t e = i;
                size_t b = e;
                if (s[b - 1] == '\'') {
                    // 'quoted'(
                    size_t q = b - 1;
                    while (q > start && s[q - 1] != '\'') q--;
                    if (q > start) {
                        f.name = Unquote(std::string_view(s).substr(q - 1, b - q + 1));
                        b = q - 1;
                    }
                } else {
                    while (b > start && (std::isalnum(static_cast<unsigned char>(s[b - 1])) || s[b - 1] == '_')) b--;
                    if (b < e && std::islower(static_cast<unsigned char>(s[b]))) f.name = s.substr(b, e - b);
                }
                if (!f.name.empty() && b > start + 1 && s[b - 1] == ':' && s[b - 2] != ':') {
                    size_t qb = b - 1;
                    while (qb > start && (std::isalnum(static_cast<unsigned char>(s[qb - 1])) || s[qb - 1] == '_')) qb--;
                    if (qb < b - 1) f.qual = s.substr(qb, b - 1 - qb);
                }
            }
            stack.push_back(f);
            continue;
        }
        if (c == ')' || c == ']' || c == '}') {
            if (!stack.empty()) stack.pop_back();
            continue;
        }
        if (c == ',' && !stack.empty()) stack.back().commas++;
        if (c == '.' && (i + 1 >= s.size() || std::isspace(static_cast<unsigned char>(s[i + 1]))) && stack.empty()) {
            // The end of a clause before the cursor.
            stack.clear();
        }
    }
    for (size_t i = stack.size(); i-- > 0;) {
        if (stack[i].open == '(' && !stack[i].name.empty()) {
            cc.found = true;
            cc.name = stack[i].name;
            cc.qual = stack[i].qual;
            cc.arg = stack[i].commas;
            return cc;
        }
        if (stack[i].open == '(') continue;
        // Inside a list or braces of the call: the argument is the list's.
        if (stack[i].open == '[' || stack[i].open == '{') continue;
    }
    return cc;
}

}  // namespace

// --- The API ----------------------------------------------------------------------------------------

std::string PrologLspPlDocToMarkdown(const std::string &pldoc) { return RenderPlDoc(pldoc); }

std::shared_ptr<const PrologLspDocument> PrologLspAnalyze(const std::vector<std::string> &lines, const std::string &path) {
    auto doc = std::make_shared<PrologLspDocument>();
    doc->lines = lines;
    if (doc->lines.empty()) doc->lines.emplace_back();
    doc->path = path.empty() ? std::string() : Canonical(path);
    doc->real = path.empty() ? std::string() : RealPath(doc->path);
    doc->text = JoinLines(doc->lines);
    size_t at = 0;
    for (const std::string &l : doc->lines) {
        doc->line_start.push_back(at);
        at += l.size() + 1;
    }
    doc->tree = ts_parser_parse_string(Parser(), nullptr, doc->text.data(), static_cast<uint32_t>(doc->text.size()));
    doc->decls = ExtractDecls(doc->path, doc->text, doc->tree);
    doc->decls->real = doc->real;
    return doc;
}

void PrologLspSetWorkspace(const std::vector<std::string> &roots) {
    auto &index = IndexFiles();
    index.clear();
    // MEP_PROLOG_PATH first: the binding a workspace uses is what completion needs most.
    std::vector<std::string> all_roots = SplitPathList(std::getenv("MEP_PROLOG_PATH"));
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

void PrologLspIndexFile(const std::string &path) {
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

size_t PrologLspIndexSize() {
    size_t n = 0;
    for (const auto &kv : IndexFiles()) n += kv.second->preds.size();
    return n;
}

std::string PrologLspDocFor(const std::string &name_in, const PrologLspDocument *doc) {
    std::string name = Trim(name_in);
    if (name.empty()) return std::string();
    std::string qual;
    // module:name
    {
        const size_t colon = name.find(':');
        if (colon != std::string::npos && colon > 0 && colon + 1 < name.size() && name[colon + 1] != '-' &&
            name[0] != '\'') {
            qual = name.substr(0, colon);
            name = name.substr(colon + 1);
        }
    }
    int arity = -1;
    bool dcg = false;
    {
        const size_t slash = name.rfind('/');
        if (slash != std::string::npos && slash > 0 && slash + 1 < name.size() &&
            std::isdigit(static_cast<unsigned char>(name[slash + 1]))) {
            arity = std::atoi(name.c_str() + slash + 1);
            dcg = slash > 1 && name[slash - 1] == '/';
            name = name.substr(0, dcg ? slash - 1 : slash);
            if (dcg) arity += 2;
        }
    }
    name = Unquote(name);
    // A module.
    if (arity < 0 && qual.empty()) {
        for (const FileDecls *f : IndexList(doc)) {
            if (f->module == name) return ModuleMarkdown(doc, name);
        }
    }
    Target t;
    if (arity >= 0) {
        t = Resolve(doc, name, arity, qual);
        if (t.refs.empty() && t.builtins.empty() && qual.empty()) {
            for (const FileDecls *f : IndexList(doc)) {
                const auto it = f->by_key.find(KeyOf(name, arity));
                if (it != f->by_key.end()) t.refs.push_back({f, it->second});
            }
        }
    } else {
        for (const FileDecls *f : IndexList(doc)) {
            if (!qual.empty() && f->module != qual) continue;
            const auto it = f->by_name.find(name);
            if (it == f->by_name.end()) continue;
            for (int i : it->second) t.refs.push_back({f, i});
        }
        if (t.refs.empty()) {
            const auto bt = Builtins().by_name.find(name);
            if (bt != Builtins().by_name.end()) {
                for (const PrologBuiltin *b : bt->second) {
                    if (qual.empty() || b->module == qual) t.builtins.push_back(b);
                }
            }
        }
        if (t.refs.empty() && t.builtins.empty()) return ModuleMarkdown(doc, name);
    }
    std::stable_sort(t.refs.begin(), t.refs.end(), [](const Ref &a, const Ref &b) { return a.p().arity < b.p().arity; });
    return TargetMarkdown(t, 12);
}

std::vector<PrologLspOutlineRow> PrologLspOutline(const PrologLspDocument &doc) {
    struct Item {
        int line;
        PrologLspOutlineRow row;
    };
    std::vector<Item> items;
    const FileDecls &f = *doc.decls;
    for (const Directive &d : f.directives) {
        PrologLspOutlineRow r;
        if (d.kind == "module") {
            r.kind = "module";
            r.name = f.module;
            r.summary = f.module_title;
        } else if (d.kind == "use_module" || d.kind == "ensure_loaded" || d.kind == "consult" || d.kind == "include" ||
                   d.kind == "reexport" || d.kind == "autoload") {
            r.kind = "import";
            r.name = d.text.substr(3, d.text.size() - 4);
        } else {
            r.kind = "directive";
            r.name = d.text.substr(3, d.text.size() - 4);
        }
        r.signature = d.text;
        r.line = d.line;
        r.depth = 0;
        items.push_back({d.line, r});
    }
    for (const Pred &p : f.preds) {
        PrologLspOutlineRow r;
        r.kind = p.dcg ? "dcg" : "predicate";
        r.name = (p.qual.empty() ? std::string() : QuoteAtom(p.qual) + ":") + Indicator(p.name, p.arity, p.dcg);
        r.signature = PredSignature(f, p);
        r.summary = FirstSentence(DocOf(f, p));
        r.line = p.line;
        r.depth = 0;
        items.push_back({p.line, r});
    }
    std::stable_sort(items.begin(), items.end(), [](const Item &a, const Item &b) { return a.line < b.line; });
    std::vector<PrologLspOutlineRow> out;
    for (const Item &i : items) out.push_back(i.row);
    return out;
}

std::vector<PrologLspDiagnostic> PrologLspDiagnostics(const PrologLspDocument &doc) {
    std::vector<PrologLspDiagnostic> out;
    if (!doc.tree) return out;
    std::function<void(TSNode, int)> walk = [&](TSNode n, int depth) {
        if (out.size() >= 100 || depth > 500) return;
        if (ts_node_is_missing(n)) {
            PrologLspDiagnostic d;
            const TSPoint p = ts_node_start_point(n);
            d.range = {static_cast<int>(p.row), static_cast<int>(p.column), static_cast<int>(p.row), static_cast<int>(p.column)};
            d.code = "missing";
            std::string what = ts_node_type(n);
            if (what == "end") what = "`.` (end of clause)";
            else if (what == "close") what = "`)`";
            else if (what == "close_list") what = "`]`";
            else if (what == "close_curly") what = "`}`";
            else what = "`" + what + "`";
            d.message = "syntax error: missing " + what;
            out.push_back(d);
            return;
        }
        if (ts_node_is_error(n)) {
            if (ts_node_end_point(n).row > ts_node_start_point(n).row) {
                bool nested = false;
                for (TSNode c : Children(n)) {
                    if (ts_node_is_error(c) || ts_node_is_missing(c) || ts_node_has_error(c)) nested = true;
                }
                if (nested) {
                    for (TSNode c : Children(n)) walk(c, depth + 1);
                    return;
                }
            }
            PrologLspDiagnostic d;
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
        TSTreeCursor c = ts_tree_cursor_new(n);
        if (ts_tree_cursor_goto_first_child(&c)) {
            do {
                walk(ts_tree_cursor_current_node(&c), depth + 1);
            } while (ts_tree_cursor_goto_next_sibling(&c));
        }
        ts_tree_cursor_delete(&c);
    };
    walk(ts_tree_root_node(doc.tree), 0);

    // Singleton variables (and `_Name` variables used twice), clause by clause, as swipl warns on load.
    const Tree t = TreeOf(doc);
    int warnings = 0;
    TSTreeCursor c = ts_tree_cursor_new(ts_tree_root_node(doc.tree));
    if (ts_tree_cursor_goto_first_child(&c)) {
        do {
            const TSNode item = ts_tree_cursor_current_node(&c);
            if (!Is(item, "clause_term") || ts_node_has_error(item)) continue;
            std::vector<TSNode> vars;
            Variables(item, &vars);
            std::map<std::string, std::vector<TSNode>> uses;
            for (TSNode v : vars) uses[std::string(t.Text(v))].push_back(v);
            for (const auto &kv : uses) {
                const std::string &name = kv.first;
                if (name == "_" || warnings >= 200) continue;
                const bool marked = name[0] == '_';
                if (!marked && kv.second.size() == 1) {
                    PrologLspDiagnostic d;
                    d.range = RangeOf(kv.second[0]);
                    d.severity = PrologLspSeverity::Warning;
                    d.code = "singleton";
                    d.message = "singleton variable " + Code(name) + " (use " + Code("_" + name) + " or " + Code("_") +
                                " if it is unused)";
                    out.push_back(d);
                    warnings++;
                } else if (marked && kv.second.size() > 1 && name.size() > 1 &&
                           !(name.size() > 1 && name[1] == '_')) {
                    PrologLspDiagnostic d;
                    d.range = RangeOf(kv.second[1]);
                    d.severity = PrologLspSeverity::Warning;
                    d.code = "multiton";
                    d.message = "singleton-marked variable " + Code(name) + " appears more than once";
                    out.push_back(d);
                    warnings++;
                }
            }
        } while (ts_tree_cursor_goto_next_sibling(&c));
    }
    ts_tree_cursor_delete(&c);

    // Clauses not together (swipl: "Clauses of foo/1 are not together in the source-file").
    const FileDecls &f = *doc.decls;
    std::set<std::string> closed, reported;
    std::string prev;
    for (const auto &kv : f.order) {
        const std::string &key = kv.first;
        if (key != prev) {
            if (!prev.empty()) closed.insert(prev);
            if (closed.count(key) && !f.discontiguous.count(key) && !reported.count(key) && warnings < 200) {
                const auto it = f.by_key.find(key);
                const Pred *p = it == f.by_key.end() ? nullptr : &f.preds[static_cast<size_t>(it->second)];
                bool dynamic = p && (p->declared == "dynamic" || p->declared == "multifile");
                if (!dynamic && key.find(':') == std::string::npos) {
                    PrologLspDiagnostic d;
                    const int line = kv.second;
                    d.range = {line, 0, line, static_cast<int>(doc.lines[static_cast<size_t>(line)].size())};
                    d.severity = PrologLspSeverity::Warning;
                    d.code = "discontiguous";
                    std::string ind = key;
                    if (p) ind = Indicator(p->name, p->arity, p->dcg);
                    d.message = "clauses of " + Code(ind) + " are not together (first at line " +
                                std::to_string((p ? p->line : 0) + 1) + "; declare `:- discontiguous " + ind + ".`)";
                    out.push_back(d);
                    reported.insert(key);
                    warnings++;
                }
            }
            prev = key;
        }
    }
    return out;
}

namespace {

// The checker swipl runs: reads every term of the file with read_term/3 and applies only op/3
// declarations (and the use_module of SWI-Prolog's own libraries, for their operators); prints
// `Line:Col:Message` for each syntax error. Nothing of the file is executed.
const char *const kSwiplChecker = R"PL(
mep_lint_main :-
    current_prolog_flag(argv, Argv),
    last(Argv, File),
    current_prolog_flag(home, Home),
    catch(setup_call_cleanup(open(File, read, In, [encoding(utf8)]),
                             mep_lint_check(In, Home, 0),
                             close(In)),
          E, (print_message(error, E), halt(2))),
    halt(0).
mep_lint_check(In, Home, N) :-
    N < 50,
    catch(read_term(In, T, [module(mep_lint), syntax_errors(error)]), E, true),
    !,
    (   nonvar(E) -> mep_lint_report(E), N1 is N + 1, mep_lint_check(In, Home, N1)
    ;   T == end_of_file -> true
    ;   mep_lint_directive(T, In, Home), mep_lint_check(In, Home, N)
    ).
mep_lint_check(_, _, _).
mep_lint_directive((:- D), In, Home) :- !, catch(mep_lint_decl(D, In, Home), _, true).
mep_lint_directive(_, _, _).
mep_lint_decl(op(P, T, N), _, _) :- !, op(P, T, mep_lint:N).
mep_lint_decl(module(_, Es), _, _) :- !, forall(member(op(P, T, N), Es), op(P, T, mep_lint:N)).
mep_lint_decl(use_module(Spec), _, Home) :- !, mep_lint_trusted(Spec, Home), mep_lint:use_module(Spec).
mep_lint_decl(use_module(Spec, I), _, Home) :- !, mep_lint_trusted(Spec, Home), mep_lint:use_module(Spec, I).
mep_lint_decl(encoding(Enc), In, _) :- !, set_stream(In, encoding(Enc)).
mep_lint_decl((A, B), In, Home) :- !, mep_lint_decl(A, In, Home), mep_lint_decl(B, In, Home).
mep_lint_decl(_, _, _).
mep_lint_trusted(library(L), Home) :-
    absolute_file_name(library(L), F, [file_type(prolog), access(read), file_errors(fail)]),
    atom_concat(Home, _, F).
mep_lint_report(error(syntax_error(What), Ctx)) :- !,
    mep_lint_pos(Ctx, Line, Col),
    mep_lint_message(What, Msg),
    format("~d:~d:~s~n", [Line, Col, Msg]).
mep_lint_report(E) :- mep_lint_message(E, Msg), format("0:0:~s~n", [Msg]).
mep_lint_pos(stream(_, L, C, _), L, C) :- !.
mep_lint_pos(file(_, L, C, _), L, C) :- !.
mep_lint_pos(_, 0, 0).
mep_lint_message(T, S) :-
    (   catch(phrase('$messages':syntax_error(T), Lines), _, fail) -> true
    ;   Lines = ['~p'-[T]] ),
    with_output_to(codes(S0), print_message_lines(current_output, '', Lines)),
    exclude([C]>>(C == 0'\n), S0, S).
)PL";

}  // namespace

std::vector<PrologLspDiagnostic> PrologLspSwiplLint(const std::vector<std::string> &lines, const std::string &path,
                                                    bool *ran) {
    std::vector<PrologLspDiagnostic> out;
    if (ran) *ran = false;
#if !defined(_WIN32)
    if (const char *off = std::getenv("MEP_PROLOG_LINT")) {
        if (std::string(off) == "0") return out;
    }
    const std::string swipl = Swipl();
    if (swipl.empty() || access(swipl.c_str(), X_OK) != 0) return out;
    (void)path;
    char dir_tmpl[] = "/tmp/mep-prolog-lint-XXXXXX";
    if (!mkdtemp(dir_tmpl)) return out;
    const std::string dir = dir_tmpl;
    const std::string file = dir + "/source.pl";
    const std::string checker = dir + "/check.pl";
    {
        std::ofstream o(file, std::ios::binary);
        o << JoinLines(lines) << "\n";
    }
    {
        std::ofstream o(checker, std::ios::binary);
        o << kSwiplChecker;
    }
    // -f none: no init file; the checker is loaded with -s and the source is only an argument after
    // `--` (a file named on the command line before it would be consulted).
    const std::string cmd = "cd '" + dir + "' && '" + swipl + "' -q -f none -s '" + checker +
                            "' -g mep_lint_main -t 'halt(3)' -- '" + file + "' 2>/dev/null";
    std::string result;
    int status = -1;
    if (FILE *p = popen(cmd.c_str(), "r")) {
        char buf[512];
        size_t got;
        while ((got = std::fread(buf, 1, sizeof buf, p)) > 0) result.append(buf, got);
        status = pclose(p);
    }
    unlink(file.c_str());
    unlink(checker.c_str());
    rmdir(dir.c_str());
    if (status == -1 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) return out;
    if (ran) *ran = true;
    std::istringstream in(result);
    std::string line;
    while (std::getline(in, line) && out.size() < 50) {
        int ln = 0, col = 0, consumed = 0;
        if (std::sscanf(line.c_str(), "%d:%d:%n", &ln, &col, &consumed) != 2 || consumed <= 0) continue;
        PrologLspDiagnostic d;
        const int l = std::max(0, std::min(ln - 1, static_cast<int>(lines.size()) - 1));
        const std::string &text = lines.empty() ? std::string() : lines[static_cast<size_t>(l)];
        // swipl's column counts bytes of the UTF-8 text (checked with multi-byte lines).
        const int c = std::max(0, std::min(col, static_cast<int>(text.size())));
        int e = c;
        while (e < static_cast<int>(text.size()) && !std::isspace(static_cast<unsigned char>(text[static_cast<size_t>(e)]))) e++;
        if (e == c) e = static_cast<int>(text.size());
        d.range = {l, c, l, e};
        d.severity = PrologLspSeverity::Error;
        d.code = "swipl";
        std::string msg = Trim(line.substr(static_cast<size_t>(consumed)));
        if (!msg.empty()) msg[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(msg[0])));
        d.message = "syntax error: " + msg;
        out.push_back(d);
    }
#else
    (void)lines;
    (void)path;
#endif
    return out;
}

std::vector<PrologLspDiagnostic> PrologLspAllDiagnostics(const PrologLspDocument &doc) {
    std::vector<PrologLspDiagnostic> all = PrologLspDiagnostics(doc);
    bool ran = false;
    std::vector<PrologLspDiagnostic> swipl = PrologLspSwiplLint(doc.lines, doc.path, &ran);
    if (!ran) return all;
    std::vector<PrologLspDiagnostic> out;
    for (const PrologLspDiagnostic &d : all) {
        if (d.code != "syntax-error" && d.code != "missing") out.push_back(d);
    }
    for (const PrologLspDiagnostic &d : swipl) out.push_back(d);
    std::stable_sort(out.begin(), out.end(), [](const PrologLspDiagnostic &a, const PrologLspDiagnostic &b) {
        return a.range.line < b.range.line || (a.range.line == b.range.line && a.range.col < b.range.col);
    });
    return out;
}

std::string PrologLspFormatDiagnostic(const std::string &path, const PrologLspDiagnostic &d) {
    const char *sev = d.severity == PrologLspSeverity::Error         ? "error"
                      : d.severity == PrologLspSeverity::Warning     ? "warning"
                      : d.severity == PrologLspSeverity::Information ? "info"
                                                                     : "hint";
    return path + ":" + std::to_string(d.range.line + 1) + ":" + std::to_string(d.range.col + 1) + ": " + sev + ": " +
           d.message + " [" + d.code + "]";
}

bool PrologLspDiagnosticFails(const PrologLspDiagnostic &d) {
    return d.severity == PrologLspSeverity::Error || d.severity == PrologLspSeverity::Warning;
}

std::vector<PrologLspCompletionItem> PrologLspCompletions(const PrologLspDocument &doc, int line, int col) {
    std::vector<PrologLspCompletionItem> out;
    if (line < 0 || static_cast<size_t>(line) >= doc.lines.size()) return out;
    const std::string &l = doc.lines[static_cast<size_t>(line)];
    col = std::max(0, std::min(col, static_cast<int>(l.size())));
    int start = col;
    while (start > 0 && (std::isalnum(static_cast<unsigned char>(l[static_cast<size_t>(start - 1)])) ||
                         l[static_cast<size_t>(start - 1)] == '_')) {
        start--;
    }
    const std::string prefix = l.substr(static_cast<size_t>(start), static_cast<size_t>(col - start));
    std::set<std::string> seen;
    const size_t kMax = 600;
    auto add = [&](PrologLspCompletionItem it) {
        if (out.size() >= kMax || !seen.insert(it.label).second) return;
        it.replace_start = start;
        it.replace_end = col;
        out.push_back(std::move(it));
    };
    auto pred_item = [&](const FileDecls &f, const Pred &p) {
        PrologLspCompletionItem it;
        it.label = Indicator(p.name, p.arity, p.dcg);
        it.insert_text = QuoteAtom(p.name);
        it.kind = PredKind(p);
        it.detail = PredSignature(f, p);
        it.documentation = PredMarkdown(f, p);
        return it;
    };
    auto builtin_item = [&](const PrologBuiltin &b) {
        PrologLspCompletionItem it;
        it.label = Indicator(b.name, BuiltinArity(b), b.dcg);
        it.insert_text = QuoteAtom(b.name);
        it.kind = b.dcg ? PrologLspKind::Method : PrologLspKind::Function;
        it.detail = b.head[0] ? b.head : it.label;
        it.documentation = BuiltinMarkdown(b);
        return it;
    };
    auto matches = [&](const std::string &name) { return prefix.empty() || LowerStartsWith(name, prefix); };

    // library(  -> library modules.
    {
        const std::string before = l.substr(0, static_cast<size_t>(start));
        const size_t lib = before.rfind("library(");
        if (lib != std::string::npos && lib + 8 <= before.size() &&
            before.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_/", lib + 8) == std::string::npos) {
            std::set<std::string> mods;
            for (const auto &kv : IndexFiles()) {
                if (!kv.second->module.empty()) mods.insert(fs::path(kv.second->path).stem().string());
            }
            for (const auto &kv : SwiplLibraryModules()) {
                std::string rel = kv.second.substr(SwiplLibraryDir().size() + 1);
                if (EndsWith(rel, ".pl")) rel = rel.substr(0, rel.size() - 3);
                mods.insert(rel);
            }
            for (const auto &kv : Builtins().by_module) {
                if (kv.first != "system") mods.insert(kv.first);
            }
            for (const std::string &m : mods) {
                if (!matches(m)) continue;
                PrologLspCompletionItem it;
                it.label = m;
                it.insert_text = m;
                it.kind = PrologLspKind::Module;
                it.detail = "library(" + m + ")";
                add(it);
            }
            const std::string sub = before.substr(lib + 8);
            if (!sub.empty() || !out.empty()) return out;
        }
    }

    // module:  -> that module's exports.
    if (start >= 2 && l[static_cast<size_t>(start - 1)] == ':' && l[static_cast<size_t>(start - 2)] != ':') {
        int qs = start - 1;
        while (qs > 0 && (std::isalnum(static_cast<unsigned char>(l[static_cast<size_t>(qs - 1)])) ||
                          l[static_cast<size_t>(qs - 1)] == '_')) {
            qs--;
        }
        const std::string qual = l.substr(static_cast<size_t>(qs), static_cast<size_t>(start - 1 - qs));
        if (!qual.empty() && std::islower(static_cast<unsigned char>(qual[0]))) {
            bool any = false;
            for (const FileDecls *f : IndexList(&doc)) {
                if (f->module != qual) continue;
                any = true;
                for (const std::string &key : f->exports) {
                    const Pred *p = f->Find(key);
                    if (!p || !matches(p->name)) continue;
                    add(pred_item(*f, *p));
                }
            }
            const auto mods = SwiplLibraryModules().find(qual);
            if (!any && mods != SwiplLibraryModules().end()) {
                const auto fd = LibraryFile(mods->second);
                if (fd) {
                    any = true;
                    for (const std::string &key : fd->exports) {
                        const Pred *p = fd->Find(key);
                        if (!p || !matches(p->name)) continue;
                        add(pred_item(*fd, *p));
                    }
                }
            }
            const auto bm = Builtins().by_module.find(qual);
            if (bm != Builtins().by_module.end()) {
                for (const PrologBuiltin *b : bm->second) {
                    if (matches(b->name)) add(builtin_item(*b));
                }
                any = true;
            }
            if (any) return out;
        }
    }

    // A variable: the clause's variables.
    if (!prefix.empty() && (std::isupper(static_cast<unsigned char>(prefix[0])) || prefix[0] == '_')) {
        const TSNode item = TopLevelAt(doc, OffsetOf(doc, line, col));
        if (!ts_node_is_null(item)) {
            const Tree t = TreeOf(doc);
            std::vector<TSNode> vars;
            Variables(item, &vars);
            for (TSNode v : vars) {
                const std::string name(t.Text(v));
                if (name == "_" || name == prefix || !StartsWith(name, prefix)) continue;
                PrologLspCompletionItem it;
                it.label = name;
                it.insert_text = name;
                it.kind = PrologLspKind::Variable;
                it.detail = "variable";
                add(it);
            }
        }
        return out;
    }

    // Predicates: the document's, the imports', the workspace modules' exports, the built-ins.
    for (const Pred &p : doc.decls->preds) {
        if (p.qual.empty() && matches(p.name)) add(pred_item(*doc.decls, p));
    }
    for (const Import &im : doc.decls->imports) {
        for (const FileDecls *f : ImportFiles(&doc, im, false)) {
            for (const Pred &p : f->preds) {
                const std::string key = KeyOf(p.name, p.arity);
                if (!p.qual.empty() || !matches(p.name)) continue;
                if (!f->module.empty() && !f->export_set.count(key)) continue;
                if (!ImportBrings(im, key)) continue;
                add(pred_item(*f, p));
            }
        }
    }
    for (const auto &kv : IndexFiles()) {
        const FileDecls *f = kv.second.get();
        if (!doc.real.empty() && f->real == doc.real) continue;
        if (f->module.empty()) continue;
        for (const std::string &key : f->exports) {
            const Pred *p = f->Find(key);
            if (!p || !matches(p->name)) continue;
            add(pred_item(*f, *p));
        }
    }
    for (size_t i = 0; i < kPrologBuiltinCount; i++) {
        const PrologBuiltin &b = kPrologBuiltins[i];
        if (!matches(b.name) || !std::isalpha(static_cast<unsigned char>(b.name[0]))) continue;
        add(builtin_item(b));
    }
    return out;
}

PrologLspHoverInfo PrologLspHover(const PrologLspDocument &doc, int line, int col) {
    PrologLspHoverInfo info;
    if (line < 0 || static_cast<size_t>(line) >= doc.lines.size()) return info;
    const TSNode node = NodeAt(doc, line, col);
    if (ts_node_is_null(node)) return info;
    const Tree t = TreeOf(doc);
    if (Is(node, "variable_term")) {
        const std::string name(t.Text(node));
        if (name == "_") return info;
        const TSNode item = TopLevelAt(doc, ts_node_start_byte(node));
        std::vector<TSNode> vars;
        if (!ts_node_is_null(item)) Variables(item, &vars);
        int uses = 0;
        int first = -1;
        for (TSNode v : vars) {
            if (t.Text(v) != name) continue;
            if (first < 0) first = static_cast<int>(ts_node_start_point(v).row);
            uses++;
        }
        info.found = true;
        info.text = "```prolog\n" + name + "\n```\n\nVariable of the clause at line " +
                    std::to_string((ts_node_is_null(item) ? line : static_cast<int>(ts_node_start_point(item).row)) + 1) +
                    " (" + std::to_string(uses) + (uses == 1 ? " occurrence: a singleton" : " occurrences") + ").";
        info.range = RangeOf(node);
        return info;
    }
    // An import spec: library(x) -> its module's doc.
    for (const Import &im : doc.decls->imports) {
        if (im.line == line && col >= im.col && col <= im.end_col) {
            std::string s;
            for (const FileDecls *f : ImportFiles(&doc, im, true)) {
                if (!f->module.empty()) s = ModuleMarkdown(&doc, f->module);
                if (s.empty()) s = "```prolog\n" + im.spec + "\n```\n\n*" + f->path + "*";
                break;
            }
            if (s.empty() && !im.lib.empty()) s = ModuleMarkdown(&doc, im.lib);
            if (s.empty()) return info;
            info.found = true;
            info.text = s;
            info.range = {im.line, im.col, im.line, im.end_col};
            return info;
        }
    }
    Occ o;
    if (!OccAt(doc, line, col, &o)) {
        // A module qualifier.
        if (Is(node, "atom")) {
            const std::string name = AtomName(t, node);
            const std::string s = ModuleMarkdown(&doc, name);
            const size_t end = ts_node_end_byte(node);
            if (!s.empty() && end < doc.text.size() && doc.text[end] == ':') {
                info.found = true;
                info.text = s;
                info.range = RangeOf(node);
            }
        }
        return info;
    }
    Target tg = Resolve(&doc, o.name, o.arity, o.qual);
    if (tg.refs.empty() && tg.builtins.empty() && o.arity == 0) {
        // A module name used as a qualifier or a library.
        const std::string s = ModuleMarkdown(&doc, o.name);
        if (s.empty()) return info;
        info.found = true;
        info.text = s;
        info.range = RangeOf(o.name_node);
        return info;
    }
    const std::string text = TargetMarkdown(tg, 4);
    if (text.empty()) return info;
    info.found = true;
    info.text = text;
    info.range = RangeOf(o.name_node);
    return info;
}

PrologLspSignatureHelp PrologLspSignatureAt(const PrologLspDocument &doc, int line, int col) {
    PrologLspSignatureHelp sh;
    if (line < 0 || static_cast<size_t>(line) >= doc.lines.size()) return sh;
    const CallContext cc = CallAt(doc, line, col);
    if (!cc.found) return sh;
    struct Cand {
        int arity;
        std::string label, doc, raw;
    };
    std::vector<Cand> cands;
    std::set<int> arities;
    auto from_target = [&](const Target &t) {
        for (const Ref &r : t.refs) {
            const Pred &p = r.p();
            if (p.dcg || !arities.insert(p.arity).second) continue;
            const std::vector<std::string> modes = ModesFor(*r.file, p);
            std::string label = p.head;
            for (const std::string &m : modes) {
                std::string n;
                int a = 0;
                bool d = false;
                if (ParseMode(m, &n, &a, &d) && a == p.arity) {
                    label = m;
                    break;
                }
            }
            const std::string raw = DocOf(*r.file, p);
            cands.push_back({p.arity, label, FirstSentence(raw), raw});
        }
        for (const PrologBuiltin *b : t.builtins) {
            if (b->dcg || !arities.insert(b->arity).second) continue;
            std::string label = b->head[0] ? b->head : Indicator(b->name, b->arity, false);
            if (label.find('(') == std::string::npos || !StartsWith(label, b->name)) {
                // An operator's mode line (`-Number is +Expr`): spell it as a call.
                label = QuoteAtom(b->name) + "(";
                for (int i = 0; i < b->arity; i++) label += (i ? ", Arg" : "Arg") + std::to_string(i + 1);
                label += ")";
            }
            cands.push_back({b->arity, label, b->summary, ""});
        }
    };
    // Every arity the name has in the document, the imports, the index and the built-ins.
    for (int a = 0; a <= 16; a++) {
        const Target t = Resolve(&doc, cc.name, a, cc.qual);
        from_target(t);
    }
    if (cands.empty()) return sh;
    std::sort(cands.begin(), cands.end(), [](const Cand &a, const Cand &b) { return a.arity < b.arity; });
    sh.found = true;
    sh.active_param = cc.arg;
    sh.active_signature = static_cast<int>(cands.size()) - 1;
    for (size_t i = 0; i < cands.size(); i++) {
        if (cands[i].arity > cc.arg) {
            sh.active_signature = static_cast<int>(i);
            break;
        }
    }
    for (const Cand &c : cands) {
        PrologLspSignature sig;
        sig.label = c.label;
        sig.documentation = c.doc;
        for (const auto &span : ArgSpans(c.label)) {
            PrologLspSignature::Param p;
            p.start = span.first;
            p.end = span.second;
            if (!c.raw.empty()) {
                const std::string arg = ArgName(c.label.substr(static_cast<size_t>(span.first),
                                                               static_cast<size_t>(span.second - span.first)));
                const std::string d = ArgDoc(c.raw, arg);
                if (!d.empty()) p.doc = d;
            }
            sig.params.push_back(p);
        }
        sh.signatures.push_back(sig);
    }
    return sh;
}

std::vector<PrologLspLocation> PrologLspDefinition(const PrologLspDocument &doc, int line, int col) {
    std::vector<PrologLspLocation> out;
    if (line < 0 || static_cast<size_t>(line) >= doc.lines.size()) return out;
    // An import spec: the file.
    for (const Import &im : doc.decls->imports) {
        if (im.line == line && col >= im.col && col <= im.end_col) {
            for (const FileDecls *f : ImportFiles(&doc, im, true)) {
                PrologLspLocation loc;
                loc.path = f->path;
                const int l = f->module_line >= 0 ? f->module_line : 0;
                loc.range = {l, 0, l, 0};
                out.push_back(loc);
                break;
            }
            return out;
        }
    }
    const TSNode node = NodeAt(doc, line, col);
    if (!ts_node_is_null(node) && Is(node, "variable_term")) {
        // A variable: its first occurrence in the clause.
        const Tree t = TreeOf(doc);
        const TSNode item = TopLevelAt(doc, ts_node_start_byte(node));
        std::vector<TSNode> vars;
        if (!ts_node_is_null(item)) Variables(item, &vars);
        for (TSNode v : vars) {
            if (t.Text(v) == t.Text(node)) {
                out.push_back({"", RangeOf(v)});
                break;
            }
        }
        return out;
    }
    Occ o;
    if (!OccAt(doc, line, col, &o)) return out;
    const Target t = Resolve(&doc, o.name, o.arity, o.qual);
    for (const Ref &r : t.refs) {
        const Pred &p = r.p();
        PrologLspLocation loc;
        loc.path = r.file == doc.decls.get() ? std::string() : r.file->path;
        loc.range = {p.line, p.col, p.line, p.end_col};
        out.push_back(loc);
    }
    if (out.empty() && !t.builtins.empty()) {
        // A library predicate: its source in SWI-Prolog's library.
        for (const PrologBuiltin *b : t.builtins) {
            if (std::string(b->module) == "system") continue;
            const auto mods = SwiplLibraryModules().find(b->module);
            if (mods == SwiplLibraryModules().end()) continue;
            const auto fd = LibraryFile(mods->second);
            if (!fd) continue;
            const Pred *p = fd->Find(KeyOf(o.name, o.arity));
            if (!p) continue;
            out.push_back({fd->path, {p->line, p->col, p->line, p->end_col}});
            break;
        }
    }
    return out;
}

std::vector<PrologLspReference> PrologLspReferences(const PrologLspDocument &doc, int line, int col) {
    std::vector<PrologLspReference> out;
    if (line < 0 || static_cast<size_t>(line) >= doc.lines.size()) return out;
    const TSNode node = NodeAt(doc, line, col);
    if (ts_node_is_null(node)) return out;
    const Tree t = TreeOf(doc);
    if (Is(node, "variable_term")) {
        const std::string name(t.Text(node));
        if (name == "_") return out;
        const TSNode item = TopLevelAt(doc, ts_node_start_byte(node));
        std::vector<TSNode> vars;
        if (!ts_node_is_null(item)) Variables(item, &vars);
        bool first = true;
        for (TSNode v : vars) {
            if (t.Text(v) != name) continue;
            out.push_back({RangeOf(v), first});
            first = false;
        }
        return out;
    }
    Occ target;
    if (!OccAt(doc, line, col, &target)) return out;
    std::function<void(const Occ &)> fn = [&](const Occ &o) {
        if (o.name != target.name || o.arity != target.arity) return;
        // A qualified occurrence matches only its own module (or this file's).
        if (o.qual != target.qual && !(o.qual.empty() && target.qual == doc.decls->module) &&
            !(target.qual.empty() && o.qual == doc.decls->module)) {
            return;
        }
        out.push_back({RangeOf(o.name_node), o.head});
    };
    OccWalker w(t, fn);
    TSTreeCursor c = ts_tree_cursor_new(ts_tree_root_node(doc.tree));
    if (ts_tree_cursor_goto_first_child(&c)) {
        do {
            w.TopLevel(ts_tree_cursor_current_node(&c));
        } while (ts_tree_cursor_goto_next_sibling(&c));
    }
    ts_tree_cursor_delete(&c);
    return out;
}

PrologLspRenameTarget PrologLspPrepareRename(const PrologLspDocument &doc, int line, int col) {
    PrologLspRenameTarget r;
    const TSNode node = NodeAt(doc, line, col);
    if (ts_node_is_null(node)) return r;
    const Tree t = TreeOf(doc);
    if (Is(node, "variable_term")) {
        if (t.Text(node) == "_") return r;
        r.found = true;
        r.range = RangeOf(node);
        r.placeholder = std::string(t.Text(node));
        return r;
    }
    Occ o;
    if (!OccAt(doc, line, col, &o)) return r;
    // Only a predicate this document defines (a built-in or another file's is not renamed here).
    if (!doc.decls->Find(KeyOf(o.name, o.arity))) {
        bool qualified_here = false;
        for (const Pred &p : doc.decls->preds) {
            if (p.qual == o.qual && p.name == o.name && p.arity == o.arity) qualified_here = true;
        }
        if (!qualified_here) return r;
    }
    r.found = true;
    r.range = RangeOf(o.name_node);
    r.placeholder = o.name;
    return r;
}

std::vector<PrologLspTextEdit> PrologLspRename(const PrologLspDocument &doc, int line, int col,
                                               const std::string &new_name_in, std::string *error) {
    std::vector<PrologLspTextEdit> edits;
    const PrologLspRenameTarget target = PrologLspPrepareRename(doc, line, col);
    if (!target.found) {
        *error = "nothing to rename here (a variable or a predicate this file defines)";
        return edits;
    }
    const TSNode node = NodeAt(doc, line, col);
    const bool variable = Is(node, "variable_term");
    std::string new_name = Trim(new_name_in);
    if (variable) {
        bool ok = !new_name.empty() && (std::isupper(static_cast<unsigned char>(new_name[0])) || new_name[0] == '_');
        for (char c : new_name) {
            if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_')) ok = false;
        }
        if (!ok) {
            *error = "`" + new_name + "` is not a variable name (a capital letter or _, then letters, digits, _)";
            return edits;
        }
    } else {
        new_name = Unquote(new_name);
        if (new_name.empty()) {
            *error = "empty predicate name";
            return edits;
        }
        new_name = QuoteAtom(new_name);
    }
    for (const PrologLspReference &r : PrologLspReferences(doc, line, col)) edits.push_back({r.range, new_name});
    return edits;
}

std::vector<PrologLspSymbol> PrologLspSymbols(const PrologLspDocument &doc) {
    std::vector<PrologLspSymbol> out;
    const FileDecls &f = *doc.decls;
    struct Item {
        int line;
        int kind;  // 0 directive, 1 predicate
        size_t index;
    };
    std::vector<Item> items;
    for (size_t i = 0; i < f.directives.size(); i++) items.push_back({f.directives[i].line, 0, i});
    for (size_t i = 0; i < f.preds.size(); i++) items.push_back({f.preds[i].line, 1, i});
    std::stable_sort(items.begin(), items.end(), [](const Item &a, const Item &b) { return a.line < b.line; });
    auto line_len = [&](int l) {
        return static_cast<int>(doc.lines[static_cast<size_t>(std::min<int>(l, static_cast<int>(doc.lines.size()) - 1))].size());
    };
    for (const Item &it : items) {
        if (it.kind == 0) {
            const Directive &d = f.directives[it.index];
            PrologLspSymbol s;
            if (d.kind == "module") {
                s.name = f.module;
                s.kind = PrologLspSymbolKind::Module;
                s.detail = std::to_string(f.exports.size()) + " exports";
            } else if (d.kind == "use_module" || d.kind == "ensure_loaded" || d.kind == "consult" ||
                       d.kind == "include" || d.kind == "reexport" || d.kind == "autoload") {
                s.name = d.text.substr(3, d.text.size() - 4);
                s.kind = PrologLspSymbolKind::Package;
            } else if (d.kind == "initialization") {
                s.name = d.text.substr(3, d.text.size() - 4);
                s.kind = PrologLspSymbolKind::Event;
            } else if (DeclOps().count(d.kind)) {
                s.name = d.text.substr(3, d.text.size() - 4);
                s.kind = PrologLspSymbolKind::Property;
            } else {
                s.name = d.text.substr(3, d.text.size() - 4);
                s.kind = PrologLspSymbolKind::Event;
            }
            s.range = {d.line, 0, d.end_line, line_len(d.end_line)};
            s.sel_range = {d.line, 0, d.line, line_len(d.line)};
            out.push_back(s);
            continue;
        }
        const Pred &p = f.preds[it.index];
        PrologLspSymbol s;
        s.name = (p.qual.empty() ? std::string() : QuoteAtom(p.qual) + ":") + Indicator(p.name, p.arity, p.dcg);
        s.detail = PredSignature(f, p);
        s.kind = p.dcg ? PrologLspSymbolKind::Method : PrologLspSymbolKind::Function;
        const int first = p.clause_lines.empty() ? p.line : p.clause_lines.front();
        s.range = {first, 0, p.end_line, line_len(p.end_line)};
        s.sel_range = {p.line, p.col, p.line, p.end_col};
        const int parent = static_cast<int>(out.size());
        out.push_back(s);
        if (p.clause_spans.size() > 1) {
            int n = 0;
            for (const auto &span : p.clause_spans) {
                PrologLspSymbol c;
                c.name = "clause " + std::to_string(++n);
                c.detail = Trim(doc.lines[static_cast<size_t>(span.first)]);
                if (c.detail.size() > 80) c.detail = c.detail.substr(0, 80) + "…";
                c.kind = PrologLspSymbolKind::Function;
                c.range = {span.first, 0, span.second, line_len(span.second)};
                c.sel_range = {span.first, 0, span.first, line_len(span.first)};
                c.parent = parent;
                out.push_back(c);
            }
        }
    }
    return out;
}

std::vector<PrologLspFold> PrologLspFolds(const PrologLspDocument &doc) {
    std::vector<PrologLspFold> out;
    // Clauses and directives spanning lines; runs of imports.
    int import_start = -1, import_end = -1;
    auto flush_imports = [&]() {
        if (import_start >= 0 && import_end > import_start) out.push_back({import_start, import_end, "imports"});
        import_start = import_end = -1;
    };
    const Tree t = TreeOf(doc);
    TSTreeCursor c = ts_tree_cursor_new(ts_tree_root_node(doc.tree));
    if (ts_tree_cursor_goto_first_child(&c)) {
        do {
            const TSNode n = ts_tree_cursor_current_node(&c);
            const int a = static_cast<int>(ts_node_start_point(n).row);
            const int b = static_cast<int>(ts_node_end_point(n).row);
            bool import = false;
            if (Is(n, "directive_term")) {
                for (TSNode k : Terms(n)) {
                    std::string name;
                    int arity = 0;
                    TSNode nn{};
                    if (Callable(t, k, &name, &arity, &nn) &&
                        (name == "use_module" || name == "ensure_loaded" || name == "reexport" || name == "autoload")) {
                        import = true;
                    }
                }
            }
            if (import && a == b) {
                if (import_start < 0) import_start = a;
                import_end = b;
            } else if (!Is(n, "comment")) {
                flush_imports();
            }
            if ((Is(n, "clause_term") || Is(n, "directive_term")) && b > a) {
                // A clause whose last line is only its `.` folds down to the line before.
                out.push_back({a, b, ""});
            }
        } while (ts_tree_cursor_goto_next_sibling(&c));
    }
    ts_tree_cursor_delete(&c);
    flush_imports();
    // Comment blocks.
    for (const DocBlock &b : doc.decls->blocks) {
        if (b.end_line > b.start_line) out.push_back({b.start_line, b.end_line, "comment"});
    }
    std::sort(out.begin(), out.end(), [](const PrologLspFold &a, const PrologLspFold &b) {
        return a.start_line < b.start_line || (a.start_line == b.start_line && a.end_line > b.end_line);
    });
    return out;
}
