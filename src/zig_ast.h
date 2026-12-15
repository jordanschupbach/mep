/**
 * @file zig_ast.h
 * @brief Zig's own syntax tree (std.zig.Ast), ported to C++: the shared front
 *        end of mep-zig-lsp and mep's Zig formatter.
 *
 * A decision-for-decision port of Zig 0.16's lib/std/zig/tokenizer.zig,
 * Parse.zig and Ast.zig, so the tree, the token list, the extra data and the
 * parse errors are the ones `zig fmt` / `zig ast-check` build -- node for node,
 * array for array, message for message. Names follow Zig's (camelCase
 * methods, the same node and token tags, the same `full.*` views) so a reader
 * can diff this against the Zig files and a port of Ast/Render.zig reads
 * naturally on top of it. Zig names that are C++ keywords (`.@"if"`,
 * `.@"catch"`, ...) get a trailing underscore: `NodeTag::if_`, `NodeTag::catch_`.
 *
 * Deviation from Zig: the parser is recursive and runs inside an editor, so
 * nesting is capped (kMaxNesting); past it the parse stops with a
 * `nesting_too_deep` error and an empty root, instead of growing the stack
 * until it overflows. Zig has no such limit. Nothing in a real corpus comes
 * near it.
 *
 * Files: zig_tokenizer.cpp (tokenizer.zig), zig_parse.cpp (Parse.zig),
 * zig_ast.cpp (Ast.zig).
 *
 * Ported from Zig (https://ziglang.org), lib/std/zig/, under the MIT license:
 *
 * The MIT License (Expat)
 *
 * Copyright (c) Zig contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */
#pragma once

#include "zig_ast_layout.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace zig {

/// How deep the recursive parser may nest before it gives up (see the file
/// comment). Counted per parsePrefixExpr/parseTypeExpr/parseBlock/
/// parseContainerMembers activation.
constexpr std::uint32_t kMaxNesting = ZIG_MAX_NESTING;

// ---- tokens (tokenizer.zig) ------------------------------------------------

/// Token.Tag.lexeme(): the fixed spelling, or empty for tags without one.
std::string_view tokenLexeme(TokenTag tag);
/// Token.Tag.symbol(): the lexeme, or a description ("an identifier", "EOF").
std::string_view tokenSymbol(TokenTag tag);
/// The tag's Zig name ("keyword_fn"), for dumps.
std::string_view tokenTagName(TokenTag tag);
/// Token.getKeyword(): the keyword tag for `bytes`, if it is one.
std::optional<TokenTag> getKeyword(std::string_view bytes);

/// A token as the tokenizer returns it (Token: tag + loc).
struct Token {
    TokenTag tag;
    std::size_t start;
    std::size_t end;
};

/// std.zig.Tokenizer. `buffer` must be NUL-terminated at buffer[len] (a
/// std::string's data() is), as Zig's `[:0]const u8` is.
struct Tokenizer {
    const char* buffer;
    std::size_t len;
    std::size_t index;

    /// Skips a UTF-8 BOM, as Tokenizer.init does.
    static Tokenizer init(const char* buffer, std::size_t len);
    /// After this returns invalid, it resets on the next newline. An eof
    /// token is always returned at the end.
    Token next();
};

// ---- nodes (Ast.zig) ---------------------------------------------------------

/// The tag's Zig name ("if", "fn_decl"), for dumps.
std::string_view nodeTagName(NodeTag tag);

// ---- errors ------------------------------------------------------------------

enum class Mode { zig, zon };

struct Ast;

/// Ast.full: fully assembled views over the compact node encodings.
namespace full {

struct VarDecl {
    std::optional<TokenIndex> visib_token;
    std::optional<TokenIndex> extern_export_token;
    std::optional<TokenIndex> lib_name;
    std::optional<TokenIndex> threadlocal_token;
    std::optional<TokenIndex> comptime_token;
    struct Components {
        TokenIndex mut_token;
        OptionalNodeIndex type_node;
        OptionalNodeIndex align_node;
        OptionalNodeIndex addrspace_node;
        OptionalNodeIndex section_node;
        OptionalNodeIndex init_node;
    } ast;
    TokenIndex firstToken() const;
};

struct AssignDestructure {
    std::optional<TokenIndex> comptime_token;
    struct Components {
        std::span<const NodeIndex> variables;
        TokenIndex equal_token;
        NodeIndex value_expr;
    } ast;
};

struct If {
    /// The first token after the `|`: an identifier or a `*`.
    std::optional<TokenIndex> payload_token;
    /// The identifier after the `|`.
    std::optional<TokenIndex> error_token;
    /// Populated only if else_expr != none.
    TokenIndex else_token = 0;
    struct Components {
        TokenIndex if_token;
        NodeIndex cond_expr;
        NodeIndex then_expr;
        OptionalNodeIndex else_expr;
    } ast;
};

struct While {
    struct Components {
        TokenIndex while_token;
        NodeIndex cond_expr;
        OptionalNodeIndex cont_expr;
        NodeIndex then_expr;
        OptionalNodeIndex else_expr;
    } ast;
    std::optional<TokenIndex> inline_token;
    std::optional<TokenIndex> label_token;
    std::optional<TokenIndex> payload_token;
    std::optional<TokenIndex> error_token;
    /// Populated only if else_expr != none.
    TokenIndex else_token = 0;
};

struct For {
    struct Components {
        TokenIndex for_token;
        std::span<const NodeIndex> inputs;
        NodeIndex then_expr;
        OptionalNodeIndex else_expr;
    } ast;
    std::optional<TokenIndex> inline_token;
    std::optional<TokenIndex> label_token;
    TokenIndex payload_token = 0;
    /// Populated only if else_expr != none.
    std::optional<TokenIndex> else_token;
};

struct ContainerField {
    std::optional<TokenIndex> comptime_token;
    struct Components {
        TokenIndex main_token;
        /// Can only be none after convertToNonTupleLike.
        OptionalNodeIndex type_expr;
        OptionalNodeIndex align_expr;
        OptionalNodeIndex value_expr;
        bool tuple_like;
    } ast;
    TokenIndex firstToken() const { return comptime_token ? *comptime_token : ast.main_token; }
    void convertToNonTupleLike(const Ast& tree);
};

struct FnProto {
    std::optional<TokenIndex> visib_token;
    std::optional<TokenIndex> extern_export_inline_token;
    std::optional<TokenIndex> lib_name;
    std::optional<TokenIndex> name_token;
    TokenIndex lparen = 0;
    struct Components {
        NodeIndex proto_node;
        TokenIndex fn_token;
        OptionalNodeIndex return_type;
        std::span<const NodeIndex> params;
        OptionalNodeIndex align_expr;
        OptionalNodeIndex addrspace_expr;
        OptionalNodeIndex section_expr;
        OptionalNodeIndex callconv_expr;
    } ast;

    struct Param {
        std::optional<TokenIndex> first_doc_comment;
        std::optional<TokenIndex> name_token;
        std::optional<TokenIndex> comptime_noalias;
        std::optional<TokenIndex> anytype_ellipsis3;
        std::optional<NodeIndex> type_expr;
    };

    TokenIndex firstToken() const {
        return visib_token ? *visib_token : extern_export_inline_token ? *extern_export_inline_token : ast.fn_token;
    }

    /// Abstracts over anytype and `...` not being in `params`.
    struct Iterator {
        const Ast* tree;
        const FnProto* fn_proto;
        std::size_t param_i;
        TokenIndex tok_i;
        bool tok_flag;
        std::optional<Param> next();
    };
    Iterator iterate(const Ast& tree) const;
};

struct StructInit {
    struct Components {
        TokenIndex lbrace;
        std::span<const NodeIndex> fields;
        OptionalNodeIndex type_expr;
    } ast;
};

struct ArrayInit {
    struct Components {
        TokenIndex lbrace;
        std::span<const NodeIndex> elements;
        OptionalNodeIndex type_expr;
    } ast;
};

struct ArrayType {
    struct Components {
        TokenIndex lbracket;
        NodeIndex elem_count;
        OptionalNodeIndex sentinel;
        NodeIndex elem_type;
    } ast;
};

/// std.builtin.Type.Pointer.Size.
enum class PtrSize { one, many, slice, c };

struct PtrType {
    PtrSize size;
    std::optional<TokenIndex> allowzero_token;
    std::optional<TokenIndex> const_token;
    std::optional<TokenIndex> volatile_token;
    struct Components {
        TokenIndex main_token;
        OptionalNodeIndex align_node;
        OptionalNodeIndex addrspace_node;
        OptionalNodeIndex sentinel;
        OptionalNodeIndex bit_range_start;
        OptionalNodeIndex bit_range_end;
        NodeIndex child_type;
    } ast;
};

struct Slice {
    struct Components {
        NodeIndex sliced;
        TokenIndex lbracket;
        NodeIndex start;
        OptionalNodeIndex end;
        OptionalNodeIndex sentinel;
    } ast;
};

struct ContainerDecl {
    std::optional<TokenIndex> layout_token;
    struct Components {
        TokenIndex main_token;
        /// Populated when main_token is keyword_union.
        std::optional<TokenIndex> enum_token;
        std::span<const NodeIndex> members;
        OptionalNodeIndex arg;
    } ast;
};

struct Switch {
    struct Components {
        TokenIndex switch_token;
        NodeIndex condition;
        std::span<const NodeIndex> cases;
    } ast;
    std::optional<TokenIndex> label_token;
};

struct SwitchCase {
    std::optional<TokenIndex> inline_token;
    /// The first token after the `|`: an identifier or a `*`.
    std::optional<TokenIndex> payload_token;
    struct Components {
        /// Empty for an else case.
        std::span<const NodeIndex> values;
        TokenIndex arrow_token;
        NodeIndex target_expr;
    } ast;
};

struct Asm {
    struct Components {
        TokenIndex asm_token;
        NodeIndex template_;
        std::span<const NodeIndex> items;
        OptionalNodeIndex clobbers;
        TokenIndex rparen;
    } ast;
    std::optional<TokenIndex> volatile_token;
    std::span<const NodeIndex> outputs;
    std::span<const NodeIndex> inputs;
};

struct Call {
    struct Components {
        TokenIndex lparen;
        NodeIndex fn_expr;
        std::span<const NodeIndex> params;
    } ast;
};

}  // namespace full

/// Ast.Location (0-based line and column).
using Location = ZigAstLocation;

/// Ast.Span.
using Span = ZigAstSpan;

/// std.zig.Ast. Owns a copy of its source (NUL-terminated, as Zig's
/// `[:0]const u8`), so the tree outlives the caller's buffer.
struct Ast {
    std::string source;
    std::vector<TokenEntry> tokens;
    std::vector<Node> nodes;
    std::vector<std::uint32_t> extra_data;
    Mode mode = Mode::zig;
    std::vector<Error> errors;

    using NodeBuffer1 = std::array<NodeIndex, 1>;
    using NodeBuffer2 = std::array<NodeIndex, 2>;

    ZigAstView nativeView() const { return {nodes.data(), tokens.data(), extra_data.data(), tokens.size()}; }

    TokenTag tokenTag(TokenIndex i) const { return tokens[i].tag; }
    ByteOffset tokenStart(TokenIndex i) const { return tokens[i].start; }
    NodeTag nodeTag(NodeIndex n) const { return nodes[n].tag; }
    TokenIndex nodeMainToken(NodeIndex n) const { return nodes[n].main_token; }
    Data nodeData(NodeIndex n) const { return nodes[n].data; }
    bool isTokenPrecededByTags(TokenIndex ti, std::initializer_list<TokenTag> expected) const;

    /// Extra offset for the column of an error pointing after its token.
    std::uint32_t errorOffset(const Error& parse_error) const;
    Location tokenLocation(ByteOffset start_offset, TokenIndex token_index) const;
    std::string_view tokenSlice(TokenIndex token_index) const;

    std::span<const NodeIndex> extraDataSlice(SubRange range) const;
    std::span<const NodeIndex> extraDataSliceWithLen(ExtraIndex start, std::uint32_t len) const;
    SubRange extraSubRange(ExtraIndex i) const { return SubRange{extra_data[i], extra_data[i + 1]}; }

    std::span<const NodeIndex> rootDecls() const;
    /// Ast.renderError: the message text, identical to Zig's.
    std::string renderError(const Error& parse_error) const;
    TokenIndex firstToken(NodeIndex node) const;
    TokenIndex lastToken(NodeIndex node) const;
    bool tokensOnSameLine(TokenIndex token1, TokenIndex token2) const;
    std::string_view getNodeSource(NodeIndex node) const;

    full::VarDecl globalVarDecl(NodeIndex node) const;
    full::VarDecl localVarDecl(NodeIndex node) const;
    full::VarDecl simpleVarDecl(NodeIndex node) const;
    full::VarDecl alignedVarDecl(NodeIndex node) const;
    full::AssignDestructure assignDestructure(NodeIndex node) const;
    full::If ifSimple(NodeIndex node) const;
    full::If ifFull(NodeIndex node) const;
    full::ContainerField containerField(NodeIndex node) const;
    full::ContainerField containerFieldInit(NodeIndex node) const;
    full::ContainerField containerFieldAlign(NodeIndex node) const;
    full::FnProto fnProtoSimple(NodeBuffer1& buffer, NodeIndex node) const;
    full::FnProto fnProtoMulti(NodeIndex node) const;
    full::FnProto fnProtoOne(NodeBuffer1& buffer, NodeIndex node) const;
    full::FnProto fnProto(NodeIndex node) const;
    full::PtrType ptrTypeAligned(NodeIndex node) const;
    full::PtrType ptrTypeSentinel(NodeIndex node) const;
    full::PtrType ptrType(NodeIndex node) const;
    full::PtrType ptrTypeBitRange(NodeIndex node) const;
    full::Slice sliceOpen(NodeIndex node) const;
    full::Slice slice(NodeIndex node) const;
    full::Slice sliceSentinel(NodeIndex node) const;
    full::ContainerDecl containerDeclRoot() const;
    full::Switch switchFull(NodeIndex node) const;
    full::While whileSimple(NodeIndex node) const;
    full::While whileCont(NodeIndex node) const;
    full::While whileFull(NodeIndex node) const;
    full::For forSimple(NodeIndex node) const;
    full::For forFull(NodeIndex node) const;

    std::optional<full::VarDecl> fullVarDecl(NodeIndex node) const;
    std::optional<full::If> fullIf(NodeIndex node) const;
    std::optional<full::While> fullWhile(NodeIndex node) const;
    std::optional<full::For> fullFor(NodeIndex node) const;
    std::optional<full::ContainerField> fullContainerField(NodeIndex node) const;
    std::optional<full::FnProto> fullFnProto(NodeBuffer1& buffer, NodeIndex node) const;
    std::optional<full::StructInit> fullStructInit(NodeBuffer2& buffer, NodeIndex node) const;
    std::optional<full::ArrayInit> fullArrayInit(NodeBuffer2& buffer, NodeIndex node) const;
    std::optional<full::ArrayType> fullArrayType(NodeIndex node) const;
    std::optional<full::PtrType> fullPtrType(NodeIndex node) const;
    std::optional<full::Slice> fullSlice(NodeIndex node) const;
    std::optional<full::ContainerDecl> fullContainerDecl(NodeBuffer2& buffer, NodeIndex node) const;
    std::optional<full::Switch> fullSwitch(NodeIndex node) const;
    std::optional<full::SwitchCase> fullSwitchCase(NodeIndex node) const;
    std::optional<full::Asm> fullAsm(NodeIndex node) const;
    std::optional<full::Call> fullCall(NodeBuffer1& buffer, NodeIndex node) const;
    std::optional<std::span<const NodeIndex>> builtinCallParams(NodeBuffer2& buffer, NodeIndex node) const;
    std::optional<std::span<const NodeIndex>> blockStatements(NodeBuffer2& buffer, NodeIndex node) const;

    Span nodeToSpan(NodeIndex node) const;
    Span tokenToSpan(TokenIndex token) const;
    Span tokensToSpan(TokenIndex start, TokenIndex end, TokenIndex main) const;

  private:
    full::VarDecl fullVarDeclComponents(const full::VarDecl::Components& info) const;
    full::AssignDestructure fullAssignDestructureComponents(const full::AssignDestructure::Components& info) const;
    full::If fullIfComponents(const full::If::Components& info) const;
    full::ContainerField fullContainerFieldComponents(const full::ContainerField::Components& info) const;
    full::FnProto fullFnProtoComponents(const full::FnProto::Components& info) const;
    full::PtrType fullPtrTypeComponents(const full::PtrType::Components& info) const;
    full::ContainerDecl fullContainerDeclComponents(const full::ContainerDecl::Components& info) const;
    full::Switch fullSwitchComponents(const full::Switch::Components& info) const;
    full::SwitchCase fullSwitchCaseComponents(const full::SwitchCase::Components& info, NodeIndex node) const;
    full::Asm fullAsmComponents(const full::Asm::Components& info) const;
    full::While fullWhileComponents(const full::While::Components& info) const;
    full::For fullForComponents(const full::For::Components& info) const;
};

/// Ast.parse: tokenize and parse `source` (copied into the result).
Ast parse(std::string_view source, Mode mode = Mode::zig);

/// One error as `zig fmt` / `zig ast-check` print it (their AstGen
/// lowerAstErrors): the error's byte offset, 0-based line/column, the
/// message, and whether it is a note attached to the previous error.
struct RenderedError {
    std::size_t byte_offset;
    std::size_t line;
    std::size_t column;
    std::string message;
    bool is_note;
};

/// The tree's parse errors as Zig reports them: errors[0] gets the
/// "contains invalid byte" treatment when it sits on an invalid literal or
/// comment token, every other error is placed at its token (after it when
/// token_is_prev), notes follow the error they belong to.
std::vector<RenderedError> renderErrors(const Ast& tree);

}  // namespace zig
