// Whitespace-scrambling corpus tool for the C# formatter test runner.

#include <functional>
#include <string>
#include <vector>

#include "csharp_parser.h"
#include "csharp_format_index.h"
#include "csharp_format_test_scramble.h"

namespace {

const CsFormatWalkOps walk_ops{
    [](CsFormatToken node) { return node->IsToken(); },
    [](CsFormatToken node) { return node->children.size(); },
    [](CsFormatToken node, size_t index) -> CsFormatToken { return node->children[index]; },
    [](CsFormatToken node) -> CsFormatToken { return node->parent; },
    [](CsFormatToken node) { return static_cast<size_t>(node->index); },
};

/** @brief Token kinds and texts plus syntax error codes: what a scramble must keep. */
void Signature(const csharp::SyntaxTree &tree, StrList* signature) {
    cs_format_walk(tree.Root(), &walk_ops, true, signature, [](void* data, CsFormatToken node) {
        auto* parts = static_cast<StrList*>(data);
        const auto text = csharp::ToUtf8(node->green->Text_());
        cs_scramble_signature_token(parts, static_cast<CsSyntaxKind>(node->Kind()), sv_make(text.data(), text.size()));
        for (const auto* list : {&node->leading, &node->trailing}) {
            for (const auto& trivia : *list) {
                cs_scramble_signature_trivia(parts, static_cast<CsSyntaxKind>(trivia.Kind()));
            }
        }
    });
    for (const csharp::Diagnostic &d : tree.Diagnostics()) {
        const auto id = d.Id();
        cs_scramble_signature_error(signature, sv_make(id.data(), id.size()));
    }
}

void SummarizeTrivia(const CsPositionedTriviaRange& trivia, int& lines, bool& nonspace) {
    for (const auto& item : trivia) {
        if (item.Kind() == csharp::SyntaxKind::EndOfLineTrivia) ++lines;
        else if (item.Kind() != csharp::SyntaxKind::WhitespaceTrivia) nonspace = true;
    }
}

/** @brief A copy of `src` with the whitespace between main-tree tokens perturbed (level 2: also joins lines). */
std::string Scramble(std::string_view src, unsigned long long& seed, int level) {
    auto tree = csharp::SyntaxTree::Parse(src);
    const auto text = tree->Text16();
    std::vector<CsScrambleToken> tokens;
    cs_format_walk(tree->Root(), &walk_ops, true, &tokens, [](void* data, CsFormatToken node) {
        auto& views = *static_cast<std::vector<CsScrambleToken>*>(data);
        const auto span = node->Span();
        const auto token = node->green->Text_();
        CsScrambleToken view{static_cast<CsSyntaxKind>(node->Kind()),
                             node->parent ? static_cast<CsSyntaxKind>(node->parent->Kind()) : static_cast<CsSyntaxKind>(CS_SYNTAX_KIND_None),
                             span.start, span.end, token.empty(),
                             token.empty() ? u' ' : token.front(), token.empty() ? u' ' : token.back(),
                             0, 0, false, false};
        SummarizeTrivia(node->leading, view.leading_eols, view.leading_nonspace);
        SummarizeTrivia(node->trailing, view.trailing_eols, view.trailing_nonspace);
        views.push_back(view);
    });
    std::u16string out;
    cs_format_scramble_text(text.data(), text.size(), tokens.data(), tokens.size(), &seed, level, &out,
        [](void* data, const char16_t* units, size_t count) {
            static_cast<std::u16string*>(data)->append(units, count);
        });
    bool bom = src.size() >= 3 && src.compare(0, 3, "\xEF\xBB\xBF") == 0;
    return (bom ? std::string("\xEF\xBB\xBF") : std::string()) + csharp::ToUtf8(out);
}

}  // namespace

extern "C" void cs_format_scramble_signature(StrView source, StrList* signature) {
    const auto tree = csharp::SyntaxTree::Parse(std::string_view(source.ptr, source.len));
    Signature(*tree, signature);
}

extern "C" unsigned long long cs_format_scramble_path_hash(const char* path) {
    return std::hash<std::string>()(path);
}

extern "C" bool cs_format_scramble_try(StrView source, const StrList* signature, unsigned long long* seed,
                                       int level, Str* result) {
    const auto candidate = Scramble(std::string_view(source.ptr, source.len), *seed, level);
    StrList actual = STRLIST_INIT;
    cs_format_scramble_signature(sv_make(candidate.data(), candidate.size()), &actual);
    bool same = cs_scramble_signatures_equal(signature, &actual);
    strlist_free(&actual);
    if (same) str_append_n(result, candidate.data(), candidate.size());
    return same;
}
