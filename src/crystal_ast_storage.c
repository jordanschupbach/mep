#include "crystal_ast_storage.h"

#include <stdalign.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"

typedef struct CrystalAstEntry {
    struct CrystalAstEntry* previous;
    alignas(max_align_t) unsigned char payload[];
} CrystalAstEntry;

struct CrystalAstStorage {
    Arena arena;
    CrystalAstEntry* newest;
    size_t count;
};

void* crystal_ast_storage_make(CrystalAstStorage** storage, size_t node_size, CrystalNodeKind kind,
                               CrystalAstInit init) {
    if (!*storage) {
        *storage = xcalloc(1, sizeof(**storage));
        arena_init(&(*storage)->arena);
    }
    if (node_size > SIZE_MAX - sizeof(CrystalAstEntry)) abort();
    CrystalAstEntry* entry = arena_alloc(&(*storage)->arena, sizeof(*entry) + node_size);
    void* node = entry->payload;
    init(node, kind);
    entry->previous = (*storage)->newest;
    (*storage)->newest = entry;
    ++(*storage)->count;
    return node;
}

size_t crystal_ast_storage_size(const CrystalAstStorage* storage) {
    return storage ? storage->count : 0;
}

void crystal_ast_storage_free(CrystalAstStorage* storage, CrystalAstDestroy destroy) {
    if (!storage) return;
    for (CrystalAstEntry* entry = storage->newest; entry; entry = entry->previous)
        destroy(entry->payload);
    arena_free(&storage->arena);
    free(storage);
}

const char* crystal_node_kind_name(CrystalNodeKind k) {
    switch (k) {
        case CRYSTAL_NODE_Nop: return "Nop";
        case CRYSTAL_NODE_Expressions: return "Expressions";
        case CRYSTAL_NODE_NilLiteral: return "NilLiteral";
        case CRYSTAL_NODE_BoolLiteral: return "BoolLiteral";
        case CRYSTAL_NODE_NumberLiteral: return "NumberLiteral";
        case CRYSTAL_NODE_CharLiteral: return "CharLiteral";
        case CRYSTAL_NODE_StringLiteral: return "StringLiteral";
        case CRYSTAL_NODE_StringInterpolation: return "StringInterpolation";
        case CRYSTAL_NODE_SymbolLiteral: return "SymbolLiteral";
        case CRYSTAL_NODE_ArrayLiteral: return "ArrayLiteral";
        case CRYSTAL_NODE_HashLiteral: return "HashLiteral";
        case CRYSTAL_NODE_NamedTupleLiteral: return "NamedTupleLiteral";
        case CRYSTAL_NODE_RangeLiteral: return "RangeLiteral";
        case CRYSTAL_NODE_RegexLiteral: return "RegexLiteral";
        case CRYSTAL_NODE_TupleLiteral: return "TupleLiteral";
        case CRYSTAL_NODE_Var: return "Var";
        case CRYSTAL_NODE_Block: return "Block";
        case CRYSTAL_NODE_Call: return "Call";
        case CRYSTAL_NODE_NamedArgument: return "NamedArgument";
        case CRYSTAL_NODE_If: return "If";
        case CRYSTAL_NODE_Unless: return "Unless";
        case CRYSTAL_NODE_Assign: return "Assign";
        case CRYSTAL_NODE_OpAssign: return "OpAssign";
        case CRYSTAL_NODE_MultiAssign: return "MultiAssign";
        case CRYSTAL_NODE_InstanceVar: return "InstanceVar";
        case CRYSTAL_NODE_ReadInstanceVar: return "ReadInstanceVar";
        case CRYSTAL_NODE_ClassVar: return "ClassVar";
        case CRYSTAL_NODE_Global: return "Global";
        case CRYSTAL_NODE_And: return "And";
        case CRYSTAL_NODE_Or: return "Or";
        case CRYSTAL_NODE_Arg: return "Arg";
        case CRYSTAL_NODE_ProcNotation: return "ProcNotation";
        case CRYSTAL_NODE_Def: return "Def";
        case CRYSTAL_NODE_Macro: return "Macro";
        case CRYSTAL_NODE_Not: return "Not";
        case CRYSTAL_NODE_PointerOf: return "PointerOf";
        case CRYSTAL_NODE_SizeOf: return "SizeOf";
        case CRYSTAL_NODE_InstanceSizeOf: return "InstanceSizeOf";
        case CRYSTAL_NODE_AlignOf: return "AlignOf";
        case CRYSTAL_NODE_InstanceAlignOf: return "InstanceAlignOf";
        case CRYSTAL_NODE_Out: return "Out";
        case CRYSTAL_NODE_OffsetOf: return "OffsetOf";
        case CRYSTAL_NODE_VisibilityModifier: return "VisibilityModifier";
        case CRYSTAL_NODE_IsA: return "IsA";
        case CRYSTAL_NODE_RespondsTo: return "RespondsTo";
        case CRYSTAL_NODE_Require: return "Require";
        case CRYSTAL_NODE_When: return "When";
        case CRYSTAL_NODE_Case: return "Case";
        case CRYSTAL_NODE_Select: return "Select";
        case CRYSTAL_NODE_ImplicitObj: return "ImplicitObj";
        case CRYSTAL_NODE_Path: return "Path";
        case CRYSTAL_NODE_ClassDef: return "ClassDef";
        case CRYSTAL_NODE_ModuleDef: return "ModuleDef";
        case CRYSTAL_NODE_AnnotationDef: return "AnnotationDef";
        case CRYSTAL_NODE_While: return "While";
        case CRYSTAL_NODE_Until: return "Until";
        case CRYSTAL_NODE_Generic: return "Generic";
        case CRYSTAL_NODE_TypeDeclaration: return "TypeDeclaration";
        case CRYSTAL_NODE_UninitializedVar: return "UninitializedVar";
        case CRYSTAL_NODE_Rescue: return "Rescue";
        case CRYSTAL_NODE_ExceptionHandler: return "ExceptionHandler";
        case CRYSTAL_NODE_ProcLiteral: return "ProcLiteral";
        case CRYSTAL_NODE_ProcPointer: return "ProcPointer";
        case CRYSTAL_NODE_Union: return "Union";
        case CRYSTAL_NODE_Self: return "Self";
        case CRYSTAL_NODE_Return: return "Return";
        case CRYSTAL_NODE_Break: return "Break";
        case CRYSTAL_NODE_Next: return "Next";
        case CRYSTAL_NODE_Yield: return "Yield";
        case CRYSTAL_NODE_Include: return "Include";
        case CRYSTAL_NODE_Extend: return "Extend";
        case CRYSTAL_NODE_LibDef: return "LibDef";
        case CRYSTAL_NODE_FunDef: return "FunDef";
        case CRYSTAL_NODE_TypeDef: return "TypeDef";
        case CRYSTAL_NODE_CStructOrUnionDef: return "CStructOrUnionDef";
        case CRYSTAL_NODE_EnumDef: return "EnumDef";
        case CRYSTAL_NODE_ExternalVar: return "ExternalVar";
        case CRYSTAL_NODE_Alias: return "Alias";
        case CRYSTAL_NODE_Metaclass: return "Metaclass";
        case CRYSTAL_NODE_Cast: return "Cast";
        case CRYSTAL_NODE_NilableCast: return "NilableCast";
        case CRYSTAL_NODE_TypeOf: return "TypeOf";
        case CRYSTAL_NODE_Annotation: return "Annotation";
        case CRYSTAL_NODE_MacroExpression: return "MacroExpression";
        case CRYSTAL_NODE_MacroLiteral: return "MacroLiteral";
        case CRYSTAL_NODE_MacroVerbatim: return "MacroVerbatim";
        case CRYSTAL_NODE_MacroIf: return "MacroIf";
        case CRYSTAL_NODE_MacroFor: return "MacroFor";
        case CRYSTAL_NODE_MacroVar: return "MacroVar";
        case CRYSTAL_NODE_Underscore: return "Underscore";
        case CRYSTAL_NODE_Splat: return "Splat";
        case CRYSTAL_NODE_DoubleSplat: return "DoubleSplat";
        case CRYSTAL_NODE_MagicConstant: return "MagicConstant";
        case CRYSTAL_NODE_Asm: return "Asm";
        case CRYSTAL_NODE_AsmOperand: return "AsmOperand";
    }
    return "?";
}



bool crystal_ast_is_unary(CrystalNodeKind kind) {
    switch (kind) {
    case CRYSTAL_NODE_Not:
    case CRYSTAL_NODE_PointerOf:
    case CRYSTAL_NODE_SizeOf:
    case CRYSTAL_NODE_InstanceSizeOf:
    case CRYSTAL_NODE_AlignOf:
    case CRYSTAL_NODE_InstanceAlignOf:
    case CRYSTAL_NODE_Out:
    case CRYSTAL_NODE_MacroVerbatim:
    case CRYSTAL_NODE_Splat:
    case CRYSTAL_NODE_DoubleSplat: return true;
    default: return false;
    }
}

CrystalAstLocation crystal_ast_location(const void* node, bool end, CrystalAstReadLocation read) {
    while (node) {
        CrystalAstLocationView view = read(node);
        if (!end) {
            if (view.start.line > 0 || view.kind != CRYSTAL_NODE_Expressions || !view.has_children)
                return view.start;
            node = view.first_child;
            continue;
        }
        if (view.end.line > 0) return view.end;
        switch (view.kind) {
        case CRYSTAL_NODE_Expressions:
        case CRYSTAL_NODE_Yield: node = view.last_child; break;
        case CRYSTAL_NODE_Assign:
        case CRYSTAL_NODE_OpAssign:
        case CRYSTAL_NODE_NamedArgument: node = view.value; break;
        case CRYSTAL_NODE_MultiAssign: node = view.last_assignment; break;
        case CRYSTAL_NODE_And:
        case CRYSTAL_NODE_Or:
        case CRYSTAL_NODE_Cast:
        case CRYSTAL_NODE_NilableCast: node = view.right; break;
        case CRYSTAL_NODE_VisibilityModifier:
        case CRYSTAL_NODE_Return:
        case CRYSTAL_NODE_Break:
        case CRYSTAL_NODE_Next: node = view.expression; break;
        case CRYSTAL_NODE_Include:
        case CRYSTAL_NODE_Extend: node = view.name; break;
        default:
            if (!crystal_ast_is_unary(view.kind)) return view.end;
            node = view.expression;
            break;
        }
    }
    return (CrystalAstLocation){0};
}


bool crystal_ast_accepts_doc(CrystalNodeKind kind) {
    switch (kind) {
    case CRYSTAL_NODE_Var:
    case CRYSTAL_NODE_Call:
    case CRYSTAL_NODE_Assign:
    case CRYSTAL_NODE_Arg:
    case CRYSTAL_NODE_Def:
    case CRYSTAL_NODE_Macro:
    case CRYSTAL_NODE_VisibilityModifier:
    case CRYSTAL_NODE_ClassDef:
    case CRYSTAL_NODE_ModuleDef:
    case CRYSTAL_NODE_AnnotationDef:
    case CRYSTAL_NODE_TypeDeclaration:
    case CRYSTAL_NODE_LibDef:
    case CRYSTAL_NODE_FunDef:
    case CRYSTAL_NODE_TypeDef:
    case CRYSTAL_NODE_CStructOrUnionDef:
    case CRYSTAL_NODE_EnumDef:
    case CRYSTAL_NODE_ExternalVar:
    case CRYSTAL_NODE_Alias:
    case CRYSTAL_NODE_Annotation: return true;
    default: return false;
    }
}

CrystalAstVisibilityAction crystal_ast_visibility_action(CrystalNodeKind kind) {
    switch (kind) {
    case CRYSTAL_NODE_Call:
    case CRYSTAL_NODE_Def:
    case CRYSTAL_NODE_Macro:
    case CRYSTAL_NODE_Path:
    case CRYSTAL_NODE_ClassDef:
    case CRYSTAL_NODE_ModuleDef:
    case CRYSTAL_NODE_LibDef:
    case CRYSTAL_NODE_EnumDef:
    case CRYSTAL_NODE_Alias: return CRYSTAL_VISIBILITY_SET;
    case CRYSTAL_NODE_Assign: return CRYSTAL_VISIBILITY_TARGET;
    default: return CRYSTAL_VISIBILITY_IGNORE;
    }
}

static int name_width(CrystalAstText text) {
    return (int)crystal_utf8_length(text.text, text.length);
}

int crystal_ast_name_size(CrystalAstName name, int* cached, CrystalAstNamePart part, const void* context) {
    switch (name.kind) {
    case CRYSTAL_NODE_Call:
        if (*cached == -1) {
            char last = name.primary.length ? name.primary.text[name.primary.length - 1] : 0;
            *cached = name_width(name.primary) - (last == '=' || last == '@');
        }
        return *cached;
    case CRYSTAL_NODE_Var:
    case CRYSTAL_NODE_InstanceVar:
    case CRYSTAL_NODE_Global:
    case CRYSTAL_NODE_Arg:
    case CRYSTAL_NODE_Def:
    case CRYSTAL_NODE_Macro: return name_width(name.primary);
    case CRYSTAL_NODE_Path: {
        int width = 0;
        for (size_t i = 0; i < name.path_count; ++i) width += name_width(part(context, i));
        return width + ((int)name.path_count - !name.global_path) * 2;
    }
    case CRYSTAL_NODE_TypeDeclaration:
    case CRYSTAL_NODE_UninitializedVar:
        if (name.variable_kind == CRYSTAL_NODE_Var || name.variable_kind == CRYSTAL_NODE_InstanceVar ||
            name.variable_kind == CRYSTAL_NODE_ClassVar) return name_width(name.variable);
        return 0;
    default: return 0;
    }
}

static void emit_hex_byte(unsigned byte, CrystalTextSink emit, void* context) {
    char out[5];
    snprintf(out, sizeof(out), "\\x%02X", byte);
    emit(context, out, 4);
}

void crystal_ast_dump_escape(CrystalAstText text, char quote, CrystalTextSink emit, void* context) {
    for (size_t i = 0; i < text.length;) {
        unsigned char byte = (unsigned char)text.text[i];
        if (byte < 0x80) {
            char c = (char)byte;
            if (c == quote || c == '\\') {
                char escape[] = {'\\', c};
                emit(context, escape, sizeof(escape));
            } else if (c == '\n') emit(context, "\\n", 2);
            else if (c == '\t') emit(context, "\\t", 2);
            else if (c == '\r') emit(context, "\\r", 2);
            else if (byte < 0x20 || byte == 0x7F) emit_hex_byte(byte, emit, context);
            else emit(context, &c, 1);
            ++i;
        } else {
            uint32_t codepoint;
            bool bad;
            int width = crystal_utf8_decode(text.text, text.length, i, &codepoint, &bad);
            if (bad) emit_hex_byte(byte, emit, context);
            else emit(context, text.text + i, (size_t)width);
            i += (size_t)width;
        }
    }
}

#define DUMP_LITERAL(text) (CrystalAstText){text, sizeof(text) - 1}

static void dump_text(const CrystalAstDumpOps* ops, void* context, CrystalAstText text) {
    if (text.length) ops->emit(context, text.text, text.length);
}

static void dump_indent(const CrystalAstDumpOps* ops, void* context, size_t depth) {
    static const char spaces[] = "                                ";
    while (depth > 16) {
        ops->emit(context, spaces, 32);
        depth -= 16;
    }
    if (depth) ops->emit(context, spaces, depth * 2);
}

static void dump_location(const CrystalAstDumpOps* ops, void* context, CrystalAstLocation loc) {
    if (loc.line <= 0) {
        ops->emit(context, "?", 1);
        return;
    }
    char text[64];
    int length = snprintf(text, sizeof(text), "%d:%d", loc.line, loc.column);
    if (length > 0) ops->emit(context, text, (size_t)length);
}

static void dump_node(const void* node, size_t depth, CrystalAstText label, const CrystalAstDumpOps* ops,
                      void* context);

static void dump_child(CrystalAstDumpChild child, size_t depth, const CrystalAstDumpOps* ops, void* context) {
    if (child.kind == CRYSTAL_DUMP_NODE) {
        dump_node(child.first, depth, child.label, ops, context);
        return;
    }
    dump_indent(ops, context, depth);
    dump_text(ops, context, child.label);
    if (child.kind == CRYSTAL_DUMP_HASH_ENTRY) {
        dump_text(ops, context, DUMP_LITERAL(": HashLiteral::Entry\n"));
        dump_node(child.first, depth + 1, DUMP_LITERAL("key"), ops, context);
        dump_node(child.second, depth + 1, DUMP_LITERAL("value"), ops, context);
    } else {
        dump_text(ops, context, DUMP_LITERAL(": NamedTupleLiteral::Entry key=\""));
        crystal_ast_dump_escape(child.key, '"', ops->emit, context);
        dump_text(ops, context, DUMP_LITERAL("\"\n"));
        dump_node(child.first, depth + 1, DUMP_LITERAL("value"), ops, context);
    }
}

static void dump_node(const void* node, size_t depth, CrystalAstText label, const CrystalAstDumpOps* ops,
                      void* context) {
    CrystalAstLocation start = crystal_ast_location(node, false, ops->location);
    CrystalAstLocation end = crystal_ast_location(node, true, ops->location);
    CrystalAstDumpNode view = ops->read(node);
    dump_indent(ops, context, depth);
    if (label.length) {
        dump_text(ops, context, label);
        dump_text(ops, context, DUMP_LITERAL(": "));
    }
    const char* kind = crystal_node_kind_name(view.kind);
    ops->emit(context, kind, strlen(kind));
    ops->emit(context, " ", 1);
    dump_location(ops, context, start);
    ops->emit(context, "-", 1);
    dump_location(ops, context, end);
    for (size_t i = 0; i < view.scalars; ++i) {
        ops->emit(context, " ", 1);
        dump_text(ops, context, ops->scalar(view.fields, i));
    }
    ops->emit(context, "\n", 1);
    for (size_t i = 0; i < view.children; ++i) dump_child(ops->child(view.fields, i), depth + 1, ops, context);
    ops->release(view.fields);
}

void crystal_ast_dump(const void* root, const CrystalAstDumpOps* ops, void* context) {
    dump_node(root, 0, (CrystalAstText){0}, ops, context);
}
