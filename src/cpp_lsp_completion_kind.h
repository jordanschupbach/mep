#ifndef MEP_CPP_LSP_COMPLETION_KIND_H
#define MEP_CPP_LSP_COMPLETION_KIND_H

// LSP CompletionItemKind values used by the C++ language server.
#ifdef __cplusplus
enum class CppLspKind : int {
#define CPP_LSP_KIND(name) name
#else
typedef enum CppLspKind {
#define CPP_LSP_KIND(name) CPP_LSP_KIND_##name
#endif
    CPP_LSP_KIND(Text) = 1,
    CPP_LSP_KIND(Method) = 2,
    CPP_LSP_KIND(Function) = 3,
    CPP_LSP_KIND(Constructor) = 4,
    CPP_LSP_KIND(Field) = 5,
    CPP_LSP_KIND(Variable) = 6,
    CPP_LSP_KIND(Class) = 7,
    CPP_LSP_KIND(Module) = 9,
    CPP_LSP_KIND(Property) = 10,
    CPP_LSP_KIND(Value) = 12,
    CPP_LSP_KIND(Enum) = 13,
    CPP_LSP_KIND(Keyword) = 14,
    CPP_LSP_KIND(File) = 17,
    CPP_LSP_KIND(EnumMember) = 20,
    CPP_LSP_KIND(Constant) = 21,
    CPP_LSP_KIND(Struct) = 22,
    CPP_LSP_KIND(TypeParameter) = 25,
#ifdef __cplusplus
};
#else
} CppLspKind;
#endif
#undef CPP_LSP_KIND

#endif
