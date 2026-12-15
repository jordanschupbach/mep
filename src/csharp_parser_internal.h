#ifndef MEP_CSHARP_PARSER_INTERNAL_H
#define MEP_CSHARP_PARSER_INTERNAL_H

// The insides of mep's C# parser: a method-for-method translation of
// Roslyn's lexer and parsers (src/Compilers/CSharp/Portable/Parser/*.cs, MIT,
// (c) .NET Foundation and Contributors; see csharp_syntax.h for the commit).
// The public entry point is csharp_parser.h; nothing here is meant for
// callers outside the csharp_* sources.
//
// Translation conventions (so the C++ can be read side by side with the C#):
//   - Classes, methods, fields and locals keep Roslyn's names: Lexer,
//     SyntaxParser, LanguageParser, DirectiveParser, DocumentationCommentParser;
//     ParseQualifiedName(), _termState, ...  C# properties become methods
//     (this.CurrentToken -> CurrentToken()).
//   - SyntaxToken and every XxxSyntax are GreenNode*; SyntaxList<T> is
//     SyntaxList, SeparatedSyntaxList<T> is SeparatedSyntaxList, and both
//     list builders are SyntaxListBuilder (a handle, like the C# structs).
//     A node's field is GetField(node, Field::X) (csharp_syntax_factory.h).
//   - `ref`/`out` parameters are references; `bool?` is std::optional<bool>;
//     C# strings are std::u16string (owned) or Text (a view into the source
//     or the parse's Arena).
//   - The options are fixed: LanguageVersion.Preview (every feature enabled,
//     so CheckFeatureAvailability never reports), SourceCodeKind.Regular,
//     DocumentationMode.Parse, no preprocessor symbols defined.
//   - Debug.Assert is CS_ASSERT (compiled out).
//   - The incremental-parsing machinery (Blender over an old tree,
//     QuickScanner, node caches) is not ported: those reuse work, they never
//     change a tree. What a fresh parse does through them is (the doc-comment
//     parser's mode-resettable token stream re-lexes from each token's saved
//     lexer state, as the Blender does with no old tree).

#include <cassert>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <optional>
#include <string>
#include <vector>

#include "csharp_pattern_grammar.h"
#include "csharp_parser_cursor.h"
#include "csharp_lexer_cursor.h"
#include "csharp_doc_grammar.h"
#include "csharp_directive_state.h"
#include "csharp_syntax.h"
#include "csharp_syntax_factory.h"

#define CS_ASSERT(x) ((void)0)

struct CsUsingParserOps;
struct CsAttributeParserOps;
struct CsModifierParserOps;
struct CsConstraintParserOps;
struct CsTypeBodyOps;
struct CsMemberBodyOps;
struct CsPropertyParserOps;
struct CsAccessorParserOps;
struct CsParameterParserOps;
struct CsFieldParserOps;
struct CsIncompleteMemberOps;
struct CsDeclarationParserOps;
struct CsNameParserOps;
struct CsQualifiedNameOps;
struct CsTypeArgumentScanOps;
struct CsCompositeTypeOps;
struct CsSpeculativeTypeOps;
struct CsVariableRecoveryOps;
struct CsInterfaceNameOps;

struct CsConditionStatementOps;
struct CsLoopParserOps;
struct CsSwitchParserOps;
struct CsDeclarationLookaheadOps;

namespace csharp {

/** @brief Bit operations for a flags enum class. */
#define CS_FLAGS_ENUM(E)                                                                                          \
    inline constexpr E operator|(E a, E b) {                                                                      \
        return static_cast<E>(static_cast<std::underlying_type_t<E>>(a) | static_cast<std::underlying_type_t<E>>(b)); \
    }                                                                                                             \
    inline constexpr E operator&(E a, E b) {                                                                      \
        return static_cast<E>(static_cast<std::underlying_type_t<E>>(a) & static_cast<std::underlying_type_t<E>>(b)); \
    }                                                                                                             \
    inline constexpr E operator~(E a) { return static_cast<E>(~static_cast<std::underlying_type_t<E>>(a)); }      \
    inline E &operator|=(E &a, E b) { return a = a | b; }                                                         \
    inline E &operator&=(E &a, E b) { return a = a & b; }                                                         \
    inline constexpr bool Any(E a) { return static_cast<std::underlying_type_t<E>>(a) != 0; }

// --- Lexer modes (Lexer.cs) ------------------------------------------------------------

enum class LexerMode : uint32_t {
    None = 0,
    Syntax = 0x0001,
    DebuggerSyntax = 0x0002,
    Directive = 0x0004,
    XmlDocComment = 0x0008,
    XmlElementTag = 0x0010,
    XmlAttributeTextQuote = 0x0020,
    XmlAttributeTextDoubleQuote = 0x0040,
    XmlCrefQuote = 0x0080,
    XmlCrefDoubleQuote = 0x0100,
    XmlNameQuote = 0x0200,
    XmlNameDoubleQuote = 0x0400,
    XmlCDataSectionText = 0x0800,
    XmlCommentText = 0x1000,
    XmlProcessingInstructionText = 0x2000,
    XmlCharacter = 0x4000,
    MaskLexMode = 0xFFFF,
    XmlDocCommentLocationStart = 0x00000,
    XmlDocCommentLocationInterior = 0x10000,
    XmlDocCommentLocationExterior = 0x20000,
    XmlDocCommentLocationEnd = 0x40000,
    MaskXmlDocCommentLocation = 0xF0000,
    XmlDocCommentStyleSingleLine = 0x000000,
    XmlDocCommentStyleDelimited = 0x100000,
    MaskXmlDocCommentStyle = 0x300000,
};
CS_FLAGS_ENUM(LexerMode)

enum class XmlDocCommentLocation : uint32_t { Start = 0, Interior = 1, Exterior = 2, End = 4 };
enum class XmlDocCommentStyle : uint32_t { SingleLine = 0, Delimited = 1 };

// --- Directives (Directives.cs) -------------------------------------------------------------

/** @brief A directive on the stack: wraps a directive trivia node. */
struct Directive {
    GreenNode *node = nullptr;
    Directive() = default;
    explicit Directive(GreenNode *n) : node(n) {}
    SyntaxKind Kind() const { return node->kind; }
    /** @brief A #define / #undef's name (its ValueText); empty for other directives. */
    std::u16string GetIdentifier() const;
    bool HasIdentifier() const;
    bool IsActive() const;
    bool BranchTaken() const;
};

enum class DefineState { Defined, Undefined, Unspecified };

/**
 * @brief Roslyn's DirectiveStack: an immutable cons list of directives. Like the C# struct it can be null
 *        (default-constructed, IsNull()) as well as empty (Empty()) -- the two behave differently and a reset
 *        of the doc-comment parser's token stream can leave the lexer with a null one, as in Roslyn.
 */
class DirectiveStack {
public:
    DirectiveStack() = default;
    DirectiveStack(const DirectiveStack& other) : state_(cs_directive_retain(other.state_)) {}
    DirectiveStack(DirectiveStack&& other) noexcept : state_(std::exchange(other.state_, {})) {}
    DirectiveStack& operator=(DirectiveStack other) noexcept {
        std::swap(state_, other.state_);
        return *this;
    }
    ~DirectiveStack() { cs_directive_release(state_); }
    static DirectiveStack Empty();
    bool IsNull() const { return state_.head == nullptr; }
    bool IsEmpty() const;
    bool SeenAnyIfDirectives() const { return state_.seen_any_if; }
    DefineState IsDefined(Text id) const;
    bool HasUnfinishedIf() const;
    bool HasUnfinishedRegion() const;
    DirectiveStack Add(Directive directive) const;

private:
    friend class DirectiveParser;
    explicit DirectiveStack(CsDirectiveState state) : state_(state) {}
    CsDirectiveState state_{};
};

/** @brief Applies the directives found in a node / token / trivia list to a stack (CSharpSyntaxNode.ApplyDirectives). */
DirectiveStack ApplyDirectives(const GreenNode *node, DirectiveStack stack);

// --- Text window (SlidingTextWindow.cs) ------------------------------------------------------------

/** @brief The lexer's cursor over the whole text (Roslyn slides a window; the text here is all in memory). */
struct SlidingTextWindow {
    static constexpr char16_t InvalidCharacter = CS_LEXER_INVALID_CHARACTER;

    void Initialize(Text text) { cs_lexer_cursor_init(&cursor, text.data(), static_cast<int>(text.size())); }
    int Position() const { return cursor.position; }
    Text Text_() const { return cursor.length ? Text(cursor.text, static_cast<size_t>(cursor.length)) : Text(); }
    void Reset(int pos) { cursor.position = pos; }
    bool IsReallyAtEnd() const { return cs_lexer_at_end(&cursor); }
    void AdvanceChar(int width = 1) { cs_lexer_advance(&cursor, width); }
    bool TryAdvance(char16_t c) { return cs_lexer_try_advance(&cursor, c); }
    void AdvancePastNewLine() { AdvanceChar(GetNewLineWidth()); }
    int GetNewLineWidth() const { return GetNewLineWidth(PeekChar(), PeekChar(1)); }
    static int GetNewLineWidth(char16_t current, char16_t next) { return cs_lexer_newline_width(current, next); }
    char16_t NextChar() { return cs_lexer_next(&cursor); }
    char16_t PeekChar(int delta = 0) const { return cs_lexer_peek(&cursor, delta); }
    char16_t PreviousChar() const { return cs_lexer_previous(&cursor); }
    bool AdvanceIfMatches(Text desired) {
        return cs_lexer_advance_if_matches(&cursor, desired.data(), static_cast<int>(desired.size()));
    }
    bool ScanWhitespace() { return cs_lexer_scan_whitespace(&cursor); }
    int ScanNewLine() { return cs_lexer_scan_newline(&cursor); }
    void ScanNewLines() { cs_lexer_scan_newlines(&cursor); }
    void ScanLine(bool stopOnInvalid) { cs_lexer_scan_line(&cursor, stopOnInvalid); }
    bool ScanBlockComment(char16_t delimiter) { return cs_lexer_scan_block_comment(&cursor, delimiter); }
    bool ScanConflictBody(bool secondMarker) { return cs_lexer_scan_conflict_body(&cursor, secondMarker); }
    bool ScanDisabled(bool allowDirectives) { return cs_lexer_scan_disabled(&cursor, allowDirectives); }
    CsLexerTokenRoute SyntaxToken(int start, bool debugger, CsSyntaxKind &fixed) {
        return cs_lexer_syntax_token(&cursor, start, debugger, &fixed);
    }
    CsSyntaxKind ScanDirectiveToken() { return cs_lexer_scan_directive_token(&cursor); }
    CsLexerDirectiveTrivia DirectiveTrivia() const { return cs_lexer_directive_trivia(&cursor); }
    bool ScanNumber(bool debugger, void *context, void (*append)(void *, char16_t),
                    void (*invalidExponent)(void *), CsLexerNumber &result) {
        return cs_lexer_scan_number(&cursor, debugger, context, append, invalidExponent, &result);
    }
    bool ScanAsciiIdentifier(bool xmlAttribute) { return cs_lexer_scan_ascii_identifier(&cursor, xmlAttribute); }
    CsLexerStringPrefix StringPrefix() const { return cs_lexer_string_prefix(&cursor); }
    int ScanRun(char16_t character) { return cs_lexer_scan_run(&cursor, character); }
    void ScanIdentifier(bool debugger, const CsLexerIdentifierOps &ops, void *context, CsLexerIdentifier &result) {
        cs_lexer_scan_identifier(&cursor, debugger, &ops, context, &result);
    }
    void ScanSyntaxTrivia(bool trailing, bool allowDirectives, bool suppressDocs,
                          const CsLexerTriviaOps &ops, void *context) {
        cs_lexer_scan_syntax_trivia(&cursor, trailing, allowDirectives, suppressDocs, &ops, context);
    }
    bool RecoverUnexpected(bool escaped, int &badTokenCount) {
        return cs_lexer_recover_unexpected(&cursor, escaped, &badTokenCount);
    }
    bool ScanCrefIdentifier(bool first, const CsLexerCrefIdentifierOps &ops, void *context) {
        return cs_lexer_scan_cref_identifier(&cursor, first, &ops, context);
    }
    void ScanDirectiveTrivia(bool includeNewline, void *context, CsLexerDirectiveTrivia (*scan)(void *),
                             void (*append)(void *)) {
        cs_lexer_scan_directive_trivia(&cursor, includeNewline, context, scan, append);
    }
    void ScanLiteral(bool directive, const CsLexerLiteralOps &ops, void *context, CsLexerLiteral &result) {
        cs_lexer_scan_literal(&cursor, directive, &ops, context, &result);
    }
    CsLexerEscapeKind ScanEscape(char16_t &decoded) { return cs_lexer_scan_escape(&cursor, &decoded); }
    void ScanVerbatim(void (*append)(void *, char16_t), void *context, int &prefixWidth, CsLexerLiteral &result) {
        cs_lexer_scan_verbatim(&cursor, append, context, &prefixWidth, &result);
    }
    CsSyntaxKind ScanRawLiteral(bool directive) { return cs_lexer_scan_raw_literal(&cursor, directive); }
    void ScanInterpolated(bool interpolated, const CsLexerInterpolatedOps &ops, void *context,
                          CsLexerInterpolatedRanges &result) {
        cs_lexer_scan_interpolated(&cursor, interpolated, &ops, context, &result);
    }
    void ScanInterpolatedContent(CsLexerInterpolatedKind kind, int quotes, bool interpolated,
                                 const CsLexerInterpolatedContentOps &ops, void *context) {
        cs_lexer_scan_interpolated_content(&cursor, kind, quotes, interpolated, &ops, context);
    }
    void ScanInterpolatedBrace(CsLexerInterpolatedKind kind, int dollars, bool opening,
                               const CsLexerBraceOps &ops, void *context) {
        cs_lexer_scan_interpolated_brace(&cursor, kind, dollars, opening, &ops, context);
    }
    void ScanInterpolatedHole(CsLexerInterpolatedKind kind, char16_t ending, bool formatAllowed,
                              const CsLexerHoleOps &ops, void *context, int &colonStart, int &colonEnd) {
        cs_lexer_scan_interpolated_hole(&cursor, kind, ending, formatAllowed, &ops, context, &colonStart, &colonEnd);
    }
    bool IsUnicodeEscape() const { return cs_lexer_is_unicode_escape(&cursor); }
    char16_t ScanUnicodeEscape(bool peek, char16_t &surrogate, bool &invalid) {
        return cs_lexer_scan_unicode_escape(&cursor, peek, &surrogate, &invalid);
    }
    bool TryXmlEntity(char16_t &decoded, char16_t &surrogate) {
        return cs_lexer_try_xml_entity(&cursor, &decoded, &surrogate);
    }
    void ScanXmlEntity(CsLexerXmlEntity &entity) { cs_lexer_scan_xml_entity(&cursor, &entity); }
    void ScanXmlToken(CsLexerXmlTextMode mode, bool end, bool delimited, char16_t quote, CsLexerXmlToken &result) {
        cs_lexer_scan_xml_token(&cursor, mode, end, delimited, quote, &result);
    }
    CsSyntaxKind ScanXmlSection(CsLexerXmlTextMode mode, bool end, bool delimited) {
        return cs_lexer_scan_xml_section(&cursor, mode, end, delimited);
    }
    void ScanXmlExterior(CsLexerXmlLocation location, bool delimited, CsLexerXmlExterior &result) {
        cs_lexer_scan_xml_exterior(&cursor, location, delimited, &result);
    }
    void ScanXmlLeading(void *context, bool (*exterior)(void *), void (*whitespace)(void *, bool)) const {
        cs_lexer_scan_xml_leading(&cursor, context, exterior, whitespace);
    }
    bool MatchXml(char16_t expected) { return cs_lexer_xml_match(&cursor, expected); }
    void ScanCrefToken(bool end, char16_t quote, CsLexerCrefToken &result) {
        cs_lexer_scan_cref_token(&cursor, end, quote, &result);
    }
    CsLexerCrefRecovery RecoverCrefToken(char16_t decoded) { return cs_lexer_recover_cref_token(&cursor, decoded); }
    CsSyntaxKind ScanXmlCharacter(bool end, char16_t &character) {
        return cs_lexer_scan_xml_character(&cursor, end, &character);
    }
    Text GetText(int start, int length) const {
        return Text_().substr(static_cast<size_t>(start), static_cast<size_t>(length));
    }
    Text GetText(int start) const { return GetText(start, Position() - start); }

private:
    CsLexerCursor cursor{};

};

// --- Lexer (Lexer*.cs, AbstractLexer.cs) ---------------------------------------------------------------

class DirectiveParser;
class DocumentationCommentParser;

/** @brief System.Range over a text, as the interpolated-string scanner reports them. */
struct TextRange {
    int start = 0;
    int end = 0;
    int Length() const { return end - start; }
};

enum class SpecialType : uint8_t { None, System_Int32, System_UInt32, System_Int64, System_UInt64, System_Single,
                                   System_Double, System_Decimal };

class Lexer {
public:
    struct TokenInfo {
        SyntaxKind Kind = SyntaxKind::None;
        SyntaxKind ContextualKind = SyntaxKind::None;
        Text Text_;  // TokenInfo.Text
        bool HasText = false;  // Text != null
        SpecialType ValueKind = SpecialType::None;
        bool RequiresTextForXmlEntity = false;
        bool HasIdentifierEscapeSequence = false;
        Text StringValue;
        bool HasStringValue = false;  // StringValue != null
        char16_t CharValue = 0;
        int32_t IntValue = 0;
        uint32_t UintValue = 0;
        int64_t LongValue = 0;
        uint64_t UlongValue = 0;
        float FloatValue = 0;
        double DoubleValue = 0;
        double DecimalValue = 0;  // decimal, approximated (the range check is done exactly while scanning)
        bool IsVerbatim = false;
    };

    enum class InterpolatedStringKind {
        Normal = CS_LEXER_INTERPOLATED_NORMAL,
        Verbatim = CS_LEXER_INTERPOLATED_VERBATIM,
        SingleLineRaw = CS_LEXER_INTERPOLATED_SINGLE_RAW,
        MultiLineRaw = CS_LEXER_INTERPOLATED_MULTI_RAW,
    };

    struct Interpolation {
        TextRange OpenBraceRange;
        TextRange ColonRange;  // empty if there is no colon
        TextRange CloseBraceRange;  // empty if there was no close brace (an error)
        bool HasColon() const { return ColonRange.start != ColonRange.end; }
    };

    /** @param text the whole source (or a substring for an interpolation); must outlive the lexer's tokens. */
    explicit Lexer(Text text, bool allowPreprocessorDirectives = true, bool interpolationFollowedByColon = false);
    ~Lexer();
    Lexer(const Lexer &) = delete;
    Lexer &operator=(const Lexer &) = delete;

    GreenNode *Lex(LexerMode mode);
    /** @brief Lex(ref LexerMode mode): also updates `mode` to the lexer's mode afterwards. */
    GreenNode *LexRef(LexerMode &mode);
    DirectiveStack Directives() const { return _directives; }
    bool InterpolationFollowedByColon() const { return _interpolationFollowedByColon; }
    bool SuppressDocumentationCommentParse() const { return false; }  // DocumentationMode.Parse
    void Reset(int position, DirectiveStack directives) {
        TextWindow.Reset(position);
        _directives = std::move(directives);
    }
    /** @brief Leading / trailing trivia at the current position (LexSyntaxLeadingTrivia().Node). */
    GreenNode *LexSyntaxLeadingTrivia();
    GreenNode *LexSyntaxTrailingTrivia();
    GreenNode *LexEndOfDirectiveWithOptionalPreprocessingMessage();
    GreenNode *LexEndOfDirectiveWithOptionalContent(GreenNode *&content);
    void ScanInterpolatedOrRawStringLiteralTop(TokenInfo &info, bool isInterpolatedString,
                                               std::optional<SyntaxDiagnosticInfo> &error,
                                               InterpolatedStringKind &kind, TextRange &openQuoteRange,
                                               std::vector<Interpolation> *interpolations, TextRange &closeQuoteRange);
    bool TryScanXmlEntity(char16_t &ch, char16_t &surrogate);

    SlidingTextWindow TextWindow;

    // AbstractLexer.
protected:
    int LexemeStartPosition = 0;
    std::vector<SyntaxDiagnosticInfo> _errors;
    bool _hasErrors = false;  // _errors != null
    void Start() {
        LexemeStartPosition = TextWindow.Position();
        _errors.clear();
        _hasErrors = false;
    }
    bool HasErrors() const { return _hasErrors; }
    void AddError(int position, int width, ErrorCode code) { AddError(MakeError(position, width, code)); }
    void AddError(int position, int width, ErrorCode code, std::initializer_list<Text> args) {
        AddError(MakeError(position, width, code, args));
    }
    void AddError(ErrorCode code) { AddError(MakeError(code)); }
    void AddError(ErrorCode code, std::initializer_list<Text> args) { AddError(MakeError(code, args)); }
    void AddError(const std::optional<SyntaxDiagnosticInfo> &error) {
        if (error) AddError(*error);
    }
    void AddError(const SyntaxDiagnosticInfo &error) {
        _errors.push_back(error);
        _hasErrors = true;
    }
    SyntaxDiagnosticInfo MakeError(int position, int width, ErrorCode code) const;
    SyntaxDiagnosticInfo MakeError(int position, int width, ErrorCode code, std::initializer_list<Text> args) const;
    static SyntaxDiagnosticInfo MakeError(ErrorCode code);
    static SyntaxDiagnosticInfo MakeError(ErrorCode code, std::initializer_list<Text> args);
    int GetLexemeOffsetFromPosition(int position) const {
        return position >= LexemeStartPosition ? position - LexemeStartPosition : position;
    }
    Text GetNonInternedLexemeText() const { return TextWindow.GetText(LexemeStartPosition); }
    Text GetInternedLexemeText() const { return TextWindow.GetText(LexemeStartPosition); }
    int CurrentLexemeWidth() const { return TextWindow.Position() - LexemeStartPosition; }

    // Lexer state shared by the lexer's translation units.
    LexerMode _mode = LexerMode::None;
    std::u16string _builder;  // StringBuilder _builder
    std::u16string _identBuffer;
    DirectiveStack _directives;
    bool _allowPreprocessorDirectives = true;
    bool _interpolationFollowedByColon = false;
    int _badTokenCount = 0;
    std::unique_ptr<DocumentationCommentParser> _xmlParser;
    std::unique_ptr<DirectiveParser> _directiveParser;
    SyntaxListBuilder _leadingTriviaCache;
    SyntaxListBuilder _trailingTriviaCache;
    SyntaxListBuilder _directiveTriviaCache;  // null until first used

    static LexerMode ModeOf(LexerMode mode) { return mode & LexerMode::MaskLexMode; }
    bool ModeIs(LexerMode mode) const { return ModeOf(_mode) == mode; }
    static XmlDocCommentLocation LocationOf(LexerMode mode) {
        return static_cast<XmlDocCommentLocation>(static_cast<uint32_t>(mode & LexerMode::MaskXmlDocCommentLocation) >> 16);
    }
    bool LocationIs(XmlDocCommentLocation location) const { return LocationOf(_mode) == location; }
    void MutateLocation(XmlDocCommentLocation location) {
        _mode = _mode & ~LexerMode::MaskXmlDocCommentLocation;
        _mode = _mode | static_cast<LexerMode>(static_cast<uint32_t>(location) << 16);
    }
    static XmlDocCommentStyle StyleOf(LexerMode mode) {
        return static_cast<XmlDocCommentStyle>(static_cast<uint32_t>(mode & LexerMode::MaskXmlDocCommentStyle) >> 20);
    }
    bool StyleIs(XmlDocCommentStyle style) const { return StyleOf(_mode) == style; }
    bool InDocumentationComment() const;

    /** @brief Interns a string built by the lexer (arena copy, so tokens can keep it). */
    static Text Intern(const std::u16string &s) { return CurrentArena()->CopyText(s); }

    // The rest of the lexer's members, by translation unit:
#include "csharp_lexer_members.inc"   // Lexer.cs up to the XML doc-comment lexing (csharp_lexer.cpp)
#include "csharp_lexer_members2.inc"  // Lexer.cs XML/cref lexing, Lexer_StringLiteral.cs, Lexer_RawStringLiteral.cs
                                      // (csharp_lexer_xml.cpp, csharp_lexer_string.cpp)
    friend class DirectiveParser;
    friend class DocumentationCommentParser;
    friend class LanguageParser;
};

// --- SyntaxParser (SyntaxParser.cs) ------------------------------------------------------------------

/** @brief Thrown when parsing nests deeper than the stack allows (Roslyn's InsufficientExecutionStackException). */
struct InsufficientExecutionStack {};

/** @brief Roslyn's StackGuard.EnsureSufficientExecutionStack: throws InsufficientExecutionStack when deep. */
void EnsureSufficientExecutionStack(int recursionDepth);

class SyntaxParser {
public:
    virtual ~SyntaxParser();
    SyntaxParser(const SyntaxParser &) = delete;
    SyntaxParser &operator=(const SyntaxParser &) = delete;

    struct ResetPoint {
        int ResetCount = 0;
        LexerMode Mode = LexerMode::None;
        int Position = 0;
        GreenNode *PrevTokenTrailingTrivia = nullptr;
    };

protected:
    SyntaxParser(Lexer *lexer, LexerMode mode, bool allowModeReset);

    Lexer *lexer;

    void ReInitialize();
    bool IsIncremental() const { return false; }
    ResetPoint GetResetPoint();
    void Reset(ResetPoint &point);
    void Release(ResetPoint &point);
    bool IsScript() const { return false; }
    LexerMode Mode() const { return _mode; }
    void SetMode(LexerMode value);  // the C# Mode setter

    GreenNode *CurrentToken();
    GreenNode *PeekToken(int n);
    GreenNode *EatToken();
    GreenNode *TryEatToken(SyntaxKind kind);
    void ForceEndOfFile();
    GreenNode *EatToken(SyntaxKind kind);
    GreenNode *EatTokenWithPolicy(SyntaxKind kind, CsParserEatPolicy policy, bool contextual = false,
                                  ErrorCode code = ErrorCode::Void);
    GreenNode *EatTokenAsKind(SyntaxKind expected);
    GreenNode *CreateMissingToken(SyntaxKind expected, SyntaxKind actual);
    GreenNode *CreateMissingToken(SyntaxKind expected, ErrorCode code, bool reportError);
    GreenNode *EatToken(SyntaxKind kind, bool reportError);
    GreenNode *EatToken(SyntaxKind kind, ErrorCode code, bool reportError = true);
    GreenNode *EatTokenEvenWithIncorrectKind(SyntaxKind kind);
    GreenNode *EatTokenWithPrejudice(ErrorCode errorCode, std::initializer_list<Text> args = {});
    GreenNode *EatContextualToken(SyntaxKind kind, ErrorCode code);
    GreenNode *EatContextualToken(SyntaxKind kind);
    virtual SyntaxDiagnosticInfo GetExpectedTokenError(SyntaxKind expected, SyntaxKind actual, int offset, int width);
    virtual SyntaxDiagnosticInfo GetExpectedMissingNodeOrTokenError(GreenNode *missingNodeOrToken, SyntaxKind expected,
                                                                   SyntaxKind actual);
    static ErrorCode GetExpectedTokenErrorCode(SyntaxKind expected, SyntaxKind actual);

    /** @brief A copy of the node with `diagnostic` added (overridden by the doc-comment parser). */
    virtual GreenNode *WithAdditionalDiagnostics(GreenNode *node, const SyntaxDiagnosticInfo &diagnostic);
    GreenNode *AddError(GreenNode *node, ErrorCode code);
    GreenNode *AddError(GreenNode *nodeOrToken, ErrorCode code, std::initializer_list<Text> args);
    GreenNode *AddErrorAsWarning(GreenNode *node, ErrorCode code, std::initializer_list<Text> args = {});
    std::pair<int, int> GetDiagnosticSpanForMissingNodeOrToken(GreenNode *missingNodeOrToken);
    GreenNode *AddError(GreenNode *node, int offset, int length, ErrorCode code, std::initializer_list<Text> args = {});
    GreenNode *AddErrorToFirstToken(GreenNode *node, ErrorCode code, std::initializer_list<Text> args = {});
    GreenNode *AddErrorToLastToken(GreenNode *node, ErrorCode code);
    static void GetOffsetAndWidthForLastToken(GreenNode *node, int &offset, int &width);
    static SyntaxDiagnosticInfo MakeError(int offset, int width, ErrorCode code, std::initializer_list<Text> args = {});
    static SyntaxDiagnosticInfo MakeError(GreenNode *node, ErrorCode code, std::initializer_list<Text> args = {});
    static SyntaxDiagnosticInfo MakeError(ErrorCode code, std::initializer_list<Text> args = {});

    GreenNode *AddLeadingSkippedSyntax(GreenNode *node, GreenNode *skippedSyntax);
    void AddTrailingSkippedSyntax(SyntaxListBuilder list, GreenNode *skippedSyntax);
    GreenNode *AddTrailingSkippedSyntax(GreenNode *node, GreenNode *skippedSyntax);
    GreenNode *AddSkippedSyntax(GreenNode *target, GreenNode *skippedSyntax, bool trailing);
    static GreenNode *ConvertToKeyword(GreenNode *token);
    static GreenNode *ConvertToIdentifier(GreenNode *token);
    DirectiveStack Directives() const { return lexer->Directives(); }
    /** @brief Every feature is enabled (LanguageVersion.Preview): CheckFeatureAvailability returns the node. */
    static GreenNode *CheckFeatureAvailability(GreenNode *node, int /*feature*/ = 0, bool /*forceWarning*/ = false) {
        return node;
    }
    static bool IsFeatureEnabled(int /*feature*/ = 0) { return true; }
    bool IsMakingProgress(int &lastTokenPosition, bool assertIfFalse = true);
    int CurrentTokenPosition() const { return cs_parser_position(&_cursor); }

    /** @brief Helpers for diagnostic arguments: an integer, or a token's text. */
    static Text ArgInt(int64_t value);
    static Text ArgText(const std::u16string &s) { return CurrentArena()->CopyText(s); }
    /** @brief An enum value formatted as String.Format would (a SyntaxKind's name). */
    static Text ArgKind(SyntaxKind kind);

private:
    struct BlendedToken {
        GreenNode *Token = nullptr;
        // The Blender's state after this token (no old tree): where the lexer stood and what it had seen.
        int NewPosition = 0;
        DirectiveStack NewDirectives;
        LexerMode NewLexerDrivenMode = LexerMode::None;
    };
    struct BlenderState {
        int NewPosition = 0;
        DirectiveStack NewDirectives;
        LexerMode NewLexerDrivenMode = LexerMode::None;
    };

    BlendedToken ReadBlendedToken(const BlenderState &from, LexerMode mode);
    GreenNode *FetchCurrentToken();
    void AddNewToken();
    void MoveToNextToken();

    bool _allowModeReset = false;
    LexerMode _mode = LexerMode::None;
    GreenNode *_currentToken = nullptr;
    std::vector<GreenNode *> _lexedTokens;
    std::vector<BlendedToken> _blendedTokens;  // used when _allowModeReset
    BlenderState _firstBlender;
    GreenNode *_prevTokenTrailingTrivia = nullptr;
    CsParserCursor _cursor{};
};

// --- LanguageParser (LanguageParser*.cs) ----------------------------------------------------------------

/** @brief Symbols.DeclarationModifiers. */
enum class DeclarationModifiers : uint32_t {
    None = 0,
    Abstract = 1u << 0,
    Sealed = 1u << 1,
    Static = 1u << 2,
    New = 1u << 3,
    Public = 1u << 4,
    Protected = 1u << 5,
    Internal = 1u << 6,
    ProtectedInternal = 1u << 7,
    Private = 1u << 8,
    PrivateProtected = 1u << 9,
    ReadOnly = 1u << 10,
    Const = 1u << 11,
    Volatile = 1u << 12,
    Extern = 1u << 13,
    Partial = 1u << 14,
    Unsafe = 1u << 15,
    Fixed = 1u << 16,
    Virtual = 1u << 17,
    Override = 1u << 18,
    Indexer = 1u << 19,
    Async = 1u << 20,
    Ref = 1u << 21,
    Required = 1u << 22,
    Scoped = 1u << 23,
    File = 1u << 24,
    All = (1u << 25) - 1,
    Unset = 1u << 25,
    AccessibilityMask = PrivateProtected | Private | Protected | Internal | ProtectedInternal | Public,
};
CS_FLAGS_ENUM(DeclarationModifiers)

class LanguageParser : public SyntaxParser {
public:
    explicit LanguageParser(Lexer *lexer, LexerMode lexerMode = LexerMode::Syntax);
    ~LanguageParser() override;

    GreenNode *ParseCompilationUnit();

#include "csharp_parser_types.inc"  // the nested enums and structs (TerminatorState, ParseTypeMode, ...)

    // LanguageParser's own ResetPoint (base point plus the parser state it restores); it hides
    // SyntaxParser::ResetPoint inside LanguageParser, as the C# `new struct ResetPoint` does.
    struct ResetPoint {
        SyntaxParser::ResetPoint BaseResetPoint;
        TerminatorState TerminatorState_ = TerminatorState::EndOfFile;
        bool IsInAsync = false;
        bool IsInQuery = false;
        bool IsInFieldKeywordContext = false;
    };
    struct InterfaceCheckpoint {
        LanguageParser* parser;
        std::optional<ResetPoint> point;
    };
    // The members, by translation unit (each .inc declares what its .cpp defines):
#include "csharp_parser_members_a.inc"  // LanguageParser.cs: compilation unit .. type declarations
#include "csharp_parser_members_b.inc"  // LanguageParser.cs: members, accessors, parameters
#include "csharp_parser_members_c.inc"  // LanguageParser.cs: fields, variables, names and types
#include "csharp_parser_members_d.inc"  // LanguageParser.cs: statements
#include "csharp_parser_members_e.inc"  // LanguageParser.cs: expressions
#include "csharp_parser_members_f.inc"  // LanguageParser.cs: lambdas .. queries; _Patterns.cs; _InterpolatedString.cs

    // State (LanguageParser.cs, SyntaxFactoryContext.cs).
    SyntaxListPool _pool;
    int _recursionDepth = 0;
    TerminatorState _termState = TerminatorState::EndOfFile;
    struct SyntaxFactoryContext {
        bool IsInAsync = false;
        bool ForceConditionalAccessExpression = false;
        bool IsInQuery = false;
        bool IsInFieldKeywordContext = false;
    } _syntaxFactoryContext;
    bool IsInAsync() const { return _syntaxFactoryContext.IsInAsync; }
    void SetIsInAsync(bool v) { _syntaxFactoryContext.IsInAsync = v; }
    bool IsInQuery() const { return _syntaxFactoryContext.IsInQuery; }
    void SetIsInQuery(bool v) { _syntaxFactoryContext.IsInQuery = v; }
    bool IsInFieldKeywordContext() const { return _syntaxFactoryContext.IsInFieldKeywordContext; }
    void SetIsInFieldKeywordContext(bool v) { _syntaxFactoryContext.IsInFieldKeywordContext = v; }
    bool ForceConditionalAccessExpression() const { return _syntaxFactoryContext.ForceConditionalAccessExpression; }
    void SetForceConditionalAccessExpression(bool v) { _syntaxFactoryContext.ForceConditionalAccessExpression = v; }

    ResetPoint GetResetPoint();
    void Reset(ResetPoint &state);
    void Release(ResetPoint &state);

    /** @brief `using var rp = GetDisposableResetPoint(resetOnDispose)`: resets (if asked) and releases at scope end. */
    class DisposableResetPoint {
    public:
        DisposableResetPoint(LanguageParser *parser, bool resetOnDispose)
            : _languageParser(parser), _resetOnDispose(resetOnDispose), _resetPoint(parser->GetResetPoint()) {}
        ~DisposableResetPoint() {
            if (_resetOnDispose) Reset();
            _languageParser->Release(_resetPoint);
        }
        DisposableResetPoint(const DisposableResetPoint &) = delete;
        DisposableResetPoint &operator=(const DisposableResetPoint &) = delete;
        void Reset() { _languageParser->Reset(_resetPoint); }

    private:
        LanguageParser *_languageParser;
        bool _resetOnDispose;
        ResetPoint _resetPoint;
    };

    /** @brief `using var _ = new ParserSyntaxContextResetter(this, isInAsyncContext: ..., ...)`. */
    class ParserSyntaxContextResetter {
    public:
        ParserSyntaxContextResetter(LanguageParser *parser, std::optional<bool> isInAsyncContext = std::nullopt,
                                    std::optional<bool> isInQueryContext = std::nullopt,
                                    std::optional<bool> isInFieldKeywordContext = std::nullopt,
                                    std::optional<bool> forceConditionalAccessExpression = std::nullopt)
            : _parser(parser), _saved(parser->_syntaxFactoryContext) {
            if (isInAsyncContext) parser->_syntaxFactoryContext.IsInAsync = *isInAsyncContext;
            if (isInQueryContext) parser->_syntaxFactoryContext.IsInQuery = *isInQueryContext;
            if (isInFieldKeywordContext) parser->_syntaxFactoryContext.IsInFieldKeywordContext = *isInFieldKeywordContext;
            if (forceConditionalAccessExpression) {
                parser->_syntaxFactoryContext.ForceConditionalAccessExpression = *forceConditionalAccessExpression;
            }
        }
        ~ParserSyntaxContextResetter() { _parser->_syntaxFactoryContext = _saved; }
        ParserSyntaxContextResetter(const ParserSyntaxContextResetter &) = delete;
        ParserSyntaxContextResetter &operator=(const ParserSyntaxContextResetter &) = delete;

    private:
        LanguageParser *_parser;
        SyntaxFactoryContext _saved;
    };
};

// --- DirectiveParser (DirectiveParser.cs) ---------------------------------------------------------------

class DirectiveParser : public SyntaxParser {
public:
    explicit DirectiveParser(Lexer *lexer);
    void ReInitialize(DirectiveStack context);
    GreenNode *ParseDirective(bool isActive, bool endIsActive, bool isFollowingToken);

#include "csharp_directive_parser_members.inc"

    DirectiveStack _context;
};

// --- DocumentationCommentParser (DocumentationCommentParser.cs) ------------------------------------------

class DocumentationCommentParser : public SyntaxParser {
public:
    explicit DocumentationCommentParser(Lexer *lexer);
    void ReInitialize(LexerMode modeflags);
    GreenNode *ParseDocumentationComment(bool &isTerminated);

#include "csharp_doc_parser_members.inc"

    SyntaxListPool _pool;
    bool _isDelimited = false;
};

}  // namespace csharp

#endif  // MEP_CSHARP_PARSER_INTERNAL_H
