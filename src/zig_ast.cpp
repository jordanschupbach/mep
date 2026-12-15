/**
 * @file zig_ast.cpp
 * @brief std.zig.Ast's queries (lib/std/zig/Ast.zig, Zig 0.16): token
 *        locations, error messages, first/last token, the full.* views.
 *
 * Ported from Zig, MIT license, Copyright (c) Zig contributors; the notice is
 * in zig_ast.h. Function names and order follow Ast.zig. `renderErrors` at
 * the end ports the error lowering `zig fmt` / `zig ast-check` do in
 * AstGen.lowerAstErrors.
 */
#include "zig_ast.h"
#include "zig_ast_diagnostics.h"
#include "zig_ast_metadata.h"
#include "zig_ast_records.h"

#include <cassert>
#include <cstring>

namespace zig {

namespace {

ZigAstView astView(const Ast& ast) {
    return ast.nativeView();
}

StrView sourceView(const Ast& ast) { return sv_make(ast.source.data(), ast.source.size()); }

OptionalIndex opt(NodeIndex n) { return OptionalIndex::from(n); }

std::optional<TokenIndex> optionalToken(TokenIndex token) {
    return token == kNone ? std::nullopt : std::optional<TokenIndex>{token};
}


}  // namespace

std::string_view nodeTagName(NodeTag tag) {
    const StrView name = zig_node_tag_name(static_cast<ZigNodeTag>(tag));
    return {name.ptr, name.len};
}

bool Ast::isTokenPrecededByTags(TokenIndex ti, std::initializer_list<TokenTag> expected) const {
    // Scoped compatibility tags have a fixed uint8_t representation.
    return zig_ast_preceded_by(astView(*this), ti, reinterpret_cast<const ZigTokenTag *>(expected.begin()),
                               expected.size());
}

std::uint32_t Ast::errorOffset(const Error& parse_error) const {
    return parse_error.token_is_prev ? static_cast<std::uint32_t>(tokenSlice(parse_error.token).size()) : 0;
}

Location Ast::tokenLocation(ByteOffset start_offset, TokenIndex token_index) const {
    return zig_ast_token_location(sv_make(source.data(), source.size()), start_offset, tokenStart(token_index));
}

std::string_view Ast::tokenSlice(TokenIndex token_index) const {
    const StrView text = zig_ast_token_slice(sourceView(*this), astView(*this), token_index);
    return {text.ptr, text.len};
}

std::span<const NodeIndex> Ast::extraDataSlice(SubRange range) const {
    return extraDataSliceWithLen(range.start, range.end - range.start);
}

std::span<const NodeIndex> Ast::extraDataSliceWithLen(ExtraIndex start, std::uint32_t len) const {
    const ZigNodeSlice slice = zig_ast_extra_slice(extra_data.data(), start, len);
    return {slice.items, slice.len};
}

std::span<const NodeIndex> Ast::rootDecls() const {
    const ZigNodeSlice slice = zig_ast_root_declarations(astView(*this), mode == Mode::zon);
    return {slice.items, slice.len};
}

std::string Ast::renderError(const Error& error) const {
    Str text = zig_ast_render_error(sourceView(*this), astView(*this), &error);
    std::string out(str_cstr(&text), text.len);
    str_free(&text);
    return out;
}

TokenIndex Ast::firstToken(NodeIndex node) const {
    return zig_ast_first_token(astView(*this), node);
}

TokenIndex Ast::lastToken(NodeIndex node) const {
    return zig_ast_last_token(astView(*this), node);
}

bool Ast::tokensOnSameLine(TokenIndex token1, TokenIndex token2) const {
    return zig_ast_tokens_same_line(sourceView(*this), astView(*this), token1, token2);
}

std::string_view Ast::getNodeSource(NodeIndex node) const {
    const StrView text = zig_ast_node_source(sourceView(*this), astView(*this), node);
    return {text.ptr, text.len};
}

full::VarDecl Ast::globalVarDecl(NodeIndex node) const {
    return *fullVarDecl(node);
}

full::VarDecl Ast::localVarDecl(NodeIndex node) const {
    return *fullVarDecl(node);
}

full::VarDecl Ast::simpleVarDecl(NodeIndex node) const {
    return *fullVarDecl(node);
}

full::VarDecl Ast::alignedVarDecl(NodeIndex node) const {
    return *fullVarDecl(node);
}

full::AssignDestructure Ast::assignDestructure(NodeIndex node) const {
    const ZigDestructureRecord r = zig_ast_destructure_record(astView(*this), node);
    return fullAssignDestructureComponents({{r.variables.items, r.variables.len}, r.equal, r.value});
}

full::If Ast::ifSimple(NodeIndex node) const {
    return *fullIf(node);
}

full::If Ast::ifFull(NodeIndex node) const {
    return *fullIf(node);
}

full::ContainerField Ast::containerField(NodeIndex node) const {
    return *fullContainerField(node);
}

full::ContainerField Ast::containerFieldInit(NodeIndex node) const {
    return *fullContainerField(node);
}

full::ContainerField Ast::containerFieldAlign(NodeIndex node) const {
    return *fullContainerField(node);
}

full::FnProto Ast::fnProtoSimple(NodeBuffer1& buffer, NodeIndex node) const {
    return *fullFnProto(buffer, node);
}

full::FnProto Ast::fnProtoMulti(NodeIndex node) const {
    assert(nodeTag(node) == NodeTag::fn_proto_multi);
    NodeBuffer1 buffer;
    return *fullFnProto(buffer, node);
}

full::FnProto Ast::fnProtoOne(NodeBuffer1& buffer, NodeIndex node) const {
    return *fullFnProto(buffer, node);
}

full::FnProto Ast::fnProto(NodeIndex node) const {
    assert(nodeTag(node) == NodeTag::fn_proto);
    NodeBuffer1 buffer;
    return *fullFnProto(buffer, node);
}

full::PtrType Ast::ptrTypeAligned(NodeIndex node) const {
    return *fullPtrType(node);
}

full::PtrType Ast::ptrTypeSentinel(NodeIndex node) const {
    return *fullPtrType(node);
}

full::PtrType Ast::ptrType(NodeIndex node) const {
    return *fullPtrType(node);
}

full::PtrType Ast::ptrTypeBitRange(NodeIndex node) const {
    return *fullPtrType(node);
}

full::Slice Ast::sliceOpen(NodeIndex node) const {
    return *fullSlice(node);
}

full::Slice Ast::slice(NodeIndex node) const {
    return *fullSlice(node);
}

full::Slice Ast::sliceSentinel(NodeIndex node) const {
    return *fullSlice(node);
}

full::ContainerDecl Ast::containerDeclRoot() const {
    return full::ContainerDecl{std::nullopt, {0, std::nullopt, rootDecls(), OptionalIndex::none()}};
}

full::Switch Ast::switchFull(NodeIndex node) const {
    return *fullSwitch(node);
}

full::While Ast::whileSimple(NodeIndex node) const {
    return *fullWhile(node);
}

full::While Ast::whileCont(NodeIndex node) const {
    return *fullWhile(node);
}

full::While Ast::whileFull(NodeIndex node) const {
    return *fullWhile(node);
}

full::For Ast::forSimple(NodeIndex node) const {
    return *fullFor(node);
}

full::For Ast::forFull(NodeIndex node) const {
    return *fullFor(node);
}

full::VarDecl Ast::fullVarDeclComponents(const full::VarDecl::Components& info) const {
    const ZigDeclModifiers m = zig_ast_decl_modifiers(astView(*this), info.mut_token, false);
    return {optionalToken(m.visibility), optionalToken(m.linkage), optionalToken(m.library),
            optionalToken(m.threadlocal_token), optionalToken(m.comptime_token), info};
}

full::AssignDestructure Ast::fullAssignDestructureComponents(const full::AssignDestructure::Components& info) const {
    return {optionalToken(zig_ast_destructure_comptime(astView(*this), info.variables[0])), info};
}

full::If Ast::fullIfComponents(const full::If::Components& info) const {
    const ZigFlowTokens t = zig_ast_flow_tokens(astView(*this), kNone, info.cond_expr, info.then_expr,
                                               info.else_expr.value, false);
    return {optionalToken(t.payload), optionalToken(t.error), t.else_token == kNone ? 0 : t.else_token, info};
}

full::ContainerField Ast::fullContainerFieldComponents(const full::ContainerField::Components& info) const {
    return {optionalToken(zig_ast_field_comptime(astView(*this), info.main_token)), info};
}

full::FnProto Ast::fullFnProtoComponents(const full::FnProto::Components& info) const {
    const ZigAstView ast = astView(*this);
    const ZigDeclModifiers m = zig_ast_decl_modifiers(ast, info.fn_token, true);
    TokenIndex lparen;
    const TokenIndex name = zig_ast_fn_name(ast, info.fn_token, &lparen);
    return {optionalToken(m.visibility), optionalToken(m.linkage), optionalToken(m.library),
            optionalToken(name), lparen, info};
}

full::PtrType Ast::fullPtrTypeComponents(const full::PtrType::Components& info) const {
    const ZigPointerModifiers m = zig_ast_pointer_modifiers(astView(*this), info.main_token,
        info.align_node.value, info.addrspace_node.value, info.sentinel.value, info.bit_range_end.value, info.child_type);
    return {static_cast<full::PtrSize>(m.size), optionalToken(m.allowzero), optionalToken(m.const_token),
            optionalToken(m.volatile_token), info};
}

full::ContainerDecl Ast::fullContainerDeclComponents(const full::ContainerDecl::Components& info) const {
    return {optionalToken(zig_ast_container_layout(astView(*this), info.main_token)), info};
}

full::Switch Ast::fullSwitchComponents(const full::Switch::Components& info) const {
    return {info, optionalToken(zig_ast_label_before(astView(*this), info.switch_token))};
}

full::SwitchCase Ast::fullSwitchCaseComponents(const full::SwitchCase::Components& info, NodeIndex node) const {
    const ZigAstView ast = astView(*this);
    return {optionalToken(zig_ast_case_inline(ast, node, info.arrow_token, {info.values.data(), info.values.size()})),
            optionalToken(zig_ast_capture_after(ast, info.arrow_token)), info};
}

full::Asm Ast::fullAsmComponents(const full::Asm::Components& info) const {
    const std::size_t outputs = zig_ast_asm_outputs(astView(*this), {info.items.data(), info.items.size()});
    return {info, optionalToken(zig_ast_asm_volatile(astView(*this), info.asm_token)),
            info.items.subspan(0, outputs), info.items.subspan(outputs)};
}

full::While Ast::fullWhileComponents(const full::While::Components& info) const {
    const ZigFlowTokens t = zig_ast_flow_tokens(astView(*this), info.while_token, info.cond_expr, info.then_expr,
                                               info.else_expr.value, false);
    return {info, optionalToken(t.inline_token), optionalToken(t.label), optionalToken(t.payload),
            optionalToken(t.error), t.else_token == kNone ? 0 : t.else_token};
}

full::For Ast::fullForComponents(const full::For::Components& info) const {
    const ZigFlowTokens t = zig_ast_flow_tokens(astView(*this), info.for_token, info.inputs.back(), info.then_expr,
                                               info.else_expr.value, true);
    return {info, optionalToken(t.inline_token), optionalToken(t.label), t.payload, optionalToken(t.else_token)};
}

std::optional<full::VarDecl> Ast::fullVarDecl(NodeIndex node) const {
    ZigVarRecord r;
    if (!zig_ast_var_record(astView(*this), node, &r)) return std::nullopt;
    return fullVarDeclComponents({r.token, opt(r.type), opt(r.align), opt(r.addrspace), opt(r.section), opt(r.init)});
}

std::optional<full::If> Ast::fullIf(NodeIndex node) const {
    ZigIfRecord r;
    if (!zig_ast_if_record(astView(*this), node, &r)) return std::nullopt;
    return fullIfComponents({r.token, r.cond, r.then_expr, opt(r.else_expr)});
}

std::optional<full::While> Ast::fullWhile(NodeIndex node) const {
    ZigWhileRecord r;
    if (!zig_ast_while_record(astView(*this), node, &r)) return std::nullopt;
    return fullWhileComponents({r.token, r.cond, opt(r.continuation), r.then_expr, opt(r.else_expr)});
}

std::optional<full::For> Ast::fullFor(NodeIndex node) const {
    ZigForRecord r;
    if (!zig_ast_for_record(astView(*this), node, &r)) return std::nullopt;
    return fullForComponents({r.token, {r.inputs.items, r.inputs.len}, r.then_expr, opt(r.else_expr)});
}

std::optional<full::ContainerField> Ast::fullContainerField(NodeIndex node) const {
    ZigFieldRecord r;
    if (!zig_ast_field_record(astView(*this), node, &r)) return std::nullopt;
    return fullContainerFieldComponents({r.token, opt(r.type), opt(r.align), opt(r.value), r.tuple_like});
}

std::optional<full::FnProto> Ast::fullFnProto(NodeBuffer1& buffer, NodeIndex node) const {
    ZigFnRecord r;
    if (!zig_ast_fn_record(astView(*this), node, buffer.data(), &r)) return std::nullopt;
    return fullFnProtoComponents({r.node, r.token, opt(r.result), {r.params.items, r.params.len},
                                  opt(r.align), opt(r.addrspace), opt(r.section), opt(r.callconv)});
}

std::optional<full::StructInit> Ast::fullStructInit(NodeBuffer2& buffer, NodeIndex node) const {
    ZigInitRecord r;
    if (!zig_ast_init_record(astView(*this), node, buffer.data(), false, &r)) return std::nullopt;
    return full::StructInit{{r.brace, {r.items.items, r.items.len}, opt(r.type)}};
}

std::optional<full::ArrayInit> Ast::fullArrayInit(NodeBuffer2& buffer, NodeIndex node) const {
    ZigInitRecord r;
    if (!zig_ast_init_record(astView(*this), node, buffer.data(), true, &r)) return std::nullopt;
    return full::ArrayInit{{r.brace, {r.items.items, r.items.len}, opt(r.type)}};
}

std::optional<full::ArrayType> Ast::fullArrayType(NodeIndex node) const {
    ZigArrayTypeRecord r;
    if (!zig_ast_array_type_record(astView(*this), node, &r)) return std::nullopt;
    return full::ArrayType{{r.bracket, r.count, opt(r.sentinel), r.element}};
}

std::optional<full::PtrType> Ast::fullPtrType(NodeIndex node) const {
    ZigPtrRecord r;
    if (!zig_ast_ptr_record(astView(*this), node, &r)) return std::nullopt;
    return fullPtrTypeComponents({r.token, opt(r.align), opt(r.addrspace), opt(r.sentinel),
                                  opt(r.bit_start), opt(r.bit_end), r.child});
}

std::optional<full::Slice> Ast::fullSlice(NodeIndex node) const {
    ZigSliceRecord r;
    if (!zig_ast_slice_record(astView(*this), node, &r)) return std::nullopt;
    return full::Slice{{r.sliced, r.bracket, r.start, opt(r.end), opt(r.sentinel)}};
}

std::optional<full::ContainerDecl> Ast::fullContainerDecl(NodeBuffer2& buffer, NodeIndex node) const {
    ZigContainerRecord r;
    if (!zig_ast_container_record(astView(*this), node, buffer.data(), mode == Mode::zon, &r)) return std::nullopt;
    return fullContainerDeclComponents({r.token, optionalToken(r.enum_token), {r.members.items, r.members.len}, opt(r.arg)});
}

std::optional<full::Switch> Ast::fullSwitch(NodeIndex node) const {
    ZigSwitchRecord r;
    if (!zig_ast_switch_record(astView(*this), node, &r)) return std::nullopt;
    return full::Switch{{r.token, r.cond, {r.cases.items, r.cases.len}}, optionalToken(r.label)};
}

std::optional<full::SwitchCase> Ast::fullSwitchCase(NodeIndex node) const {
    ZigSwitchCaseRecord r;
    if (!zig_ast_switch_case_record(astView(*this), node, &r)) return std::nullopt;
    return fullSwitchCaseComponents({{r.values.items, r.values.len}, r.arrow, r.target}, node);
}

std::optional<full::Asm> Ast::fullAsm(NodeIndex node) const {
    ZigAsmRecord r;
    if (!zig_ast_asm_record(astView(*this), node, &r)) return std::nullopt;
    return fullAsmComponents({r.token, r.template_expr, {r.items.items, r.items.len}, opt(r.clobbers), r.rparen});
}

std::optional<full::Call> Ast::fullCall(NodeBuffer1& buffer, NodeIndex node) const {
    ZigCallRecord r;
    if (!zig_ast_call_record(astView(*this), node, buffer.data(), &r)) return std::nullopt;
    return full::Call{{r.paren, r.callee, {r.params.items, r.params.len}}};
}

std::optional<std::span<const NodeIndex>> Ast::builtinCallParams(NodeBuffer2& buffer, NodeIndex node) const {
    ZigNodeSlice slice;
    if (!zig_ast_builtin_parameters(astView(*this), node, buffer.data(), &slice)) return std::nullopt;
    return std::span<const NodeIndex>{slice.items, slice.len};
}

std::optional<std::span<const NodeIndex>> Ast::blockStatements(NodeBuffer2& buffer, NodeIndex node) const {
    ZigNodeSlice slice;
    if (!zig_ast_block_statements(astView(*this), node, buffer.data(), &slice)) return std::nullopt;
    return std::span<const NodeIndex>{slice.items, slice.len};
}

// ---- full.* methods ------------------------------------------------------------

TokenIndex full::VarDecl::firstToken() const {
    return zig_ast_var_first({visib_token.value_or(kNone), extern_export_token.value_or(kNone),
                              lib_name.value_or(kNone), threadlocal_token.value_or(kNone),
                              comptime_token.value_or(kNone)}, ast.mut_token);
}

void full::ContainerField::convertToNonTupleLike(const Ast& tree) {
    if (!zig_ast_tuple_to_named(astView(tree), ast.type_expr.value, ast.tuple_like)) return;
    ast.type_expr = OptionalIndex::none();
    ast.tuple_like = false;
}

std::optional<full::FnProto::Param> full::FnProto::Iterator::next() {
    const auto params = fn_proto->ast.params;
    ZigParameterIterator iterator{astView(*tree), {params.data(), params.size()}, param_i, tok_i, tok_flag};
    ZigParameter param;
    const bool found = zig_ast_parameter_next(&iterator, &param);
    param_i = iterator.param_index;
    tok_i = iterator.token;
    tok_flag = iterator.scan_token;
    if (!found) return std::nullopt;
    return Param{optionalToken(param.first_doc_comment), optionalToken(param.name_token),
                 optionalToken(param.comptime_noalias), optionalToken(param.anytype_ellipsis), optionalToken(param.type)};
}

full::FnProto::Iterator full::FnProto::iterate(const Ast& tree) const {
    return Iterator{&tree, this, 0, lparen + 1, true};
}

// ---- spans ---------------------------------------------------------------------

Span Ast::nodeToSpan(NodeIndex node) const {
    return tokensToSpan(firstToken(node), lastToken(node), nodeMainToken(node));
}

Span Ast::tokenToSpan(TokenIndex token) const { return tokensToSpan(token, token, token); }

Span Ast::tokensToSpan(TokenIndex start, TokenIndex end, TokenIndex main) const {
    return zig_ast_tokens_to_span(sourceView(*this), astView(*this), start, end, main);
}

std::vector<RenderedError> renderErrors(const Ast& tree) {
    struct Storage {
        ZigRenderedErrors errors;
        ~Storage() { zig_ast_rendered_errors_free(&errors); }
    } storage{zig_ast_render_errors(sourceView(tree), astView(tree), tree.errors.data(), tree.errors.size())};
    std::vector<RenderedError> out;
    out.reserve(storage.errors.len);
    for (size_t i = 0; i < storage.errors.len; i++) {
        const ZigRenderedError& e = storage.errors.items[i];
        out.push_back({e.byte_offset, e.line, e.column, std::string(str_cstr(&e.message), e.message.len), e.is_note});
    }
    return out;
}

}  // namespace zig
