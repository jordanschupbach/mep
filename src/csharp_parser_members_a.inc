// LanguageParser members of unit A (LanguageParser.cs lines 1-2380), defined in csharp_parser_a.cpp.
// Included inside class LanguageParser (csharp_parser_internal.h). The constructor, destructor and
// ParseCompilationUnit() are declared in the header itself.

static bool IsSomeWord(SyntaxKind kind);
bool IsTerminator();
GreenNode *ParseCompilationUnitCore();
/** @brief ParseWithStackGuard<TNode>: runs parseFunc; on InsufficientExecutionStack, createEmptyNodeFunc's node
 *         carrying the whole text as skipped text plus ERR_InsufficientStack. */
GreenNode *ParseWithStackGuard(const ParseElementFn &parseFunc, const ParseElementFn &createEmptyNodeFunc);
GreenNode *CreateForGlobalFailure(int position, GreenNode *node);
GreenNode *ParseNamespaceDeclaration(SyntaxList attributeLists, SyntaxListBuilder modifiers);
GreenNode *ParseNamespaceDeclarationCore(SyntaxList attributeLists, SyntaxListBuilder modifiers);
static bool IsTypeModifierOrTypeKeyword(SyntaxKind kind);
void AddSkippedNamespaceText(GreenNode *&openBraceOrSemicolon, NamespaceBodyBuilder &body,
                             SyntaxListBuilder &initialBadNodes, GreenNode *skippedSyntax);
void ParseNamespaceBody(GreenNode *&openBraceOrSemicolon, NamespaceBodyBuilder &body,
                        SyntaxListBuilder &initialBadNodes, SyntaxKind parentKind);
void ParseNamespaceBodyWorker(GreenNode *&openBraceOrSemicolon, NamespaceBodyBuilder &body,
                              SyntaxListBuilder &initialBadNodes, SyntaxKind parentKind,
                              bool &sawMemberDeclarationOnlyValidWithinTypeDeclaration);
static void AddIncompleteMembers(SyntaxListBuilder &incompleteMembers, NamespaceBodyBuilder &body);
void ReduceIncompleteMembers(SyntaxListBuilder &incompleteMembers, GreenNode *&openBraceOrSemicolon,
                             NamespaceBodyBuilder &body, SyntaxListBuilder &initialBadNodes);
bool IsPossibleNamespaceMemberDeclaration();
bool IsNamespaceMemberStartOrStop();
GreenNode *ParseNamespaceContainer(SyntaxList attributes, SyntaxListBuilder modifiers, bool compilationUnit);
static const CsUsingParserOps& UsingParserOps();
GreenNode *ParseNameEquals();
GreenNode *ParseUsingDirective();
bool IsPossibleGlobalAttributeDeclaration();
static const CsAttributeParserOps& AttributeParserOps();
bool IsPossibleAttributeDeclaration();
SyntaxList ParseAttributeDeclarations(bool inExpressionContext);
bool IsAttributeDeclarationTerminator();
GreenNode *TryParseAttributeDeclaration(bool inExpressionContext);
bool IsPossibleAttribute();
GreenNode *ParseAttribute();
bool IsPossibleAttributeArgument();
GreenNode *ParseAttributeArgument();
static DeclarationModifiers GetModifierExcludingScoped(GreenNode *token);
static DeclarationModifiers GetModifierExcludingScoped(SyntaxKind kind, SyntaxKind contextualKind);
void ParseModifiers(SyntaxListBuilder tokens, bool forAccessors, bool forTopLevelStatements,
                    bool &isPossibleTypeDeclaration);
bool ShouldContextualKeywordBeTreatedAsModifier(bool parsingStatementNotDeclaration);
static const CsModifierParserOps& ModifierParserOps();
bool IsPartialType();
bool IsPartialMember();
bool IsPossibleMemberName();
GreenNode *ParseTypeDeclaration(SyntaxList attributes, SyntaxListBuilder modifiers);
GreenNode *ParseMainTypeDeclaration(SyntaxList attributes, SyntaxListBuilder modifiers);
static const CsTypeBodyOps& TypeBodyOps();
void SkipBadMemberListTokens(GreenNode *&previousNode);
bool IsPossibleMemberStartOrStop();
bool IsPossibleAggregateClauseStartOrStop();
static const CsConstraintParserOps& ConstraintParserOps();
GreenNode *ParseBaseList();
bool IsCurrentTokenWhereOfConstraintClause();
void ParseTypeParameterConstraintClauses(SyntaxListBuilder list);
bool IsPossibleTypeParameterConstraint();
bool IsPossibleMemberStart();
