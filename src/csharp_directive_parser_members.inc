// DirectiveParser's members (DirectiveParser.cs), defined in csharp_directive_parser.cpp.
// Included inside `class DirectiveParser` (csharp_parser_internal.h).
private:

    GreenNode *ParseConditionalDirective(GreenNode *hash, GreenNode *keyword, bool isActive, bool endIsActive);
    GreenNode *ParseDefineOrUndefDirective(GreenNode *hash, GreenNode *keyword, bool isActive, bool isFollowingToken);
    GreenNode *ParseErrorOrWarningDirective(GreenNode *hash, GreenNode *keyword, bool isActive);
    static const CsDirectiveTokenOps &TokenOps();
    GreenNode *ParseLineDirective(GreenNode *hash, GreenNode *id, bool isActive);
    GreenNode *ParseScriptFileDirective(GreenNode *hash, GreenNode *keyword, bool isActive);
    GreenNode *ParseNullableDirective(GreenNode *hash, GreenNode *token, bool isActive);
    GreenNode *ParsePragmaDirective(GreenNode *hash, GreenNode *pragma, bool isActive);
    GreenNode *ParseShebangDirective(GreenNode *hash, GreenNode *exclamation, bool isActive);
    GreenNode *ParseIgnoredDirective(GreenNode *hash, GreenNode *colon, bool isActive, bool isFollowingToken);
    GreenNode *ParseEndOfDirectiveWithOptionalPreprocessingMessage();
    GreenNode *ParseEndOfDirective(bool ignoreErrors, bool afterPragma = false, bool afterLineNumber = false);
    GreenNode *ParseExpression();
    static GreenNode *TruncateIdentifier(GreenNode *identifier);
    bool EvaluateBool(GreenNode *expr);
    // Evaluate returns `object` in C#, but every value it can produce is a bool (bool literals' Token.Value,
    // IsDefined, comparisons), so `object.Equals` of two results is bool equality.

public:
