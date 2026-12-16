#ifndef MEP_JS_PARSE_H
#define MEP_JS_PARSE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/str.h"

// The JavaScript parser behind mep-js-lsp and mep's JS/TS formatter: a C
// port of acorn 8.15.0 (MIT, Marijn Haverbeke, Ingvar Stepanyan and
// contributors) plus acorn-jsx 5.3.2 (MIT) for JSX. Same tokenizer, same
// parser decisions, same ESTree tree, same error messages at the same
// positions -- tools/js_parse_check.py runs acorn itself over a 2,000-file
// corpus (and damaged copies of it) and compares the two tree for tree.
//
// What it takes (JsParseOptions): ecmaVersion "latest" (acorn's 1e8; the year
// numbers 2015..2026 or 3/5/6.. work too), sourceType script or module,
// hashbang lines, JSX on or off.
//
// What it gives (JsParseResult):
//   - program: an ESTree tree of arena-allocated JsNodes (see JsNode below for
//     where each ESTree field lives),
//   - comments: acorn's onComment array (Block/Line, value, range),
//   - tokens (JsParseOptions.tokens): acorn's onToken stream,
//   - errors: errors[0] is acorn's SyntaxError -- the message without the
//     " (line:col)" suffix, its position, acorn's raisedAt -- and later
//     entries are whatever the recovery ran into after it.
//
// Positions. Every node, comment and token carries three views of where
// it is:
//   start/end     byte offsets into the UTF-8 source (what mep's buffers use);
//   ustart/uend   UTF-16 code-unit offsets -- acorn's own start/end, which
//                 is what JavaScript tools and the acorn JSON compare with;
//   loc           acorn's {line, column}: line 1-based, column 0-based in
//                 UTF-16 code units since the last line break (\n, \r\n,
//                 \r, U+2028, U+2029). That is also LSP's default
//                 position encoding, so loc maps straight onto LSP Ranges.
// The source is decoded as WHATWG UTF-8 (what node's readFileSync(f,
// 'utf8') does): an invalid byte sequence becomes one U+FFFD.
//
// Strings (names, raw text, string values, comment text) are UTF-8 views
// into the result's arena. A lone surrogate in a string value (from
// "\ud800") is kept as its 3-byte generalized-UTF-8 (WTF-8) form.
//
// Error tolerance. acorn stops at the first error. This parser records it
// (that one is authoritative: same message, same position as acorn) and
// then keeps going so an editor still gets a tree for the rest of the
// file:
//   - errors acorn raises with raiseRecoverable (reserved words, duplicate
//     declarations, bad escapes in templates, invalid regexps, ...) are
//     recorded and parsing continues in place, as acorn-loose does;
//   - any other error drops the statement (or class member) it happened
//     in: parser state is rolled back to where that statement began, the
//     tokens are skipped to a resynchronisation point (a `;` or the
//     block's `}` at the statement's own bracket depth, a line that starts
//     a statement at or left of the failed statement's column, or -- when
//     brackets went missing -- a word at that column after a token that
//     ends an expression) and parsing resumes there;
//   - after an error inside a block, a statement keyword starting a line
//     at or left of the indentation of the block's `{` line closes the
//     block (its `}` is probably the thing that went missing).
// Recovery happens in every statement list (program, block, function
// body, switch case, static block) and in class bodies. Nesting deeper than
// JsParseOptions.max_depth is reported ("Too deeply nested") instead of
// overflowing the stack.
//
// TypeScript (JsParseOptions.typescript). The parser itself is JsParser in
// js_parse_parser.h, whose parse functions are the same methods acorn
// has, and the ones acorn plugins override go through a table of function
// pointers (JspVt). JSX is a "subclass"
// (the jsxp_ table) overriding readToken, updateContext and parseExprAtom
// exactly as acorn-jsx does; TypeScript is the tsp_ table (js_parse_ts.h) on
// top of the JSX one, overriding the same way acorn-typescript does, but making
// the decisions TypeScript 5.9's own parser (parser.ts) makes: what it
// accepts, where it reports the first syntax error (acorn's message style),
// how `<` / `(` arrow ambiguities and JSX vs `<T>x` resolve. Its trees use
// typescript-estree's node names and shapes (JSPARSE_TS_NODE_TYPES and the
// "TypeScript fields" at JsNode). tools/js_parse_ts_check.py compares it with
// ts.createSourceFile's parseDiagnostics and typescript-estree's trees.
// Token types and token contexts are objects compared by address (as in
// acorn), so a dialect can add its own.

// JsNode, JsNodeList, JsPos, JsComment, JsToken and JsParseOptions are
// plain C structs: fields are StrView and plain uint8_t enums.

// Every ESTree node type acorn and acorn-jsx produce, in one list so the
// enum, the names and the JSON writer stay in step.
#define JSPARSE_NODE_TYPES(X)                                                                                  \
    X(Program) X(Identifier) X(PrivateIdentifier) X(Literal) X(ExpressionStatement) X(BlockStatement)          \
    X(EmptyStatement) X(DebuggerStatement) X(WithStatement) X(ReturnStatement) X(LabeledStatement)             \
    X(BreakStatement) X(ContinueStatement) X(IfStatement) X(SwitchStatement) X(SwitchCase) X(ThrowStatement)  \
    X(TryStatement) X(CatchClause) X(WhileStatement) X(DoWhileStatement) X(ForStatement) X(ForInStatement)     \
    X(ForOfStatement) X(FunctionDeclaration) X(VariableDeclaration) X(VariableDeclarator) X(ThisExpression)    \
    X(Super) X(ArrayExpression) X(ObjectExpression) X(Property) X(FunctionExpression)                          \
    X(ArrowFunctionExpression) X(UnaryExpression) X(UpdateExpression) X(BinaryExpression)                      \
    X(LogicalExpression) X(AssignmentExpression) X(ConditionalExpression) X(CallExpression) X(NewExpression)   \
    X(SequenceExpression) X(YieldExpression) X(AwaitExpression) X(TemplateLiteral)                             \
    X(TaggedTemplateExpression) X(TemplateElement) X(ClassDeclaration) X(ClassExpression) X(ClassBody)         \
    X(MethodDefinition) X(PropertyDefinition) X(StaticBlock) X(MetaProperty) X(ImportExpression)               \
    X(ChainExpression) X(MemberExpression) X(ParenthesizedExpression) X(ObjectPattern) X(ArrayPattern)        \
    X(RestElement) X(AssignmentPattern) X(SpreadElement) X(ImportDeclaration) X(ImportSpecifier)               \
    X(ImportDefaultSpecifier) X(ImportNamespaceSpecifier) X(ImportAttribute) X(ExportNamedDeclaration)         \
    X(ExportDefaultDeclaration) X(ExportAllDeclaration) X(ExportSpecifier) X(JSXElement) X(JSXFragment)        \
    X(JSXOpeningElement) X(JSXClosingElement) X(JSXOpeningFragment) X(JSXClosingFragment) X(JSXAttribute)      \
    X(JSXSpreadAttribute) X(JSXIdentifier) X(JSXNamespacedName) X(JSXMemberExpression)                         \
    X(JSXExpressionContainer) X(JSXEmptyExpression) X(JSXText)

// The TypeScript node types (JsParseOptions.typescript), typescript-estree's
// names and shapes (what Prettier's TS printer and typescript-eslint use).
// Decorator and AccessorProperty are ESTree proposals typescript-estree
// emits as such; JSXSpreadChild (`<a>{...xs}</a>`, which acorn-jsx rejects)
// comes from TSX only. The TSJSDoc* types are JSDoc type syntax tsc's parser
// accepts in .ts too (`*`, `?`, `?T`/`T?`, `!T`/`T!`, `function(T=): U`; its
// checker rejects them): typescript-estree's TSJSDocAllType / UnknownType /
// NullableType / NonNullableType (typeAnnotation: a TSTypeAnnotation around
// the type, postfix: JS_TS_POSTFIX), plus two typescript-estree has no node
// for -- TSJSDocFunctionType (params: types, a `this:`/`new:` one as a
// TSNamedTupleMember, `...T` a TSRestType, `T=` a TSJSDocOptionalType;
// returnType) and TSJSDocOptionalType (typeAnnotation as above).
// See "TypeScript fields" at JsNode for where each field is.
#define JSPARSE_TS_NODE_TYPES(X)                                                                               \
    X(Decorator) X(AccessorProperty) X(TSTypeAnnotation) X(TSTypeParameterDeclaration) X(TSTypeParameter)      \
    X(TSTypeParameterInstantiation) X(TSAnyKeyword) X(TSUnknownKeyword) X(TSNumberKeyword) X(TSObjectKeyword)  \
    X(TSBooleanKeyword) X(TSBigIntKeyword) X(TSStringKeyword) X(TSSymbolKeyword) X(TSVoidKeyword)              \
    X(TSUndefinedKeyword) X(TSNullKeyword) X(TSNeverKeyword) X(TSIntrinsicKeyword) X(TSThisType)               \
    X(TSTypeReference) X(TSQualifiedName) X(TSArrayType) X(TSTupleType) X(TSNamedTupleMember) X(TSOptionalType) \
    X(TSRestType) X(TSUnionType) X(TSIntersectionType) X(TSFunctionType) X(TSConstructorType) X(TSTypeLiteral)  \
    X(TSPropertySignature) X(TSMethodSignature) X(TSIndexSignature) X(TSCallSignatureDeclaration)              \
    X(TSConstructSignatureDeclaration) X(TSTypeOperator) X(TSIndexedAccessType) X(TSConditionalType)          \
    X(TSInferType) X(TSMappedType) X(TSLiteralType) X(TSTemplateLiteralType) X(TSTypeQuery) X(TSImportType)    \
    X(TSTypePredicate) X(TSInterfaceDeclaration) X(TSInterfaceBody) X(TSInterfaceHeritage) X(TSClassImplements) \
    X(TSTypeAliasDeclaration) X(TSEnumDeclaration) X(TSEnumBody) X(TSEnumMember) X(TSModuleDeclaration)         \
    X(TSModuleBlock) X(TSDeclareFunction) X(TSEmptyBodyFunctionExpression) X(TSAbstractMethodDefinition)       \
    X(TSAbstractPropertyDefinition) X(TSAbstractAccessorProperty) X(TSParameterProperty) X(TSAsExpression)      \
    X(TSSatisfiesExpression) X(TSNonNullExpression) X(TSTypeAssertion) X(TSInstantiationExpression)            \
    X(TSImportEqualsDeclaration) X(TSExternalModuleReference) X(TSExportAssignment)                            \
    X(TSNamespaceExportDeclaration) X(JSXSpreadChild) X(TSJSDocAllType) X(TSJSDocUnknownType)                \
    X(TSJSDocNullableType) X(TSJSDocNonNullableType) X(TSJSDocOptionalType) X(TSJSDocFunctionType)



typedef enum JsNodeType {
    JSN_None,  // a node that was started but never finished (only seen mid-parse)
#define JSPARSE_C_ENUM_ITEM(n) JSN_##n,
    JSPARSE_NODE_TYPES(JSPARSE_C_ENUM_ITEM)
    JSPARSE_TS_NODE_TYPES(JSPARSE_C_ENUM_ITEM)
#undef JSPARSE_C_ENUM_ITEM
    JSN_Count_
} JsNodeType;

/** @brief "Identifier", ...; "None" for JSN_None and out-of-range values. */
const char *js_node_type_name(int t);

typedef struct JsPos {
    uint32_t line /* default: 1 */;    // 1-based
    uint32_t column /* default: 0 */;  // 0-based, UTF-16 code units (acorn's)
} JsPos;

typedef struct JsNode JsNode;

// A run of child nodes in the arena. Items can be null (array holes:
// `[a, , b]`).
typedef struct JsNodeList {
    JsNode **items /* default: nullptr */;
    uint32_t count /* default: 0 */;
} JsNodeList;

typedef enum JsLitKind {
    JS_LIT_NONE,
    JS_LIT_NULL,
    JS_LIT_BOOL,
    JS_LIT_NUMBER,
    JS_LIT_STRING,
    JS_LIT_REGEXP,
    JS_LIT_BIGINT
} JsLitKind;

// JsNode.flags bits.
enum {
    JS_FLAG_COMPUTED = 1u << 0,       // MemberExpression, Property, MethodDefinition, PropertyDefinition
    JS_FLAG_OPTIONAL = 1u << 1,       // MemberExpression, CallExpression (`?.`)
    JS_FLAG_STATIC = 1u << 2,         // MethodDefinition, PropertyDefinition
    JS_FLAG_GENERATOR = 1u << 3,      // functions
    JS_FLAG_ASYNC = 1u << 4,          // functions
    JS_FLAG_EXPRESSION = 1u << 5,     // functions: arrow with an expression body
    JS_FLAG_SHORTHAND = 1u << 6,      // Property
    JS_FLAG_METHOD = 1u << 7,         // Property
    JS_FLAG_PREFIX = 1u << 8,         // UnaryExpression, UpdateExpression
    JS_FLAG_DELEGATE = 1u << 9,       // YieldExpression (`yield*`)
    JS_FLAG_SELF_CLOSING = 1u << 10,  // JSXOpeningElement / JSXOpeningFragment
    JS_FLAG_TAIL = 1u << 11,          // TemplateElement
    JS_FLAG_AWAIT = 1u << 12,         // ForOfStatement (`for await`)
    JS_FLAG_HAS_DIRECTIVE = 1u << 13, // ExpressionStatement: `directive` is present
    JS_FLAG_HAS_COOKED = 1u << 14,    // TemplateElement: cooked is a string (else null)
    JS_FLAG_BOOL_VALUE = 1u << 15,    // Literal true
    JS_FLAG_HAS_NAME = 1u << 16,      // JSXOpening/ClosingElement have a `name`
    JS_FLAG_HAS_OPTIONS = 1u << 17,   // ImportExpression: the `options` key is present
};

// JsNode.tsflags bits (TypeScript; see "TypeScript fields" at JsNode).
enum {
    JS_TS_OPTIONAL = 1u << 0,        // `optional`: Identifier/patterns (`a?`), class members and signatures
                                     // (`m?()`), TSNamedTupleMember, TSMappedType (`]?:`)
    JS_TS_DEFINITE = 1u << 1,        // `definite`: VariableDeclarator / PropertyDefinition `x!: T`
    JS_TS_DECLARE = 1u << 2,         // `declare`: declarations, PropertyDefinition
    JS_TS_ABSTRACT = 1u << 3,        // `abstract`: ClassDeclaration/Expression, TSConstructorType
    JS_TS_READONLY = 1u << 4,        // `readonly`: properties, signatures, TSParameterProperty, TSMappedType
    JS_TS_OVERRIDE = 1u << 5,        // `override`: class members, TSParameterProperty
    JS_TS_CONST = 1u << 6,           // `const`: TSEnumDeclaration, TSTypeParameter
    JS_TS_IN = 1u << 7,              // `in`: TSTypeParameter
    JS_TS_OUT = 1u << 8,             // `out`: TSTypeParameter
    JS_TS_ASSERTS = 1u << 9,         // `asserts`: TSTypePredicate
    JS_TS_TYPE_ONLY = 1u << 10,      // importKind/exportKind "type" (else "value"): Import/Export
                                     // declarations and specifiers, TSImportEqualsDeclaration
    JS_TS_GLOBAL = 1u << 11,         // `global`: TSModuleDeclaration (`declare global {}`)
    JS_TS_MAPPED_PLUS = 1u << 12,    // TSMappedType: `optional` is "+" (with JS_TS_OPTIONAL)
    JS_TS_MAPPED_MINUS = 1u << 13,   // TSMappedType: `optional` is "-" (with JS_TS_OPTIONAL)
    JS_TS_READONLY_PLUS = 1u << 14,  // TSMappedType: `readonly` is "+" (with JS_TS_READONLY)
    JS_TS_READONLY_MINUS = 1u << 15, // TSMappedType: `readonly` is "-" (with JS_TS_READONLY)
    JS_TS_STATIC = 1u << 16,         // `static` on TSParameterProperty / TSIndexSignature / signatures
    JS_TS_POSTFIX = 1u << 17,        // `postfix`: TSJSDocNullableType / TSJSDocNonNullableType (`T?`, `T!`)
};

// One ESTree node. Child nodes live in four slots (kid) and two lists
// (list), and each ESTree field name always maps to the same slot (so
// jn_left(node) means the same slot whatever
// the node type is):
//
//   kid[0]  id left test object callee key block discriminant tag label
//           argument expression meta openingElement/openingFragment local
//           param declaration name(JSX attribute/element/namespaced name)
//   kid[1]  init right consequent property value handler quasi superClass
//           source closingElement/closingFragment namespace
//   kid[2]  update alternate finalizer options exported imported
//   kid[3]  body (when it is a single node)
//   list[0] body (when it is a list: Program, BlockStatement, ClassBody,
//           StaticBlock) params elements properties arguments quasis
//           declarations cases consequent(SwitchCase) specifiers children
//   list[1] expressions attributes
//
// Scalars:
//   str   name (Identifier, PrivateIdentifier, JSXIdentifier), raw
//         (Literal, JSXText, TemplateElement value.raw), directive
//         (ExpressionStatement, with kFlagHasDirective)
//   str2  string value (Literal string, JSXText), regex pattern, bigint
//         digits (decimal, as acorn's `bigint`), TemplateElement cooked
//   str3  regex flags
//   num   number value (Literal number)
//   op    operator ("+", "+=", "typeof", ...)
//   kind  "var" "let" "const" "using" "await using" (VariableDeclaration),
//         "init" "get" "set" (Property), "constructor" "method" "get" "set"
//         (MethodDefinition), "script"/"module" (Program sourceType)
//
// A shorthand property `{a}` has key and value as two separate nodes over
// the same range (acorn copies the key).
//
// TypeScript fields (JsParseOptions.typescript; typescript-estree's names). The
// four TS slots and two TS lists hold the fields TS adds to JS nodes and
// that TS nodes share:
//
//   ts[0]     typeAnnotation (Identifier and patterns, PropertyDefinition and
//             friends, TSPropertySignature, TSIndexSignature, TSTypeAnnotation,
//             TSAs/Satisfies/TypeAssertion, TSTypePredicate, TSTypeAliasDeclaration,
//             TSMappedType, TSOptionalType, TSRestType, TSTypeOperator)
//   ts[1]     typeParameters (functions, classes, interfaces, type aliases,
//             signatures, function/constructor types)
//   ts[2]     returnType (functions, signatures, function/constructor types)
//   ts[3]     typeArguments (Call/New/TaggedTemplate, JSXOpeningElement,
//             TSTypeReference, TSTypeQuery, TSImportType, TSInstantiationExpression,
//             TSInterfaceHeritage, TSClassImplements) and a class's
//             superTypeArguments
//   tslist[0] decorators (classes, class members, parameters)
//   tslist[1] implements (classes)
//   tsflags   JS_TS_* bits above; accessibility "public"/"protected"/"private"
//
// TS node types put their other fields in the JS slots:
//
//   kid[0]  typeName (TSTypeReference) left (TSQualifiedName) label
//           (TSNamedTupleMember) objectType checkType
//           typeParameter (TSInferType) literal (TSLiteralType) exprName
//           (TSTypeQuery) parameterName (TSTypePredicate) name (TSTypeParameter)
//           id key expression parameter (TSParameterProperty) qualifier
//           (TSImportType)
//   kid[1]  right (TSQualifiedName) elementType (TSArrayType,
//           TSNamedTupleMember) indexType
//           extendsType constraint (TSTypeParameter, TSMappedType) initializer
//           (TSEnumMember) moduleReference source (TSImportType)
//   kid[2]  trueType default (TSTypeParameter) nameType (TSMappedType) options
//           (TSImportType)
//   kid[3]  falseType body (TSInterfaceDeclaration, TSEnumDeclaration,
//           TSModuleDeclaration)
//   list[0] params (type parameter lists, signatures, function types) types
//           (union/intersection) elementTypes members (TSTypeLiteral, TSEnumBody)
//           body (TSInterfaceBody, TSModuleBlock) extends (TSInterfaceDeclaration)
//           quasis (TSTemplateLiteralType) parameters (TSIndexSignature)
//   list[1] types (TSTemplateLiteralType)
//   kind    "method"/"get"/"set" (TSMethodSignature), "global"/"module"/
//           "namespace" (TSModuleDeclaration)
//   op      operator "keyof"/"unique"/"readonly" (TSTypeOperator)
//   flags   JS_FLAG_COMPUTED, JS_FLAG_STATIC as for the JS member nodes
struct JsNode {
    uint8_t type /* default: jsparse::NodeType::None */;  // JsNodeType
    uint8_t lit /* default: jsparse::LitKind::None */;    // JsLitKind
    uint32_t flags /* default: 0 */;
    uint32_t start /* default: 0 */, end /* default: 0 */;    // byte offsets
    uint32_t ustart /* default: 0 */, uend /* default: 0 */;  // UTF-16 offsets (acorn's start/end)
    JsPos loc_start, loc_end;
    JsNode *kid[4] /* default: {nullptr, nullptr, nullptr, nullptr} */;
    JsNodeList list[2];
    StrView str, str2, str3, op, kind;
    double num /* default: 0 */;
    // TypeScript (see above); null/empty/zero in JS trees.
    JsNode *ts[4] /* default: {nullptr, nullptr, nullptr, nullptr} */;
    JsNodeList tslist[2];
    uint32_t tsflags /* default: 0 */;
    StrView accessibility;
};

// The C accessors (named after the old C++ view's members), as lvalue
// macros (jn_left(n) = x assigns); jn_has(n, JS_FLAG_X), jn_has_ts(n, JS_TS_X).
#define jn_has(n, f) (((n)->flags & (uint32_t)(f)) != 0)
#define jn_set(n, f, on) ((n)->flags = (on) ? ((n)->flags | (uint32_t)(f)) : ((n)->flags & ~(uint32_t)(f)))
#define jn_has_ts(n, f) (((n)->tsflags & (uint32_t)(f)) != 0)
#define jn_set_ts(n, f, on) ((n)->tsflags = (on) ? ((n)->tsflags | (uint32_t)(f)) : ((n)->tsflags & ~(uint32_t)(f)))
#define jn_id(n) ((n)->kid[0])
#define jn_left(n) ((n)->kid[0])
#define jn_test(n) ((n)->kid[0])
#define jn_object(n) ((n)->kid[0])
#define jn_callee(n) ((n)->kid[0])
#define jn_key(n) ((n)->kid[0])
#define jn_block(n) ((n)->kid[0])
#define jn_discriminant(n) ((n)->kid[0])
#define jn_tag(n) ((n)->kid[0])
#define jn_label(n) ((n)->kid[0])
#define jn_argument(n) ((n)->kid[0])
#define jn_expression(n) ((n)->kid[0])
#define jn_meta(n) ((n)->kid[0])
#define jn_opening(n) ((n)->kid[0])
#define jn_local(n) ((n)->kid[0])
#define jn_param(n) ((n)->kid[0])
#define jn_declaration(n) ((n)->kid[0])
#define jn_name(n) ((n)->kid[0])
#define jn_init(n) ((n)->kid[1])
#define jn_right(n) ((n)->kid[1])
#define jn_consequent(n) ((n)->kid[1])
#define jn_property(n) ((n)->kid[1])
#define jn_value(n) ((n)->kid[1])
#define jn_handler(n) ((n)->kid[1])
#define jn_quasi(n) ((n)->kid[1])
#define jn_superClass(n) ((n)->kid[1])
#define jn_source(n) ((n)->kid[1])
#define jn_closing(n) ((n)->kid[1])
#define jn_nspace(n) ((n)->kid[1])
#define jn_update(n) ((n)->kid[2])
#define jn_alternate(n) ((n)->kid[2])
#define jn_finalizer(n) ((n)->kid[2])
#define jn_options(n) ((n)->kid[2])
#define jn_exported(n) ((n)->kid[2])
#define jn_imported(n) ((n)->kid[2])
#define jn_body(n) ((n)->kid[3])
#define jn_typeName(n) ((n)->kid[0])
#define jn_objectType(n) ((n)->kid[0])
#define jn_checkType(n) ((n)->kid[0])
#define jn_typeParameter(n) ((n)->kid[0])
#define jn_literal(n) ((n)->kid[0])
#define jn_exprName(n) ((n)->kid[0])
#define jn_parameterName(n) ((n)->kid[0])
#define jn_parameter(n) ((n)->kid[0])
#define jn_qualifier(n) ((n)->kid[0])
#define jn_elementType(n) ((n)->kid[1])
#define jn_indexType(n) ((n)->kid[1])
#define jn_extendsType(n) ((n)->kid[1])
#define jn_constraint(n) ((n)->kid[1])
#define jn_initializer(n) ((n)->kid[1])
#define jn_moduleReference(n) ((n)->kid[1])
#define jn_trueType(n) ((n)->kid[2])
#define jn_defaultType(n) ((n)->kid[2])
#define jn_nameType(n) ((n)->kid[2])
#define jn_falseType(n) ((n)->kid[3])
#define jn_typeAnnotation(n) ((n)->ts[0])
#define jn_typeParameters(n) ((n)->ts[1])
#define jn_returnType(n) ((n)->ts[2])
#define jn_typeArguments(n) ((n)->ts[3])
#define jn_decorators(n) ((n)->tslist[0])
#define jn_implements(n) ((n)->tslist[1])
#define jn_body_list(n) ((n)->list[0])
#define jn_params(n) ((n)->list[0])
#define jn_elements(n) ((n)->list[0])
#define jn_properties(n) ((n)->list[0])
#define jn_arguments(n) ((n)->list[0])
#define jn_quasis(n) ((n)->list[0])
#define jn_declarations(n) ((n)->list[0])
#define jn_cases(n) ((n)->list[0])
#define jn_consequent_list(n) ((n)->list[0])
#define jn_specifiers(n) ((n)->list[0])
#define jn_children(n) ((n)->list[0])
#define jn_expressions(n) ((n)->list[1])
#define jn_attributes(n) ((n)->list[1])
#define jn_types(n) ((n)->list[0])
#define jn_elementTypes(n) ((n)->list[0])
#define jn_members(n) ((n)->list[0])
#define jn_parameters(n) ((n)->list[0])
#define jn_extends_list(n) ((n)->list[0])
#define jn_template_types(n) ((n)->list[1])

typedef struct JsComment {
    bool block /* default: false */;                // "Block" (/* */) or "Line" (//, <!--, -->, #!)
    StrView value;  // text between the delimiters
    uint32_t start /* default: 0 */, end /* default: 0 */, ustart /* default: 0 */, uend /* default: 0 */;
    JsPos loc_start, loc_end;
} JsComment;

typedef struct JsToken {
    const char *type /* default: "" */;              // acorn's token type label: "name", "num", "{", "=>", "jsxName", ...
    StrView value;  // the token text for names/strings/operators (decoded), else empty
    uint32_t start /* default: 0 */, end /* default: 0 */, ustart /* default: 0 */, uend /* default: 0 */;
    JsPos loc_start, loc_end;
} JsToken;

typedef struct JsError {
    Str message;         // acorn's text without the " (line:col)" suffix
    uint32_t upos;       // acorn's err.pos (UTF-16 offset)
    uint32_t offset;     // the same as a byte offset
    JsPos loc;           // acorn's err.loc
    uint32_t raised_at;  // acorn's err.raisedAt (UTF-16 offset)
} JsError;

/** @brief acorn's err.message: "Unexpected token (3:7)", appended to `out`. */
void js_error_full(Str *out, const JsError *e);

typedef enum JsSourceType { JS_SOURCE_SCRIPT, JS_SOURCE_MODULE } JsSourceType;

typedef struct JsParseOptions {
    int ecma_version /* default: 100000000 */;  // "latest"; 3, 5, 6..17 or 2015..2026 also accepted
    uint8_t source_type /* default: jsparse::SourceType::Script */;  // JsSourceType
    bool jsx /* default: false */;
    int allow_hash_bang /* default: -1 */;  // -1: acorn's default (on for ecmaVersion >= 2023)
    bool allow_return_outside_function /* default: false */;
    bool allow_import_export_everywhere /* default: false */;
    int allow_await_outside_function /* default: -1 */;  // -1: acorn's default (null)
    bool allow_super_outside_method /* default: false */;
    bool check_private_fields /* default: true */;
    bool preserve_parens /* default: false */;  // ParenthesizedExpression nodes
    bool tokens /* default: false */;           // fill JsParseResult.tokens
    bool recover /* default: true */;           // keep parsing after the first error
    int max_depth /* default: 1500 */;          // nesting limit for the recursive descent
    // TypeScript (src/js_parse_ts*.c): the TS dialect, with type syntax
    // and typescript-estree's TS nodes. With jsx too it is .tsx (JSX, no
    // `<T>x` assertions); dts marks a declaration file (.d.ts). A TS parse
    // follows TypeScript's own parser: it accepts what tsc's parser accepts
    // (errors tsc leaves to its binder/checker -- duplicate declarations,
    // strict-mode words, misplaced modifiers -- are not reported), and the
    // source type does not matter (import/export are allowed anywhere).
    bool typescript /* default: false */;
    bool dts /* default: false */;
    // TypeScript: a .mts file, always an ES module, so a top-level `await`
    // is an AwaitExpression even without import/export (typescript-estree's
    // impliedNodeFormat). A .ts/.tsx/.cts file is a module only when it has
    // a top-level import or export (tsc's isFileProbablyExternalModule);
    // otherwise `await(1)` there is a call.
    bool mts /* default: false */;
} JsParseOptions;

/** @brief The defaults (what `JsParseOptions o;` gave in C++). */
void js_parse_options_init(JsParseOptions *o);

typedef ARRAY(JsComment) JsCommentArray;
typedef ARRAY(JsToken) JsTokenArray;
typedef ARRAY(JsError) JsErrorArray;
typedef ARRAY(uint32_t) JsU32Array;
typedef ARRAY(JsNode *) JsNodePtrArray;

typedef struct JsParseResult {
    Arena arena;  // owns every node and string
    JsNode *program;
    JsCommentArray comments;
    JsTokenArray tokens;  // with JsParseOptions.tokens
    JsErrorArray errors;  // errors.items[0] is acorn's
    bool has_error;
    uint32_t first_error_offset;  // byte offset of errors.items[0]
    uint8_t source_type;          // JsSourceType
    bool jsx;
    bool typescript;  // JsParseOptions.typescript
    // u16_to_byte.items[i] is the byte offset of UTF-16 offset i (len n16 + 1).
    JsU32Array u16_to_byte;
} JsParseResult;

/** @brief An empty result (no program); what js_parse_result_free leaves. */
void js_parse_result_init(JsParseResult *r);
void js_parse_result_free(JsParseResult *r);
/** @brief The byte offset of a UTF-16 offset (clamped to the end). */
uint32_t js_parse_byte_offset(const JsParseResult *r, uint32_t u16);
/** @brief The UTF-16 offset at or before a byte offset. */
uint32_t js_parse_u16_offset(const JsParseResult *r, uint32_t byte);

/** @brief Parses `source` into `out` (initialised here; free it with js_parse_result_free). `options` NULL: the defaults. */
void js_parse(JsParseResult *out, StrView source, const JsParseOptions *options);

/** @brief Parse as a module, and if that fails as a script; if both fail,
 *  the module result. (What `mep-js-parse-test --json --auto` and the
 *  parity harness do for .js/.jsx files.) */
void js_parse_auto(JsParseResult *out, StrView source, const JsParseOptions *options);

/** @brief acorn's JSON, appended to `out`: JSON.stringify(acorn.parse(src,
 *  {ecmaVersion: "latest", locations: true, ...})). Literal regex and bigint
 *  `value`s are written as null (JSON.stringify can't write a RegExp or a
 *  BigInt); the `regex` and `bigint` fields carry them. With comments, the
 *  output is {"ast": ..., "comments": [...]}; on error it is
 *  {"error": "<message (l:c)>", "pos": N, "line": L, "column": C}. */
void js_parse_to_json(Str *out, const JsParseResult *r, bool with_comments);

/** @brief `n`'s non-null children in source order (stable by ustart), replacing `out`'s contents. */
void js_collect_children(const JsNode *n, JsNodePtrArray *out);

/** @brief JavaScript's Number.prototype.toString() of `v`, appended to `out`. */
void js_number_to_string(Str *out, double v);


#endif  // MEP_JS_PARSE_H
