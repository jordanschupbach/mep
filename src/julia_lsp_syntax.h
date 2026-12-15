#ifndef MEP_JULIA_LSP_SYNTAX_H
#define MEP_JULIA_LSP_SYNTAX_H

#include "julia_green_tree.h"

#ifdef __cplusplus
enum class JuliaLspNodeKind : uint8_t {
#define JULIA_LSP_NODE_KIND(name) name
#else
typedef uint8_t JuliaLspNodeKind;
enum {
#define JULIA_LSP_NODE_KIND(name) JULIA_LSP_NODE_##name
#endif
    JULIA_LSP_NODE_KIND(Other), JULIA_LSP_NODE_KIND(Ident), JULIA_LSP_NODE_KIND(MacroName), JULIA_LSP_NODE_KIND(StrMacroName),
    JULIA_LSP_NODE_KIND(Var), JULIA_LSP_NODE_KIND(Call), JULIA_LSP_NODE_KIND(DotCall), JULIA_LSP_NODE_KIND(MacroCall),
    JULIA_LSP_NODE_KIND(Function), JULIA_LSP_NODE_KIND(Macro), JULIA_LSP_NODE_KIND(Struct), JULIA_LSP_NODE_KIND(Abstract),
    JULIA_LSP_NODE_KIND(Primitive), JULIA_LSP_NODE_KIND(Module), JULIA_LSP_NODE_KIND(Let), JULIA_LSP_NODE_KIND(For),
    JULIA_LSP_NODE_KIND(While), JULIA_LSP_NODE_KIND(If), JULIA_LSP_NODE_KIND(Elseif), JULIA_LSP_NODE_KIND(Else),
    JULIA_LSP_NODE_KIND(Try), JULIA_LSP_NODE_KIND(Catch), JULIA_LSP_NODE_KIND(Finally), JULIA_LSP_NODE_KIND(Block),
    JULIA_LSP_NODE_KIND(Assign), JULIA_LSP_NODE_KIND(OpAssign), JULIA_LSP_NODE_KIND(DotAssign), JULIA_LSP_NODE_KIND(Local),
    JULIA_LSP_NODE_KIND(Global), JULIA_LSP_NODE_KIND(Const), JULIA_LSP_NODE_KIND(Return), JULIA_LSP_NODE_KIND(Break),
    JULIA_LSP_NODE_KIND(Continue), JULIA_LSP_NODE_KIND(Tuple), JULIA_LSP_NODE_KIND(Parameters), JULIA_LSP_NODE_KIND(Arrow),
    JULIA_LSP_NODE_KIND(Do), JULIA_LSP_NODE_KIND(Quote), JULIA_LSP_NODE_KIND(Interp), JULIA_LSP_NODE_KIND(Dot),
    JULIA_LSP_NODE_KIND(DColon), JULIA_LSP_NODE_KIND(Where), JULIA_LSP_NODE_KIND(Curly), JULIA_LSP_NODE_KIND(Braces),
    JULIA_LSP_NODE_KIND(Comprehension), JULIA_LSP_NODE_KIND(Generator), JULIA_LSP_NODE_KIND(Filter), JULIA_LSP_NODE_KIND(CartIter),
    JULIA_LSP_NODE_KIND(Using), JULIA_LSP_NODE_KIND(Import), JULIA_LSP_NODE_KIND(Export), JULIA_LSP_NODE_KIND(Public),
    JULIA_LSP_NODE_KIND(ImportPath), JULIA_LSP_NODE_KIND(Colon), JULIA_LSP_NODE_KIND(As), JULIA_LSP_NODE_KIND(Splat),
    JULIA_LSP_NODE_KIND(Ref), JULIA_LSP_NODE_KIND(String), JULIA_LSP_NODE_KIND(StrLit), JULIA_LSP_NODE_KIND(Parens),
    JULIA_LSP_NODE_KIND(Error), JULIA_LSP_NODE_KIND(Toplevel), JULIA_LSP_NODE_KIND(Doc), JULIA_LSP_NODE_KIND(Subtype),
    JULIA_LSP_NODE_KIND(Supertype), JULIA_LSP_NODE_KIND(Outer), JULIA_LSP_NODE_KIND(Inert), JULIA_LSP_NODE_KIND(False),
    JULIA_LSP_NODE_KIND(True), JULIA_LSP_NODE_KIND(Ternary), JULIA_LSP_NODE_KIND(AndAnd), JULIA_LSP_NODE_KIND(OrOr),
    JULIA_LSP_NODE_KIND(Vect), JULIA_LSP_NODE_KIND(Integer), JULIA_LSP_NODE_KIND(Float), JULIA_LSP_NODE_KIND(Char),
    JULIA_LSP_NODE_KIND(Nothing),
};
#undef JULIA_LSP_NODE_KIND

#ifdef __cplusplus
extern "C" {
#endif

typedef struct JuliaLspNode {
    JuliaLspNodeKind k;
    JuliaKind kind;
    uint16_t flags;
    uint32_t b, e; // Half-open byte range.
    uint32_t kid0, nkid;
    int parent;
    bool leaf;
} JuliaLspNode;

typedef struct JuliaLspSyntax {
    ARRAY(JuliaLspNode) nodes;
    ARRAY(uint32_t) kids;
    int root;
} JuliaLspSyntax;

// Initialize an owned preorder view of the green tree with trivia removed.
void julia_lsp_syntax_build(JuliaLspSyntax *syntax, const JuliaGreenTree *green);
void julia_lsp_syntax_free(JuliaLspSyntax *syntax);

int julia_lsp_syntax_node_at(const JuliaLspSyntax *syntax, uint32_t byte);
StrView julia_lsp_syntax_name(const JuliaLspSyntax *syntax, StrView source, int node);

typedef struct JuliaLspLine {
    uint32_t start, length;
} JuliaLspLine;

typedef struct JuliaLspSource {
    Str text;
    ARRAY(JuliaLspLine) lines;
} JuliaLspSource;

void julia_lsp_source_build_text(JuliaLspSource *source, StrView text);
void julia_lsp_source_free(JuliaLspSource *source);
StrView julia_lsp_source_line(const JuliaLspSource *source, size_t line);
void julia_lsp_source_position(const JuliaLspSource *source, uint32_t byte, int *line, int *column);
uint32_t julia_lsp_source_offset(const JuliaLspSource *source, int line, int column);

#ifdef __cplusplus
}
#endif
#endif
