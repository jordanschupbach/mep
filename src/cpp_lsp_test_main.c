#include <stdio.h>

void cpp_lsp_test_native(void);
void cpp_lsp_test_compatibility(void);

int main(void) {
    cpp_lsp_test_native();
    cpp_lsp_test_compatibility();
    puts("mep-cpp-lsp-test: all checks passed");
    return 0;
}
