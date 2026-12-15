// LanguageParser members of translation unit E (LanguageParser.cs 11028-12893: ParseExpressionStatement ..
// ParseTupleExpressionTail), defined in csharp_parser_e_shim.cpp. Included inside class LanguageParser.

GreenNode *ParseExpressionStatement(SyntaxList attributes);
GreenNode *ParseExpressionStatement(SyntaxList attributes, GreenNode *expression);
GreenNode *ParseExpression();
GreenNode *ParseExpressionCore();
bool CanStartExpression();
bool IsPossibleExpression();
bool IsPossibleExpression(bool allowBinaryExpressions, bool allowAssignmentExpressions);
static Precedence GetPrecedence(SyntaxKind op);
static bool IsExpectedBinaryOperator(SyntaxKind kind);
static bool IsExpectedAssignmentOperator(SyntaxKind kind);
bool IsPossibleAwaitExpressionStatement();
bool IsAwaitExpression();
GreenNode *ParseSubExpression(Precedence precedence);
GreenNode *ParseSubExpressionCore(Precedence precedence);
GreenNode *ParseConditionalExpressionTail(GreenNode *leftOperand);
GreenNode *ParseExpressionContinued(GreenNode *unaryOrPrimaryExpression, Precedence precedence);
/** @brief Returns (operatorTokenKind, operatorExpressionKind). */
std::pair<SyntaxKind, SyntaxKind> GetExpressionOperatorTokenKindAndExpressionKind();
GreenNode *EatExpressionOperatorToken(SyntaxKind operatorTokenKind);
GreenNode *ParseAssignmentExpression(SyntaxKind operatorExpressionKind, GreenNode *leftOperand, GreenNode *operatorToken);
bool IsAtDotDotToken();
GreenNode *EatDotDotToken();
GreenNode *ParseDeclarationExpression(ParseTypeMode mode, bool isScoped);
GreenNode *ParseThrowExpression();
GreenNode *ParseIsExpression(GreenNode *leftOperand, GreenNode *opToken);
GreenNode *ParsePrimaryExpression(Precedence precedence);
bool IsPossibleDeconstructionLeft(Precedence precedence);
bool IsPossibleAnonymousMethodExpression();
bool TryParseConditionalAccessExpression(GreenNode *primaryExpression, GreenNode *&conditionalAccessExpression);
GreenNode *ParseParenthesizedArgumentList();
GreenNode *ParseBracketedArgumentList();
GreenNode *ParseArgumentList(bool indexer);
bool IsEndOfArgumentList();
bool IsPossibleArgumentExpression();
GreenNode *ParseArgumentExpression(bool isIndexer);
bool ScanParenthesizedLambda(Precedence precedence);
bool ScanImplicitlyTypedLambdaOrSimpleExplicitlyTypedParenthesizedLambda(Precedence precedence);
bool ScanExplicitlyTypedLambda(Precedence precedence);
GreenNode *ParseCastOrParenExpressionOrTuple();
