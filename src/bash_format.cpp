#include "bash_format.h"
#include "bash_format_text.h"
#include "bash_format_layout.h"
#include "base/cxx_shim.h"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "bash_parse.h"

// The layout rules are listed in bash_format.h. The printer walks the tree
// in source order; what it prints between the tree's tokens (spaces, `;`,
// line breaks) is its own, what it prints for a token is the source's, so
// the check at the end only has to compare trees.

namespace bashfmt {
namespace {

struct Pos {
    int l = 0;
    int c = 0;
};
bool operator<(Pos a, Pos b) { return a.l != b.l ? a.l < b.l : a.c < b.c; }
Pos Start(const BashRange &r) { return Pos{r.line, r.col}; }
Pos End(const BashRange &r) { return Pos{r.end_line, r.end_col}; }

std::string RTrim(const std::string &s) { return mepc::to_std(bash_format_trim_right(mepc::sv(s))); }

std::string Collapse(std::string_view s) {
    Str text = bash_format_collapse(mepc::sv(s));
    return mepc::take_std(text);
}

std::string ArithFormat(std::string_view s) {
    Str text = bash_format_arithmetic(mepc::sv(s), false);
    return mepc::take_std(text);
}

std::string ArithSig(std::string_view s) {
    Str text = bash_format_arithmetic(mepc::sv(s), true);
    return mepc::take_std(text);
}

struct Source {
    std::vector<std::string> lines;
    BashFormatLineStarts starts{};
    std::string text;

    explicit Source(std::string_view src) : text(src) {
        StrList native_lines{};
        bash_format_lines(mepc::sv(text), &native_lines, &starts);
        lines = mepc::to_std(native_lines);
        strlist_free(&native_lines);
    }
    ~Source() { array_free(&starts); }
    Source(const Source &) = delete;
    Source &operator=(const Source &) = delete;

    size_t Off(Pos pos) const { return bash_format_offset(&starts, text.size(), pos.l, pos.c); }
    std::string Slice(Pos a, Pos b) const {
        const size_t x = Off(a), y = Off(b);
        return y > x ? text.substr(x, y - x) : std::string();
    }
};

std::string UnescapeBackquoted(std::string_view inner) {
    Str text = bash_format_unescape_backquote(mepc::sv(inner));
    return mepc::take_std(text);
}

std::vector<std::string> SplitLines(const std::string &text);

// --- Comparing trees ---------------------------------------------------------

// A word's text with its command substitutions, arithmetic and process
// substitutions replaced by their structure, so a re-laid-out `$(...)`
// compares equal and anything else changed does not.
class Signer {
public:
    explicit Signer(const Source &src) : src_(src) {}

    std::string Statement(const BashAndOr &ao) {
        Str out{};
        AppendStatement(ao, &out);
        return mepc::take_std(out);
    }

    std::string Word(const BashWord &w) { return Span(Start(w.range), End(w.range), w.parts); }

private:
    const Source &src_;

    void AppendList(const BashList &l, Str *out) {
        struct ListContext {
            Signer &signer;
            const BashList &list;
        } context{*this, l};
        bash_format_signature_sequence(out, mepc::sv("L{"), mepc::sv("}"), l.items.size(),
            [](void *data, size_t index, Str *result) {
                auto &ctx = *static_cast<ListContext *>(data);
                ctx.signer.AppendStatement(ctx.list.items[index], result);
            }, nullptr, &context);
    }

    void AppendBody(const BashList *body, Str *out) {
        if (body) AppendList(*body, out);
        else str_append(out, mepc::sv("L{}"));
    }

    void AppendStatement(const BashAndOr &ao, Str *out) {
        struct StatementContext {
            Signer &signer;
            const BashAndOr &statement;
        } context{*this, ao};
        bash_format_signature_sequence(out, mepc::sv("A{"), mepc::sv(ao.terminator == "&" ? "&}" : ";}"),
            ao.pipelines.size(),
            [](void *data, size_t index, Str *result) {
                auto &ctx = *static_cast<StatementContext *>(data);
                ctx.signer.Pipeline(ctx.statement.pipelines[index], result);
            },
            [](const void *data, size_t index) {
                return mepc::sv(static_cast<const StatementContext *>(data)->statement.ops[index]);
            }, &context);
    }

    void Pipeline(const BashPipeline &pl, Str *out) {
        std::string open = "P{";
        if (!pl.commands.empty()) open += Collapse(src_.Slice(Start(pl.range), Start(pl.commands[0].range)));
        open += "|";
        struct PipelineContext {
            Signer &signer;
            const BashPipeline &pipeline;
        } context{*this, pl};
        bash_format_signature_sequence(out, mepc::sv(open), mepc::sv("}"), pl.commands.size(),
            [](void *data, size_t index, Str *result) {
                auto &ctx = *static_cast<PipelineContext *>(data);
                ctx.signer.Command(ctx.pipeline.commands[index], result);
            },
            [](const void *data, size_t index) {
                return mepc::sv(static_cast<const PipelineContext *>(data)->pipeline.ops[index]);
            }, &context);
    }

    void Redirect(const BashRedirect &r, Str *out) {
        str_append(out, mepc::sv("R{" + r.fd + r.op));
        if (r.heredoc) {
            bash_format_heredoc_signature(out, mepc::sv(r.target.text), r.body_range.line, r.body_range.end_line,
                                          r.op == "<<-", src_.lines.size(), [](const void *context, size_t line) {
                return mepc::sv(static_cast<const Source *>(context)->lines[line]);
            }, &src_);
        } else {
            str_append(out, mepc::sv(Word(r.target)));
        }
        str_append(out, mepc::sv("}"));
    }

    void Assignment(const BashAssignment &a, Str *out) {
        struct AssignmentContext {
            Signer &signer;
            const BashAssignment &assignment;
        } context{*this, a};
        const StrView subscript = mepc::sv(a.subscript);
        bash_format_assignment_signature(out, mepc::sv(a.name), a.has_subscript ? &subscript : nullptr,
            a.append, a.declaration, a.is_array, a.elements.size(),
            [](void *data, size_t index, Str *result) {
                auto &ctx = *static_cast<AssignmentContext *>(data);
                const auto &assignment = ctx.assignment;
                const BashWord &word = assignment.is_array ? assignment.elements[index] : assignment.value;
                str_append(result, mepc::sv(ctx.signer.Word(word)));
            }, &context);
    }

    void Command(const BashCommand &c, Str *out) {
        const bool loop = c.kind == BashCommandKind::For || c.kind == BashCommandKind::Select;
        const bool is_case = c.kind == BashCommandKind::Case;
        const bool named = c.kind == BashCommandKind::Function || c.kind == BashCommandKind::Coproc;
        const BashFormatCommandSignature command{
            static_cast<int>(c.kind), c.has_else, loop, c.has_in, named, c.function_keyword,
            mepc::sv(c.var), mepc::sv(c.name),
            {c.assignments.size(), c.words.size(), c.redirects.size(), c.bodies.size(),
             loop ? c.items.size() : 0, c.ariths.size(), is_case ? size_t{1} : size_t{0},
             is_case ? c.case_items.size() : 0, c.sub.size(), c.cond.size()}
        };
        struct CommandContext {
            Signer &signer;
            const BashCommand &command;
        } context{*this, c};
        bash_format_command_signature(out, &command, [](void *data, BashFormatCommandChild group, size_t i, Str *result) {
            auto &ctx = *static_cast<CommandContext *>(data);
            ctx.signer.CommandChild(ctx.command, group, i, result);
        }, &context);
    }

    void CommandChild(const BashCommand &c, BashFormatCommandChild group, size_t i, Str *out) {
        switch (group) {
            case BASH_SIG_ASSIGNMENT: Assignment(c.assignments[i], out); break;
            case BASH_SIG_REDIRECT: Redirect(c.redirects[i], out); break;
            case BASH_SIG_BODY: AppendBody(c.bodies[i].get(), out); break;
            case BASH_SIG_ITEM: str_append(out, mepc::sv(Word(c.items[i]))); break;
            case BASH_SIG_ARITH: str_append(out, mepc::sv(ArithSig(c.ariths[i].text))); break;
            case BASH_SIG_SUBJECT: str_append(out, mepc::sv(Word(c.subject))); break;
            case BASH_SIG_COMMAND: Command(c.sub[i], out); break;
            case BASH_SIG_WORD: {
                const BashWord &w = c.words[i];
                // A declaration's argument is compared as its assignment.
                for (const BashAssignment &a : c.assignments) {
                    if (a.declaration && a.range.line == w.range.line && a.range.col == w.range.col) {
                        str_append(out, mepc::sv("W{=}"));
                        return;
                    }
                }
                str_append(out, mepc::sv("W{" + Word(w) + "}"));
                break;
            }
            case BASH_SIG_CASE_ITEM: {
                const BashCaseItem &item = c.case_items[i];
                str_append(out, mepc::sv("I{"));
                for (const BashWord &pattern : item.patterns) {
                    str_append(out, mepc::sv(Word(pattern)));
                    str_push(out, '\x03');
                }
                AppendBody(item.body.get(), out);
                str_append(out, item.terminator.empty() ? mepc::sv(";;") : mepc::sv(item.terminator));
                str_push(out, '}');
                break;
            }
            case BASH_SIG_CONDITION: {
                const BashCondTerm &term = c.cond[i];
                str_appendf(out, "T%d", static_cast<int>(term.kind));
                str_append(out, mepc::sv(Word(term.word)));
                break;
            }
            case BASH_SIG_CHILD_COUNT: break;
        }
    }

    std::string Part(const BashWordPart &p) {
        switch (p.kind) {
            case BashPartKind::CommandSub:
            case BashPartKind::ProcessSub: {
                struct SubstitutionContext {
                    Signer &signer;
                    const BashWordPart &part;
                } context{*this, p};
                Str signature = bash_format_substitution_signature(mepc::sv(p.text),
                    p.kind == BashPartKind::ProcessSub, p.backquoted, bool(p.body),
                    [](void *, StrView inner, Str *out) {
                        const std::string text = mepc::to_std(inner);
                        const BashParseResult parsed = BashParse(SplitLines(text));
                        if (parsed.has_syntax_error) return false;
                        const Source source(text);
                        Signer(source).AppendList(parsed.program, out);
                        return true;
                    },
                    [](void *data) {
                        auto &ctx = *static_cast<SubstitutionContext *>(data);
                        Str out{};
                        ctx.signer.AppendList(*ctx.part.body, &out);
                        return out;
                    }, &context);
                return mepc::take_std(signature);
            }
            case BashPartKind::ArithSub: {
                Str signature = bash_format_arithmetic_signature(mepc::sv(p.arith.text));
                return mepc::take_std(signature);
            }
            case BashPartKind::DoubleQuoted:
            case BashPartKind::Locale: return Span(Start(p.range), End(p.range), p.parts);
            case BashPartKind::Param: {
                std::vector<BashWordPart> kids;
                for (const BashWord &w : p.args) kids.insert(kids.end(), w.parts.begin(), w.parts.end());
                return Span(Start(p.range), End(p.range), kids);
            }
            default: return p.text;
        }
    }

    std::string Span(Pos from, Pos to, const std::vector<BashWordPart> &parts) {
        struct SpanContext {
            Signer &signer;
            const std::vector<BashWordPart> &parts;
        } context{*this, parts};
        static const BashFormatSpanOps ops{
            [](void *data, size_t index) { return static_cast<SpanContext *>(data)->parts[index].range; },
            [](void *data, size_t index) {
                auto &span = *static_cast<SpanContext *>(data);
                return str_from(mepc::sv(span.signer.Part(span.parts[index])));
            },
        };
        Str signature = bash_format_span_signature(mepc::sv(src_.text), &src_.starts,
                                                  {from.l, from.c, to.l, to.c}, parts.size(), &ops, &context);
        return mepc::take_std(signature);
    }
};

std::vector<BashComment> Comments(const BashParseResult &pr) {
    std::vector<BashComment> cs = pr.comments;
    std::sort(cs.begin(), cs.end(),
              [](const BashComment &a, const BashComment &b) { return Start(a.range) < Start(b.range); });
    std::vector<BashComment> out;
    for (const BashComment &c : cs) {
        if (!out.empty() && out.back().range.line == c.range.line && out.back().range.col == c.range.col) continue;
        out.push_back(c);
    }
    return out;
}

// --- The printer -------------------------------------------------------------

class Printer {
public:
    Printer(const Source &src, const BashParseResult &pr, std::string unit, bool case_indent)
        : src_(src), unit_(std::move(unit)), case_indent_(case_indent), comments_(Comments(pr)) {
        bash_format_output_init(&output_, mepc::sv(unit_));
        blank_.assign(src_.lines.size(), false);
        for (size_t l = 0; l < src_.lines.size(); l++) {
            blank_[l] = src_.lines[l].find_first_not_of(" \t\r") == std::string::npos;
        }
        for (const BashRange &r : pr.heredoc_bodies) {
            for (int l = r.line; l <= r.end_line && l < static_cast<int>(blank_.size()); l++) {
                if (l >= 0) blank_[static_cast<size_t>(l)] = false;
            }
        }
    }

    ~Printer() { bash_format_output_free(&output_); }
    Printer(const Printer &) = delete;
    Printer &operator=(const Printer &) = delete;

    std::string Run(const BashList &program) {
        Statements(program, Pos{static_cast<int>(src_.lines.size()), 0});
        if (!AtLineStart()) Newline();
        Str result = bash_format_output_finish(&output_);
        return mepc::take_std(result);
    }

private:
    const Source &src_;
    std::string unit_;
    bool case_indent_;
    std::vector<BashComment> comments_;
    size_t next_comment_ = 0;
    std::vector<bool> blank_;

    BashFormatOutput output_{};
    // Continued right-hand sides do not indent nested breaks further.
    bool in_rhs_ = false;
    Pos last_tok_{-1, 0};

    // --- output -------------------------------------------------------------

    bool AtLineStart() const { return output_.current.len == 0; }

    void Emit(const std::string &s) { bash_format_output_emit(&output_, mepc::sv(s)); }

    void Tok(Pos end) {
        last_tok_ = end;
        output_.last_source_line = std::max(output_.last_source_line, end.l);
    }

    void Kw(const BashRange &r) {
        Emit(src_.Slice(Start(r), End(r)));
        Tok(End(r));
    }

    void Newline() {
        bash_format_output_newline(&output_, src_.lines.size(), [](const void *context, size_t line) {
            return mepc::sv(static_cast<const Source *>(context)->lines[line]);
        }, &src_);
    }

    bool BlankBetween(int a, int b) const {
        for (int l = std::max(a + 1, 0); l < b && l < static_cast<int>(blank_.size()); l++) {
            if (blank_[static_cast<size_t>(l)]) return true;
        }
        return false;
    }

    // Puts what comes next (at source position `p`) on a line of its own,
    // keeping one blank line before it if the source had any.
    void StartOwnLine(Pos p) {
        if (!AtLineStart()) Newline();
        if (output_.last_source_line >= 0 && BlankBetween(output_.last_source_line, p.l)) bash_format_output_gap(&output_);
    }

    // Prints `f` on trial: kept if it stayed on the current line, else
    // undone (returns false) so the caller can print a block instead. A
    // statement written on one line can still not fit on one, when it holds
    // a `case` or a block of several statements.
    bool Try(const std::function<void()> &f) {
        BashFormatTrial output = bash_format_output_begin_trial(&output_);
        const bool rhs = in_rhs_;
        const size_t comment = next_comment_;
        const Pos tok = last_tok_;
        f();
        if (bash_format_output_finish_trial(&output_, &output)) return true;
        in_rhs_ = rhs;
        next_comment_ = comment;
        last_tok_ = tok;
        return false;
    }

    // The indent of the line what is printed next is on.
    int LineIndentHere() const { return bash_format_output_indent(&output_); }

    // Every comment before `p` not yet printed: after the code on its line,
    // or on a line of its own at the current indent.
    void CommentsBefore(Pos p) {
        while (next_comment_ < comments_.size() && Start(comments_[next_comment_].range) < p) {
            const BashComment &c = comments_[next_comment_++];
            const std::string text = RTrim(c.text);
            if (!AtLineStart() && c.range.line == last_tok_.l) {
                bash_format_output_comment(&output_, mepc::sv(text));
                Newline();
            } else {
                StartOwnLine(Start(c.range));
                Emit(text);
                Newline();
            }
            last_tok_ = End(c.range);
            output_.last_source_line = std::max(output_.last_source_line, c.range.line);
        }
    }

    bool CommentBetween(Pos a, Pos b) const {
        for (size_t k = next_comment_; k < comments_.size(); k++) {
            const Pos s = Start(comments_[k].range);
            if (!(s < b)) break;
            if (!(s < a)) return true;
        }
        return false;
    }

    // --- words --------------------------------------------------------------

    void Word(const BashWord &w) {
        Span(Start(w.range), End(w.range), w.parts);
        Tok(End(w.range));
    }

    void Span(Pos from, Pos to, const std::vector<BashWordPart> &parts) {
        Pos cur = from;
        for (const BashWordPart &p : parts) {
            if (Start(p.range) < cur || to < End(p.range)) {
                Emit(src_.Slice(cur, to));
                return;
            }
            Emit(src_.Slice(cur, Start(p.range)));
            Part(p);
            cur = End(p.range);
        }
        Emit(src_.Slice(cur, to));
    }

    static bool StartsWithParen(const BashList &b) {
        if (b.items.empty() || b.items[0].pipelines.empty()) return false;
        const BashPipeline &pl = b.items[0].pipelines[0];
        if (pl.negated || pl.timed || pl.commands.empty()) return false;
        const BashCommandKind k = pl.commands[0].kind;
        return k == BashCommandKind::Subshell || k == BashCommandKind::Arith;
    }

    void Part(const BashWordPart &p) {
        switch (p.kind) {
            case BashPartKind::CommandSub:
            case BashPartKind::ProcessSub: {
                // `$` + backquotes as `$$(` would be $$ and a `(`.
                const size_t at = src_.Off(Start(p.range));
                const bool after_dollar = at > 0 && src_.text[at - 1] == '$';
                const bool escapes = p.backquoted && p.text.find('\\') != std::string::npos;
                const bool convertible = p.body && (!p.backquoted || (!escapes && !after_dollar));
                if (escapes && !after_dollar && p.text.size() >= 2) {
                    // With escapes: the command they stand for, as written.
                    // Not inside double quotes with a `\"` in it, whose
                    // meaning in backquotes is not what it is in `$(...)`.
                    const std::string inner = UnescapeBackquoted(std::string_view(p.text).substr(1, p.text.size() - 2));
                    // Nor with backquotes inside (`a \`b\``): converting the outer
                    // only would leave the inner for a second run to convert.
                    if (!(p.quoted && p.text.find("\\\"") != std::string::npos) && inner.find('`') == std::string::npos &&
                        !BashParse(SplitLines(inner)).has_syntax_error) {
                        // Laid out as `$(...)`'s body would be, on one line.
                        Options o;
                        o.indent = unit_;
                        o.default_indent = unit_;
                        o.case_indent = case_indent_ ? 1 : 0;
                        const Result r = Format(inner, o);
                        std::string t = r.text;
                        if (!t.empty() && t.back() == '\n') t.pop_back();
                        if (r.ok && !t.empty() && t.find('\n') == std::string::npos) {
                            Emit((t[0] == '(' ? "$( " : "$(") + t + ")");
                            Tok(End(p.range));
                            return;
                        }
                    }
                }
                if (!convertible) {
                    Emit(src_.Slice(Start(p.range), End(p.range)));
                    Tok(End(p.range));
                    return;
                }
                const std::string open = p.kind == BashPartKind::ProcessSub ? p.text.substr(0, 2) : "$(";
                Pos close = End(p.range);
                close.c = std::max(0, close.c - 1);
                Emit(open);
                Tok(Start(p.range));
                Parenthesized(*p.body, Start(p.range), close);
                Emit(")");
                Tok(End(p.range));
                return;
            }
            case BashPartKind::ArithSub:
                Emit("$((" + ArithFormat(p.arith.text) + "))");
                Tok(End(p.range));
                return;
            case BashPartKind::DoubleQuoted:
            case BashPartKind::Locale:
                Span(Start(p.range), End(p.range), p.parts);
                return;
            case BashPartKind::Param: {
                std::vector<BashWordPart> kids;
                for (const BashWord &w : p.args) kids.insert(kids.end(), w.parts.begin(), w.parts.end());
                Span(Start(p.range), End(p.range), kids);
                return;
            }
            default: Emit(src_.Slice(Start(p.range), End(p.range))); return;
        }
    }

    // The inside of `( )`, `$( )`, `<( )`: on the opener's line when it
    // was one statement there, else a block.
    void Parenthesized(const BashList &body, Pos open, Pos close) {
        if (body.items.empty()) {
            CommentsBefore(close);
            return;
        }
        // One statement hugs the parentheses even when a block inside it
        // spreads over lines (`$(a || (` ... `))`): it still starts on the
        // opener's line and ends on the closer's, so this holds next time.
        if (Hugs(body, open, close)) {
            if (StartsWithParen(body)) Emit(" ");
            InlineItems(body, false);
            return;
        }
        output_.indent++;
        Statements(body, close);
        output_.indent--;
        StartOwnLine(close);
    }

    // One statement, starting on the opener's line and ending on the
    // closer's, with no comment in it: printed between them as it is.
    bool Hugs(const BashList &body, Pos open, Pos close) const {
        if (body.items.size() != 1) return false;
        const BashAndOr &ao = body.items[0];
        return bash_format_inline_range(ao.range, open.l, close.l) && !CommentBetween(open, close);
    }

    // --- statements ---------------------------------------------------------

    void RenderStatements(const BashList &list, Pos end, bool inline_items, bool final_separator) {
        struct StatementContext {
            Printer &printer;
            const BashList &list;
        } context{*this, list};
        static const BashFormatStatementOps ops{
            [](const void *data, size_t i) { return static_cast<const StatementContext *>(data)->list.items[i].range; },
            [](const void *data, size_t i) { return static_cast<const StatementContext *>(data)->list.items[i].terminator == "&"; },
            [](void *data, size_t i) {
                auto &ctx = *static_cast<StatementContext *>(data);
                ctx.printer.AndOr(ctx.list.items[i]);
            },
            [](void *data, BashFormatPoint point) {
                static_cast<StatementContext *>(data)->printer.CommentsBefore(Pos{point.line, point.col});
            },
            [](void *data, BashFormatPoint point) {
                static_cast<StatementContext *>(data)->printer.StartOwnLine(Pos{point.line, point.col});
            }
        };
        bash_format_statements(&output_, &in_rhs_, list.items.size(), {end.l, end.c},
                               inline_items, final_separator, &ops, &context);
    }

    void Statements(const BashList &list, Pos end) { RenderStatements(list, end, false, false); }
    void InlineItems(const BashList &list, bool final_sep) { RenderStatements(list, {}, true, final_sep); }

    template <typename Child>
    void Chain(const std::vector<Child> &children, const std::vector<std::string> &separators,
               void (Printer::*print)(const Child &)) {
        struct ChainContext {
            Printer &printer;
            const std::vector<Child> &children;
            const std::vector<std::string> &separators;
            void (Printer::*print)(const Child &);
        } context{*this, children, separators, print};
        static const BashFormatChainOps ops{
            [](const void *data, size_t index) {
                return static_cast<const ChainContext *>(data)->children[index].range;
            },
            [](const void *data, size_t index) {
                return mepc::sv(static_cast<const ChainContext *>(data)->separators[index]);
            },
            [](void *data, size_t index) {
                auto &ctx = *static_cast<ChainContext *>(data);
                (ctx.printer.*ctx.print)(ctx.children[index]);
            },
            [](void *data, BashFormatPoint point) {
                static_cast<ChainContext *>(data)->printer.CommentsBefore(Pos{point.line, point.col});
            },
            [](void *data) { static_cast<ChainContext *>(data)->printer.Newline(); }
        };
        bash_format_chain(&output_, &in_rhs_, children.size(), &ops, &context);
    }

    void AndOr(const BashAndOr &ao) { Chain(ao.pipelines, ao.ops, &Printer::Pipeline); }

    void Pipeline(const BashPipeline &pl) {
        if (pl.commands.empty()) {  // a bare `time` or `!`
            Emit(Collapse(src_.Slice(Start(pl.range), End(pl.range))));
            Tok(End(pl.range));
            return;
        }
        const std::string prefix = Collapse(src_.Slice(Start(pl.range), Start(pl.commands[0].range)));
        if (!prefix.empty()) Emit(prefix + " ");
        Chain(pl.commands, pl.ops, &Printer::Command);
    }

    void Redirect(const BashRedirect &r) {
        Emit(r.fd + r.op);
        if (r.heredoc) {
            Emit(r.target.text);
            Tok(End(r.target.range));
            bash_format_output_heredoc(&output_, r.body_range.line, r.body_range.end_line, r.op == "<<-");
            return;
        }
        // `< <(cmd)` must not become `<<(cmd)`.
        if (r.target.text.size() > 1 && (r.target.text[0] == '<' || r.target.text[0] == '>') && r.target.text[1] == '(') {
            Emit(" ");
        }
        Word(r.target);
    }

    void Assignment(const BashAssignment &a) {
        const Pos vs = Start(a.value.range);
        Emit(src_.Slice(Start(a.range), vs));
        if (!a.is_array) {
            Word(a.value);
            Tok(End(a.range));
            return;
        }
        // name=( elements ): breaks where the source broke, the elements of
        // a continued line one level in.
        Emit("(");
        Tok(Pos{vs.l, vs.c + 1});
        Pos close = End(a.range);
        close.c = std::max(0, close.c - 1);
        const int save_indent = output_.indent;
        const int base = output_.line_indent;
        bool broke = false;
        Pos prev = vs;
        for (size_t k = 0; k < a.elements.size(); k++) {
            const BashWord &e = a.elements[k];
            CommentsBefore(Start(e.range));
            if (e.range.line > prev.l || AtLineStart()) {
                if (!broke) {
                    output_.indent = base + 1;
                    broke = true;
                }
                if (!AtLineStart()) Newline();
            } else if (k > 0) {
                Emit(" ");
            }
            Word(e);
            prev = End(e.range);
        }
        CommentsBefore(close);
        output_.indent = base;
        if (close.l > prev.l || AtLineStart()) {
            if (!AtLineStart()) Newline();
        }
        Emit(")");
        output_.indent = save_indent;
        Tok(End(a.range));
    }

    void Simple(const BashCommand &c) {
        CompoundContext context{*this, c};
        static const BashFormatSimpleOps ops{
            [](const void *opaque, BashFormatElementKind kind, size_t index) -> BashFormatElementView {
                const auto &command = static_cast<const CompoundContext *>(opaque)->command;
                switch (kind) {
                    case BASH_FORMAT_ASSIGNMENT: {
                        const auto &assignment = command.assignments[index];
                        return {assignment.range, assignment.range.end_line, assignment.declaration, false};
                    }
                    case BASH_FORMAT_WORD: {
                        const auto &word = command.words[index];
                        return {word.range, word.range.end_line, false, false};
                    }
                    case BASH_FORMAT_REDIRECT: {
                        const auto &redirect = command.redirects[index];
                        return {redirect.range, redirect.heredoc ? redirect.target.range.end_line : redirect.range.end_line,
                                false, redirect.heredoc};
                    }
                }
                return {};
            },
            [](void *opaque, BashFormatElementKind kind, size_t index) {
                const auto &ctx = *static_cast<CompoundContext *>(opaque);
                switch (kind) {
                    case BASH_FORMAT_ASSIGNMENT: ctx.printer.Assignment(ctx.command.assignments[index]); break;
                    case BASH_FORMAT_REDIRECT: ctx.printer.Redirect(ctx.command.redirects[index]); break;
                    case BASH_FORMAT_WORD: {
                        const BashWord &word = ctx.command.words[index];
                        const BashAssignment *declaration = nullptr;
                        for (const BashAssignment &assignment : ctx.command.assignments) {
                            if (assignment.declaration && assignment.range.line == word.range.line &&
                                assignment.range.col == word.range.col) declaration = &assignment;
                        }
                        if (declaration) ctx.printer.Assignment(*declaration);
                        else ctx.printer.Word(word);
                        break;
                    }
                }
            },
            [](void *opaque) { static_cast<CompoundContext *>(opaque)->printer.Newline(); },
        };
        bash_format_simple(&output_, &ops, &context, c.assignments.size(), c.words.size(), c.redirects.size());
    }

    // A keyword that follows a list on the same line: `; then`, or `then`
    // at the start of a line a comment ended.
    void After(const BashRange &kw, bool amp) {
        CommentsBefore(Start(kw));
        if (AtLineStart()) {
            StartOwnLine(Start(kw));
        } else {
            Emit(amp ? " " : "; ");
        }
        Kw(kw);
    }

    static bool LastAmp(const BashList &l) { return !l.items.empty() && l.items.back().terminator == "&"; }

    // The condition of if/elif/while/until, after its keyword: on the
    // keyword's line when it was written on one line, else a block.
    void Condition(const BashList &cond, const BashRange &kw, const BashRange &next) {
        // Inline when it starts on the keyword's line and every statement in
        // it does (the last may run on, `if a &&` newline `b; then`).
        bool one_line = bash_format_inline_condition(cond.items.size(), [](const void *context, size_t index) {
            return static_cast<const BashList *>(context)->items[index].range;
        }, &cond, kw.end_line);
        // A comment inside it would end the line early.
        if (one_line && CommentBetween(End(kw), Start(cond.items.back().range))) one_line = false;
        if (one_line) {
            Emit(" ");
            InlineItems(cond, false);
            // `if x # why` newline `then`: the comment goes after `then`.
            if (next_comment_ + 1 <= comments_.size() && next_comment_ < comments_.size()) {
                const BashComment &cm = comments_[next_comment_];
                const bool only = next_comment_ + 1 == comments_.size() ||
                                  !(Start(comments_[next_comment_ + 1].range) < Start(next));
                if (Start(cm.range) < Start(next) && cm.range.line == last_tok_.l && next.line > cm.range.line && only &&
                    !LastAmp(cond)) {
                    next_comment_++;
                    Emit("; ");
                    Kw(next);
                    bash_format_output_comment(&output_, mepc::sv(cm.text));
                    Newline();
                    output_.last_source_line = std::max(output_.last_source_line, next.end_line);
                    return;
                }
            }
            After(next, LastAmp(cond));
            return;
        }
        Block(cond, next);
        StartOwnLine(Start(next));
        Kw(next);
    }

    void Block(const BashList &body, const BashRange &closer) {
        output_.indent++;
        Statements(body, Start(closer));
        output_.indent--;
    }

    // The keyword that ends a block body (fi, done, }, else, ...).
    void Closer(const BashRange &kw) {
        StartOwnLine(Start(kw));
        Kw(kw);
    }

    bool OneLine(const BashCommand &c, size_t from_kw, size_t to_kw) const {
        const BashRange &a = c.keywords[from_kw], &b = c.keywords[to_kw];
        return a.line == b.end_line && !CommentBetween(Start(a), End(b));
    }

    struct CompoundContext {
        Printer &printer;
        const BashCommand &command;
    };

    static const BashFormatCompoundOps &CompoundOps() {
        static const BashFormatCompoundOps ops{
            [](void *opaque, size_t body) -> BashFormatBodyInfo {
                const auto &c = static_cast<CompoundContext *>(opaque)->command;
                if (body >= c.bodies.size() || !c.bodies[body]) return {};
                return {c.bodies[body]->items.size(), true};
            },
            [](void *opaque, size_t open, size_t close) {
                const auto &ctx = *static_cast<CompoundContext *>(opaque);
                return ctx.printer.OneLine(ctx.command, open, close);
            },
            [](void *opaque) { return static_cast<CompoundContext *>(opaque)->printer.AtLineStart(); },
            [](void *opaque, size_t keyword) {
                const auto &ctx = *static_cast<CompoundContext *>(opaque);
                ctx.printer.Kw(ctx.command.keywords[keyword]);
            },
            [](void *opaque, size_t body, size_t keyword, size_t next) {
                const auto &ctx = *static_cast<CompoundContext *>(opaque);
                ctx.printer.Condition(*ctx.command.bodies[body], ctx.command.keywords[keyword], ctx.command.keywords[next]);
            },
            [](void *opaque, size_t body, size_t next, bool inline_body) {
                const auto &ctx = *static_cast<CompoundContext *>(opaque);
                ctx.printer.Body(*ctx.command.bodies[body], ctx.command.keywords[next], inline_body);
            },
            [](void *opaque, size_t body, size_t next) {
                const auto &ctx = *static_cast<CompoundContext *>(opaque);
                return ctx.printer.Try([&] { ctx.printer.Body(*ctx.command.bodies[body], ctx.command.keywords[next], true); });
            },
            [](void *opaque) {
                const auto &ctx = *static_cast<CompoundContext *>(opaque);
                return ctx.printer.Try([&] {
                    bash_format_if_body(&CompoundOps(), opaque, ctx.command.bodies.size(), ctx.command.has_else, true);
                });
            },
            [](void *opaque, size_t keyword) {
                const auto &ctx = *static_cast<CompoundContext *>(opaque);
                ctx.printer.After(ctx.command.keywords[keyword], false);
            },
            [](void *opaque) {
                const auto &ctx = *static_cast<CompoundContext *>(opaque);
                ctx.printer.ArithmeticLoopHeader(ctx.command);
            },
            [](void *opaque) {
                const auto &ctx = *static_cast<CompoundContext *>(opaque);
                ctx.printer.WordLoopHeader(ctx.command);
            },
        };
        return ops;
    }

    void If(const BashCommand &c) {
        CompoundContext context{*this, c};
        bash_format_if(&CompoundOps(), &context, c.keywords.size(), c.bodies.size(), c.has_else);
    }

    // A then/else/do body, then the keyword after it.
    void Body(const BashList &body, const BashRange &next, bool inline_body) {
        if (inline_body) {
            Emit(" ");
            InlineItems(body, true);
            CommentsBefore(Start(next));
            Emit(" ");
            Kw(next);
            return;
        }
        Block(body, next);
        Closer(next);
    }

    void ArithmeticLoopHeader(const BashCommand &c) {
        StrView parts[3]{};
        for (size_t i = 0; i < 3 && i < c.ariths.size(); ++i) parts[i] = mepc::sv(c.ariths[i].text);
        Str text = bash_format_arithmetic_loop_header(parts, 3);
        Emit(mepc::take_std(text));
        Tok(End(c.keywords[1]));
    }

    void WordLoopHeader(const BashCommand &c) {
        const auto &kw = c.keywords;
        // for/select NAME [in WORDS]
        Emit(" " + c.var);
        Tok(End(c.var_range));
        if (c.has_in) {
            Emit(" ");
            Kw(kw[1]);
            int prev_line = kw[1].end_line;
            const int save_indent = output_.indent;
            const int base = LineIndentHere();
            for (const BashWord &w : c.items) {
                if (w.range.line > prev_line) {
                    Emit(" \\");
                    Newline();
                    output_.indent = base + 1;
                } else {
                    Emit(" ");
                }
                Word(w);
                prev_line = w.range.end_line;
            }
            output_.indent = save_indent;
        }
    }

    void Loop(const BashCommand &c) {
        const auto kind = c.kind == BashCommandKind::While || c.kind == BashCommandKind::Until
                              ? BASH_FORMAT_CONDITION_LOOP
                              : c.kind == BashCommandKind::ForArith ? BASH_FORMAT_ARITHMETIC_LOOP : BASH_FORMAT_WORD_LOOP;
        CompoundContext context{*this, c};
        bash_format_loop(&CompoundOps(), &context, kind, c.has_in);
    }

    static const BashFormatCaseOps &CaseOps() {
        static const BashFormatCaseOps ops{
            [](void *opaque) {
                const auto &ctx = *static_cast<CompoundContext *>(opaque);
                return ctx.command.keywords.size() >= 3 &&
                       ctx.printer.OneLine(ctx.command, 0, ctx.command.keywords.size() - 1);
            },
            [](void *opaque) {
                const auto &ctx = *static_cast<CompoundContext *>(opaque);
                return ctx.printer.Try([&] {
                    bash_format_case_inline(&ctx.printer.output_, &CaseOps(), opaque, ctx.command.case_items.size());
                });
            },
            [](void *opaque) -> BashFormatPoint {
                const Pos point = Start(static_cast<CompoundContext *>(opaque)->command.keywords.back());
                return {point.l, point.c};
            },
            [](void *opaque) {
                const auto &ctx = *static_cast<CompoundContext *>(opaque);
                ctx.printer.Kw(ctx.command.keywords[0]);
                ctx.printer.Emit(" ");
                ctx.printer.Word(ctx.command.subject);
                ctx.printer.Emit(" ");
                ctx.printer.Kw(ctx.command.keywords[1]);
            },
            [](void *opaque, bool inline_case) {
                const auto &ctx = *static_cast<CompoundContext *>(opaque);
                if (inline_case) ctx.printer.Kw(ctx.command.keywords.back());
                else ctx.printer.Closer(ctx.command.keywords.back());
            },
            [](void *opaque, size_t index) -> BashFormatCaseItemView {
                const auto &item = static_cast<CompoundContext *>(opaque)->command.case_items[index];
                const size_t statements = item.body ? item.body->items.size() : 0;
                return {
                    item.range, item.body ? item.body->range : BashRange{},
                    statements ? item.body->items.front().range : BashRange{}, mepc::sv(item.terminator),
                    item.patterns.size(), statements, item.body != nullptr,
                    !item.patterns.empty() && item.patterns.front().text == "esac",
                };
            },
            [](void *opaque, size_t item, size_t pattern) {
                return static_cast<CompoundContext *>(opaque)->command.case_items[item].patterns[pattern].range;
            },
            [](void *opaque, size_t item, size_t pattern) {
                const auto &ctx = *static_cast<CompoundContext *>(opaque);
                ctx.printer.Word(ctx.command.case_items[item].patterns[pattern]);
            },
            [](void *opaque, size_t item, BashFormatPoint end, bool inline_body) {
                const auto &ctx = *static_cast<CompoundContext *>(opaque);
                const auto &body = *ctx.command.case_items[item].body;
                if (inline_body) ctx.printer.InlineItems(body, false);
                else ctx.printer.Statements(body, {end.line, end.col});
            },
            [](void *opaque, BashFormatPoint start, BashFormatPoint end) {
                return static_cast<CompoundContext *>(opaque)->printer.CommentBetween(
                    {start.line, start.col}, {end.line, end.col});
            },
            [](void *opaque, BashFormatPoint point) {
                static_cast<CompoundContext *>(opaque)->printer.CaseComments({point.line, point.col});
            },
            [](void *opaque, BashFormatPoint point) {
                static_cast<CompoundContext *>(opaque)->printer.StartOwnLine({point.line, point.col});
            },
            [](void *opaque) { static_cast<CompoundContext *>(opaque)->printer.Newline(); },
            [](void *opaque, BashFormatPoint point) {
                static_cast<CompoundContext *>(opaque)->printer.Tok({point.line, point.col});
            },
        };
        return ops;
    }

    void Case(const BashCommand &c) {
        CompoundContext context{*this, c};
        bash_format_case(&output_, &CaseOps(), &context, c.case_items.size(), case_indent_);
    }

    // Comments on lines of their own before a case item (or `esac`): with
    // the item's body when they were indented past it, else with the
    // patterns -- shfmt's reading of which one a comment belongs to.
    void CaseComments(Pos next) {
        const int at = SourceColumn(next);
        while (next_comment_ < comments_.size() && Start(comments_[next_comment_].range) < next) {
            const BashComment &cm = comments_[next_comment_];
            const bool own_line = AtLineStart() || cm.range.line != last_tok_.l;
            const int save = output_.indent;
            if (own_line && SourceColumn(Start(cm.range)) > at) output_.indent = save + 1;
            CommentsBefore(Pos{cm.range.line, cm.range.col + 1});
            output_.indent = save;
        }
    }

    int SourceColumn(Pos p) const {
        if (p.l < 0 || p.l >= static_cast<int>(src_.lines.size())) return 0;
        const std::string &line = src_.lines[static_cast<size_t>(p.l)];
        int w = 0;
        for (int k = 0; k < p.c && k < static_cast<int>(line.size()); k++) {
            w = line[static_cast<size_t>(k)] == '\t' ? w + 8 - w % 8 : w + 1;
        }
        return w;
    }

    void Cond(const BashCommand &c) {
        CompoundContext context{*this, c};
        static const BashFormatConditionOps ops{
            [](const void *data, size_t i) {
                const auto &term = static_cast<const CompoundContext *>(data)->command.cond[i];
                return BashFormatConditionTerm{
                    term.word.range, term.kind == BashCondTerm::And || term.kind == BashCondTerm::Or,
                    term.kind == BashCondTerm::Open, term.kind == BashCondTerm::Close
                };
            },
            [](void *data, size_t i) {
                auto &ctx = *static_cast<CompoundContext *>(data);
                const auto &term = ctx.command.cond[i];
                if (term.kind == BashCondTerm::Word) {
                    ctx.printer.Word(term.word);
                } else {
                    ctx.printer.Emit(term.word.text);
                    ctx.printer.Tok(End(term.word.range));
                }
            },
            [](void *data, bool closing) {
                auto &ctx = *static_cast<CompoundContext *>(data);
                ctx.printer.Kw(closing ? ctx.command.keywords.back() : ctx.command.keywords.front());
            },
            [](void *data, BashFormatPoint point) {
                static_cast<CompoundContext *>(data)->printer.CommentsBefore(Pos{point.line, point.col});
            },
            [](void *data) { static_cast<CompoundContext *>(data)->printer.Newline(); }
        };
        const Pos close = Start(c.keywords.back());
        bash_format_condition(&output_, c.cond.size(), {close.l, close.c}, &ops, &context);
    }

    void Command(const BashCommand &c) {
        switch (c.kind) {
            case BashCommandKind::Simple: Simple(c); return;
            case BashCommandKind::Subshell: {
                Kw(c.keywords[0]);
                const BashRange &close = c.keywords.back();
                if (!c.bodies.empty() && c.bodies[0]) Parenthesized(*c.bodies[0], End(c.keywords[0]), Start(close));
                Kw(close);
                break;
            }
            case BashCommandKind::Group: {
                Kw(c.keywords[0]);
                const BashRange &close = c.keywords.back();
                const BashList &body = *c.bodies[0];
                auto f = [&] {
                    Emit(" ");
                    InlineItems(body, true);
                    Emit(" ");
                    Kw(close);
                };
                if (Hugs(body, Start(c.keywords[0]), Start(close))) {
                    f();
                } else {
                    Block(body, close);
                    Closer(close);
                }
                break;
            }
            case BashCommandKind::If: If(c); break;
            case BashCommandKind::While:
            case BashCommandKind::Until:
            case BashCommandKind::For:
            case BashCommandKind::Select:
            case BashCommandKind::ForArith: Loop(c); break;
            case BashCommandKind::Case: Case(c); break;
            case BashCommandKind::Function: {
                if (c.sub.empty()) return;
                const std::string between = src_.Slice(End(c.name_range), Start(c.sub[0].range));
                bash_format_function_header(&output_, mepc::sv(c.name), mepc::sv(between), c.function_keyword);
                Tok(End(c.name_range));
                CommentsBefore(Start(c.sub[0].range));
                if (!AtLineStart()) Emit(" ");
                Command(c.sub[0]);
                break;
            }
            case BashCommandKind::Cond: Cond(c); break;
            case BashCommandKind::Arith:
                Emit("((" + (c.ariths.empty() ? std::string() : ArithFormat(c.ariths[0].text)) + "))");
                Tok(End(c.keywords.back()));
                break;
            case BashCommandKind::Coproc:
                Kw(c.keywords[0]);
                Emit(" ");
                if (!c.name.empty()) Emit(c.name + " ");
                if (!c.sub.empty()) Command(c.sub[0]);
                break;
        }
        CompoundContext context{*this, c};
        static const BashFormatRedirectOps ops{
            [](const void *data, size_t i) {
                return static_cast<const CompoundContext *>(data)->command.redirects[i].range.line;
            },
            [](void *data, size_t i) {
                auto &ctx = *static_cast<CompoundContext *>(data);
                ctx.printer.Redirect(ctx.command.redirects[i]);
            },
            [](void *data) { static_cast<CompoundContext *>(data)->printer.Newline(); }
        };
        bash_format_compound_redirects(&output_, c.redirects.size(), &last_tok_.l, &ops, &context);
    }


};

// --- The file's conventions -----------------------------------------------

BashFormatIndentNode IndentList(const BashList *list) {
    BashFormatIndentNode view{};
    if (list) {
        view.node = list;
        view.range = list->range;
        view.statements = list->items.size();
    }
    return view;
}

BashFormatIndentNode IndentChild(const void *parent, BashFormatIndentChild kind, size_t i) {
    BashFormatIndentNode view{};
    switch (kind) {
        case BASH_INDENT_STATEMENT: {
            const auto &statement = static_cast<const BashList *>(parent)->items[i];
            view.node = &statement;
            view.range = statement.range;
            view.pipelines = statement.pipelines.size();
            break;
        }
        case BASH_INDENT_PIPELINE: {
            const auto &pipeline = static_cast<const BashAndOr *>(parent)->pipelines[i];
            view.node = &pipeline;
            view.range = pipeline.range;
            view.commands = pipeline.commands.size();
            break;
        }
        case BASH_INDENT_COMMAND:
        case BASH_INDENT_SUBCOMMAND: {
            const auto &command = kind == BASH_INDENT_COMMAND
                ? static_cast<const BashPipeline *>(parent)->commands[i]
                : static_cast<const BashCommand *>(parent)->sub[i];
            view.node = &command;
            view.range = command.range;
            view.commands = command.sub.size();
            view.bodies = command.bodies.size();
            view.case_items = command.case_items.size();
            view.words = command.words.size();
            view.function = command.kind == BashCommandKind::Function;
            view.case_command = command.kind == BashCommandKind::Case;
            view.simple = command.kind == BashCommandKind::Simple;
            break;
        }
        case BASH_INDENT_BODY:
            return IndentList(static_cast<const BashCommand *>(parent)->bodies[i].get());
        case BASH_INDENT_CASE_BODY:
            return IndentList(static_cast<const BashCaseItem *>(parent)->body.get());
        case BASH_INDENT_CASE_ITEM: {
            const auto &item = static_cast<const BashCommand *>(parent)->case_items[i];
            view.node = &item;
            view.range = item.range;
            view.terminator_width = item.terminator.size();
            break;
        }
        case BASH_INDENT_WORD:
            view.range = static_cast<const BashCommand *>(parent)->words[i].range;
            break;
    }
    return view;
}

std::string DetectIndent(const Source &src, const BashParseResult &pr, const std::string &fallback) {
    static const BashFormatIndentOps ops{
        IndentChild,
        [](const void *source, size_t line) { return mepc::sv(static_cast<const Source *>(source)->lines[line]); }
    };
    Str indent = bash_format_detect_indent(IndentList(&pr.program), &ops, &src, src.lines.size(), mepc::sv(fallback));
    return mepc::take_std(indent);
}

class CaseCounter : public BashVisitor {
public:
    const Source &src;
    BashFormatCaseVotes votes{};
    explicit CaseCounter(const Source &s) : src(s) {}
    bool Command(const BashCommand &c, const BashCommand *) override {
        if (c.kind != BashCommandKind::Case || c.keywords.empty()) return true;
        const auto &opener = src.lines[static_cast<size_t>(c.keywords[0].line)];
        for (const BashCaseItem &ci : c.case_items) {
            const auto &line = src.lines[static_cast<size_t>(ci.range.line)];
            bash_format_vote_case(&votes, mepc::sv(opener), mepc::sv(line), ci.range.col);
        }
        return true;
    }
};

std::vector<std::string> SplitLines(const std::string &text) {
    StrList native_lines{};
    bash_format_lines(mepc::sv(text), &native_lines, nullptr);
    auto lines = mepc::to_std(native_lines);
    strlist_free(&native_lines);
    return lines;
}

struct ParsedFormatSource {
    Source source;
    BashParseResult parse;
    explicit ParsedFormatSource(StrView input) : source(mepc::view(input)), parse(BashParse(source.lines)) {}
};

Str RenderFormatSource(const void *document, const BashFormatOptions *options) {
    const auto &parsed = *static_cast<const ParsedFormatSource *>(document);
    const Source &source = parsed.source;
    const BashParseResult &parse = parsed.parse;
    const std::string unit = options->indent.len ? mepc::to_std(options->indent)
                                                : DetectIndent(source, parse, mepc::to_std(options->default_indent));
    bool case_indent = options->case_indent == 1;
    if (options->case_indent < 0) {
        CaseCounter counter(source);
        BashWalk(parse.program, counter);
        case_indent = counter.votes.indented > counter.votes.flat;
    }
    Printer printer(source, parse, unit, case_indent);
    return str_from(mepc::sv(printer.Run(parse.program)));
}

bool SameFormatScript(const void *left, const void *right, int *bad_line) {
    const auto &a = *static_cast<const ParsedFormatSource *>(left);
    const auto &b = *static_cast<const ParsedFormatSource *>(right);
    struct SignatureView {
        Signer signer;
        const BashList &program;
        const std::vector<BashComment> comments;
    } before{Signer(a.source), a.parse.program, Comments(a.parse)}, after{Signer(b.source), b.parse.program, Comments(b.parse)};
    const BashFormatSignatureOps ops{
        [](void *opaque, size_t index) {
            auto &view = *static_cast<SignatureView *>(opaque);
            return str_from(mepc::sv(view.signer.Statement(view.program.items[index])));
        },
        [](const void *opaque, size_t index, bool comment) {
            const auto &view = *static_cast<const SignatureView *>(opaque);
            return comment ? view.comments[index].range.line : view.program.items[index].range.line;
        },
        [](const void *opaque, size_t index) {
            const auto &view = *static_cast<const SignatureView *>(opaque);
            return mepc::sv(view.comments[index].text);
        },
    };
    return bash_format_same_script({&before, before.program.items.size(), before.comments.size()},
                                   {&after, after.program.items.size(), after.comments.size()}, &ops, bad_line);
}

const BashFormatAstOps *AstOps() {
    static const BashFormatAstOps ops{
        [](StrView input) -> BashFormatParseInfo {
            auto *parsed = new ParsedFormatSource(input);
            return {parsed, parsed->parse.has_syntax_error, parsed->parse.errors.size()};
        },
        [](void *document) { delete static_cast<ParsedFormatSource *>(document); },
        [](const void *document, size_t index) -> BashFormatDiagnosticView {
            const auto &error = static_cast<const ParsedFormatSource *>(document)->parse.errors[index];
            return {mepc::sv(error.code), mepc::sv(error.message), error.range.line, error.warning};
        },
        RenderFormatSource,
        SameFormatScript,
    };
    return &ops;
}

}  // namespace

Result Format(std::string_view input, const Options &opt) {
    const BashFormatOptions options{mepc::sv(opt.indent), mepc::sv(opt.default_indent), opt.case_indent, opt.unchecked};
    BashFormatResult result = bash_format_script(mepc::sv(input), &options);
    return {result.ok, mepc::take_std(result.text), mepc::take_std(result.error), result.error_line};
}

}  // namespace bashfmt

const BashFormatAstOps *bash_format_ast_ops(void) { return bashfmt::AstOps(); }
