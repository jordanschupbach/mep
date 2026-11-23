; Highlight captures for Pascal (Free Pascal, Delphi), nvim-treesitter
; naming. mep's own, over tree-sitter-pascal's node names (its upstream
; highlights.scm is not used: it captures every identifier as @identifier
; last and guesses constants from their spelling).
;
; Pattern order is load-bearing: two captures over the same bytes resolve
; later-pattern-wins, so the broad rules come first and the narrower ones
; that should override them after. Pascal is case-insensitive: the grammar's
; keyword tokens match any case, and the builtin-name patterns below do too.

; ---- Names ------------------------------------------------------------------

(identifier) @variable

(declArg name: (identifier) @variable.parameter)
(exceptionHandler variable: (identifier) @variable.parameter)

(exprDot rhs: (identifier) @variable.member)
(declField name: (identifier) @variable.member)
(declProp name: (identifier) @property)
(declProp getter: (identifier) @variable.member)
(declProp setter: (identifier) @variable.member)
(recInitializerField name: (identifier) @variable.member)

(declConst name: (identifier) @constant)
(declEnumValue name: (identifier) @constant)
(caseLabel (identifier) @constant)

((identifier) @variable.builtin
 (#match? @variable.builtin "^([sS][eE][lL][fF]|[rR][eE][sS][uU][lL][tT])$"))

(moduleName (identifier) @module)

; ---- Types ------------------------------------------------------------------

(typeref (identifier) @type)
(typerefDot (identifier) @type)
(typerefTpl (identifier) @type)
(genericArg name: (identifier) @type.definition)
(genericDot lhs: (identifier) @type)

((typeref (identifier) @type.builtin)
 (#match? @type.builtin "^([iI][nN][tT][eE][gG][eE][rR]|[cC][aA][rR][dD][iI][nN][aA][lL]|[sS][hH][oO][rR][tT][iI][nN][tT]|[sS][mM][aA][lL][lL][iI][nN][tT]|[lL][oO][nN][gG][iI][nN][tT]|[iI][nN][tT]64|[bB][yY][tT][eE]|[wW][oO][rR][dD]|[lL][oO][nN][gG][wW][oO][rR][dD]|[dD][wW][oO][rR][dD]|[qQ][wW][oO][rR][dD]|[nN][aA][tT][iI][vV][eE][iI][nN][tT]|[nN][aA][tT][iI][vV][eE][uU][iI][nN][tT]|[pP][tT][rR][iI][nN][tT]|[pP][tT][rR][uU][iI][nN][tT]|[sS][iI][zZ][eE][iI][nN][tT]|[sS][iI][zZ][eE][uU][iI][nN][tT]|[iI][nN][tT]8|[iI][nN][tT]16|[iI][nN][tT]32|[uU][iI][nN][tT]8|[uU][iI][nN][tT]16|[uU][iI][nN][tT]32|[uU][iI][nN][tT]64|[rR][eE][aA][lL]|[sS][iI][nN][gG][lL][eE]|[dD][oO][uU][bB][lL][eE]|[eE][xX][tT][eE][nN][dD][eE][dD]|[cC][oO][mM][pP]|[cC][uU][rR][rR][eE][nN][cC][yY]|[bB][oO][oO][lL][eE][aA][nN]|[bB][yY][tT][eE][bB][oO][oO][lL]|[wW][oO][rR][dD][bB][oO][oO][lL]|[lL][oO][nN][gG][bB][oO][oO][lL]|[cC][hH][aA][rR]|[aA][nN][sS][iI][cC][hH][aA][rR]|[wW][iI][dD][eE][cC][hH][aA][rR]|[uU][nN][iI][cC][oO][dD][eE][cC][hH][aA][rR]|[sS][tT][rR][iI][nN][gG]|[aA][nN][sS][iI][sS][tT][rR][iI][nN][gG]|[wW][iI][dD][eE][sS][tT][rR][iI][nN][gG]|[uU][nN][iI][cC][oO][dD][eE][sS][tT][rR][iI][nN][gG]|[sS][hH][oO][rR][tT][sS][tT][rR][iI][nN][gG]|[rR][aA][wW][bB][yY][tT][eE][sS][tT][rR][iI][nN][gG]|[uU][tT][fF]8[sS][tT][rR][iI][nN][gG]|[pP][cC][hH][aA][rR]|[pP][aA][nN][sS][iI][cC][hH][aA][rR]|[pP][wW][iI][dD][eE][cC][hH][aA][rR]|[pP][oO][iI][nN][tT][eE][rR]|[tT][oO][bB][jJ][eE][cC][tT]|[tT][cC][lL][aA][sS][sS]|[vV][aA][rR][iI][aA][nN][tT]|[oO][lL][eE][vV][aA][rR][iI][aA][nN][tT]|[tT][eE][xX][tT]|[tT][eE][xX][tT][fF][iI][lL][eE]|[tT][bB][yY][tT][eE][sS]|[iI][iI][nN][tT][eE][rR][fF][aA][cC][eE]|[iI][uU][nN][kK][nN][oO][wW][nN])$"))

(declType name: (identifier) @type.definition)
(declType name: (genericTpl entity: (identifier) @type.definition))

; ---- Routines ---------------------------------------------------------------

(declProc name: (identifier) @function)
(declProc name: (genericTpl entity: (identifier) @function))
(declProc name: (genericDot rhs: (identifier) @function.method))
(declProc name: (genericDot rhs: (genericTpl entity: (identifier) @function.method)))
(declSection (declProc name: (identifier) @function.method))
(declClass (declProc name: (identifier) @function.method))
(declIntf (declProc name: (identifier) @function.method))
(declHelper (declProc name: (identifier) @function.method))

; A call written with parentheses, and a statement that is just a name (a
; procedure called without arguments).
(exprCall entity: (identifier) @function.call)
(exprCall entity: (exprTpl entity: (identifier) @function.call))
(exprCall entity: (exprDot rhs: (identifier) @function.method.call))
(exprCall entity: (exprDot rhs: (exprTpl entity: (identifier) @function.method.call)))
(statement (identifier) @function.call)
(statement (exprDot rhs: (identifier) @function.method.call))

((exprCall entity: (identifier) @function.builtin)
 (#match? @function.builtin "^([wW][rR][iI][tT][eE][lL][nN]|[wW][rR][iI][tT][eE]|[rR][eE][aA][dD][lL][nN]|[rR][eE][aA][dD]|[iI][nN][cC]|[dD][eE][cC]|[lL][eE][nN][gG][tT][hH]|[sS][eE][tT][lL][eE][nN][gG][tT][hH]|[hH][iI][gG][hH]|[lL][oO][wW]|[oO][rR][dD]|[cC][hH][rR]|[sS][iI][zZ][eE][oO][fF]|[aA][sS][sS][iI][gG][nN][eE][dD]|[eE][xX][iI][tT]|[bB][rR][eE][aA][kK]|[cC][oO][nN][tT][iI][nN][uU][eE]|[hH][aA][lL][tT]|[nN][eE][wW]|[dD][iI][sS][pP][oO][sS][eE]|[gG][eE][tT][mM][eE][mM]|[fF][rR][eE][eE][mM][eE][mM]|[cC][oO][pP][yY]|[dD][eE][lL][eE][tT][eE]|[iI][nN][sS][eE][rR][tT]|[pP][oO][sS]|[cC][oO][nN][cC][aA][tT]|[tT][rR][uU][nN][cC]|[rR][oO][uU][nN][dD]|[aA][bB][sS]|[sS][qQ][rR]|[sS][qQ][rR][tT]|[oO][dD][dD]|[sS][uU][cC][cC]|[pP][rR][eE][dD]|[iI][nN][cC][lL][uU][dD][eE]|[eE][xX][cC][lL][uU][dD][eE]|[fF][rR][eE][eE][aA][nN][dD][nN][iI][lL]|[aA][sS][sS][eE][rR][tT]|[tT][yY][pP][eE][iI][nN][fF][oO]|[dD][eE][fF][aA][uU][lL][tT])$"))
((statement (identifier) @function.builtin)
 (#match? @function.builtin "^([wW][rR][iI][tT][eE][lL][nN]|[wW][rR][iI][tT][eE]|[rR][eE][aA][dD][lL][nN]|[rR][eE][aA][dD]|[iI][nN][cC]|[dD][eE][cC]|[lL][eE][nN][gG][tT][hH]|[sS][eE][tT][lL][eE][nN][gG][tT][hH]|[hH][iI][gG][hH]|[lL][oO][wW]|[oO][rR][dD]|[cC][hH][rR]|[sS][iI][zZ][eE][oO][fF]|[aA][sS][sS][iI][gG][nN][eE][dD]|[eE][xX][iI][tT]|[bB][rR][eE][aA][kK]|[cC][oO][nN][tT][iI][nN][uU][eE]|[hH][aA][lL][tT]|[nN][eE][wW]|[dD][iI][sS][pP][oO][sS][eE]|[gG][eE][tT][mM][eE][mM]|[fF][rR][eE][eE][mM][eE][mM]|[cC][oO][pP][yY]|[dD][eE][lL][eE][tT][eE]|[iI][nN][sS][eE][rR][tT]|[pP][oO][sS]|[cC][oO][nN][cC][aA][tT]|[tT][rR][uU][nN][cC]|[rR][oO][uU][nN][dD]|[aA][bB][sS]|[sS][qQ][rR]|[sS][qQ][rR][tT]|[oO][dD][dD]|[sS][uU][cC][cC]|[pP][rR][eE][dD]|[iI][nN][cC][lL][uU][dD][eE]|[eE][xX][cC][lL][uU][dD][eE]|[fF][rR][eE][eE][aA][nN][dD][nN][iI][lL]|[aA][sS][sS][eE][rR][tT]|[tT][yY][pP][eE][iI][nN][fF][oO]|[dD][eE][fF][aA][uU][lL][tT])$"))

; `TFoo.Create(...)`: a constructor call by convention.
(exprCall entity: (exprDot rhs: (identifier) @constructor
 (#match? @constructor "^[cC][rR][eE][aA][tT][eE]$")))
(declProc (kConstructor) name: (identifier) @constructor)
(declProc (kConstructor) name: (genericDot rhs: (identifier) @constructor))
(declProc (kDestructor) name: (identifier) @constructor)
(declProc (kDestructor) name: (genericDot rhs: (identifier) @constructor))

(inherited (identifier) @function.method.call)

; ---- Literals ---------------------------------------------------------------

(literalNumber) @number
(literalString) @string
(literalChar) @string.escape
(guid) @string.special

[
  (kTrue)
  (kFalse)
] @boolean

(kNil) @constant.builtin

(caseLabel (literalNumber) @number)
(caseLabel (literalString) @string)

; ---- Keywords ---------------------------------------------------------------

[
  (kProgram)
  (kLibrary)
  (kUnit)
  (kInterface)
  (kImplementation)
  (kInitialization)
  (kFinalization)
  (kBegin)
  (kEnd)
  (kAsm)
  (kVar)
  (kThreadvar)
  (kConst)
  (kResourcestring)
  (kType)
  (kLabel)
  (kExports)
  (kAbsolute)
  (kProperty)
  (kRead)
  (kWrite)
  (kImplements)
  (kDefault)
  (kNodefault)
  (kStored)
  (kIndex)
  (kDispId)
  (kOf)
  (kHelper)
  (kGeneric)
  (kSpecialize)
  (kInherited)
  (kWith)
  (kGoto)
  (kReference)
  (kName)
  (kMessage)
  (kAlias)
  (kDelayed)
  (kNested)
] @keyword

(kUses) @keyword.import

[
  (kFunction)
  (kProcedure)
  (kConstructor)
  (kDestructor)
  (kOperator)
] @keyword.function

[
  (kClass)
  (kDispInterface)
  (kObject)
  (kRecord)
  (kObjcclass)
  (kObjccategory)
  (kObjcprotocol)
  (kArray)
  (kFile)
  (kString)
  (kSet)
  (kPacked)
] @keyword.type

(declIntf (kInterface) @keyword.type)

[
  (kPublished)
  (kPublic)
  (kProtected)
  (kPrivate)
  (kStrict)
  (kRequired)
  (kOptional)
  (kForward)
  (kStatic)
  (kVirtual)
  (kAbstract)
  (kSealed)
  (kDynamic)
  (kOverride)
  (kOverload)
  (kReintroduce)
  (kInline)
  (kStdcall)
  (kCdecl)
  (kCppdecl)
  (kPascal)
  (kRegister)
  (kMwpascal)
  (kExternal)
  (kDeprecated)
  (kExperimental)
  (kPlatform)
  (kUnimplemented)
  (kCvar)
  (kExport)
  (kFar)
  (kNear)
  (kSafecall)
  (kAssembler)
  (kNostackframe)
  (kInterrupt)
  (kNoreturn)
  (kIocheck)
  (kLocal)
  (kHardfloat)
  (kSoftfloat)
  (kMs_abi_default)
  (kMs_abi_cdecl)
  (kSaveregisters)
  (kSysv_abi_default)
  (kSysv_abi_cdecl)
  (kVectorcall)
  (kVarargs)
  (kWinapi)
  (kConstref)
  (kOut)
] @keyword.modifier

[
  (kIf)
  (kThen)
  (kElse)
  (kCase)
] @keyword.conditional

[
  (kFor)
  (kTo)
  (kDownto)
  (kDo)
  (kWhile)
  (kRepeat)
  (kUntil)
] @keyword.repeat

[
  (kTry)
  (kExcept)
  (kFinally)
  (kRaise)
  (kOn)
] @keyword.exception

[
  (kOr)
  (kXor)
  (kDiv)
  (kMod)
  (kAnd)
  (kShl)
  (kShr)
  (kNot)
  (kIs)
  (kAs)
  (kIn)
] @keyword.operator

((statement (identifier) @keyword.return)
 (#match? @keyword.return "^([eE][xX][iI][tT]|[bB][rR][eE][aA][kK]|[cC][oO][nN][tT][iI][nN][uU][eE])$"))
((exprCall entity: (identifier) @keyword.return)
 (#match? @keyword.return "^[eE][xX][iI][tT]$"))

; ---- Operators and punctuation ------------------------------------------------

[
  (kAdd)
  (kSub)
  (kMul)
  (kFdiv)
  (kAssign)
  (kAssignAdd)
  (kAssignSub)
  (kAssignMul)
  (kAssignDiv)
  (kEq)
  (kLt)
  (kLte)
  (kGt)
  (kGte)
  (kNeq)
  (kAt)
  (kHat)
] @operator

[
  "("
  ")"
  "["
  "]"
] @punctuation.bracket

[
  ";"
  ","
  ":"
  "."
  ".."
  (kDot)
  (kEndDot)
] @punctuation.delimiter

; ---- Comments and directives ------------------------------------------------

(comment) @comment

((comment) @comment.documentation
 (#match? @comment.documentation "^(///|[{][*][*]|[(][*][*])"))

(pp) @keyword.directive
