#ifndef MEP_CSHARP_PARSER_H
#define MEP_CSHARP_PARSER_H

// Parsing C#: mep's translation of Roslyn's lexer and parser (see
// csharp_syntax.h) behind one call, and a red layer over the green tree --
// parents, positions, tokens and trivia -- for the language server and the
// formatter.
//
//   auto tree = csharp::SyntaxTree::Parse(utf8_text);
//   for (const csharp::Diagnostic &d : tree->Diagnostics()) ...
//   const csharp::SyntaxNode *root = tree->Root();
//
// The tree is exactly the one Roslyn's CSharpSyntaxTree.ParseText builds
// (C# preview, DocumentationMode.Parse, no preprocessor symbols): the same
// node kinds, spans, missing tokens, skipped-token trivia and syntax errors.
// Positions are UTF-16 offsets, as Roslyn's; Utf8Offset / Utf16Offset and
// LineCol translate for callers working in UTF-8.

#ifndef __cplusplus
#include "csharp_parse_driver.h"
#else
// --- C++ shim

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "csharp_syntax.h"
#include "csharp_tree_positions.h"
#include "csharp_text_span.h"
#include "csharp_parse_driver.h"
#include "csharp_syntax_factory.h"

namespace csharp {

using TextSpan = CsTextSpan;

/** @brief One syntax diagnostic, as Roslyn's SyntaxTree.GetDiagnostics reports it. */
struct Diagnostic {
    ErrorCode code = ErrorCode::Void;
    DiagnosticSeverity severity = DiagnosticSeverity::Error;
    TextSpan span;        // UTF-16 offsets
    std::string message;  // UTF-8, arguments substituted
    std::string Id() const { return ErrorId(code); }
};

class SyntaxTree {
public:
    /** @brief Parses UTF-8 source (a leading BOM dropped, invalid bytes decoded as U+FFFD, as .NET's
     *         File.ReadAllText does). Never fails: errors are in Diagnostics(). */
    static std::unique_ptr<SyntaxTree> Parse(std::string_view utf8);
    static std::unique_ptr<SyntaxTree> ParseUtf16(std::u16string_view text);
    ~SyntaxTree();

    std::u16string_view Text16() const { return {parsed_.source.text, parsed_.source.length}; }
    const CsSourceIndex &SourceIndex() const { return parsed_.source.index; }
    const GreenNode *GreenRoot() const { return parsed_.green_root; }
    const SyntaxNode *Root() const { return parsed_.root; }
    const CsSyntaxBuilder& TokenIndex() const { return parsed_.tokens; }
    const CsParsedTree& ParsedTree() const { return parsed_; }
    /** @brief Every diagnostic in the tree, in Roslyn's order (tree order). */
    const std::vector<Diagnostic> &Diagnostics() const { return diagnostics_; }

    /** @brief The token whose full span holds `pos` (the EOF token at the end); like Roslyn's FindToken. */
    const SyntaxNode *FindToken(int pos) const;
    /** @brief The token touching `pos` from the left when `pos` is just past it, else FindToken. */
    const SyntaxNode *FindTokenOnLeft(int pos) const;

    // Offsets: UTF-16 (Roslyn) <-> UTF-8 bytes of the text as given to Parse.
    int Utf8Offset(int utf16) const;
    int Utf16Offset(int utf8) const;
    /** @brief 0-based line and UTF-8 byte column of a UTF-16 offset (lines end at \n, \r\n or \r, as LSP counts). */
    void LineCol(int utf16, int *line, int *col) const;
    /** @brief The UTF-16 offset of a 0-based line and UTF-8 byte column. */
    int OffsetOf(int line, int col) const;
    std::string Utf8(TextSpan span) const;
    std::string Utf8(const SyntaxNode *node) const { return Utf8(node->Span()); }

    /** @brief The tree in tools/csharp_oracle/DUMP.md's format (what `csharp-oracle dump` prints). */
    std::string Dump(const std::string &path) const;

private:
    SyntaxTree() = default;
    void ParseSource();

    CsParsedTree parsed_{};
    std::vector<Diagnostic> diagnostics_;
};

}  // namespace csharp

#endif  // __cplusplus

#endif  // MEP_CSHARP_PARSER_H
