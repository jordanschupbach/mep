// mep's C# formatter: the engine. A port of Roslyn's AbstractFormatEngine (+
// OperationApplier), TokenStream, TreeData, FormattingContext (+ its interval
// trees: ContextMutableIntervalTree over MutableIntervalTree) and
// FormattingResult/TriviaRewriter. See csharp_format_internal.h (Roslyn is
// MIT-licensed, Copyright (c) .NET Foundation and Contributors).

#include <algorithm>
#include <climits>
#include <cstring>
#include <utility>

#include "csharp_format_internal.h"
#include "csharp_format_context.h"
#include "csharp_format_trivia_analysis.h"
#include "csharp_tree_positions.h"

namespace csfmt {

using csharp::Field;

// --- Syntax helpers ------------------------------------------------------------------------------

Token FirstToken(const Node *n, bool include_zero_width) {
    return n ? n->EdgeToken(false, include_zero_width) : nullptr;
}

Token LastToken(const Node *n, bool include_zero_width) {
    return n ? n->EdgeToken(true, include_zero_width) : nullptr;
}

const Node *F(const Node *n, Field f) {
    return n && !n->IsToken() ? n->Field(f) : nullptr;
}

std::vector<const Node *> Items(const Node *n, Field f, bool skip_separators) {
    if (!n || n->IsToken()) return {};
    auto items = n->FieldItems(f);
    // A separated list starts with a node; filter the separator tokens between its items.
    if (skip_separators && items.size() > 1 && !items.front()->IsToken())
        std::erase_if(items, [](const Node* item) { return item->IsToken(); });
    return items;
}

// --- Tree ----------------------------------------------------------------------------------------

namespace {

const CsFormatWalkOps walk_ops{
    [](Token node) { return node->IsToken(); },
    [](Token node) { return node->children.size(); },
    [](Token node, size_t index) -> Token { return node->children[index]; },
    [](CsFormatToken node) -> CsFormatToken { return node->parent; },
    [](CsFormatToken node) { return static_cast<size_t>(node->index); },
};

void CollectTokens(const Node *node, std::vector<Token>& tokens) {
    cs_format_walk(node, &walk_ops, true, &tokens,
        [](void* out, Token token) { static_cast<std::vector<Token>*>(out)->push_back(token); });
}

Token StepTreeToken(const CsFormatIndex* index, const std::vector<Token>& tokens,
                    Token token, int direction, bool include_zero_width) {
    return cs_format_index_step(index, tokens.data(), tokens.size(), token, direction, include_zero_width,
        [](Token candidate) { return !candidate->green->Text_().empty(); },
        [](Token current, int step, bool include_empty) { return current->StepToken(step, include_empty); });
}

}  // namespace

Tree::Tree(const csharp::SyntaxTree *tree) : tree_(tree) {
    CollectTokens(tree->Root(), tokens_);
    static const CsFormatDirectiveOps directives{
        [](Token token) { return token->leading.size(); },
        [](Token token, size_t i) {
            const auto& trivia = token->leading[i];
            return CsFormatDirectiveView{static_cast<CsSyntaxKind>(trivia.Kind()), trivia.structure};
        },
    };
    index_ = cs_format_index_create(tokens_.data(), tokens_.size(), &directives);
    if (!index_) throw std::bad_alloc();
}

Tree::~Tree() { cs_format_index_destroy(index_); }

int Tree::IndexOf(Token t) const { return cs_format_index_token(index_, t); }

Token Tree::NextToken(Token t, bool include_zero_width) const {
    return StepTreeToken(index_, tokens_, t, 1, include_zero_width);
}

Token Tree::PreviousToken(Token t, bool include_zero_width) const {
    return StepTreeToken(index_, tokens_, t, -1, include_zero_width);
}

const Node *Tree::MatchingRegion(const Node *endregion) const {
    return cs_format_index_region(index_, endregion);
}

Trivia Tree::FindTrivia(int pos) const {
    if (pos < 0) return nullptr;
    Token t = tree_->FindToken(pos);
    if (!t) return nullptr;
    const auto view = [](const void* data, size_t i) -> CsTreeTriviaView {
        const auto& trivia = static_cast<const csharp::SyntaxTrivia*>(data)[i];
        return {&trivia, trivia.position, trivia.green->full_width};
    };
    const auto* leading = cs_tree_find_trivia(t->leading.data(), t->leading.size(), pos, view);
    if (leading) return static_cast<Trivia>(leading);
    return static_cast<Trivia>(cs_tree_find_trivia(t->trailing.data(), t->trailing.size(), pos, view));
}

// --- Strings -------------------------------------------------------------------------------------

U16View TriviaText(const Tree &tree, Trivia t) {
    return U16View(tree.Text()).substr(static_cast<size_t>(t->position), static_cast<size_t>(t->green->full_width));
}

bool IsDocComment(SyntaxKind k) {
    return k == SyntaxKind::SingleLineDocumentationCommentTrivia || k == SyntaxKind::MultiLineDocumentationCommentTrivia;
}

bool IsRegularOrDocComment(SyntaxKind k) {
    return cs_format_comment_trivia(static_cast<CsSyntaxKind>(k));
}

int ConvertTabToSpace(U16View text, int tab_size, int initial_column, int end_position) {
    return cs_format_expand_tabs(text.data(), tab_size, initial_column, end_position);
}

int GetColumnFromLineOffset(U16View line, int end_position, int tab_size) {
    return ConvertTabToSpace(line, tab_size, 0, end_position);
}

U16View GetLastLineText(U16View text) {
    return text.substr(cs_format_last_line(text.data(), text.size()));
}

bool ContainsLineBreak(U16View text) {
    return cs_format_has_line_break(text.data(), text.size());
}

int GetNumberOfLineBreaks(U16View text) {
    return cs_format_count_line_breaks(text.data(), text.size());
}

int GetTextColumn(U16View text, int tab_size, int initial_column) {
    return cs_format_text_column(text.data(), text.size(), tab_size, initial_column);
}

int GetFirstNonWhitespaceIndexInString(U16View text) {
    return cs_format_first_nonindent(text.data(), text.size());
}

U16 CreateIndentationString(int desired, bool use_tab, int tab_size) {
    int tabs, spaces;
    cs_format_indentation(desired, use_tab, tab_size, &tabs, &spaces);
    return U16(static_cast<size_t>(tabs), u'\t') + U16(static_cast<size_t>(spaces), u' ');
}

bool IsCSharpWhitespace(char16_t c) { return csharp::SyntaxFacts::IsWhitespace(c); }
bool IsCSharpNewLine(char16_t c) { return csharp::SyntaxFacts::IsNewLine(c); }
bool IsDotNetWhiteSpace(char16_t c) { return cs_format_dotnet_whitespace(c); }

std::vector<Trivia> TriviaListBetween(Token token1, Token token2) {
    std::vector<Trivia> list;
    if (token1) {
        for (const csharp::SyntaxTrivia &t : token1->trailing) list.push_back(&t);
    }
    if (token2) {
        for (const csharp::SyntaxTrivia &t : token2->leading) list.push_back(&t);
    }
    return list;
}

// --- TokenStream ---------------------------------------------------------------------------------

TokenStream::TokenStream(Engine &engine, std::vector<Token> tokens) : engine_(engine), tokens_(std::move(tokens)) {
    index_ = cs_format_index_create(tokens_.data(), tokens_.size(), nullptr);
    if (!index_) throw std::bad_alloc();
    if (!cs_format_pair_cache_init(&cache_, tokens_.size())) {
        cs_format_index_destroy(index_);
        throw std::bad_alloc();
    }
}

TokenStream::~TokenStream() {
    cs_format_pair_cache_destroy(&cache_);
    cs_format_index_destroy(index_);
}

bool TokenStream::FormatBeginningOfTree() const { return engine_.IsFirstToken(tokens_.front()); }
bool TokenStream::FormatEndOfTree() const { return engine_.IsLastToken(tokens_.back()); }

TokenData TokenStream::GetTokenData(Token token) const {
    return {cs_format_index_token(index_, token), token};
}

TokenData TokenStream::GetPreviousTokenData(TokenData t) const {
    return cs_format_stream_step(tokens_.data(), TokenCount(), t, -1, &engine_.tree,
        [](const void* data, Token token, int) { return static_cast<const Tree*>(data)->PreviousToken(token, true); });
}

TokenData TokenStream::GetNextTokenData(TokenData t) const {
    return cs_format_stream_step(tokens_.data(), TokenCount(), t, 1, &engine_.tree,
        [](const void* data, Token token, int) { return static_cast<const Tree*>(data)->NextToken(token, true); });
}

Token TokenStream::FirstTokenOfBaseTokenLine(Token token) const {
    return cs_format_first_token_on_line(this, GetTokenData(token),
        [](const void* data, Token token) { return static_cast<const TokenStream*>(data)->IsFirstTokenOnLine(token); },
        [](const void* data, TokenData token) { return static_cast<const TokenStream*>(data)->GetPreviousTokenData(token); });
}

bool TokenStream::TwoTokensOnSameLineWorker(Token t1, Token t2, bool original) const {
    if (t1 == t2) return true;
    if (SpanOf(t1).end > SpanStart(t2)) return false;
    TokenData d1 = GetTokenData(t1);
    TokenData d2 = GetTokenData(t2);
    if (d1.index < 0 || d2.index < 0) {
        // Tokens outside the stream (inside structured trivia): their original text decides.
        U16View between = engine_.tree.TextOf(FromBounds(SpanOf(t1).end, SpanStart(t2)));
        return !ContainsLineBreak(between);
    }
    return cs_format_stream_same_line(this, tokens_.data(), d1, d2, original,
        [](const void* data, TokenData left, TokenData right, bool original) -> const CsFormatTriviaState* {
            return static_cast<const TokenStream*>(data)->Getter(left, right, original);
        });
}

void TokenStream::ApplyChange(int pair_index, TriviaData *data) {
    GetOriginalTriviaData(pair_index);
    cs_format_pair_set_change(&cache_, pair_index, data);
}

int TokenStream::GetColumn(TokenData t, bool original) const {
    static const CsFormatColumnOps ops{
        [](const void* data, TokenData token) {
            return static_cast<const TokenStream*>(data)->GetPreviousTokenData(token);
        },
        [](const void* data, TokenData left, TokenData right, bool original) -> const CsFormatTriviaState* {
            return static_cast<const TokenStream*>(data)->Getter(left, right, original);
        },
        [](const void* data, Token token, int* length, bool* multiline) {
            static_cast<const TokenStream*>(data)->GetTokenLength(token, length, multiline);
        },
    };
    return cs_format_token_column(this, &ops, t, original);
}

void TokenStream::GetTokenLength(Token token, int *length, bool *on_multiple_lines) const {
    const U16View text = TokenText(token);
    cs_format_token_length(text.data(), text.size(), engine_.options.tab_size, this, token,
        [](const void* data, Token token) {
            return static_cast<const TokenStream*>(data)->engine_.GetOriginalColumn(token);
        }, length, on_multiple_lines);
}

TriviaData *TokenStream::GetTriviaData(TokenData t1, TokenData t2) const {
    int route = cs_format_trivia_route(t1, t2, engine_.first_token, engine_.last_token,
                                       tokens_.empty() ? nullptr : tokens_.front(),
                                       tokens_.empty() ? nullptr : tokens_.back(), false);
    switch (route) {
    case CS_FORMAT_BEGINNING: return GetTriviaDataAtBeginningOfTree();
    case CS_FORMAT_END: return GetTriviaDataAtEndOfTree();
    case CS_FORMAT_LEADING_ORIGINAL: return engine_.factory->CreateLeadingTrivia(t2.token);
    case CS_FORMAT_TRAILING_ORIGINAL: return engine_.factory->CreateTrailingTrivia(t1.token);
    case CS_FORMAT_UNCACHED: return engine_.factory->Create(t1.token, t2.token);
    default: return GetTriviaData(route);
    }
}

TriviaData *TokenStream::GetOriginalTriviaData(TokenData t1, TokenData t2) const {
    int route = cs_format_trivia_route(t1, t2, engine_.first_token, engine_.last_token,
                                       nullptr, nullptr, true);
    switch (route) {
    case CS_FORMAT_LEADING_ORIGINAL: return engine_.factory->CreateLeadingTrivia(t2.token);
    case CS_FORMAT_TRAILING_ORIGINAL: return engine_.factory->CreateTrailingTrivia(t1.token);
    case CS_FORMAT_UNCACHED: return engine_.factory->Create(t1.token, t2.token);
    default: return GetOriginalTriviaData(route);
    }
}

TriviaData *TokenStream::GetTriviaDataAtBeginningOfTree() const {
    if (auto* change = cs_format_pair_change(&cache_, CS_FORMAT_BEGINNING)) return static_cast<TriviaData*>(change);
    return GetOriginalTriviaData(TokenData{-1, nullptr}, FirstTokenInStream());
}

TriviaData *TokenStream::GetTriviaDataAtEndOfTree() const {
    if (auto* change = cs_format_pair_change(&cache_, CS_FORMAT_END)) return static_cast<TriviaData*>(change);
    return GetOriginalTriviaData(LastTokenInStream(), TokenData{-1, nullptr});
}

TriviaData *TokenStream::GetTriviaData(int pair_index) const {
    auto* c = static_cast<TriviaData*>(cs_format_pair_change(&cache_, pair_index));
    return c ? c : GetOriginalTriviaData(pair_index);
}

TriviaData *TokenStream::GetOriginalTriviaData(int pair_index) const {
    return static_cast<TriviaData*>(cs_format_pair_original(&cache_, pair_index, this,
        [](const void* data, int index) -> void* {
            const auto& stream = *static_cast<const TokenStream*>(data);
            return stream.engine_.factory->Create(stream.GetToken(index), stream.GetToken(index + 1));
        }));
}

bool TokenStream::IsFirstTokenOnLine(Token token) const {
    TokenData t = GetTokenData(token);
    TokenData prev = GetPreviousTokenData(t);
    return IsFirstTokenOnLine(prev, t);
}

bool TokenStream::IsFirstTokenOnLine(TokenData t1, TokenData t2) const {
    if (!t1.token) return true;
    return GetTriviaData(t1, t2)->SecondTokenIsFirstTokenOnLine();
}

// --- FormattingContext ---------------------------------------------------------------------------

namespace {

const CsFormatIndentationOps indentation_ops{
    [](const void* data, Token token) { return static_cast<const FormattingContext*>(data)->Stream().FirstTokenOfBaseTokenLine(token); },
    [](Token token) { return FullSpanOf(token).start; },
    [](const void* data, Token base, Token effective) {
        const auto& context = *static_cast<const FormattingContext*>(data);
        const Node* condition = ConditionStatementForHeader(context.engine.tree, SpanStart(base));
        return condition && FirstToken(condition) == effective;
    },
    [](const void* data, Token token) { return static_cast<const FormattingContext*>(data)->Stream().GetCurrentColumn(token); },
};

}  // namespace

FormattingContext::FormattingContext(Engine &e) : engine(e), state_(cs_format_context_create()) {
    if (!state_) throw std::bad_alloc();
}

FormattingContext::~FormattingContext() { cs_format_context_destroy(state_); }

void FormattingContext::InitializeWholeDocument() {
    if (!cs_format_indentation_init(cs_format_context_indentation(state_), FullSpanOf(engine.root))) throw std::bad_alloc();
}

void FormattingContext::AddIndentBlockOperations(std::vector<IndentBlockOperation> &ops) {
    cs_format_sort_indents(ops.data(), ops.size());
    for (const IndentBlockOperation &o : ops) AddIndentBlockOperation(o);
}

void FormattingContext::AddIndentBlockOperation(const IndentBlockOperation &op_in) {
    if (!cs_format_indentation_add(cs_format_context_indentation(state_), &op_in, Options().indentation_size, this, &indentation_ops))
        throw std::bad_alloc();
}

void FormattingContext::AddSuppressOperations(const std::vector<SuppressOperation> &ops) {
    for (const SuppressOperation &op : ops) {
        const bool same_line = Stream().TwoTokensOriginallyOnSameLine(op.start_token, op.end_token);
        if (!cs_format_context_suppress(state_, &op, same_line)) throw std::bad_alloc();
    }
}

void FormattingContext::AddAnchorIndentationOperation(const AnchorIndentationOperation &op) {
    if (!cs_format_context_anchor(state_, &op, this,
        [](const void* data, Token token) { return static_cast<const FormattingContext*>(data)->Stream().FirstTokenOfBaseTokenLine(token); },
        [](const void* data, Token token) { return static_cast<const FormattingContext*>(data)->Stream().GetOriginalColumn(token); }))
        throw std::bad_alloc();
}

int FormattingContext::GetBaseIndentation(int position) const {
    return cs_format_indentation_at(cs_format_context_indentation(state_), position, Options().indentation_size,
                                    this, &indentation_ops);
}

void FormattingContext::ApplyAnchors(const CsFormatPairOps* pairs) {
    static const CsFormatAnchorOps ops{
        [](void* data, int index) { return static_cast<FormattingContext*>(data)->Stream().GetToken(index); },
        [](void* data, Token token) { return static_cast<FormattingContext*>(data)->Stream().GetTokenData(token); },
        [](void* data, TokenData token) { return static_cast<FormattingContext*>(data)->Stream().GetPreviousTokenData(token); },
        [](void* data, Token token) { return static_cast<FormattingContext*>(data)->Stream().FirstTokenOfBaseTokenLine(token); },
        [](void* data, Token left, Token right) {
            return static_cast<FormattingContext*>(data)->Stream().TwoTokensOriginallyOnSameLine(left, right);
        },
        [](void* data, int pair) -> const CsFormatTriviaState* {
            return static_cast<FormattingContext*>(data)->Stream().GetTriviaData(pair);
        },
        [](void* data, int pair) { return static_cast<FormattingContext*>(data)->IsSpacingSuppressed(pair); },
        [](void* data, Token token) { return static_cast<FormattingContext*>(data)->GetAnchorDeltaFromOriginalColumn(token); },
        [](void* data, Token token) { return static_cast<FormattingContext*>(data)->Stream().GetCurrentColumn(token); },
        [](void* data, int pair, int indentation) {
            auto& c = *static_cast<FormattingContext*>(data);
            auto* info = c.Stream().GetTriviaData(pair);
            c.Stream().ApplyChange(pair, info->WithIndentation(indentation, c));
        },
    };
    cs_format_context_apply_anchors(state_, pairs, Stream().TokenCount(), this, &ops);
}

int FormattingContext::GetAnchorDeltaFromOriginalColumn(Token token) const {
    return cs_format_context_anchor_delta(state_, SpanStart(token), this, indentation_ops.column);
}

bool FormattingContext::IsWrappingSuppressed(TextSpan span) const {
    return cs_format_context_suppressed(state_, span, true);
}

bool FormattingContext::IsSpacingSuppressed(TextSpan span) const {
    return cs_format_context_suppressed(state_, span, false);
}

bool FormattingContext::IsSpacingSuppressed(int pair_index) const {
    Token t1 = Stream().GetToken(pair_index);
    Token t2 = Stream().GetToken(pair_index + 1);
    return IsSpacingSuppressed(FromBounds(SpanStart(t1), SpanOf(t2).end));
}

bool FormattingContext::IsFormattingDisabled(TextSpan span) const {
    return cs_format_context_disabled(state_, span);
}

bool FormattingContext::IsFormattingDisabled(int pair_index) const {
    Token t1 = Stream().GetToken(pair_index);
    Token t2 = Stream().GetToken(pair_index + 1);
    return IsFormattingDisabled(FromBounds(SpanStart(t1), SpanOf(t2).end));
}

void FormattingContext::Apply(int pair_index, TriviaData *data) {
    if (pair_index == kApplyBeginningOfTree) {
        Stream().ApplyBeginningOfTreeChange(data);
    } else if (pair_index == kApplyEndOfTree) {
        Stream().ApplyEndOfTreeChange(data);
    } else {
        Stream().ApplyChange(pair_index, data);
    }
}

// --- Engine --------------------------------------------------------------------------------------

Engine::Engine(const Tree &t, const Rules &r, const LineOptions &o, const Node *rt, bool s, int ic)
    : tree(t), rules(r), options(o), root(rt), structured(s), initial_column(ic) {
    first_token = FirstToken(root, true);
    last_token = LastToken(root, true);
    start_position = FullSpanOf(root).start;
    end_position = FullSpanOf(root).end;
}

Engine::~Engine() = default;

U16View Engine::GetTextBetween(Token t1, Token t2) const {
    if (!t1) return tree.TextOf(FromBounds(FullSpanOf(t2).start, SpanStart(t2)));
    if (!t2) return tree.TextOf(FromBounds(SpanOf(t1).end, FullSpanOf(t1).end));
    return tree.TextOf(FromBounds(SpanOf(t1).end, SpanStart(t2)));
}

int Engine::GetOriginalColumn(Token t) const {
    return cs_format_original_column(tree.Text().data(), SpanStart(t), options.tab_size);
}

void Engine::Format() {
    struct Run {
        Engine& engine;
        std::vector<IndentBlockOperation> indents;
        std::vector<SuppressOperation> suppressions;
        std::vector<AnchorIndentationOperation> anchors;
        std::vector<CsFormatPairOps> pairs;
    } run{*this, {}, {}, {}, {}};
    static const CsFormatEngineOps ops{
        [](void* data) {
            auto& r = *static_cast<Run*>(data);
            auto& e = r.engine;
            std::vector<Token> tokens;
            if (e.structured) {
                CollectTokens(e.root, tokens);
            } else {
                cs_format_walk(e.root, &walk_ops, false, &r, [](void* context, Token node) {
                    auto& run_state = *static_cast<Run*>(context);
                    const auto& rules = run_state.engine.rules;
                    rules.AddIndentBlockOperations(run_state.indents, node);
                    rules.AddSuppressOperations(run_state.suppressions, node);
                    rules.AddAnchorIndentationOperations(run_state.anchors, node);
                });
                tokens = e.tree.Tokens();
            }
            e.factory_owner_ = std::make_unique<TriviaFactory>(e);
            e.factory = e.factory_owner_.get();
            e.stream_owner_ = std::make_unique<TokenStream>(e, std::move(tokens));
            e.stream = e.stream_owner_.get();
            return e.stream->TokenCount();
        },
        [](void* data, size_t count) {
            auto& pairs = static_cast<Run*>(data)->pairs;
            pairs.resize(count);
            return pairs.data();
        },
        [](void* data, int index) { return static_cast<Run*>(data)->engine.stream->GetToken(index); },
        IsMissing,
        SpanOf,
        [](void* data, Token left, Token right) {
            return static_cast<Run*>(data)->engine.rules.GetAdjustSpacesOperation(left, right);
        },
        [](void* data, Token left, Token right) {
            return static_cast<Run*>(data)->engine.rules.GetAdjustNewLinesOperation(left, right);
        },
        [](void* data) {
            auto& r = *static_cast<Run*>(data);
            auto& e = r.engine;
            e.context_owner_ = std::make_unique<FormattingContext>(e);
            e.context = e.context_owner_.get();
            if (!e.structured && e.stream->IsFormattingWholeDocument()) e.context->InitializeWholeDocument();
            for (const auto& anchor : r.anchors) e.context->AddAnchorIndentationOperation(anchor);
            e.context->AddIndentBlockOperations(r.indents);
            e.context->AddSuppressOperations(r.suppressions);
        },
        [](void* data) {
            auto& e = static_cast<Run*>(data)->engine;
            if (!e.stream->FormatBeginningOfTree()) return;
            auto* info = e.stream->GetTriviaDataAtBeginningOfTree()->WithIndentation(0, *e.context);
            info->Format(*e.context, CS_FORMAT_BEGINNING);
        },
        [](void* data, int pair) -> const CsFormatTriviaState* {
            return static_cast<Run*>(data)->engine.stream->GetTriviaData(pair);
        },
        [](void* data, TextSpan span, bool wrapping) {
            const auto& context = *static_cast<Run*>(data)->engine.context;
            return wrapping ? context.IsWrappingSuppressed(span) : context.IsSpacingSuppressed(span);
        },
        [](void* data, Token left, Token right) {
            return static_cast<Run*>(data)->engine.stream->TwoTokensOnSameLine(left, right);
        },
        [](void* data, Token token) { return static_cast<Run*>(data)->engine.context->GetBaseIndentation(token); },
        [](void* data, Token token) {
            const auto& stream = *static_cast<Run*>(data)->engine.stream;
            int length = 0;
            bool multiline = false;
            stream.GetTokenLength(token, &length, &multiline);
            return multiline ? length : stream.GetCurrentColumn(token) + length;
        },
        [](void* data, int pair, const CsFormatTriviaState* trivia, CsFormatTriviaDecision decision) {
            auto& e = static_cast<Run*>(data)->engine;
            auto* info = static_cast<TriviaData*>(const_cast<CsFormatTriviaState*>(trivia));
            switch (decision.action) {
            case CS_FORMAT_CHANGE_LINES: info = info->WithLine(decision.lines, decision.spaces, *e.context); break;
            case CS_FORMAT_CHANGE_INDENTATION: info = info->WithIndentation(decision.spaces, *e.context); break;
            case CS_FORMAT_CHANGE_SPACES: info = info->WithSpace(decision.spaces, *e.context); break;
            default: return;
            }
            e.stream->ApplyChange(pair, info);
        },
        [](void* data, const CsFormatPairOps* pairs) { static_cast<Run*>(data)->engine.context->ApplyAnchors(pairs); },
        [](void* data) {
            auto& e = static_cast<Run*>(data)->engine;
            static const CsFormatFinalPassOps finish{
                [](void* data, int pair) { return static_cast<Engine*>(data)->context->IsFormattingDisabled(pair); },
                [](void* data) {
                    auto& e = *static_cast<Engine*>(data);
                    const int end = SpanStart(e.stream->LastTokenInStream().token);
                    return e.context->IsFormattingDisabled(TextSpan{end, end});
                },
                [](void* data, int pair) {
                    auto& e = *static_cast<Engine*>(data);
                    auto* trivia = pair == CS_FORMAT_END
                        ? e.stream->GetTriviaDataAtEndOfTree()->WithIndentation(0, *e.context)
                        : e.stream->GetTriviaData(pair);
                    trivia->Format(*e.context, pair);
                },
            };
            cs_format_final_trivia(&e, &finish, e.stream->TokenCount(), e.stream->FormatEndOfTree());
        },
    };
    cs_format_engine_run(&run, &ops);
}

namespace {

TriviaData* ResultTrivia(const Engine& engine, int pair) {
    if (pair == CS_FORMAT_BEGINNING) return engine.stream->GetTriviaDataAtBeginningOfTree();
    if (pair == CS_FORMAT_END) return engine.stream->GetTriviaDataAtEndOfTree();
    return engine.stream->GetTriviaData(pair);
}

const CsFormatResultOps result_ops{
    [](const void* data, int pair) {
        return ResultTrivia(*static_cast<const Engine*>(data), pair)->ContainsChanges();
    },
    [](const void* data, int index) { return SpanOf(static_cast<const Engine*>(data)->stream->GetToken(index)); },
    [](void* output, const void* data, TextSpan span) {
        static_cast<U16*>(output)->append(static_cast<const Engine*>(data)->tree.TextOf(span));
    },
    [](void* output, const void* data, int pair) {
        static_cast<U16*>(output)->append(ResultTrivia(*static_cast<const Engine*>(data), pair)->NewText());
    },
};

}  // namespace

bool Engine::HasChanges() const {
    return cs_format_has_changes(this, &result_ops, stream->TokenCount(),
                                 stream->FormatBeginningOfTree(), stream->FormatEndOfTree());
}

U16 Engine::Result() const {
    U16 out;
    cs_format_emit_result(&out, this, &result_ops, {start_position, end_position}, stream->TokenCount(),
                          stream->FormatBeginningOfTree(), stream->FormatEndOfTree());
    return out;
}

U16 FormatTree(const Tree &tree, const Rules &rules, const LineOptions &options) {
    if (FullSpanOf(tree.Root()).Length() == 0) return U16();
    Engine engine(tree, rules, options, tree.Root(), false, 0);
    engine.Format();
    return engine.Result();
}

U16 FormatStructuredTrivia(const Tree &tree, const Rules &rules, const LineOptions &options, Trivia trivia,
                           int initial_column, bool *changed) {
    Engine engine(tree, rules, options, trivia->structure, true, initial_column);
    engine.Format();
    *changed = engine.HasChanges();
    return engine.Result();
}

}  // namespace csfmt
