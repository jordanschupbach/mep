// mep's own Perl formatter: see perl_format.h.
#include "perl_format.h"

#include <tree_sitter/api.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <vector>

extern "C" const TSLanguage *tree_sitter_perl(void);

namespace perlfmt {
namespace {

enum class Kind {
    Open,      // ( [ {
    Close,     // ) ] }
    Semi,      // ;
    Comma,     // ,  (not `=>`: a value on the next line continues the item)
    Comment,   // # ...
    Verbatim,  // POD, a heredoc body with its terminator, __END__ and its data, a format's picture lines
    Atomic,    // a string, regex, qw() list or other literal: may span lines, kept whole
    Other,
};

struct Tok {
    uint32_t sb = 0, eb = 0;  // bytes
    uint32_t sr = 0, sc = 0, er = 0, ec = 0;
    Kind kind = Kind::Other;
    bool block_open = false;  // a `{` opening a code block (not an anonymous hash or subscript)
    bool stmt_block = false;  // ... the block of a statement (sub, if, while, package), not of an expression (sub {}, map {})
};

// Nodes kept whole: their insides are text, not code.
bool IsAtomicType(const char *t) {
    static const char *const kAtomic[] = {
        "string_literal", "interpolated_string_literal", "quoted_word_list", "command_string", "quoted_regexp",
        "match_regexp", "substitution_regexp", "transliteration_expression", "readline_expression",
        "fileglob_expression", "heredoc_token", "command_heredoc_token", "unterminated_quote", "number", "version",
        "varname", "autoquoted_bareword", "bareword", "attribute_value", "prototype", "filename",
    };
    for (const char *a : kAtomic) {
        if (std::strcmp(a, t) == 0) return true;
    }
    return false;
}

bool IsVerbatimType(const char *t) {
    return std::strcmp(t, "pod") == 0 || std::strcmp(t, "heredoc_content") == 0 || std::strcmp(t, "data_section") == 0 ||
           std::strcmp(t, "eof_marker") == 0 || std::strcmp(t, "format_content") == 0;
}

struct TreeDeleter {
    void operator()(TSTree *t) const { ts_tree_delete(t); }
};
struct ParserDeleter {
    void operator()(TSParser *p) const { ts_parser_delete(p); }
};
using TreePtr = std::unique_ptr<TSTree, TreeDeleter>;

TreePtr Parse(std::string_view src) {
    std::unique_ptr<TSParser, ParserDeleter> p(ts_parser_new());
    ts_parser_set_language(p.get(), tree_sitter_perl());
    return TreePtr(ts_parser_parse_string(p.get(), nullptr, src.data(), static_cast<uint32_t>(src.size())));
}

// The first ERROR or MISSING node's line (1-based), 0 when the tree is clean.
int ErrorLine(TSNode root) {
    if (!ts_node_has_error(root)) return 0;
    TSNode n = root;
    for (int guard = 0; guard < 100000; guard++) {
        if (ts_node_is_error(n) || ts_node_is_missing(n)) return static_cast<int>(ts_node_start_point(n).row) + 1;
        bool down = false;
        const uint32_t count = ts_node_child_count(n);
        for (uint32_t i = 0; i < count; i++) {
            TSNode c = ts_node_child(n, i);
            if (ts_node_has_error(c) || ts_node_is_error(c) || ts_node_is_missing(c)) {
                n = c;
                down = true;
                break;
            }
        }
        if (!down) return static_cast<int>(ts_node_start_point(n).row) + 1;
    }
    return 1;
}

// The tokens of the file in source order: leaves, with atomic and verbatim nodes kept whole.
std::vector<Tok> Tokens(TSNode root, std::string_view src) {
    std::vector<Tok> out;
    TSTreeCursor cur = ts_tree_cursor_new(root);
    bool visit_children = true;
    for (;;) {
        TSNode n = ts_tree_cursor_current_node(&cur);
        const char *type = ts_node_type(n);
        const bool verbatim = IsVerbatimType(type);
        const bool atomic = !verbatim && IsAtomicType(type);
        const uint32_t count = ts_node_child_count(n);
        if (visit_children && (verbatim || atomic || count == 0) && ts_node_end_byte(n) > ts_node_start_byte(n)) {
            Tok t;
            t.sb = ts_node_start_byte(n);
            t.eb = ts_node_end_byte(n);
            const TSPoint a = ts_node_start_point(n), b = ts_node_end_point(n);
            t.sr = a.row;
            t.sc = a.column;
            t.er = b.row;
            t.ec = b.column;
            if (verbatim) {
                t.kind = Kind::Verbatim;
            } else if (atomic) {
                t.kind = Kind::Atomic;
            } else if (std::strcmp(type, "comment") == 0) {
                t.kind = Kind::Comment;
            } else if (!ts_node_is_named(n)) {
                const std::string_view s = src.substr(t.sb, t.eb - t.sb);
                if (s == "(" || s == "[" || s == "{") {
                    t.kind = Kind::Open;
                    TSNode parent = ts_node_parent(n);
                    t.block_open = s == "{" && !ts_node_is_null(parent) && std::strcmp(ts_node_type(parent), "block") == 0;
                    if (t.block_open) {
                        TSNode owner = ts_node_parent(parent);
                        const char *ot = ts_node_is_null(owner) ? "source_file" : ts_node_type(owner);
                        const size_t ol = std::strlen(ot);
                        t.stmt_block = (ol > 10 && std::strcmp(ot + ol - 10, "_statement") == 0) ||
                                       std::strcmp(ot, "else") == 0 || std::strcmp(ot, "elsif") == 0 ||
                                       std::strcmp(ot, "source_file") == 0 || std::strcmp(ot, "block") == 0;
                    }
                } else if (s == ")" || s == "]" || s == "}") {
                    t.kind = Kind::Close;
                } else if (s == ";") {
                    t.kind = Kind::Semi;
                } else if (s == ",") {
                    t.kind = Kind::Comma;
                }
            }
            out.push_back(t);
        }
        if (visit_children && !verbatim && !atomic && count > 0 && ts_tree_cursor_goto_first_child(&cur)) continue;
        if (ts_tree_cursor_goto_next_sibling(&cur)) {
            visit_children = true;
            continue;
        }
        bool done = true;
        while (ts_tree_cursor_goto_parent(&cur)) {
            if (ts_tree_cursor_goto_next_sibling(&cur)) {
                done = false;
                break;
            }
        }
        if (done) break;
        visit_children = true;
    }
    ts_tree_cursor_delete(&cur);
    std::stable_sort(out.begin(), out.end(), [](const Tok &a, const Tok &b) { return a.sb < b.sb; });
    return out;
}

// Every leaf as (symbol, text) -- what must not change. A comment's trailing blanks don't count.
std::vector<std::pair<TSSymbol, std::string_view>> Leaves(TSNode root, std::string_view src) {
    std::vector<std::pair<TSSymbol, std::string_view>> out;
    TSTreeCursor cur = ts_tree_cursor_new(root);
    for (;;) {
        TSNode n = ts_tree_cursor_current_node(&cur);
        if (ts_node_child_count(n) == 0) {
            std::string_view s = src.substr(ts_node_start_byte(n), ts_node_end_byte(n) - ts_node_start_byte(n));
            if (std::strcmp(ts_node_type(n), "comment") == 0) {
                while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
            }
            out.emplace_back(ts_node_symbol(n), s);
        } else if (ts_tree_cursor_goto_first_child(&cur)) {
            continue;
        }
        if (ts_tree_cursor_goto_next_sibling(&cur)) continue;
        bool done = true;
        while (ts_tree_cursor_goto_parent(&cur)) {
            if (ts_tree_cursor_goto_next_sibling(&cur)) {
                done = false;
                break;
            }
        }
        if (done) break;
    }
    ts_tree_cursor_delete(&cur);
    return out;
}

int Width(std::string_view line) {
    int w = 0;
    for (char c : line) {
        if (c == ' ') w++;
        else if (c == '\t') w = (w / 8 + 1) * 8;
        else break;
    }
    return w;
}

size_t IndentBytes(std::string_view line) {
    size_t i = 0;
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) i++;
    return i;
}

struct Lines {
    std::vector<std::string_view> text;  // without '\n' and a trailing '\r'
    bool crlf = false;
};

Lines SplitLines(std::string_view src) {
    Lines out;
    size_t start = 0, cr = 0, lf = 0;
    for (size_t i = 0; i <= src.size(); i++) {
        if (i == src.size() || src[i] == '\n') {
            std::string_view l = src.substr(start, i - start);
            if (i < src.size()) {
                lf++;
                if (!l.empty() && l.back() == '\r') {
                    l.remove_suffix(1);
                    cr++;
                }
            }
            out.text.push_back(l);
            start = i + 1;
        }
    }
    out.crlf = lf > 0 && cr * 2 > lf;
    return out;
}

// What each line is, from the tokens.
struct LineInfo {
    bool verbatim = false;    // starts inside (or with) POD, a heredoc body, a multi-line string...: kept as is
    bool keep_end = false;    // ends inside a multi-line literal: trailing blanks are its text
    int first = -1;           // index of the first token starting on the line
};

std::vector<LineInfo> Classify(const std::vector<Tok> &toks, size_t nlines) {
    std::vector<LineInfo> info(nlines);
    for (size_t i = 0; i < toks.size(); i++) {
        const Tok &t = toks[i];
        if (t.sr < nlines && info[t.sr].first < 0) info[t.sr].first = static_cast<int>(i);
        if (t.kind == Kind::Verbatim) {
            for (uint32_t r = t.sr; r <= t.er && r < nlines; r++) {
                if (r == t.er && t.ec == 0 && r > t.sr) break;
                if (r == t.sr && t.sc > 0) {
                    info[r].keep_end = true;
                    continue;
                }
                info[r].verbatim = true;
                info[r].keep_end = true;
            }
        } else if (t.er > t.sr) {
            for (uint32_t r = t.sr; r <= t.er && r < nlines; r++) {
                if (r > t.sr && (r < t.er || t.ec > 0)) info[r].verbatim = true;
                if (r < t.er) info[r].keep_end = true;
            }
        }
    }
    return info;
}

int Detect(const std::vector<Tok> &toks, const Lines &lines, const std::vector<LineInfo> &info) {
    std::map<int, int> votes;
    const size_t n = lines.text.size();
    for (size_t i = 0; i + 1 < toks.size(); i++) {
        const Tok &t = toks[i];
        if (t.kind != Kind::Open) continue;
        // An opener ending its line (a comment may follow).
        size_t j = i + 1;
        while (j < toks.size() && toks[j].sr == t.sr && toks[j].kind == Kind::Comment) j++;
        if (j < toks.size() && toks[j].sr == t.sr) continue;
        if (t.sr >= n || info[t.sr].verbatim) continue;
        // The next line holding code.
        size_t r = t.sr + 1;
        while (r < n && (info[r].verbatim || info[r].first < 0 || toks[static_cast<size_t>(info[r].first)].kind == Kind::Comment)) r++;
        if (r >= n || toks[static_cast<size_t>(info[r].first)].kind == Kind::Close) continue;
        const int d = Width(lines.text[r]) - Width(lines.text[t.sr]);
        if (d > 0 && d <= 8) votes[d]++;
    }
    int best = 0, best_n = 0;
    for (const auto &kv : votes) {
        if (kv.second > best_n) {
            best = kv.first;
            best_n = kv.second;
        }
    }
    return best;
}

struct Frame {
    int base = 0;          // the new indentation the frame's items hang from (its closer goes here)
    int line_delta = 0;    // how far the opener's line moved
    bool hanging = false;  // code follows the opener on its line: items keep their alignment
    bool top = false;
    bool block = false;    // a code block: a comma there continues a statement, it doesn't end a list item
    bool stmt_block = false;  // a statement's block: the code after its `}` starts a new statement
    int item_new = 0;      // the current item's first line: new indentation and how far it moved
    int item_delta = 0;
};

}  // namespace

int DetectIndent(std::string_view src) {
    TreePtr tree = Parse(src);
    if (!tree) return 0;
    const Lines lines = SplitLines(src);
    const std::vector<Tok> toks = Tokens(ts_tree_root_node(tree.get()), src);
    return Detect(toks, lines, Classify(toks, lines.text.size()));
}

Result Format(std::string_view src, const Options &opts) {
    Result res;
    res.text = std::string(src);
    TreePtr tree = Parse(src);
    if (!tree) {
        res.error = "tree-sitter-perl did not parse the file";
        return res;
    }
    const TSNode root = ts_tree_root_node(tree.get());
    if (const int line = ErrorLine(root)) {
        res.error = "syntax error: not formatted";
        res.error_line = line;
        return res;
    }
    const Lines lines = SplitLines(src);
    const size_t n = lines.text.size();
    const std::vector<Tok> toks = Tokens(root, src);
    const std::vector<LineInfo> info = Classify(toks, n);
    int step = opts.indent > 0 ? opts.indent : Detect(toks, lines, info);
    if (step <= 0) step = 4;

    std::vector<Frame> stack;
    Frame top;
    top.base = -step;
    top.top = true;
    stack.push_back(top);
    Kind prev = Kind::Semi;  // the last significant token's kind
    bool prev_close_brace = false;

    std::string out;
    out.reserve(src.size() + src.size() / 16);
    const char *eol = lines.crlf ? "\r\n" : "\n";
    // The lines to emit (the last, after a final newline, is the empty remainder).
    size_t emit = n;
    if (emit > 0 && lines.text[emit - 1].empty()) emit--;
    // Trailing blank lines go, unless they belong to a literal or the data after __END__.
    while (emit > 0 && !info[emit - 1].verbatim && !info[emit - 1].keep_end && info[emit - 1].first < 0 &&
           lines.text[emit - 1].find_first_not_of(" \t") == std::string_view::npos) {
        emit--;
    }
    size_t ti = 0;
    for (size_t r = 0; r < n; r++) {
        const std::string_view line = lines.text[r];
        const LineInfo &li = info[r];
        int delta = 0, new_indent = 0;
        bool computed = false;
        if (r < emit) {
            if (li.verbatim) {
                out.append(line);
            } else if (li.first < 0) {
                // blank (or only whitespace)
                if (li.keep_end) out.append(line);
            } else {
                const Tok &first = toks[static_cast<size_t>(li.first)];
                const int orig = Width(line);
                Frame &f = stack.back();
                if (first.kind == Kind::Close && !f.top) {
                    new_indent = f.base;
                } else {
                    const bool start = prev == Kind::Semi || prev == Kind::Open || (prev == Kind::Close && prev_close_brace) ||
                                       (prev == Kind::Comma && !f.top && !f.block);
                    if (start) {
                        new_indent = f.hanging ? orig + f.line_delta : f.base + step;
                        if (first.kind != Kind::Comment) {
                            f.item_new = new_indent;
                            f.item_delta = new_indent - orig;
                        }
                    } else {
                        new_indent = orig + f.item_delta;
                    }
                }
                if (new_indent < 0) new_indent = 0;
                delta = new_indent - orig;
                computed = true;
                out.append(static_cast<size_t>(new_indent), ' ');
                std::string_view rest = line.substr(IndentBytes(line));
                if (!li.keep_end) {
                    while (!rest.empty() && (rest.back() == ' ' || rest.back() == '\t')) rest.remove_suffix(1);
                }
                out.append(rest);
            }
            out.append(eol);
        }
        // The line's tokens move the bracket structure on.
        for (; ti < toks.size() && toks[ti].sr <= r; ti++) {
            const Tok &t = toks[ti];
            if (t.sr < r) continue;
            switch (t.kind) {
            case Kind::Open: {
                Frame &parent = stack.back();
                Frame fr;
                const int line_new = computed ? new_indent : Width(line);
                // A code block hangs from its statement's first line (`if (... \n ...) {`), a
                // bracket from the line it opens on (`->method(` on a continuation line).
                // A statement's code block hangs from the statement's first line (`if (... \n ...) {`);
                // a block on a line of its own (Allman, GNU), an expression's block (`sub {`, `map {`)
                // and a bracket hang from the line they open on (`->method(` on a continuation line).
                bool first_on_line = true;
                for (size_t j = ti; j-- > 0 && toks[j].sr == r;) {
                    if (toks[j].kind != Kind::Comment) first_on_line = false;
                }
                fr.base = t.stmt_block && !first_on_line ? parent.item_new : line_new;
                fr.block = t.block_open;
                fr.stmt_block = t.stmt_block;
                fr.line_delta = delta;
                // hanging: code (not just a comment) follows on the line
                size_t j = ti + 1;
                while (j < toks.size() && toks[j].sr == r && toks[j].kind == Kind::Comment) j++;
                fr.hanging = j < toks.size() && toks[j].sr == r;
                fr.item_new = fr.base;
                fr.item_delta = delta;
                stack.push_back(fr);
                prev = Kind::Open;
                break;
            }
            case Kind::Close:
                prev_close_brace = stack.size() > 1 && stack.back().stmt_block;
                if (stack.size() > 1) stack.pop_back();
                prev = Kind::Close;
                break;
            case Kind::Semi:
            case Kind::Comma:
            case Kind::Atomic:
            case Kind::Other:
                prev = t.kind == Kind::Atomic ? Kind::Other : t.kind;
                break;
            case Kind::Verbatim:
            case Kind::Comment:
                break;
            }
            // A multi-line token's later lines are verbatim: skip to its end.
        }
    }
    // A file without a final newline gets one; an empty file stays empty.
    if (src.empty()) out.clear();

    // The result must parse into the same tokens.
    TreePtr again = Parse(out);
    if (!again || ts_node_has_error(ts_tree_root_node(again.get()))) {
        res.error = "internal error: the formatted text does not parse; not formatted";
        return res;
    }
    if (Leaves(root, src) != Leaves(ts_tree_root_node(again.get()), out)) {
        res.error = "internal error: formatting would change the code; not formatted";
        return res;
    }
    res.ok = true;
    res.text = std::move(out);
    return res;
}

}  // namespace perlfmt
