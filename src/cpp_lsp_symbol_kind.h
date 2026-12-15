#ifndef MEP_CPP_LSP_SYMBOL_KIND_H
#define MEP_CPP_LSP_SYMBOL_KIND_H

#ifdef __cplusplus
enum class CppSymbolKind : int {
#define CPP_SYMBOL_KIND(name) name
#else
typedef enum CppSymbolKind {
#define CPP_SYMBOL_KIND(name) CPP_SYMBOL_##name
#endif
    CPP_SYMBOL_KIND(Namespace),
    CPP_SYMBOL_KIND(Class),
    CPP_SYMBOL_KIND(Struct),
    CPP_SYMBOL_KIND(Union),
    CPP_SYMBOL_KIND(Enum),
    CPP_SYMBOL_KIND(Enumerator),
    CPP_SYMBOL_KIND(Function),
    CPP_SYMBOL_KIND(Method),
    CPP_SYMBOL_KIND(Constructor),
    CPP_SYMBOL_KIND(Destructor),
    CPP_SYMBOL_KIND(Variable),
    CPP_SYMBOL_KIND(Field),
    CPP_SYMBOL_KIND(Parameter),
    CPP_SYMBOL_KIND(Typedef),
    CPP_SYMBOL_KIND(Macro),
    CPP_SYMBOL_KIND(Concept),
    CPP_SYMBOL_KIND(TemplateParam),
    CPP_SYMBOL_KIND(Label),
#ifdef __cplusplus
};
#else
} CppSymbolKind;
#endif
#undef CPP_SYMBOL_KIND

#endif
