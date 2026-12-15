// C++ compatibility adapters for the C# parse driver and syntax tree.
#include "csharp_parser.h"

#include <algorithm>
#include <exception>

#include "csharp_parse_driver.h"
#include "csharp_parser_internal.h"
#include "csharp_tree_diagnostics.h"
#include "csharp_tree_positions.h"

namespace csharp {

// --- Parsing ---------------------------------------------------------------------------------

namespace {

GreenNode *RunParse(void* context, CsGreenText text, CsSyntaxArena* storage) {
    try {
        Arena arena(*storage);
        ArenaScope scope(&arena);
        Lexer lexer(Text(text.data, text.size));
        LanguageParser parser(&lexer);
        return parser.ParseCompilationUnit();
    } catch (...) {
        *static_cast<std::exception_ptr*>(context) = std::current_exception();
        return nullptr;
    }
}

}  // namespace

extern "C" bool cs_parse_language_utf8(CsParsedTree* tree, const char* text, size_t length) {
    if (!cs_parse_source_utf8(&tree->source, text, length)) return false;
    std::exception_ptr error;
    const bool ok = cs_parsed_tree_build(tree, RunParse, &error);
    return ok && !error;
}

std::unique_ptr<SyntaxTree> SyntaxTree::Parse(std::string_view utf8) {
    std::unique_ptr<SyntaxTree> tree(new SyntaxTree());
    if (!cs_parse_source_utf8(&tree->parsed_.source, utf8.data(), utf8.size())) throw std::bad_alloc();
    tree->ParseSource();
    return tree;
}

std::unique_ptr<SyntaxTree> SyntaxTree::ParseUtf16(std::u16string_view text) {
    std::unique_ptr<SyntaxTree> tree(new SyntaxTree());
    if (!cs_parse_source_utf16(&tree->parsed_.source, text.data(), text.size())) throw std::bad_alloc();
    tree->ParseSource();
    return tree;
}

SyntaxTree::~SyntaxTree() { cs_parsed_tree_free(&parsed_); }

// --- Red layer ---------------------------------------------------------------------------------

TextSpan SyntaxNode::Span() const {
    int lead = green->GetLeadingTriviaWidth();
    int trail = green->GetTrailingTriviaWidth();
    return {position + lead, position + green->full_width - trail};
}

const SyntaxNode *SyntaxNode::Field(csharp::Field f) const {
    const auto range = cs_tree_field_range(green, static_cast<unsigned>(f), children.size());
    return range.count ? children[range.first] : nullptr;
}

std::vector<const SyntaxNode *> SyntaxNode::FieldItems(csharp::Field f) const {
    const auto range = cs_tree_field_range(green, static_cast<unsigned>(f), children.size());
    if (!range.count) return {};
    const auto* first = children.data() + range.first;
    return {first, first + range.count};
}

const SyntaxNode *SyntaxNode::FirstToken() const {
    return static_cast<const SyntaxNode*>(cs_tree_edge_token(&cs_tree_node_reader, this, false));
}

const SyntaxNode *SyntaxNode::LastToken() const {
    return static_cast<const SyntaxNode*>(cs_tree_edge_token(&cs_tree_node_reader, this, true));
}

const SyntaxNode *SyntaxNode::PreviousToken() const {
    return static_cast<const SyntaxNode*>(cs_tree_step_token(&cs_tree_node_reader, this, -1));
}

const SyntaxNode *SyntaxNode::NextToken() const {
    return static_cast<const SyntaxNode*>(cs_tree_step_token(&cs_tree_node_reader, this, 1));
}

const SyntaxNode *SyntaxNode::EdgeToken(bool last, bool include_zero_width) const {
    return static_cast<const SyntaxNode*>(cs_tree_edge_token_with_width(&cs_tree_node_reader, this, last, include_zero_width));
}

const SyntaxNode *SyntaxNode::StepToken(int direction, bool include_zero_width) const {
    return static_cast<const SyntaxNode*>(cs_tree_step_token_with_width(&cs_tree_node_reader, this, direction, include_zero_width));
}

void SyntaxTree::ParseSource() {
    std::exception_ptr error;
    const bool ok = cs_parsed_tree_build(&parsed_, RunParse, &error);
    if (error) std::rethrow_exception(error);
    if (!ok) throw std::bad_alloc();

    const auto& output = parsed_.diagnostics;
    const auto* records = static_cast<const CsTreeDiagnostic*>(output.data);
    diagnostics_.reserve(output.count);
    for (size_t i = 0; i < output.count; ++i) {
        const auto& diagnostic = records[i];
        diagnostics_.push_back({static_cast<ErrorCode>(diagnostic.code),
                                static_cast<DiagnosticSeverity>(diagnostic.severity),
                                {diagnostic.start, diagnostic.end},
                                {str_cstr(&diagnostic.message), diagnostic.message.len}});
    }
}

const SyntaxNode *SyntaxTree::FindToken(int pos) const {
    return static_cast<const SyntaxNode*>(cs_tree_find_token(&cs_tree_token_reader, parsed_.tokens.data, parsed_.tokens.count, pos, false));
}

const SyntaxNode *SyntaxTree::FindTokenOnLeft(int pos) const {
    return static_cast<const SyntaxNode*>(cs_tree_find_token(&cs_tree_token_reader, parsed_.tokens.data, parsed_.tokens.count, pos, true));
}

int SyntaxTree::Utf8Offset(int utf16) const {
    return cs_source_utf8_offset(&parsed_.source.index, utf16);
}

int SyntaxTree::Utf16Offset(int utf8) const {
    return cs_source_utf16_offset(&parsed_.source.index, utf8);
}

void SyntaxTree::LineCol(int utf16, int *line, int *col) const {
    cs_source_line_col(&parsed_.source.index, utf16, line, col);
}

int SyntaxTree::OffsetOf(int line, int col) const {
    return cs_source_offset_of(&parsed_.source.index, line, col);
}

std::string SyntaxTree::Utf8(TextSpan span) const {
    span.start = std::clamp(span.start, 0, static_cast<int>(parsed_.source.length));
    span.end = std::clamp(span.end, span.start, static_cast<int>(parsed_.source.length));
    return ToUtf8(Text16().substr(static_cast<size_t>(span.start), static_cast<size_t>(span.Length())));
}

// --- Dump (tools/csharp_oracle/DUMP.md) -------------------------------------------------------------

std::string SyntaxTree::Dump(const std::string &path) const {
    std::string output;
    const auto sink = [](void* context, const char* text, size_t length) {
        static_cast<std::string*>(context)->append(text, length);
    };
    cs_tree_dump(parsed_.green_root, path.data(), path.size(), sink, &output);
    for (const auto& diagnostic : diagnostics_) {
        cs_tree_dump_diagnostic(static_cast<uint16_t>(diagnostic.code), diagnostic.span.start, diagnostic.span.end,
                                diagnostic.message.data(), diagnostic.message.size(), sink, &output);
    }
    return output;
}

}  // namespace csharp
