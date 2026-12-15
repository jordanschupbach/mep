// mep-bash-lsp's document index: see bash_lsp_index.h.
#include "bash_lsp_index.h"
#include "bash_lsp_index_scan.h"
#include "base/cxx_shim.h"

#include <algorithm>

#include "bash_lsp.h"

namespace bash_lsp {

namespace {

const std::string *PlainText(const BashWord &word) {
    if (word.parts.size() != 1 || word.parts[0].kind != BashPartKind::Literal) return nullptr;
    const std::string &text = word.parts[0].text;
    return bash_index_is_plain_literal(mepc::sv(text)) ? &text : nullptr;
}

BashIndexCommandView CommandView(const BashCommand *command) {
    BashIndexCommandView view{
        BASH_INDEX_COMPOUND_OTHER, mepc::sv(command->name), command->name_range,
        command->redirects.size(), command->cond.size(), command->bodies.size(),
        command->case_items.size(), command->sub.size(),
    };
    switch (command->kind) {
        case BashCommandKind::Simple: view.kind = BASH_INDEX_COMPOUND_SIMPLE; break;
        case BashCommandKind::Function: view.kind = BASH_INDEX_COMPOUND_FUNCTION; break;
        case BashCommandKind::For:
        case BashCommandKind::Select:
            view.kind = BASH_INDEX_COMPOUND_LOOP_VARIABLE;
            view.name = mepc::sv(command->var);
            view.name_range = command->var_range;
            break;
        case BashCommandKind::If:
        case BashCommandKind::While:
        case BashCommandKind::Until:
        case BashCommandKind::ForArith:
        case BashCommandKind::Case: view.kind = BASH_INDEX_COMPOUND_BRANCH; break;
        case BashCommandKind::Coproc: view.kind = BASH_INDEX_COMPOUND_COPROC; break;
        case BashCommandKind::Cond: view.kind = BASH_INDEX_COMPOUND_TEST; break;
        default: break;
    }
    return view;
}

class Collector : public BashVisitor {
public:
    explicit Collector(Index *ix) : ix_(ix) {}


    bool Command(const BashCommand &c, const BashCommand *fn) override {
        const BashIndexCompoundOps ops{
            CommandView,
            [](const BashCommand *command, size_t index) -> BashIndexRedirectView {
                const BashRedirect &redirect = command->redirects[index];
                return {mepc::sv(redirect.fd), redirect.fd_range};
            },
            [](const BashCommand *command, size_t index) -> BashIndexConditionView {
                const BashCondTerm &term = command->cond[index];
                return {mepc::sv(term.word.text), term.word.range,
                        term.kind == BashCondTerm::UnaryOp, PlainText(term.word) != nullptr};
            },
            [](const BashCommand *command, size_t index, StrView *text, void *context) {
                auto &collector = *static_cast<Collector *>(context);
                if (!BashWordLiteral(command->cond[index].word, &collector.literal_)) return false;
                *text = mepc::sv(collector.literal_);
                return true;
            },
            [](const BashCommand *command, const BashCommand *function, void *context) {
                static_cast<Collector *>(context)->Simple(*command, function);
            },
        };
        bash_index_collect_command(&ix_->records, &c, fn, &ops, this);
        return true;
    }

    void Part(const BashWordPart &p, const BashCommand *fn) override {
        if (p.kind == BashPartKind::SingleQuoted || p.kind == BashPartKind::Literal) {
            bash_index_record_string_refs(&ix_->records, mepc::sv(p.text));
        }
        if (p.kind != BashPartKind::Param) return;
        if (p.has_subscript) bash_index_record_subscript(&ix_->records, mepc::sv(p.name), p.subscript_arith.range);
        bash_index_record_parameter(&ix_->records, fn, mepc::sv(p.name), p.name_range, mepc::sv(p.op),
                                    p.quoted, p.indirect, p.has_subscript);
    }

    void ArithRef(const BashArithRef &r, const BashCommand *fn) override {
        bash_index_record_arithmetic(&ix_->records, fn, mepc::sv(r.name), r.range, r.assigned, true, true);
    }

private:
    Index *ix_;

    std::string literal_;

    void Simple(const BashCommand &c, const BashCommand *fn) {
        struct Input {
            const BashCommand &command;
            std::string literal;
        } context{c, {}};
        const BashIndexCommandInput input{
            c.words.size(), c.assignments.size(),
            [](void *opaque, size_t index) -> BashIndexWordView {
                const auto &word = static_cast<Input *>(opaque)->command.words[index];
                const std::string *plain = PlainText(word);
                return {mepc::sv(word.text), plain ? mepc::sv(*plain) : SV_LIT(""), word.range, plain != nullptr};
            },
            [](void *opaque, size_t index) -> BashIndexAssignmentView {
                const auto &assignment = static_cast<Input *>(opaque)->command.assignments[index];
                const std::string *target = PlainText(assignment.value);
                return {
                    mepc::sv(assignment.name), target ? mepc::sv(*target) : SV_LIT(""),
                    assignment.name_range, assignment.value.range, assignment.subscript_arith.range,
                    assignment.declaration, assignment.is_array, assignment.has_subscript, assignment.append,
                };
            },
            [](void *opaque, size_t index, StrView *text) {
                auto &state = *static_cast<Input *>(opaque);
                if (!BashWordLiteral(state.command.words[index], &state.literal)) return false;
                *text = mepc::sv(state.literal);
                return true;
            },
            &context,
        };
        ix_->CollectSimple(fn, input);
    }
};

BashIndexWalkEntry NextCommand(const BashList *list, BashIndexWalkCursor *cursor) {
    while (cursor->item < list->items.size()) {
        const BashAndOr &item = list->items[cursor->item];
        while (cursor->pipeline < item.pipelines.size()) {
            const BashPipeline &pipeline = item.pipelines[cursor->pipeline];
            if (cursor->command < pipeline.commands.size()) {
                return {&pipeline.commands[cursor->command++], item.pipelines.size(), pipeline.commands.size()};
            }
            ++cursor->pipeline;
            cursor->command = 0;
        }
        ++cursor->item;
        cursor->pipeline = 0;
    }
    return {};
}

}  // namespace

bool PlainWord(const BashWord &w, std::string *out) {
    const std::string *text = PlainText(w);
    if (!text) return false;
    *out = *text;
    return true;
}

int FirstNonBlank(const std::string &line) { return bash_index_first_nonblank(mepc::sv(line)); }

bool IsKnownShellVariable(const std::string &name) { return bash_index_known_variable(mepc::sv(name)); }

const Occurrence *Index::VarAt(int line, int col) const {
    return bash_index_occurrence_at(&records.vars, line, col);
}

const Occurrence *Index::FuncAt(int line, int col) const {
    return bash_index_occurrence_at(&records.calls, line, col);
}

bool Index::DefinesFunction(const std::string &name) const {
    return bash_index_defines_function(&records, mepc::sv(name));
}

std::unique_ptr<Index> BuildIndex(const std::vector<std::string> &lines) {
    auto ix = std::make_unique<Index>();
    ix->lines = lines.empty() ? std::vector<std::string>{std::string()} : lines;
    ix->parse = BashParse(ix->lines);

    const BashIndexShebang shebang = bash_index_shebang(mepc::sv(ix->lines[0]));
    ix->records.facts.has_shebang = shebang.present;
    ix->records.facts.posix_sh = shebang.posix;
    ix->records.facts.set_e = shebang.errexit;

    Collector collector(ix.get());
    BashWalk(ix->parse.program, collector);

    ix->FinishRecords();

    const BashIndexWalkOps walk{
        CommandView, NextCommand,
        [](const BashCommand *command, size_t index, bool case_item) -> const BashList * {
            return case_item ? command->case_items[index].body.get() : command->bodies[index].get();
        },
        [](const BashCommand *command, size_t index) -> const BashCommand * {
            return &command->sub[index];
        },
    };
    bash_index_mark_conditional(&ix->records, &ix->parse.program, &walk);
    return ix;
}

}  // namespace bash_lsp
