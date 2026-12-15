// mep's C# green trees: see csharp_syntax.h. A port of Roslyn's GreenNode,
// InternalSyntax SyntaxToken / SyntaxTrivia / SyntaxList / SyntaxListBuilder
// and the hand-written half of InternalSyntax.SyntaxFactory (MIT, (c) .NET
// Foundation and Contributors).
#include "csharp_tree_diagnostics.h"
#include <memory>
#include "csharp_syntax.h"

#include <algorithm>
#include <cstdlib>

#include "csharp_green_walk.h"
#include "csharp_syntax_factory.h"
#include "csharp_syntax_tables.h"
#include "csharp_syntax_text.h"

namespace csharp {

// --- Kinds -------------------------------------------------------------------------

const char *KindName(SyntaxKind kind) {
    return cs_syntax_kind_name(static_cast<uint16_t>(kind));
}

// --- Errors --------------------------------------------------------------------------

std::string ErrorId(ErrorCode code) {
    char id[CS_SYNTAX_ERROR_ID_CAPACITY];
    cs_syntax_error_id(static_cast<uint16_t>(code), id);
    return id;
}

const char *ErrorMessageFormat(ErrorCode code) {
    return cs_syntax_error(static_cast<uint16_t>(code)).message;
}

static_assert(static_cast<uint8_t>(DiagnosticSeverity::Hidden) == CS_SYNTAX_Hidden);
static_assert(static_cast<uint8_t>(DiagnosticSeverity::Info) == CS_SYNTAX_Info);
static_assert(static_cast<uint8_t>(DiagnosticSeverity::Warning) == CS_SYNTAX_Warning);
static_assert(static_cast<uint8_t>(DiagnosticSeverity::Error) == CS_SYNTAX_Error);

DiagnosticSeverity ErrorSeverity(ErrorCode code) {
    return static_cast<DiagnosticSeverity>(cs_syntax_error(static_cast<uint16_t>(code)).severity);
}

std::string FormatDiagnosticMessage(const SyntaxDiagnosticInfo &d) {
    Str output = STR_INIT;
    const std::unique_ptr<Str, decltype(&str_free)> cleanup(&output, str_free);
    cs_tree_format_diagnostic(&d, &output);
    return {str_cstr(&output), output.len};
}

// --- Text ----------------------------------------------------------------------------

std::string ToUtf8(Text text) {
    std::string out;
    out.reserve(text.size());
    cs_syntax_utf16_to_utf8(text.data(), text.size(),
        [](void* context, const char* bytes, size_t count) {
            static_cast<std::string*>(context)->append(bytes, count);
        }, &out);
    return out;
}

std::u16string ToUtf16(std::string_view text) {
    std::u16string out(text.size(), u'\0');
    out.resize(cs_syntax_utf8_to_utf16(text.data(), text.size(), out.data()));
    return out;
}

// --- Arena ---------------------------------------------------------------------------

Arena::Arena() = default;
Arena::Arena(CsSyntaxArena& borrowed) : storage_(&borrowed) {}

Arena::~Arena() {
    cs_syntax_arena_free(&owned_);
}

void *Arena::Allocate(size_t bytes, size_t align) {
    if (void* result = cs_syntax_arena_alloc(storage_, bytes, align)) return result;
    throw std::bad_alloc();
}

Text Arena::CopyText(Text text) {
    if (text.empty()) return Text();
    void* copy = cs_syntax_arena_copy(storage_, text.data(), text.size(), sizeof(char16_t), alignof(char16_t));
    if (!copy) throw std::bad_alloc();
    return Text(static_cast<const char16_t*>(copy), text.size());
}

CsSyntaxBuilder* Arena::NewBuilderStorage() {
    if (auto* builder = cs_syntax_arena_new_builder(storage_)) return builder;
    throw std::bad_alloc();
}

Arena *CurrentArena() { return static_cast<Arena*>(cs_syntax_current_arena()); }

ArenaScope::ArenaScope(Arena *arena) : saved_(static_cast<Arena*>(cs_syntax_swap_arena(arena))) {}
ArenaScope::~ArenaScope() { cs_syntax_swap_arena(saved_); }

namespace {

GreenNode* RequireNode(GreenNode* node) {
    if (!node) throw std::bad_alloc();
    return node;
}

CsSyntaxArena* NodeArena() { return CurrentArena()->Storage(); }

static_assert(static_cast<int>(GreenType::Node) == CS_GREEN_NODE);
static_assert(static_cast<int>(GreenType::List) == CS_GREEN_LIST);
static_assert(static_cast<int>(GreenType::Token) == CS_GREEN_TOKEN);
static_assert(static_cast<int>(GreenType::Trivia) == CS_GREEN_TRIVIA);
static_assert(static_cast<int>(kIsNotMissing) == CS_GREEN_NOT_MISSING);
static_assert(static_cast<int>(kContainsDiagnostics) == CS_GREEN_DIAGNOSTICS);
static_assert(static_cast<int>(kContainsStructuredTrivia) == CS_GREEN_STRUCTURED_TRIVIA);
static_assert(static_cast<int>(kContainsDirectives) == CS_GREEN_DIRECTIVES);
static_assert(static_cast<int>(kContainsSkippedText) == CS_GREEN_SKIPPED_TEXT);
static_assert(static_cast<int>(kInheritMask) == CS_GREEN_INHERIT_MASK);

}  // namespace

// --- GreenNode ---------------------------------------------------------------------------

bool GreenNode::IsStructuredTrivia() const { return type == GreenType::Node && IsStructuredTriviaKind(kind); }
bool GreenNode::IsDirective() const { return type == GreenType::Node && IsDirectiveTriviaKind(kind); }

int GreenNode::GetLeadingTriviaWidth() const { return cs_green_trivia_width(this, false); }
int GreenNode::GetTrailingTriviaWidth() const { return cs_green_trivia_width(this, true); }

GreenNode *GreenNode::GetLeadingTrivia() const { return type == GreenType::Token ? leading : nullptr; }
GreenNode *GreenNode::GetTrailingTrivia() const { return type == GreenType::Token ? trailing : nullptr; }

const GreenNode *GreenNode::GetFirstTerminal() const {
    return cs_green_terminal(this, false, false);
}

const GreenNode *GreenNode::GetLastTerminal() const {
    return cs_green_terminal(this, true, false);
}

GreenNode *GreenNode::GetFirstToken() const {
    if (type == GreenType::Token) return const_cast<GreenNode *>(this);
    return const_cast<GreenNode *>(GetFirstTerminal());
}

GreenNode *GreenNode::GetLastToken() const {
    if (type == GreenType::Token) return const_cast<GreenNode *>(this);
    return const_cast<GreenNode *>(GetLastTerminal());
}

GreenNode *GreenNode::GetLastNonmissingToken() const {
    return const_cast<GreenNode*>(cs_green_terminal(this, true, true));
}

namespace {

GreenNode* CopyDiagnostics(const GreenNode* node, const SyntaxDiagnosticInfo* diags, int count,
                           const SyntaxDiagnosticInfo* extra) {
    static_assert(std::is_trivially_copyable_v<SyntaxDiagnosticInfo>);
    return RequireNode(cs_green_with_diagnostics(NodeArena(), node, diags, count, extra,
                                                 sizeof(SyntaxDiagnosticInfo), alignof(SyntaxDiagnosticInfo)));
}

}  // namespace

GreenNode *WithDiagnosticsGreen(const GreenNode *node, const SyntaxDiagnosticInfo *diags, int count) {
    return CopyDiagnostics(node, diags, count, nullptr);
}

GreenNode *WithAdditionalDiagnostics(const GreenNode *node, const SyntaxDiagnosticInfo &extra) {
    return CopyDiagnostics(node, node->diags, node->diag_count, &extra);
}

std::vector<GreenNode *> EnumerateNodes(GreenNode *node) {
    CsSyntaxBuilder output{};
    const bool ok = cs_green_preorder(node, &output);
    std::unique_ptr<void, decltype(&std::free)> storage(output.data, std::free);
    if (!ok) throw std::bad_alloc();
    if (!output.count) return {};
    auto* first = static_cast<GreenNode**>(output.data);
    return {first, first + output.count};
}

// --- Lists ------------------------------------------------------------------------------------

bool SyntaxList::Any(SyntaxKind kind) const {
    return cs_green_list_any(node, static_cast<uint16_t>(kind));
}

SyntaxListBuilder SyntaxListBuilder::Create() { return SyntaxListBuilder(CurrentArena()->NewBuilderStorage()); }

SyntaxListBuilder &SyntaxListBuilder::Add(GreenNode *item) {
    if (!cs_green_builder_add(items_, item)) throw std::bad_alloc();
    return *this;
}

void SyntaxListBuilder::AddRange(SyntaxList list, int offset, int length) {
    if (!cs_green_builder_add_range(items_, list.Node(), offset, length)) throw std::bad_alloc();
}

void SyntaxListBuilder::AddRange(const SyntaxListBuilder &other) {
    if (!cs_green_builder_append(items_, other.items_)) throw std::bad_alloc();
}

void SyntaxListBuilder::AddRangeSeparated(SeparatedSyntaxList nodes, int count) {
    SyntaxList list = nodes.GetWithSeparators();
    AddRange(list, Count(), cs_green_separated_range_end(count, list.Count()));
}

bool SyntaxListBuilder::Any(SyntaxKind kind) const {
    return cs_green_builder_any(items_, static_cast<uint16_t>(kind));
}

GreenNode *SyntaxListBuilder::ToListNode() const {
    GreenNode* result = nullptr;
    if (!cs_green_builder_list(Count() > 1 ? NodeArena() : nullptr, items_, &result)) throw std::bad_alloc();
    return result;
}

SyntaxListBuilder SyntaxListPool::Allocate() {
    CsSyntaxBuilder* storage = cs_syntax_pool_acquire(&pool_);
    return storage ? SyntaxListBuilder(storage) : SyntaxListBuilder::Create();
}

void SyntaxListPool::Free(SyntaxListBuilder builder) {
    cs_syntax_pool_release(&pool_, builder.Storage());
}

// --- SyntaxFactory (hand-written half) -------------------------------------------------------

namespace SyntaxFactory {

GreenNode *MakeNode(SyntaxKind kind, GreenNode *const *slots, int count) {
    return RequireNode(cs_green_make_slots(NodeArena(), static_cast<uint16_t>(kind), false, slots, count));
}

GreenNode *MakeList(GreenNode *const *items, int count) {
    return RequireNode(cs_green_make_slots(NodeArena(), static_cast<uint16_t>(SyntaxKind::List), true, items, count));
}

GreenNode *List(GreenNode *a, GreenNode *b) {
    GreenNode *items[] = {a, b};
    return MakeList(items, 2);
}

GreenNode *List(GreenNode *a, GreenNode *b, GreenNode *c) {
    GreenNode *items[] = {a, b, c};
    return MakeList(items, 3);
}

GreenNode *Trivia(SyntaxKind kind, Text text) {
    return RequireNode(cs_green_make_trivia(NodeArena(), static_cast<uint16_t>(kind), {text.data(), text.size()}));
}

GreenNode *const Space = cs_green_space();

GreenNode *Whitespace(Text text) { return Trivia(SyntaxKind::WhitespaceTrivia, text); }
GreenNode *EndOfLine(Text text) { return Trivia(SyntaxKind::EndOfLineTrivia, text); }
GreenNode *Comment(Text text) {
    return RequireNode(cs_green_make_comment(NodeArena(), {text.data(), text.size()}));
}
GreenNode *ConflictMarker(Text text) { return Trivia(SyntaxKind::ConflictMarkerTrivia, text); }
GreenNode *DisabledText(Text text) { return Trivia(SyntaxKind::DisabledTextTrivia, text); }
GreenNode *PreprocessingMessage(Text text) { return Trivia(SyntaxKind::PreprocessingMessageTrivia, text); }
GreenNode *DocumentationCommentExteriorTrivia(Text text) {
    return Trivia(SyntaxKind::DocumentationCommentExteriorTrivia, text);
}

GreenNode *Token(SyntaxKind kind) { return Token(nullptr, kind, nullptr); }

GreenNode *Token(GreenNode *leading, SyntaxKind kind, GreenNode *trailing) {
    return RequireNode(cs_green_default_token(NodeArena(), static_cast<uint16_t>(kind), leading, trailing));
}

GreenNode *Token(GreenNode *leading, SyntaxKind kind, Text text, GreenNode *trailing) {
    return Token(leading, kind, text, text, trailing);
}

GreenNode *Token(GreenNode *leading, SyntaxKind kind, Text text, Text value_text, GreenNode *trailing) {
    return RequireNode(cs_green_text_token(NodeArena(), static_cast<uint16_t>(kind), {text.data(), text.size()},
                                          {value_text.data(), value_text.size()}, leading, trailing));
}

GreenNode *MissingToken(SyntaxKind kind) { return MissingToken(nullptr, kind, nullptr); }

GreenNode *MissingToken(GreenNode *leading, SyntaxKind kind, GreenNode *trailing) {
    // A missing token has no text, whatever its kind (SyntaxToken.MissingTokenWithTrivia.Text is "").
    return RequireNode(cs_green_missing_token(NodeArena(), static_cast<uint16_t>(kind), leading, trailing));
}

GreenNode *Identifier(Text text) { return Identifier(SyntaxKind::IdentifierToken, nullptr, text, text, nullptr); }

GreenNode *Identifier(GreenNode *leading, Text text, GreenNode *trailing) {
    return Identifier(SyntaxKind::IdentifierToken, leading, text, text, trailing);
}

GreenNode *Identifier(SyntaxKind contextual_kind, GreenNode *leading, Text text, Text value_text, GreenNode *trailing) {
    return RequireNode(cs_green_identifier(NodeArena(), static_cast<uint16_t>(contextual_kind),
                                          {text.data(), text.size()}, {value_text.data(), value_text.size()},
                                          leading, trailing));
}

GreenNode *TokenWithValue(SyntaxKind kind, GreenNode *leading, Text text, Text value_text, const LiteralValue *value,
                          GreenNode *trailing) {
    return RequireNode(cs_green_value_token(NodeArena(), static_cast<uint16_t>(kind), {text.data(), text.size()},
                                           {value_text.data(), value_text.size()}, value, leading, trailing));
}

GreenNode *Literal(GreenNode *leading, Text text, SyntaxKind kind, Text value, GreenNode *trailing) {
    return TokenWithValue(kind, leading, text, value, nullptr, trailing);
}

GreenNode *BadToken(GreenNode *leading, Text text, GreenNode *trailing) {
    return TokenWithValue(SyntaxKind::BadToken, leading, text, text, nullptr, trailing);
}

GreenNode *XmlTextLiteral(GreenNode *leading, Text text, Text value, GreenNode *trailing) {
    return TokenWithValue(SyntaxKind::XmlTextLiteralToken, leading, text, value, nullptr, trailing);
}

GreenNode *XmlTextNewLine(GreenNode *leading, Text text, Text value, GreenNode *trailing) {
    return TokenWithValue(SyntaxKind::XmlTextLiteralNewLineToken, leading, text, value, nullptr, trailing);
}

GreenNode *XmlTextNewLine(Text text) { return XmlTextNewLine(nullptr, text, text, nullptr); }

GreenNode *XmlEntity(GreenNode *leading, Text text, Text value, GreenNode *trailing) {
    return TokenWithValue(SyntaxKind::XmlEntityLiteralToken, leading, text, value, nullptr, trailing);
}

}  // namespace SyntaxFactory

GreenNode *TokenWithLeadingTrivia(const GreenNode *token, GreenNode *trivia) {
    return RequireNode(cs_green_replace_trivia(NodeArena(), token, trivia, false));
}

GreenNode *TokenWithTrailingTrivia(const GreenNode *token, GreenNode *trivia) {
    return RequireNode(cs_green_replace_trivia(NodeArena(), token, trivia, true));
}

GreenNode *WithSlot(const GreenNode *node, int index, GreenNode *child) {
    return RequireNode(cs_green_replace_slot(NodeArena(), node, index, child,
                                            sizeof(SyntaxDiagnosticInfo), alignof(SyntaxDiagnosticInfo)));
}

}  // namespace csharp
