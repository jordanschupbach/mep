#pragma once

// The shared analysis behind crystal_lsp.h's features: the parse (with
// recovery for a file being edited), the scopes and every local's
// occurrences, the names the file defines, and a reader's type inference.
// Internal to mep-crystal-lsp.

#include <map>
#include <memory>
#include <string>
#include <vector>
#include <utility>

#include "crystal_lsp_references.h"
#include "crystal_lsp_bindings.h"
#include "crystal_ast.h"
#include "crystal_lsp.h"

namespace crlsp {

using crystal::Node;
using crystal::NodeKind;

enum class ScopeKind { File, Type, Def, Block, Proc };

struct Scope {
    ScopeKind kind = ScopeKind::File;
    int parent = -1;
    CrRange range;              // where it is (for the cursor)
    std::string owner;          // enclosing type path ("" at the top level)
    StrMap vars;  // name -> local id

    Scope() { strmap_init(&vars, sizeof(int)); }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
    Scope(Scope&& other) noexcept
        : kind(other.kind), parent(other.parent), range(other.range), owner(std::move(other.owner)),
          vars(std::exchange(other.vars, {})), has_macro(other.has_macro) {}
    ~Scope() { strmap_free(&vars); }

    CrystalBindingScope Bindings() const {
        return {&vars, parent, kind == ScopeKind::Block || kind == ScopeKind::Proc};
    }
    bool has_macro = false;           // macro code inside: names may be used there unseen
};

struct Local {
    std::string name;
    int scope = 0;
    CrRange def_range;
    CrystalLocalOccurrenceChain occs{};
    bool is_param = false;        // a def's (or proc's) parameter
    bool is_block_param = false;  // a block's
    bool abstract_owner = false;  // a parameter of an abstract def or one with an empty body
    Node *declared_type = nullptr;
    Node *first_value = nullptr;
    int bind_kind = 0;  // first bound by: 0 an assignment, 1 a multiple assignment, 2 `rescue x`, 3 `out x`
};

enum class NameKind {
    Call = CRYSTAL_NAME_CALL, DefName = CRYSTAL_NAME_DEFINITION, Path = CRYSTAL_NAME_PATH,
    InstanceVar = CRYSTAL_NAME_INSTANCE_VAR, ClassVar = CRYSTAL_NAME_CLASS_VAR,
};

/** @brief A definition the file makes (or one in the workspace: see CrProjectDef). */
struct Def {
    std::string kind;   // as CrProjectDef::kind, plus "getter"/"setter" for macro-made accessors
    std::string owner;
    std::string name;
    std::string signature;
    std::string doc;
    std::string ret;
    std::string superclass;
    std::vector<std::string> includes;
    bool class_method = false;
    bool is_abstract = false;
    CrRange range;       // the name
    CrRange full_range;  // the whole definition
    Node *node = nullptr;
    int parent = -1;     // enclosing type's index in defs (outline nesting)
};

struct Analysis {
    Analysis() = default;
    Analysis(const Analysis&) = delete;
    Analysis& operator=(const Analysis&) = delete;
    ~Analysis() {
        crystal_lsp_free_local_occurrences(&local_occs);
        crystal_lsp_free_name_occurrences(&names);
    }

    std::vector<std::string> lines;
    crystal::Ast ast;
    Node *root = nullptr;
    bool ok = false;        // the file as it stands parses
    bool repaired = false;  // root comes from a copy with broken lines blanked
    std::string error;
    int error_line = 0;  // 0-based
    int error_col = 0;   // byte
    std::vector<std::pair<CrRange, std::string>> warnings;

    std::vector<Scope> scopes;
    std::vector<Local> locals;
    CrystalLocalOccurrences local_occs{};
    CrystalNameOccurrences names{};
    std::vector<Def> defs;
    std::vector<CrRange> unreachable_ranges;
    std::vector<std::pair<CrRange, std::string>> shadows;  // a block parameter hiding an outer local
    std::vector<Node *> require_nodes;

    /** @brief The range [loc, end] of 1-based character positions (end inclusive), as a byte range. */
    CrRange RangeOf(crystal::Location loc, crystal::Location end) const;
    /** @brief A range starting at loc spanning `chars` characters. */
    CrRange RangeAt(crystal::Location loc, int chars) const;
    CrRange NodeRange(const Node *n) const;
};

/** @brief Parses and analyzes. When the file does not parse, the error is kept and the tree comes from a copy
 *         with the offending lines blanked (up to a bound), so outline and navigation keep working. */
std::unique_ptr<Analysis> Analyze(const std::vector<std::string> &lines);

bool Contains(const CrRange &r, int line, int col);
bool Before(int l1, int c1, int l2, int c2);

/** @brief The innermost scope containing a position. */
int ScopeAt(const Analysis &a, int line, int col);

/** @brief A type expression as Crystal writes it ("Array(String)", "Int32 | Nil"...). */
std::string TypeText(const Node *n);

/** @brief A reader's type of an expression ("" when not visible). */
std::string InferType(const Analysis &a, const Node *n, int depth = 0);

/** @brief The header of a definition as written: "def split(separator : String) : Array(String)". */
std::string HeaderText(const Analysis &a, const Node *n);

/** @brief "Array(String)?" -> "Array", "Foo::Bar | Nil" -> "Foo::Bar". */
std::string BaseType(const std::string &type);

}  // namespace crlsp
