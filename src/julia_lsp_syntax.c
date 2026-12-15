#include "julia_lsp_syntax.h"

enum {
#define JULIA_LEX_KIND(symbol, spelling, value) symbol = value,
#include "julia_lexer_kinds.inc"
#undef JULIA_LEX_KIND
    TRIVIA_FLAG = 1u << 0,
    DOTOP_FLAG = 1u << 1,
};

static const JuliaLspNodeKind node_kinds[] = {
    [JL_Identifier] = JULIA_LSP_NODE_Ident,
    [JL_MacroName] = JULIA_LSP_NODE_MacroName,
    [JL_StringMacroName] = JULIA_LSP_NODE_StrMacroName,
    [JL_CmdMacroName] = JULIA_LSP_NODE_StrMacroName,
    [JL_var] = JULIA_LSP_NODE_Var,
    [JL_call] = JULIA_LSP_NODE_Call,
    [JL_dotcall] = JULIA_LSP_NODE_DotCall,
    [JL_macrocall] = JULIA_LSP_NODE_MacroCall,
    [JL_function] = JULIA_LSP_NODE_Function,
    [JL_macro] = JULIA_LSP_NODE_Macro,
    [JL_struct] = JULIA_LSP_NODE_Struct,
    [JL_abstract] = JULIA_LSP_NODE_Abstract,
    [JL_primitive] = JULIA_LSP_NODE_Primitive,
    [JL_module] = JULIA_LSP_NODE_Module,
    [JL_let] = JULIA_LSP_NODE_Let,
    [JL_for] = JULIA_LSP_NODE_For,
    [JL_while] = JULIA_LSP_NODE_While,
    [JL_if] = JULIA_LSP_NODE_If,
    [JL_elseif] = JULIA_LSP_NODE_Elseif,
    [JL_else] = JULIA_LSP_NODE_Else,
    [JL_try] = JULIA_LSP_NODE_Try,
    [JL_catch] = JULIA_LSP_NODE_Catch,
    [JL_finally] = JULIA_LSP_NODE_Finally,
    [JL_block] = JULIA_LSP_NODE_Block,
    [JL_EQ] = JULIA_LSP_NODE_Assign,
    [JL_PLUS_EQ] = JULIA_LSP_NODE_OpAssign,
    [JL_MINUS_EQ] = JULIA_LSP_NODE_OpAssign,
    [JL_STAR_EQ] = JULIA_LSP_NODE_OpAssign,
    [JL_SLASH_EQ] = JULIA_LSP_NODE_OpAssign,
    [JL_SLASH_SLASH_EQ] = JULIA_LSP_NODE_OpAssign,
    [JL_BACKSLASH_EQ] = JULIA_LSP_NODE_OpAssign,
    [JL_CARET_EQ] = JULIA_LSP_NODE_OpAssign,
    [JL_DIVIDE_EQ] = JULIA_LSP_NODE_OpAssign,
    [JL_PERCENT_EQ] = JULIA_LSP_NODE_OpAssign,
    [JL_LT_LT_EQ] = JULIA_LSP_NODE_OpAssign,
    [JL_GT_GT_EQ] = JULIA_LSP_NODE_OpAssign,
    [JL_GT_GT_GT_EQ] = JULIA_LSP_NODE_OpAssign,
    [JL_BAR_EQ] = JULIA_LSP_NODE_OpAssign,
    [JL_AMPER_EQ] = JULIA_LSP_NODE_OpAssign,
    [JL_XOR_EQ] = JULIA_LSP_NODE_OpAssign,
    [JL_DOLLAR_EQ] = JULIA_LSP_NODE_OpAssign,
    [JL_local] = JULIA_LSP_NODE_Local,
    [JL_global] = JULIA_LSP_NODE_Global,
    [JL_const] = JULIA_LSP_NODE_Const,
    [JL_return] = JULIA_LSP_NODE_Return,
    [JL_break] = JULIA_LSP_NODE_Break,
    [JL_continue] = JULIA_LSP_NODE_Continue,
    [JL_tuple] = JULIA_LSP_NODE_Tuple,
    [JL_parameters] = JULIA_LSP_NODE_Parameters,
    [JL_FUNCTION_ARROW] = JULIA_LSP_NODE_Arrow,
    [JL_do] = JULIA_LSP_NODE_Do,
    [JL_quote] = JULIA_LSP_NODE_Quote,
    [JL_DOLLAR] = JULIA_LSP_NODE_Interp,
    [JL_DOT] = JULIA_LSP_NODE_Dot,
    [JL_DOUBLE_COLON] = JULIA_LSP_NODE_DColon,
    [JL_where] = JULIA_LSP_NODE_Where,
    [JL_curly] = JULIA_LSP_NODE_Curly,
    [JL_braces] = JULIA_LSP_NODE_Braces,
    [JL_comprehension] = JULIA_LSP_NODE_Comprehension,
    [JL_typed_comprehension] = JULIA_LSP_NODE_Comprehension,
    [JL_generator] = JULIA_LSP_NODE_Generator,
    [JL_filter] = JULIA_LSP_NODE_Filter,
    [JL_cartesian_iterator] = JULIA_LSP_NODE_CartIter,
    [JL_using] = JULIA_LSP_NODE_Using,
    [JL_import] = JULIA_LSP_NODE_Import,
    [JL_export] = JULIA_LSP_NODE_Export,
    [JL_public] = JULIA_LSP_NODE_Public,
    [JL_importpath] = JULIA_LSP_NODE_ImportPath,
    [JL_COLON] = JULIA_LSP_NODE_Colon,
    [JL_as] = JULIA_LSP_NODE_As,
    [JL_ELLIPSIS] = JULIA_LSP_NODE_Splat,
    [JL_ref] = JULIA_LSP_NODE_Ref,
    [JL_string] = JULIA_LSP_NODE_String,
    [JL_String] = JULIA_LSP_NODE_StrLit,
    [JL_parens] = JULIA_LSP_NODE_Parens,
    [JL_error] = JULIA_LSP_NODE_Error,
    [JL_toplevel] = JULIA_LSP_NODE_Toplevel,
    [JL_doc] = JULIA_LSP_NODE_Doc,
    [JL_LT_COLON] = JULIA_LSP_NODE_Subtype,
    [JL_GT_COLON] = JULIA_LSP_NODE_Supertype,
    [JL_outer] = JULIA_LSP_NODE_Outer,
    [JL_inert] = JULIA_LSP_NODE_Inert,
    [JL_false] = JULIA_LSP_NODE_False,
    [JL_true] = JULIA_LSP_NODE_True,
    [JL_QUESTION] = JULIA_LSP_NODE_Ternary,
    [JL_AMPER_AMPER] = JULIA_LSP_NODE_AndAnd,
    [JL_BAR_BAR] = JULIA_LSP_NODE_OrOr,
    [JL_vect] = JULIA_LSP_NODE_Vect,
    [JL_Integer] = JULIA_LSP_NODE_Integer,
    [JL_BinInt] = JULIA_LSP_NODE_Integer,
    [JL_HexInt] = JULIA_LSP_NODE_Integer,
    [JL_OctInt] = JULIA_LSP_NODE_Integer,
    [JL_Float] = JULIA_LSP_NODE_Float,
    [JL_Float32] = JULIA_LSP_NODE_Float,
    [JL_Char] = JULIA_LSP_NODE_Char,
};

static bool keep_node(const JuliaGreenNode *node) {
    JuliaKind kind = node->kind;
    bool error = (kind >= JL_ErrorEofMultiComment && kind <= JL_error) ||
        kind == JL_ErrorInvalidOperator || kind == JL_ErrorDoubleStar;
    bool trivia = (node->flags & TRIVIA_FLAG) || kind == JL_Whitespace || kind == JL_NewlineWs || kind == JL_Comment;
    return error || !trivia;
}

typedef struct SyntaxParent {
    uint32_t end;
    int node;
} SyntaxParent;

void julia_lsp_syntax_build(JuliaLspSyntax *syntax, const JuliaGreenTree *green) {
    *syntax = (JuliaLspSyntax){.root = -1};
    if (!green->len) return;
    ARRAY(SyntaxParent) parents = ARRAY_INIT;

    for (uint32_t i = 0; i < green->len;) {
        while (parents.len && i >= array_last(&parents).end) --parents.len;
        const JuliaGreenNode *entry = &green->items[i];
        if (i && !keep_node(entry)) {
            i = entry->end;
            continue;
        }
        int parent = parents.len ? array_last(&parents).node : -1;
        int id = (int)syntax->nodes.len;
        JuliaKind kind = entry->kind;
        JuliaLspNodeKind mapped = kind < sizeof(node_kinds) / sizeof(node_kinds[0]) ?
            node_kinds[kind] : JULIA_LSP_NODE_Other;
        if (mapped == JULIA_LSP_NODE_Assign && (entry->flags & DOTOP_FLAG)) mapped = JULIA_LSP_NODE_DotAssign;
        JuliaLspNode node = {
            .k = mapped, .kind = kind, .flags = entry->flags, .b = entry->offset,
            .e = entry->offset + entry->span, .parent = parent, .leaf = entry->leaf,
        };
        array_push(&syntax->nodes, node);
        if (parent >= 0) ++syntax->nodes.items[parent].nkid;
        if (entry->end > i + 1) array_push(&parents, ((SyntaxParent){entry->end, id}));
        ++i;
    }
    array_free(&parents);

    // Reserve contiguous slots per parent, then fill them in preorder.
    uint32_t offset = 0;
    for (size_t i = 0; i < syntax->nodes.len; ++i) {
        JuliaLspNode *node = &syntax->nodes.items[i];
        node->kid0 = offset;
        offset += node->nkid;
        node->nkid = 0;
    }
    if (offset) array_resize(&syntax->kids, offset);
    for (uint32_t i = 1; i < syntax->nodes.len; ++i) {
        JuliaLspNode *parent = &syntax->nodes.items[syntax->nodes.items[i].parent];
        syntax->kids.items[parent->kid0 + parent->nkid++] = i;
    }
    syntax->root = 0;
}

void julia_lsp_syntax_free(JuliaLspSyntax *syntax) {
    array_free(&syntax->nodes);
    array_free(&syntax->kids);
    syntax->root = -1;
}

int julia_lsp_syntax_node_at(const JuliaLspSyntax *syntax, uint32_t byte) {
    int best = -1;
    for (size_t i = 0; i < syntax->nodes.len; ++i) {
        const JuliaLspNode *node = &syntax->nodes.items[i];
        // Descendants follow their parents in preorder.
        if (node->b <= byte && byte < node->e) best = (int)i;
    }
    return best;
}

StrView julia_lsp_syntax_name(const JuliaLspSyntax *syntax, StrView source, int id) {
    if (id < 0) return SV_LIT("");
    const JuliaLspNode *node = &syntax->nodes.items[id];
    if (node->k == JULIA_LSP_NODE_Var) {
        // A var"..." name is the text of the identifier inside the quotes.
        if (!node->nkid) return SV_LIT("");
        node = &syntax->nodes.items[syntax->kids.items[node->kid0]];
    }
    return sv_sub(source, node->b, node->e - node->b);
}

static void append_source_line(JuliaLspSource *source, StrView text) {
    if (source->lines.len) str_push(&source->text, '\n');
    JuliaLspLine line = {(uint32_t)source->text.len, (uint32_t)text.len};
    array_push(&source->lines, line);
    str_append(&source->text, text);
}


void julia_lsp_source_build_text(JuliaLspSource *source, StrView text) {
    *source = (JuliaLspSource){0};
    StrView line;
    while (sv_split_next(&text, '\n', &line)) {
        if (line.len && line.ptr[line.len - 1] == '\r') --line.len;
        append_source_line(source, line);
    }
}

void julia_lsp_source_free(JuliaLspSource *source) {
    str_free(&source->text);
    array_free(&source->lines);
}

StrView julia_lsp_source_line(const JuliaLspSource *source, size_t line) {
    if (line >= source->lines.len) return SV_LIT("");
    JuliaLspLine item = source->lines.items[line];
    return sv_sub(str_view(&source->text), item.start, item.length);
}

void julia_lsp_source_position(const JuliaLspSource *source, uint32_t byte, int *line, int *column) {
    if (byte > source->text.len) byte = (uint32_t)source->text.len;
    size_t low = 0, high = source->lines.len;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        if (byte < source->lines.items[mid].start) high = mid;
        else low = mid + 1;
    }
    size_t index = low ? low - 1 : 0;
    uint32_t start = low ? source->lines.items[index].start : 0;
    *line = (int)index;
    *column = (int)(byte - start);
}

uint32_t julia_lsp_source_offset(const JuliaLspSource *source, int line, int column) {
    if (line < 0) return 0;
    if ((size_t)line >= source->lines.len) return (uint32_t)source->text.len;
    JuliaLspLine item = source->lines.items[line];
    uint32_t offset = column > 0 ? (uint32_t)column : 0;
    return item.start + (offset < item.length ? offset : item.length);
}
