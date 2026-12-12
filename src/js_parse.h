#ifndef MEP_JS_PARSE_H
#define MEP_JS_PARSE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/array.h"
#include "base/defaults.h"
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

// C and C++ read the same tree (C_MIGRATION_PLAN.md): JsNode, JsNodeList,
// JsPos, JsComment, JsToken and JsParseOptions are one struct for both
// languages. Only how a field's type is *spelled* differs -- C sees StrView
// and plain uint8_t enums, C++ sees layout-identical jsparse_cxx::SV (a
// string_view-shaped wrapper) and the old enum classes (MEP_JS_FIELD) --
// and C++ also sees the old accessor members (node->left(), Has(), ...).
// The C++ shim at the bottom keeps jsparse::Parse/ParseResult; it copies
// only the flat arrays (comments, tokens, errors), never the tree.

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

#ifdef __cplusplus
#include <cstring>
#include <string>
#include <string_view>

namespace jsparse {

enum class NodeType : uint8_t {
    None,  // a node that was started but never finished (only seen mid-parse)
#define JSPARSE_ENUM_ITEM(n) n,
    JSPARSE_NODE_TYPES(JSPARSE_ENUM_ITEM)
    JSPARSE_TS_NODE_TYPES(JSPARSE_ENUM_ITEM)
#undef JSPARSE_ENUM_ITEM
        Count_
};

enum class LitKind : uint8_t { None, Null, Bool, Number, String, RegExp, BigInt };
enum class SourceType : uint8_t { Script, Module };

}  // namespace jsparse

namespace jsparse_cxx {

// A C StrView field (same layout: ptr, len) read and written like the
// std::string_view it was. Points into the parse result's arena (or at a
// string literal); never owns.
struct SV {
    const char *ptr = nullptr;
    size_t len = 0;

    SV() = default;
    SV(const char *s) : ptr(s), len(s ? std::strlen(s) : 0) {}  // NOLINT: implicit like string_view's
    explicit SV(std::string_view s) : ptr(s.data()), len(s.size()) {}
    operator std::string_view() const { return std::string_view(ptr ? ptr : "", len); }  // NOLINT
    std::string_view view() const { return *this; }
    explicit operator std::string() const { return std::string(view()); }

    bool empty() const { return len == 0; }
    size_t size() const { return len; }
    size_t length() const { return len; }
    const char *data() const { return ptr; }
    const char *begin() const { return ptr; }
    const char *end() const { return ptr + len; }
    char operator[](size_t i) const { return ptr[i]; }
    char front() const { return ptr[0]; }
    char back() const { return ptr[len - 1]; }
    std::string_view substr(size_t pos, size_t n = std::string_view::npos) const { return view().substr(pos, n); }
    size_t find(std::string_view s, size_t pos = 0) const { return view().find(s, pos); }
    size_t find(char c, size_t pos = 0) const { return view().find(c, pos); }
    size_t rfind(char c, size_t pos = std::string_view::npos) const { return view().rfind(c, pos); }
    size_t find_first_of(std::string_view s, size_t pos = 0) const { return view().find_first_of(s, pos); }
    size_t find_first_not_of(std::string_view s, size_t pos = 0) const { return view().find_first_not_of(s, pos); }
    bool starts_with(std::string_view s) const { return view().starts_with(s); }
    bool starts_with(char c) const { return view().starts_with(c); }
    bool ends_with(std::string_view s) const { return view().ends_with(s); }
    bool ends_with(char c) const { return view().ends_with(c); }
    int compare(std::string_view s) const { return view().compare(s); }
};

inline bool operator==(SV a, SV b) { return a.view() == b.view(); }
inline bool operator==(SV a, std::string_view b) { return a.view() == b; }
inline bool operator==(SV a, const char *b) { return a.view() == std::string_view(b); }
inline bool operator==(SV a, const std::string &b) { return a.view() == std::string_view(b); }
inline auto operator<=>(SV a, SV b) { return a.view() <=> b.view(); }
inline auto operator<=>(SV a, std::string_view b) { return a.view() <=> b; }
inline std::string operator+(const std::string &a, SV b) { return a + std::string(b.view()); }
inline std::string operator+(SV a, const std::string &b) { return std::string(a.view()) + b; }
inline std::string operator+(const char *a, SV b) { return a + std::string(b.view()); }
inline std::string operator+(SV a, const char *b) { return std::string(a.view()) + b; }
inline std::string operator+(SV a, char b) { return std::string(a.view()) + b; }
inline std::string operator+(char a, SV b) { return a + std::string(b.view()); }

}  // namespace jsparse_cxx

#define MEP_JS_FIELD(cxx, c) cxx
#else
#define MEP_JS_FIELD(cxx, c) c
#endif

#ifdef __cplusplus
extern "C" {
#endif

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
    uint32_t line MEP_DEFAULT(1);    // 1-based
    uint32_t column MEP_DEFAULT(0);  // 0-based, UTF-16 code units (acorn's)
} JsPos;

typedef struct JsNode JsNode;

// A run of child nodes in the arena. Items can be null (array holes:
// `[a, , b]`).
typedef struct JsNodeList {
    JsNode **items MEP_DEFAULT(nullptr);
    uint32_t count MEP_DEFAULT(0);
#ifdef __cplusplus
    JsNode **begin() const { return items; }
    JsNode **end() const { return items + count; }
    uint32_t size() const { return count; }
    bool empty() const { return count == 0; }
    JsNode *operator[](size_t i) const { return items[i]; }
#endif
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
// jn_left(node) -- node->left() in C++ -- means the same slot whatever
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
    MEP_JS_FIELD(jsparse::NodeType, uint8_t) type MEP_DEFAULT(jsparse::NodeType::None);  // JsNodeType
    MEP_JS_FIELD(jsparse::LitKind, uint8_t) lit MEP_DEFAULT(jsparse::LitKind::None);    // JsLitKind
    uint32_t flags MEP_DEFAULT(0);
    uint32_t start MEP_DEFAULT(0), end MEP_DEFAULT(0);    // byte offsets
    uint32_t ustart MEP_DEFAULT(0), uend MEP_DEFAULT(0);  // UTF-16 offsets (acorn's start/end)
    JsPos loc_start, loc_end;
    JsNode *kid[4] MEP_DEFAULT({nullptr, nullptr, nullptr, nullptr});
    JsNodeList list[2];
    MEP_JS_FIELD(jsparse_cxx::SV, StrView) str, str2, str3, op, kind;
    double num MEP_DEFAULT(0);
    // TypeScript (see above); null/empty/zero in JS trees.
    JsNode *ts[4] MEP_DEFAULT({nullptr, nullptr, nullptr, nullptr});
    JsNodeList tslist[2];
    uint32_t tsflags MEP_DEFAULT(0);
    MEP_JS_FIELD(jsparse_cxx::SV, StrView) accessibility;
#ifdef __cplusplus
    // The C++ view's accessors (the C ones are the jn_* macros below).
    bool HasTs(uint32_t f) const { return (tsflags & f) != 0; }
    void SetTs(uint32_t f, bool on) { tsflags = on ? (tsflags | f) : (tsflags & ~f); }
    bool Has(uint32_t f) const { return (flags & f) != 0; }
    void Set(uint32_t f, bool on) { flags = on ? (flags | f) : (flags & ~f); }
#define JSPARSE_KID(fn, i)              \
    JsNode *&fn() { return kid[i]; }    \
    JsNode *fn() const { return kid[i]; }
    JSPARSE_KID(id, 0)
    JSPARSE_KID(left, 0)
    JSPARSE_KID(test, 0)
    JSPARSE_KID(object, 0)
    JSPARSE_KID(callee, 0)
    JSPARSE_KID(key, 0)
    JSPARSE_KID(block, 0)
    JSPARSE_KID(discriminant, 0)
    JSPARSE_KID(tag, 0)
    JSPARSE_KID(label, 0)
    JSPARSE_KID(argument, 0)
    JSPARSE_KID(expression, 0)
    JSPARSE_KID(meta, 0)
    JSPARSE_KID(opening, 0)  // openingElement / openingFragment
    JSPARSE_KID(local, 0)
    JSPARSE_KID(param, 0)
    JSPARSE_KID(declaration, 0)
    JSPARSE_KID(name, 0)  // JSX names
    JSPARSE_KID(init, 1)
    JSPARSE_KID(right, 1)
    JSPARSE_KID(consequent, 1)
    JSPARSE_KID(property, 1)
    JSPARSE_KID(value, 1)
    JSPARSE_KID(handler, 1)
    JSPARSE_KID(quasi, 1)
    JSPARSE_KID(superClass, 1)
    JSPARSE_KID(source, 1)
    JSPARSE_KID(closing, 1)  // closingElement / closingFragment
    JSPARSE_KID(nspace, 1)  // JSXNamespacedName.namespace
    JSPARSE_KID(update, 2)
    JSPARSE_KID(alternate, 2)
    JSPARSE_KID(finalizer, 2)
    JSPARSE_KID(options, 2)
    JSPARSE_KID(exported, 2)
    JSPARSE_KID(imported, 2)
    JSPARSE_KID(body, 3)
    JSPARSE_KID(typeName, 0)
    JSPARSE_KID(objectType, 0)
    JSPARSE_KID(checkType, 0)
    JSPARSE_KID(typeParameter, 0)
    JSPARSE_KID(literal, 0)
    JSPARSE_KID(exprName, 0)
    JSPARSE_KID(parameterName, 0)
    JSPARSE_KID(parameter, 0)
    JSPARSE_KID(qualifier, 0)
    JSPARSE_KID(elementType, 1)
    JSPARSE_KID(indexType, 1)
    JSPARSE_KID(extendsType, 1)
    JSPARSE_KID(constraint, 1)
    JSPARSE_KID(initializer, 1)
    JSPARSE_KID(moduleReference, 1)
    JSPARSE_KID(trueType, 2)
    JSPARSE_KID(defaultType, 2)
    JSPARSE_KID(nameType, 2)
    JSPARSE_KID(falseType, 3)
#undef JSPARSE_KID
#define JSPARSE_TSKID(fn, i)            \
    JsNode *&fn() { return ts[i]; }     \
    JsNode *fn() const { return ts[i]; }
    JSPARSE_TSKID(typeAnnotation, 0)
    JSPARSE_TSKID(typeParameters, 1)
    JSPARSE_TSKID(returnType, 2)
    JSPARSE_TSKID(typeArguments, 3)
#undef JSPARSE_TSKID
    JsNodeList &decorators() { return tslist[0]; }
    const JsNodeList &decorators() const { return tslist[0]; }
    JsNodeList &implements() { return tslist[1]; }
    const JsNodeList &implements() const { return tslist[1]; }
#define JSPARSE_LIST(fn, i)                          \
    JsNodeList &fn() { return list[i]; }             \
    const JsNodeList &fn() const { return list[i]; }
    JSPARSE_LIST(body_list, 0)
    JSPARSE_LIST(params, 0)
    JSPARSE_LIST(elements, 0)
    JSPARSE_LIST(properties, 0)
    JSPARSE_LIST(arguments, 0)
    JSPARSE_LIST(quasis, 0)
    JSPARSE_LIST(declarations, 0)
    JSPARSE_LIST(cases, 0)
    JSPARSE_LIST(consequent_list, 0)
    JSPARSE_LIST(specifiers, 0)
    JSPARSE_LIST(children, 0)
    JSPARSE_LIST(expressions, 1)
    JSPARSE_LIST(attributes, 1)
    JSPARSE_LIST(types, 0)  // TSUnionType / TSIntersectionType
    JSPARSE_LIST(elementTypes, 0)  // TSTupleType
    JSPARSE_LIST(members, 0)  // TSTypeLiteral / TSEnumBody
    JSPARSE_LIST(parameters, 0)  // TSIndexSignature
    JSPARSE_LIST(extends_list, 0)  // TSInterfaceDeclaration `extends`
    JSPARSE_LIST(template_types, 1)  // TSTemplateLiteralType `types`
#undef JSPARSE_LIST
#endif
};

#ifndef __cplusplus
// The C accessors: the same names as the C++ view's members, as lvalue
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
#endif

typedef struct JsComment {
    bool block MEP_DEFAULT(false);                // "Block" (/* */) or "Line" (//, <!--, -->, #!)
    MEP_JS_FIELD(jsparse_cxx::SV, StrView) value;  // text between the delimiters
    uint32_t start MEP_DEFAULT(0), end MEP_DEFAULT(0), ustart MEP_DEFAULT(0), uend MEP_DEFAULT(0);
    JsPos loc_start, loc_end;
} JsComment;

typedef struct JsToken {
    const char *type MEP_DEFAULT("");              // acorn's token type label: "name", "num", "{", "=>", "jsxName", ...
    MEP_JS_FIELD(jsparse_cxx::SV, StrView) value;  // the token text for names/strings/operators (decoded), else empty
    uint32_t start MEP_DEFAULT(0), end MEP_DEFAULT(0), ustart MEP_DEFAULT(0), uend MEP_DEFAULT(0);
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
    int ecma_version MEP_DEFAULT(100000000);  // "latest"; 3, 5, 6..17 or 2015..2026 also accepted
    MEP_JS_FIELD(jsparse::SourceType, uint8_t) source_type MEP_DEFAULT(jsparse::SourceType::Script);  // JsSourceType
    bool jsx MEP_DEFAULT(false);
    int allow_hash_bang MEP_DEFAULT(-1);  // -1: acorn's default (on for ecmaVersion >= 2023)
    bool allow_return_outside_function MEP_DEFAULT(false);
    bool allow_import_export_everywhere MEP_DEFAULT(false);
    int allow_await_outside_function MEP_DEFAULT(-1);  // -1: acorn's default (null)
    bool allow_super_outside_method MEP_DEFAULT(false);
    bool check_private_fields MEP_DEFAULT(true);
    bool preserve_parens MEP_DEFAULT(false);  // ParenthesizedExpression nodes
    bool tokens MEP_DEFAULT(false);           // fill JsParseResult.tokens
    bool recover MEP_DEFAULT(true);           // keep parsing after the first error
    int max_depth MEP_DEFAULT(1500);          // nesting limit for the recursive descent
    // TypeScript (src/js_parse_ts*.c): the TS dialect, with type syntax
    // and typescript-estree's TS nodes. With jsx too it is .tsx (JSX, no
    // `<T>x` assertions); dts marks a declaration file (.d.ts). A TS parse
    // follows TypeScript's own parser: it accepts what tsc's parser accepts
    // (errors tsc leaves to its binder/checker -- duplicate declarations,
    // strict-mode words, misplaced modifiers -- are not reported), and the
    // source type does not matter (import/export are allowed anywhere).
    bool typescript MEP_DEFAULT(false);
    bool dts MEP_DEFAULT(false);
    // TypeScript: a .mts file, always an ES module, so a top-level `await`
    // is an AwaitExpression even without import/export (typescript-estree's
    // impliedNodeFormat). A .ts/.tsx/.cts file is a module only when it has
    // a top-level import or export (tsc's isFileProbablyExternalModule);
    // otherwise `await(1)` there is a call.
    bool mts MEP_DEFAULT(false);
} JsParseOptions;

/** @brief The defaults (what `JsParseOptions o;` gives in C++). */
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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The tree types are the C structs above (one struct, two spellings);
// ParseResult owns the C result and copies its flat arrays into vectors.
#include <algorithm>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"

namespace jsparse {

using Pos = ::JsPos;
using Node = ::JsNode;
using NodeList = ::JsNodeList;
using Comment = ::JsComment;
using Token = ::JsToken;
using Options = ::JsParseOptions;

static_assert(sizeof(jsparse_cxx::SV) == sizeof(StrView), "SV must match StrView");
static_assert(static_cast<int>(NodeType::Count_) == JSN_Count_, "NodeType must match JsNodeType");
static_assert(static_cast<int>(LitKind::BigInt) == JS_LIT_BIGINT, "LitKind must match JsLitKind");

// Node::flags / Node::tsflags bits under their old names.
constexpr uint32_t kFlagComputed = JS_FLAG_COMPUTED, kFlagOptional = JS_FLAG_OPTIONAL, kFlagStatic = JS_FLAG_STATIC,
                   kFlagGenerator = JS_FLAG_GENERATOR, kFlagAsync = JS_FLAG_ASYNC,
                   kFlagExpression = JS_FLAG_EXPRESSION, kFlagShorthand = JS_FLAG_SHORTHAND,
                   kFlagMethod = JS_FLAG_METHOD, kFlagPrefix = JS_FLAG_PREFIX, kFlagDelegate = JS_FLAG_DELEGATE,
                   kFlagSelfClosing = JS_FLAG_SELF_CLOSING, kFlagTail = JS_FLAG_TAIL, kFlagAwait = JS_FLAG_AWAIT,
                   kFlagHasDirective = JS_FLAG_HAS_DIRECTIVE, kFlagHasCooked = JS_FLAG_HAS_COOKED,
                   kFlagBoolValue = JS_FLAG_BOOL_VALUE, kFlagHasName = JS_FLAG_HAS_NAME,
                   kFlagHasOptions = JS_FLAG_HAS_OPTIONS;
constexpr uint32_t kTsOptional = JS_TS_OPTIONAL, kTsDefinite = JS_TS_DEFINITE, kTsDeclare = JS_TS_DECLARE,
                   kTsAbstract = JS_TS_ABSTRACT, kTsReadonly = JS_TS_READONLY, kTsOverride = JS_TS_OVERRIDE,
                   kTsConst = JS_TS_CONST, kTsIn = JS_TS_IN, kTsOut = JS_TS_OUT, kTsAsserts = JS_TS_ASSERTS,
                   kTsTypeOnly = JS_TS_TYPE_ONLY, kTsGlobal = JS_TS_GLOBAL, kTsMappedPlus = JS_TS_MAPPED_PLUS,
                   kTsMappedMinus = JS_TS_MAPPED_MINUS, kTsReadonlyPlus = JS_TS_READONLY_PLUS,
                   kTsReadonlyMinus = JS_TS_READONLY_MINUS, kTsStatic = JS_TS_STATIC, kTsPostfix = JS_TS_POSTFIX;

inline const char *NodeTypeName(NodeType t) { return js_node_type_name(static_cast<int>(t)); }

struct Error {
    std::string message;     // acorn's text without the " (line:col)" suffix
    uint32_t upos = 0;       // acorn's err.pos (UTF-16 offset)
    uint32_t offset = 0;     // the same as a byte offset
    Pos loc;                 // acorn's err.loc
    uint32_t raised_at = 0;  // acorn's err.raisedAt (UTF-16 offset)
    // acorn's err.message: "Unexpected token (3:7)".
    std::string Full() const {
        return message + " (" + std::to_string(loc.line) + ":" + std::to_string(loc.column) + ")";
    }
};

struct ParseResultCDeleter {
    void operator()(JsParseResult *r) const {
        js_parse_result_free(r);
        delete r;
    }
};

struct ParseResult {
    std::unique_ptr<JsParseResult, ParseResultCDeleter> c;  // owns every Node and string
    Node *program = nullptr;
    std::vector<Comment> comments;
    std::vector<Token> tokens;
    std::vector<Error> errors;  // errors[0] is acorn's
    bool has_error = false;
    uint32_t first_error_offset = 0;  // byte offset of errors[0]
    SourceType source_type = SourceType::Script;
    bool jsx = false;
    bool typescript = false;  // Options::typescript

    // u16_to_byte[i] is the byte offset of UTF-16 offset i (size n16 + 1).
    std::vector<uint32_t> u16_to_byte;
    uint32_t ByteOffset(uint32_t u16) const {
        if (u16_to_byte.empty()) return u16;
        if (u16 >= u16_to_byte.size()) return u16_to_byte.back();
        return u16_to_byte[u16];
    }
    // The UTF-16 offset at or before a byte offset.
    uint32_t U16Offset(uint32_t byte) const {
        if (u16_to_byte.empty()) return byte;
        auto it = std::upper_bound(u16_to_byte.begin(), u16_to_byte.end(), byte);
        if (it == u16_to_byte.begin()) return 0;
        return static_cast<uint32_t>(it - u16_to_byte.begin() - 1);
    }

    // Takes over a C result (the shim's Parse/ParseAuto).
    static ParseResult FromC(JsParseResult *raw) {
        ParseResult r;
        r.c.reset(raw);
        r.program = raw->program;
        r.comments.assign(raw->comments.items, raw->comments.items + raw->comments.len);
        r.tokens.assign(raw->tokens.items, raw->tokens.items + raw->tokens.len);
        r.errors.reserve(raw->errors.len);
        for (size_t i = 0; i < raw->errors.len; i++) {
            const JsError &e = raw->errors.items[i];
            Error o;
            o.message = mepc::to_std(e.message);
            o.upos = e.upos;
            o.offset = e.offset;
            o.loc = e.loc;
            o.raised_at = e.raised_at;
            r.errors.push_back(std::move(o));
        }
        r.has_error = raw->has_error;
        r.first_error_offset = raw->first_error_offset;
        r.source_type = static_cast<SourceType>(raw->source_type);
        r.jsx = raw->jsx;
        r.typescript = raw->typescript;
        r.u16_to_byte.assign(raw->u16_to_byte.items, raw->u16_to_byte.items + raw->u16_to_byte.len);
        return r;
    }
};

inline ParseResult Parse(std::string_view source, const Options &options = {}) {
    JsParseResult *raw = new JsParseResult;
    js_parse(raw, mepc::sv(source), &options);
    return ParseResult::FromC(raw);
}

// Parse as a module, and if that fails as a script; if both fail, the
// module result. (What `mep-js-parse-test --json --auto` and the parity
// harness do for .js/.jsx files.)
inline ParseResult ParseAuto(std::string_view source, Options options = {}) {
    JsParseResult *raw = new JsParseResult;
    js_parse_auto(raw, mepc::sv(source), &options);
    return ParseResult::FromC(raw);
}

// acorn's JSON (js_parse_to_json).
inline std::string ToJson(const ParseResult &r, bool with_comments = true) {
    mepc::OwnedStr out;
    if (r.c) {
        js_parse_to_json(out.get(), r.c.get(), with_comments);
    } else {
        JsParseResult empty;
        js_parse_result_init(&empty);
        js_parse_to_json(out.get(), &empty, with_comments);
    }
    return out.str();
}

inline std::string JsNumberToString(double v) {
    mepc::OwnedStr out;
    js_number_to_string(out.get(), v);
    return out.str();
}

// Every non-null child node, in source order.
inline void CollectChildren(const Node *n, std::vector<Node *> &out) {
    JsNodePtrArray a = {nullptr, 0, 0};
    js_collect_children(n, &a);
    out.assign(a.items, a.items + a.len);
    std::free(a.items);
}

// Calls fn(child) for every non-null child node, in source order.
template <class Fn>
void ForEachChild(const Node *n, Fn &&fn) {
    std::vector<Node *> kids;
    CollectChildren(n, kids);
    for (Node *k : kids) fn(k);
}

}  // namespace jsparse
#endif

#undef MEP_JS_FIELD

#endif  // MEP_JS_PARSE_H
