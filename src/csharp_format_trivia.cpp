// mep's C# formatter: trivia. A port of Roslyn's TriviaDataFactory (whitespace,
// complex trivia, the analyzers), AbstractTriviaFormatter and
// CSharpTriviaFormatter (comments, doc comments, directives). See
// csharp_format_internal.h (Roslyn is MIT-licensed, Copyright (c) .NET
// Foundation and Contributors).

#include <algorithm>

#include "csharp_format_internal.h"
#include "csharp_format_trivia_analysis.h"

namespace csfmt {

namespace {

int TriviaSpanStart(Trivia t) {
    return t->position + (t->structure ? t->green->GetLeadingTriviaWidth() : 0);
}

// --- LineColumn / LineColumnDelta / LineColumnRule -------------------------------------------------

struct LineColumnDelta {
    int lines = 0;
    int spaces = 0;
    bool whitespace_only = true;
    bool force_update = false;
    LineColumnDelta With(LineColumnDelta d) const {
        const auto result = cs_format_combine_line_delta({lines, spaces, whitespace_only, force_update},
                                                         {d.lines, d.spaces, d.whitespace_only, d.force_update});
        return {result.lines, result.spaces, result.whitespace_only, result.force_update};
    }
};

struct LineColumn {
    int line = 0;
    int column = 0;
    bool whitespace_only = true;
    LineColumn With(LineColumnDelta d) const {
        const auto result = cs_format_apply_line_delta({line, column, whitespace_only},
                                                       {d.lines, d.spaces, d.whitespace_only, d.force_update});
        return {result.line, result.column, result.whitespace_only};
    }
};

// --- Analyzer --------------------------------------------------------------------------------------

using AnalysisResult = CsFormatTriviaAnalysis;

void AnalyzeList(const Tree &tree, const CsPositionedTriviaRange& list, AnalysisResult &result) {
    for (const auto& trivia : list) {
        const auto kind = trivia.Kind();
        const U16View text = kind == SyntaxKind::WhitespaceTrivia ? TriviaText(tree, &trivia) : U16View();
        cs_format_analyze_trivia(&result, static_cast<CsSyntaxKind>(kind), text.data(), text.size());
    }
}

bool ContainsSkippedTokensOrText(const std::vector<Trivia> &list) {
    for (Trivia t : list) {
        if (t->Kind() == SyntaxKind::SkippedTokensTrivia || t->Kind() == SyntaxKind::PreprocessingMessageTrivia) return true;
    }
    return false;
}

// --- Whitespace data -------------------------------------------------------------------------------

struct Whitespace : TriviaData {
    Whitespace(int lines, int indentation, Type t = Type::Whitespace) : TriviaData(t) {
        line_breaks = lines;
        spaces = indentation;
    }
    TriviaData *WithSpace(int space, FormattingContext &context) override {
        return Change(0, space, line_breaks, context);
    }
    TriviaData *WithLine(int line, int indentation, FormattingContext &context) override {
        return Change(line, indentation, line, context);
    }
    TriviaData *WithIndentation(int indentation, FormattingContext &context) override {
        return Change(line_breaks, indentation, line_breaks, context);
    }
    TriviaData *Change(int lines, int columns, int original_lines, FormattingContext &context);
    Whitespace *original = nullptr;
    void Format(FormattingContext &, int) override {}
};

struct ModifiedWhitespace : Whitespace {
    ModifiedWhitespace(Whitespace *orig, int lines, int indentation)
        : Whitespace(lines, indentation, Type::ModifiedWhitespace) { original = orig; }
    void Format(FormattingContext &context, int pair_index) override;
};

struct FormattedWhitespace : TriviaData {
    FormattedWhitespace(const LineOptions &o, int lines, int indentation) : TriviaData(Type::FormattedWhitespace) {
        line_breaks = std::max(0, lines);
        spaces = std::max(0, indentation);
        if (line_breaks > 0) {
            for (int i = 0; i < line_breaks; i++) text += o.new_line;
            text += CreateIndentationString(spaces, o.use_tabs, o.tab_size);
        } else {
            text = U16(static_cast<size_t>(spaces), u' ');
        }
    }
    U16 text;
    bool ContainsChanges() const override { return true; }
    U16 NewText() const override { return text; }
    TriviaData *WithSpace(int, FormattingContext &) override { return this; }
    TriviaData *WithLine(int, int, FormattingContext &) override { return this; }
    TriviaData *WithIndentation(int, FormattingContext &) override { return this; }
    void Format(FormattingContext &, int) override {}
};

TriviaData *Whitespace::Change(int lines, int columns, int original_lines, FormattingContext &context) {
    switch (cs_format_whitespace_change(this, original, lines, columns, original_lines)) {
    case CS_FORMAT_TRIVIA_REUSE_ORIGINAL: return original;
    case CS_FORMAT_TRIVIA_REPLACE: return context.engine.New<ModifiedWhitespace>(this, lines, columns);
    default: return this;
    }
}

void ModifiedWhitespace::Format(FormattingContext &context, int pair_index) {
    context.Apply(pair_index, context.engine.New<FormattedWhitespace>(context.Options(), line_breaks, spaces));
}

// --- The trivia formatter (AbstractTriviaFormatter + CSharpTriviaFormatter) --------------------------

class TriviaFormatter {
public:
    TriviaFormatter(FormattingContext &context, Token token1, Token token2, U16View original_string, int line_breaks,
                    int spaces)
        : context_(context), tree_(context.engine.tree), rules_(context.engine.rules), opt_(context.Options()),
          original_(original_string), line_breaks_(line_breaks), spaces_(spaces), token1_(token1), token2_(token2) {
        initial_ = GetInitialLineColumn();
        indentation_ = line_breaks_ > 0 ? GetIndentation() : -1;
        first_line_blank_ = FirstLineBlank();
    }

    /** @brief FormatToSyntaxTrivia: the formatted trivia list (the original one when formatting failed). */
    std::vector<OutTrivia> FormatToSyntaxTrivia() {
        std::vector<OutTrivia> list;
        LineColumn lc = FormatTrivia(list);
        AddExtraLines(lc.line, list);
        if (succeeded_) return list;
        list.clear();
        for (Trivia t : TriviaListBetween(token1_, token2_)) list.push_back({t->Kind(), U16(TriviaText(tree_, t))});
        return list;
    }

    bool Succeeded() const { return succeeded_; }

private:
    int StartPosition() const { return token1_ ? SpanOf(token1_).end : context_.engine.start_position; }
    int EndPosition() const { return token2_ ? SpanStart(token2_) : context_.engine.end_position; }

    LineColumnDelta GetLineColumnDelta(int initial_column, U16View text) const {
        const auto delta = cs_format_trivia_delta(text.data(), text.size(), initial_column, opt_.tab_size);
        return {delta.lines, delta.spaces, delta.whitespace_only, delta.force_update};
    }

    LineColumn GetInitialLineColumn() const {
        U16View text = TokenText(token1_);
        int initial = token1_ ? context_.Stream().GetCurrentColumn(token1_) : 0;
        LineColumnDelta d = GetLineColumnDelta(initial, text);
        return {0, initial + d.spaces, d.whitespace_only};
    }

    int GetIndentation() const {
        return cs_format_trivia_indentation(original_.data(), original_.size(), initial_.column, opt_.tab_size, spaces_);
    }

    bool FirstLineBlank() const {
        return cs_format_trivia_first_line_blank(original_.data(), original_.size());
    }

    int GetExistingIndentation(Trivia trivia) const {
        int offset = trivia->position - StartPosition();
        U16View text = original_.substr(0, static_cast<size_t>(std::max(0, offset)));
        return initial_.With(GetLineColumnDelta(initial_.column, text)).column;
    }

    LineColumn FormatTrivia(std::vector<OutTrivia> &changes) {
        const auto list = TriviaListBetween(token1_, token2_);
        struct Rewrite {
            TriviaFormatter& formatter;
            const std::vector<Trivia>& list;
            std::vector<OutTrivia>& changes;
        } job{*this, list, changes};
        static const CsFormatTriviaRewriteOps ops{
            [](const void* data, size_t index) {
                const auto& rewrite = *static_cast<const Rewrite*>(data);
                Trivia trivia = rewrite.list[index];
                const auto kind = trivia->Kind();
                const U16View text = kind == SyntaxKind::WhitespaceTrivia ? TriviaText(rewrite.formatter.tree_, trivia) : U16View();
                return CsFormatTriviaView{static_cast<CsSyntaxKind>(kind), text.data(), text.size(), trivia};
            },
            [](const void* trivia) { return ContainsImplicitLineBreak(static_cast<Trivia>(trivia)); },
            [](void* data, CsFormatLineColumn before, const void* left,
               CsFormatLineDelta existing, const void* right, bool implicit_break) {
                auto& rewrite = *static_cast<Rewrite*>(data);
                const auto column = rewrite.formatter.FormatFirstTriviaAndWhitespaceAfter(
                    {before.line, before.column, before.whitespace_only}, static_cast<Trivia>(left),
                    {existing.lines, existing.spaces, existing.whitespace_only, existing.force_update},
                    static_cast<Trivia>(right), rewrite.changes, implicit_break);
                return CsFormatLineColumn{column.line, column.column, column.whitespace_only};
            },
        };
        const auto column = cs_format_rewrite_trivia(&job, &ops, list.size(),
            {initial_.line, initial_.column, initial_.whitespace_only}, opt_.tab_size);
        return {column.line, column.column, column.whitespace_only};
    }

    static bool ContainsImplicitLineBreak(Trivia trivia) {
        if (!trivia->structure) return false;
        Token last = LastToken(trivia->structure, true);
        if (!last) return false;
        for (const csharp::SyntaxTrivia &t : last->trailing) {
            if (t.Kind() == SyntaxKind::EndOfLineTrivia) return true;
        }
        return false;
    }

    LineColumn FormatFirstTriviaAndWhitespaceAfter(LineColumn before, Trivia trivia1, LineColumnDelta existing,
                                                   Trivia trivia2, std::vector<OutTrivia> &changes,
                                                   bool implicit_line_break) {
        LineColumn after1 = trivia1 ? before.With(Format(before, trivia1, changes)) : before;
        CsFormatTriviaRule rule = GetOverallLineColumnRuleBetween(trivia1, existing, implicit_line_break, trivia2);
        LineColumnDelta delta = Apply(before, trivia1, after1, existing, trivia2, rule);
        AddWhitespaceTrivia(after1, delta, changes);
        return after1.With(delta);
    }

    CsFormatTriviaRule GetOverallLineColumnRuleBetween(Trivia trivia1, LineColumnDelta existing, bool implicit_line_break,
                                                   Trivia trivia2) {
        CsFormatTriviaRule rule = GetLineColumnRuleBetween(trivia1, existing, implicit_line_break, trivia2);
        Token t1 = nullptr;
        Token t2 = nullptr;
        if (!trivia1) {
            t1 = token1_;
        } else if (trivia1->structure) {
            Token last = LastToken(trivia1->structure, true);
            if (last && ContainsOnlyWhitespace(SpanOf(last).end, FullSpanOf(last).end)) t1 = last;
        }
        if (!trivia2) {
            t2 = token2_;
        } else if (trivia2->structure) {
            Token first = FirstToken(trivia2->structure, true);
            if (first && ContainsOnlyWhitespace(FullSpanOf(first).start, SpanStart(first))) t2 = first;
        }
        if (!t1 || !t2) return rule;

        NewLinesOp line_op = rules_.GetAdjustNewLinesOperation(t1, t2);
        const bool same_line = line_op.valid && line_op.option == NewLinesOption::ForceLinesIfOnSingleLine &&
                               context_.Stream().TwoTokensOnSameLine(t1, t2);
        if (cs_format_trivia_overlay_lines(&rule, &line_op, existing.lines, same_line)) {
            const SpacesOp space_op = rules_.GetAdjustSpacesOperation(t1, t2);
            cs_format_trivia_overlay_spaces(&rule, &space_op);
        }
        return rule;
    }

    bool ContainsOnlyWhitespace(int start, int end) const {
        int t1_end = token1_ ? SpanOf(token1_).end : 0;
        int length = end - start;
        for (int i = start - t1_end; i < length; i++) {
            if (i < 0 || i >= static_cast<int>(original_.size())) break;
            if (!IsDotNetWhiteSpace(original_[static_cast<size_t>(i)])) return false;
        }
        return true;
    }

    bool IsStartOrEndOfFile(Trivia trivia1, Trivia trivia2) const {
        bool start_or_end = (!token1_ || !token2_) && (!trivia1 || !trivia2);
        bool at_eof = Kind(token2_) == SyntaxKind::EndOfFileToken && !trivia2;
        return start_or_end || at_eof;
    }

    CsFormatTriviaRule GetLineColumnRuleBetween(Trivia trivia1, LineColumnDelta existing, bool implicit_line_break,
                                            Trivia trivia2) {
        struct Inputs {
            TriviaFormatter& formatter;
            Trivia right;
        } inputs{*this, trivia2};
        static const CsFormatTriviaRuleOps ops{
            [](const void* data) {
                const auto& formatter = static_cast<const Inputs*>(data)->formatter;
                return formatter.rules_.GetAdjustNewLinesOperation(formatter.token1_, formatter.token2_).valid;
            },
            [](const void* data, int position, CsFormatDirectiveTrivia* result) {
                const auto& formatter = static_cast<const Inputs*>(data)->formatter;
                Trivia trivia = formatter.tree_.FindTrivia(position);
                if (!trivia) return false;
                bool branching = trivia->structure && Is(trivia->structure, kBranchingDirective);
                *result = {static_cast<CsSyntaxKind>(trivia->Kind()), trivia->position, branching,
                           branching && csharp::BranchTaken(trivia->structure->green)};
                return true;
            },
            [](const void* data, int* indentation) {
                const auto& input = *static_cast<const Inputs*>(data);
                if (!input.right->structure) return false;
                const Node* region = input.formatter.tree_.MatchingRegion(input.right->structure);
                if (!region) return false;
                *indentation = input.formatter.context_.GetBaseIndentation(region->Span().start);
                return true;
            },
        };
        const auto left = trivia1 ? trivia1->Kind() : SyntaxKind::None;
        const auto right = trivia2 ? trivia2->Kind() : SyntaxKind::None;
        return cs_format_trivia_base_rule(static_cast<CsSyntaxKind>(left), static_cast<CsSyntaxKind>(right),
            IsStartOrEndOfFile(trivia1, trivia2), token1_ != nullptr, trivia2 ? trivia2->position : 0,
            {existing.lines, existing.spaces, existing.whitespace_only, existing.force_update},
            implicit_line_break, spaces_, &succeeded_, &ops, &inputs);
    }

    LineColumnDelta Apply(LineColumn before, Trivia trivia1, LineColumn after1, LineColumnDelta existing, Trivia trivia2,
                          const CsFormatTriviaRule &rule) {
        const auto delta = cs_format_apply_trivia_rule(
            {before.line, before.column, before.whitespace_only},
            {after1.line, after1.column, after1.whitespace_only},
            {existing.lines, existing.spaces, existing.whitespace_only, existing.force_update},
            rule,
            (IsMissing(token1_) && !trivia1) || (!trivia2 && IsMissing(token2_)),
            trivia2 ? std::max(0, indentation_) : spaces_, trivia2 ? TriviaSpanStart(trivia2) : EndPosition(),
            [](const void* data, int position) { return static_cast<const FormattingContext*>(data)->GetBaseIndentation(position); },
            &context_);
        return {delta.lines, delta.spaces, delta.whitespace_only, delta.force_update};
    }

    void AddWhitespaceTrivia(LineColumn lc, LineColumnDelta delta, std::vector<OutTrivia> &changes) const {
        struct Output {
            const LineOptions& options;
            std::vector<OutTrivia>& changes;
        } output{opt_, changes};
        cs_format_emit_trivia_whitespace(lc.column, delta.lines, delta.spaces, opt_.use_tabs, opt_.tab_size,
            &output,
            [](void* data) {
                auto& out = *static_cast<Output*>(data);
                out.changes.push_back({SyntaxKind::EndOfLineTrivia, out.options.new_line});
            },
            [](void* data, int tabs, int spaces) {
                auto& out = *static_cast<Output*>(data);
                out.changes.push_back({SyntaxKind::WhitespaceTrivia,
                    U16(static_cast<size_t>(tabs), u'\t') + U16(static_cast<size_t>(std::max(0, spaces)), u' ')});
            });
    }

    void AddExtraLines(int lines_between_tokens, std::vector<OutTrivia> &changes) const {
        if (lines_between_tokens >= line_breaks_) return;
        const size_t at = cs_format_extra_line_position(first_line_blank_, changes.size(), &changes,
            [](const void* data, size_t index) {
                const auto& trivia = (*static_cast<const std::vector<OutTrivia>*>(data))[index];
                return CsFormatTriviaView{static_cast<CsSyntaxKind>(trivia.kind), trivia.text.data(), trivia.text.size(), nullptr};
            });
        changes.insert(changes.begin() + static_cast<std::ptrdiff_t>(at),
                       static_cast<size_t>(line_breaks_ - lines_between_tokens),
                       OutTrivia{SyntaxKind::EndOfLineTrivia, opt_.new_line});
    }

    LineColumnDelta Format(LineColumn lc, Trivia trivia, std::vector<OutTrivia> &changes) {
        if (trivia->structure) return FormatStructured(lc, trivia, changes);
        U16View text = TriviaText(tree_, trivia);
        if (trivia->Kind() == SyntaxKind::MultiLineCommentTrivia) {
            int indentation = lc.column;
            int delta = indentation - GetExistingIndentation(trivia);
            if (delta != 0) {
                U16 comment = ReindentStartOfComment(text, delta);
                LineColumnDelta d = GetLineColumnDelta(lc.column, comment);
                changes.push_back({trivia->Kind(), std::move(comment)});
                return d;
            }
        }
        changes.push_back({trivia->Kind(), U16(text)});
        return GetLineColumnDelta(lc.column, text);
    }

    LineColumnDelta FormatStructured(LineColumn lc, Trivia trivia, std::vector<OutTrivia> &changes) {
        U16View text = TriviaText(tree_, trivia);
        if (trivia->Kind() == SyntaxKind::SkippedTokensTrivia) {
            succeeded_ = false;
            changes.push_back({trivia->Kind(), U16(text)});
            return GetLineColumnDelta(lc.column, text);
        }
        if (!IsDocComment(trivia->Kind())) {
            bool changed = false;
            U16 formatted = FormatStructuredTrivia(tree_, rules_, opt_, trivia, initial_.column, &changed);
            LineColumnDelta d = GetLineColumnDelta(lc.column, formatted);
            changes.push_back({trivia->Kind(), std::move(formatted)});
            return d;
        }
        U16 doc = FormatDocumentComment(lc, trivia);
        LineColumnDelta d = GetLineColumnDelta(lc.column, doc);
        changes.push_back({trivia->Kind(), std::move(doc)});
        return d;
    }

    /** @brief FormattingExtensions.ReindentStartOfXmlDocumentationComment with forceIndentation false. */
    CsFormatCommentOptions CommentOptions() const {
        return {opt_.use_tabs, opt_.tab_size, opt_.new_line.data(), opt_.new_line.size()};
    }

    static void AppendComment(void* output, const char16_t* text, size_t length) {
        static_cast<U16*>(output)->append(text, length);
    }

    U16 ReindentStartOfComment(U16View text, int delta) const {
        U16 out;
        const auto options = CommentOptions();
        cs_format_reindent_comment(text.data(), text.size(), delta, &options, AppendComment, &out);
        return out;
    }

    /** @brief DocumentationCommentExteriorCommentRewriter over a doc comment. */
    U16 RewriteDocComment(Trivia trivia, bool force, int indentation, int delta) const {
        const Node *doc = trivia->structure;
        std::vector<TextSpan> exteriors;
        const auto visit = [&](const csharp::SyntaxTrivia& item) {
            if (item.Kind() == SyntaxKind::DocumentationCommentExteriorTrivia) exteriors.push_back(item.Span());
        };
        const Token last = LastToken(doc, true);
        for (Token tok = FirstToken(doc, true); tok;) {
            for (const auto& item : tok->leading) visit(item);
            for (const auto& item : tok->trailing) visit(item);
            if (tok == last) break;
            tok = tok->StepToken(1, true);
        }
        U16 out;
        const auto text = TriviaText(tree_, trivia);
        const auto options = CommentOptions();
        cs_format_rewrite_doc_exteriors(text.data(), text.size(), trivia->position, doc->Span(),
                                         exteriors.data(), exteriors.size(), force, indentation, delta,
                                         &options, AppendComment, &out);
        return out;
    }

    U16 FormatDocumentComment(LineColumn lc, Trivia trivia) const {
        int indentation = lc.column;
        U16View text = TriviaText(tree_, trivia);
        if (trivia->Kind() == SyntaxKind::SingleLineDocumentationCommentTrivia) {
            if (!cs_format_doc_has_multiple_lines(text.data(), text.size())) return U16(text);
            return RewriteDocComment(trivia, true, indentation, 0);
        }
        int delta = indentation - GetExistingIndentation(trivia);
        if (delta == 0) return U16(text);
        return RewriteDocComment(trivia, false, indentation, delta);
    }

    FormattingContext &context_;
    const Tree &tree_;
    const Rules &rules_;
    const LineOptions &opt_;
    U16View original_;
    int line_breaks_;
    int spaces_;
    Token token1_;
    Token token2_;
    LineColumn initial_;
    int indentation_ = -1;
    bool first_line_blank_ = false;
    bool succeeded_ = true;
};

// --- Complex trivia --------------------------------------------------------------------------------

struct ComplexTrivia;

struct FormattedComplexTrivia : TriviaData {
    FormattedComplexTrivia(FormattingContext &context, Token t1, Token t2, int lines, int spaces_in, U16View original)
        : TriviaData(Type::FormattedComplex) {
        line_breaks = std::max(0, lines);
        spaces = std::max(0, spaces_in);
        TriviaFormatter formatter(context, t1, t2, original, line_breaks, spaces);
        std::vector<OutTrivia> list = formatter.FormatToSyntaxTrivia();
        succeeded = formatter.Succeeded();
        for (const OutTrivia &t : list) text += t.text;
    }
    bool succeeded = true;
    U16 text;
    bool ContainsChanges() const override { return succeeded; }
    U16 NewText() const override { return text; }
    TriviaData *WithSpace(int, FormattingContext &) override { return this; }
    TriviaData *WithLine(int, int, FormattingContext &) override { return this; }
    TriviaData *WithIndentation(int, FormattingContext &) override { return this; }
    void Format(FormattingContext &, int) override {}
};

/** @brief ProcessTextBetweenTokens (ComplexTrivia.ExtractLineAndSpace). */
void ExtractLineAndSpace(const Engine &engine, U16View text, Token token1, int *lines, int *spaces) {
    const U16View previous = TokenText(token1);
    const int initial = token1 && !ContainsLineBreak(text) ? engine.GetOriginalColumn(token1) : 0;
    cs_format_measure_trivia(text.data(), text.size(), previous.data(), previous.size(), initial,
                             engine.options.tab_size, lines, spaces);
}

struct ModifiedComplexTrivia : TriviaData {
    ModifiedComplexTrivia(ComplexTrivia *orig, int lines, int sp) : TriviaData(Type::ModifiedComplex), original(orig) {
        line_breaks = lines;
        spaces = sp;
    }
    ComplexTrivia *original;
    TriviaData *WithSpace(int space, FormattingContext &context) override;
    TriviaData *WithLine(int line, int indentation, FormattingContext &context) override;
    TriviaData *WithIndentation(int indentation, FormattingContext &context) override;
    void Format(FormattingContext &context, int pair_index) override;
};

bool DocCommentNeedsIndent(FormattingContext& context, Trivia t, int indentation) {
    bool saw_first = false;
    const Token last = LastToken(t->structure, true);
    for (Token tok = FirstToken(t->structure, true); tok;) {
        for (const csharp::SyntaxTrivia &x : tok->leading) {
            if (x.Kind() == SyntaxKind::DocumentationCommentExteriorTrivia) {
                if (!saw_first) {
                    saw_first = true;
                    break;
                }
                U16View text = TriviaText(context.engine.tree, &x);
                if (!cs_format_doc_exterior_aligned(text.data(), text.size(), context.Options().tab_size, indentation)) {
                    return true;
                }
                break;
            }
        }
        if (tok == last) break;
        tok = tok->StepToken(1, true);
    }
    return false;
}

bool TriviaNeedsFormat(FormattingContext& context, const std::vector<Trivia>& list,
                       bool multiline, bool first_trivia_in_tree) {
    struct Shape {
        FormattingContext& context;
        const std::vector<Trivia>& list;
    } shape{context, list};
    static const CsFormatShapeOps ops{
        [](const void* data, size_t index) {
            const auto& input = *static_cast<const Shape*>(data);
            Trivia trivia = input.list[index];
            const auto kind = trivia->Kind();
            U16View text;
            if (kind == SyntaxKind::WhitespaceTrivia || kind == SyntaxKind::DisabledTextTrivia) {
                text = TriviaText(input.context.engine.tree, trivia);
            }
            return CsFormatTriviaView{static_cast<CsSyntaxKind>(kind), text.data(), text.size(), trivia};
        },
        [](const void* data, const void* trivia) {
            return static_cast<const Shape*>(data)->context.GetBaseIndentation(TriviaSpanStart(static_cast<Trivia>(trivia)));
        },
        [](const void* data, const void* trivia, int indentation) {
            return DocCommentNeedsIndent(static_cast<const Shape*>(data)->context, static_cast<Trivia>(trivia), indentation);
        },
    };
    return cs_format_trivia_needs_format(&shape, &ops, list.size(), multiline,
                                         first_trivia_in_tree, context.Options().tab_size);
}

struct ComplexTrivia : TriviaData {
    ComplexTrivia(const Engine &engine, Token t1, Token t2) : TriviaData(Type::Complex), token1(t1), token2(t2) {
        original = engine.GetTextBetween(t1, t2);
        ExtractLineAndSpace(engine, original, token1, &line_breaks, &spaces);
    }
    Token token1;
    Token token2;
    U16View original;

    TriviaData *WithSpace(int, FormattingContext &) override { return this; }

    TriviaData *WithLine(int line, int indentation, FormattingContext &context) override {
        switch (cs_format_complex_line_change(this, line)) {
        case CS_FORMAT_TRIVIA_REPLACE: return context.engine.New<ModifiedComplexTrivia>(this, line, indentation);
        case CS_FORMAT_TRIVIA_REINDENT: return WithIndentation(indentation, context);
        default: return this;
        }
    }

    TriviaData *WithIndentation(int indentation, FormattingContext &context) override {
        if (!cs_format_complex_reindent(this, indentation)) return this;
        std::vector<Trivia> list = TriviaListBetween(token1, token2);
        if (ContainsSkippedTokensOrText(list)) return this;
        FormattedComplexTrivia formatted(context, token1, token2, line_breaks, indentation, original);
        int lines = 0, sp = 0;
        ExtractLineAndSpace(context.engine, formatted.text, token1, &lines, &sp);
        if (!formatted.succeeded) {
            // FormatToSyntaxTrivia hands back the original trivia then.
            ExtractLineAndSpace(context.engine, original, token1, &lines, &sp);
        }
        return context.engine.New<ModifiedComplexTrivia>(this, lines, sp);
    }

    bool ShouldFormat(FormattingContext &context) const {
        int end = token2 ? SpanStart(token2) : SpanOf(token1).end;
        TextSpan span = FromBounds(token1 ? SpanOf(token1).end : 0, end);
        if (context.IsSpacingSuppressed(span)) return false;
        std::vector<Trivia> list = TriviaListBetween(token1, token2);
        if (ContainsSkippedTokensOrText(list)) return false;
        const bool multiline = SecondTokenIsFirstTokenOnLine();
        if (multiline && context.Options().use_tabs) return true;
        return TriviaNeedsFormat(context, list, multiline, token1 == nullptr);
    }

    void Format(FormattingContext &context, int pair_index) override {
        if (!ShouldFormat(context)) return;
        context.Apply(pair_index,
                      context.engine.New<FormattedComplexTrivia>(context, token1, token2, line_breaks, spaces, original));
    }
};

TriviaData *ModifiedComplexTrivia::WithSpace(int space, FormattingContext &context) {
    return original->WithSpace(space, context);
}
TriviaData *ModifiedComplexTrivia::WithLine(int line, int indentation, FormattingContext &context) {
    return original->WithLine(line, indentation, context);
}
TriviaData *ModifiedComplexTrivia::WithIndentation(int indentation, FormattingContext &context) {
    return original->WithIndentation(indentation, context);
}
void ModifiedComplexTrivia::Format(FormattingContext &context, int pair_index) {
    std::vector<Trivia> list = TriviaListBetween(original->token1, original->token2);
    if (ContainsSkippedTokensOrText(list)) return;
    context.Apply(pair_index, context.engine.New<FormattedComplexTrivia>(context, original->token1, original->token2,
                                                                          line_breaks, spaces, original->original));
}

}  // namespace

// --- TriviaFactory ---------------------------------------------------------------------------------

TriviaFactory::TriviaFactory(Engine &e) : engine(e) {
    for (int i = 0; i < 10; i++) spaces_.push_back(engine.New<Whitespace>(0, i));
    for (int line = 0; line < 5; line++) {
        for (int level = 0; level < 20; level++) {
            whitespaces_.push_back(engine.New<Whitespace>(line + 1, level * engine.options.indentation_size));
        }
    }
}

TriviaData *TriviaFactory::GetSpaceTriviaData(int space) {
    if (space < 10) return spaces_[static_cast<size_t>(space)];
    return engine.New<Whitespace>(0, space);
}

TriviaData *TriviaFactory::GetWhitespaceTriviaData(int line_breaks, int indentation, bool use_as_is) {
    int size = engine.options.indentation_size;
    bool can_use_cache = use_as_is && line_breaks > 0 && line_breaks <= 5 && indentation % size == 0;
    if (can_use_cache) {
        int level = indentation / size;
        if (level < 20) return whitespaces_[static_cast<size_t>((line_breaks - 1) * 20 + level)];
    }
    if (use_as_is) return engine.New<Whitespace>(line_breaks, indentation);
    return engine.New<ModifiedWhitespace>(nullptr, line_breaks, indentation);
}

namespace {

TriviaData *WhitespaceOnlyInfo(TriviaFactory &f, Token t1, Token t2, const AnalysisResult &r) {
    const auto plan = cs_format_whitespace_plan(&r, f.engine.options.tab_size, f.engine.options.use_tabs);
    switch (plan.kind) {
    case CS_FORMAT_TRIVIA_COMPLEX:
        return nullptr;
    case CS_FORMAT_TRIVIA_SPACES:
        return f.GetSpaceTriviaData(plan.columns);
    case CS_FORMAT_TRIVIA_EXPAND_TABS: {
        int initial = t1 ? f.engine.GetOriginalColumn(t1) + SpanOf(t1).Length() : 0;
        U16View snippet = f.engine.GetTextBetween(t1, t2);
        int spaces = ConvertTabToSpace(snippet, f.engine.options.tab_size, initial, static_cast<int>(snippet.size()));
        return f.engine.New<ModifiedWhitespace>(nullptr, r.line_breaks, spaces);
    }
    case CS_FORMAT_TRIVIA_INDENT:
        return f.GetWhitespaceTriviaData(r.line_breaks, plan.columns, plan.as_is);
    }
    return nullptr;
}

}  // namespace

TriviaData *TriviaFactory::CreateLeadingTrivia(Token token) {
    if (!HasLeadingTrivia(token)) return GetSpaceTriviaData(0);
    AnalysisResult r{};
    AnalyzeList(engine.tree, token->leading, r);
    if (TriviaData *info = WhitespaceOnlyInfo(*this, nullptr, token, r)) return info;
    return engine.New<ComplexTrivia>(engine, nullptr, token);
}

TriviaData *TriviaFactory::CreateTrailingTrivia(Token token) {
    if (!HasTrailingTrivia(token)) return GetSpaceTriviaData(0);
    AnalysisResult r{};
    AnalyzeList(engine.tree, token->trailing, r);
    if (TriviaData *info = WhitespaceOnlyInfo(*this, token, nullptr, r)) return info;
    return engine.New<ComplexTrivia>(engine, token, nullptr);
}

TriviaData *TriviaFactory::Create(Token token1, Token token2) {
    if (!HasTrailingTrivia(token1) && !HasLeadingTrivia(token2)) return GetSpaceTriviaData(0);
    AnalysisResult r{};
    if (IsMissing(token1) && FullWidth(token1) == 0) {
        for (Token current = token1; current;) {
            Token previous = engine.tree.PreviousToken(current, true);
            if (FullWidth(previous) == 0) {
                current = previous;
                continue;
            }
            if (!previous->trailing.empty() && previous->trailing.back().Kind() == SyntaxKind::EndOfLineTrivia) {
                r.line_breaks = 1;
            }
            break;
        }
    } else if (token1) {
        AnalyzeList(engine.tree, token1->trailing, r);
    }
    if (token2) AnalyzeList(engine.tree, token2->leading, r);
    if (TriviaData *info = WhitespaceOnlyInfo(*this, token1, token2, r)) return info;
    return engine.New<ComplexTrivia>(engine, token1, token2);
}

}  // namespace csfmt
