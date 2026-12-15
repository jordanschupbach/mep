#pragma once

// mep-zig-lsp's semantic checks: the part of Zig's own AstGen
// (lib/std/zig/AstGen.zig, MIT, Copyright (c) Zig contributors) that
// `zig ast-check` reports without types -- scopes and names (undeclared
// identifiers, unused locals/parameters/captures, `var` never mutated,
// pointless discards, shadowing, redeclaration), labels, container member
// names, builtin names and arities, number/string/char literal checks,
// `return`/`try`/`break`/`continue` placement, unreachable code -- ported
// decision for decision so the messages, positions and the per-declaration
// "stop at the first hard error" behaviour are AstGen's own.
//
// It also records what the language server needs from the same walk: which
// declaration every identifier resolves to, and the scopes with the names
// visible in each (for completion).
//
// Pure: no I/O; works on a tree from zig::parse (zig_ast.h). Only run it
// on a tree without parse errors (AstGen does not run otherwise).

#include "zig_check_result.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Check a parse-error-free AST. The caller frees the returned records. */
ZigCheckResult zig_check_run(ZigAstView tree, StrView source, bool zon);

#ifdef __cplusplus
}

#include <cstdint>
#include <string>
#include <vector>

#include "base/cxx_shim.h"
#include "zig_ast.h"

namespace zigcheck {

struct Note {
    std::uint32_t byte_offset = 0;  // into the source
    std::string message;
};

struct Diagnostic {
    std::uint32_t byte_offset = 0;      // where Zig puts the caret
    std::uint32_t end_offset = 0;       // end of the token/node it is about (>= byte_offset)
    std::string message;                // exactly AstGen's text
    std::string code;                   // stable id: unused-local, undeclared-identifier, ...
    std::vector<Note> notes;
};

enum class BindingKind {
    container_const = ZIG_BINDING_CONTAINER_CONST,  // `const x = ...;` in a container (file or struct/union/enum/opaque)
    container_var = ZIG_BINDING_CONTAINER_VAR,
    function = ZIG_BINDING_FUNCTION,         // container-level `fn`
    test = ZIG_BINDING_TEST,             // named test (`test name {}` with an identifier)
    field = ZIG_BINDING_FIELD,            // container field (not in scope by itself; for symbols/navigation)
    local_const = ZIG_BINDING_LOCAL_CONST,
    local_var = ZIG_BINDING_LOCAL_VAR,
    param = ZIG_BINDING_PARAM,
    capture = ZIG_BINDING_CAPTURE,          // if/while/for/switch/catch/errdefer payloads
    label = ZIG_BINDING_LABEL,            // block/loop/switch labels
};

struct Binding {
    zig::TokenIndex name_token = 0;  // the declaring identifier
    BindingKind kind = BindingKind::local_const;
    zig::NodeIndex node = 0;         // the declaration's node (0 when none, e.g. a capture)
    int scope = -1;                  // index into Result::scopes where it is declared
};

struct Scope {
    std::uint32_t start = 0, end = 0;  // byte range where the scope's names are visible
    int parent = -1;
    bool is_container = false;          // a namespace: names visible in the whole range, order-free
    zig::NodeIndex node = 0;            // the container / block / fn node
    std::vector<int> bindings;          // indices into Result::bindings
};

struct Result {
    std::vector<Diagnostic> diagnostics;
    std::vector<Binding> bindings;
    std::vector<Scope> scopes;
    // For every identifier token that resolves: (use token, binding index).
    // Declaring tokens are not listed here. Field accesses (`a.b`) and enum
    // literals are not resolved (that needs types).
    std::vector<std::pair<zig::TokenIndex, int>> references;
};

namespace detail {

inline Result projectResult(const ZigCheckResult &res) {
    Result out;
    out.diagnostics.reserve(res.diagnostics.len);
    for (size_t i = 0; i < res.diagnostics.len; ++i) {
        const auto &record = res.diagnostics.items[i];
        Diagnostic diagnostic{record.byte_offset, record.end_offset, mepc::to_std(record.message), record.code, {}};
        diagnostic.notes.reserve(record.notes.len);
        for (size_t j = 0; j < record.notes.len; ++j) {
            const auto &note = record.notes.items[j];
            diagnostic.notes.push_back({note.byte_offset, mepc::to_std(note.message)});
        }
        out.diagnostics.push_back(std::move(diagnostic));
    }
    out.scopes.reserve(res.scopes.len);
    for (size_t i = 0; i < res.scopes.len; ++i) {
        const auto &record = res.scopes.items[i];
        Scope scope{record.start, record.end, record.parent, record.is_container, record.node, {}};
        if (record.bindings.len)
            scope.bindings.assign(record.bindings.items, record.bindings.items + record.bindings.len);
        out.scopes.push_back(std::move(scope));
    }
    out.bindings.reserve(res.bindings.len);
    for (size_t i = 0; i < res.bindings.len; ++i) {
        const auto &record = res.bindings.items[i];
        out.bindings.push_back({record.name_token, static_cast<BindingKind>(record.kind), record.node, record.scope});
    }
    out.references.reserve(res.references.len);
    for (size_t i = 0; i < res.references.len; ++i)
        out.references.emplace_back(res.references.items[i].token, res.references.items[i].binding);
    return out;
}

}  // namespace detail

/** @brief Runs the checks over a parsed tree (no parse errors). */
inline Result Check(const zig::Ast &tree) {
    struct OwnedResult {
        ZigCheckResult result;
        ~OwnedResult() { zig_check_result_free(&result); }
    } checked{zig_check_run(tree.nativeView(), mepc::sv(tree.source), tree.mode == zig::Mode::zon)};
    return detail::projectResult(checked.result);
}

}  // namespace zigcheck

#endif
