// Checks compatibility-only C++ defaults and signature projection.
#include "cpp_ast.h"

#include <cstdio>
#include <cstdlib>

#define CHECK(condition) do { \
    if (!(condition)) { \
        std::fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", #condition, __FILE__, __LINE__); \
        std::abort(); \
    } \
} while (0)

extern "C" void cpp_lsp_test_compatibility(void) {
    CppNode function;
    CHECK(function.kind == CppNodeKind::Placeholder);
    CHECK(function.start.line == 0 && function.start.col == 0 && !function.is_definition);
    function.name = "read";
    function.trailing_qualifiers = "const &";
    auto parameter = std::make_unique<CppNode>();
    parameter->name = "data";
    auto type = std::make_unique<CppNode>();
    type->type_base = "char";
    type->ptr_depth = 1;
    CHECK(CppTypeText(type.get()) == "char *");
    parameter->kids.push_back(std::move(type));
    parameter->kids.push_back(nullptr);
    function.params.push_back(std::move(parameter));
    auto variadic = std::make_unique<CppNode>();
    variadic->is_variadic = true;
    function.params.push_back(std::move(variadic));
    CHECK(CppSignatureText(&function) == "read(char *data = ..., ...) const &");
}
