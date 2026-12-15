#include "nim_lsp.h"

#include <stdio.h>
#include <stdlib.h>

static int checks;

static void check(bool ok, const char *expr, int line) {
    ++checks;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}

#define CHECK(expr) check((expr), #expr, __LINE__)

int main(void) {
    StrList lines = {0};
    strlist_push(&lines, SV_LIT("alpha beta"));
    strlist_push(&lines, SV_LIT("al"));
    NimLspCompletion completion = nim_lsp_complete(&lines, 1, 2);
    CHECK(completion.labels.len == 1 && sv_eq_cstr(str_view(&completion.labels.items[0]), "alpha"));
    CHECK(completion.replace_start == 0 && completion.replace_end == 2);
    strlist_free(&completion.labels);
    strlist_free(&lines);

    const StrView source = SV_LIT("replace with a realistic Nim file");
    for (size_t n = 0; n <= source.len; ++n) {
        strlist_push(&lines, sv_sub(source, 0, n));
        completion = nim_lsp_complete(&lines, 0, (int)n);
        NimLspFormat formatted = nim_lsp_format(&lines, 100);
        CHECK(!formatted.changed && formatted.error.len == 0);
        str_free(&formatted.text);
        str_free(&formatted.error);
        strlist_free(&completion.labels);
        strlist_free(&lines);
    }
    printf("nim_lsp_test: %d checks passed\n", checks);
    return 0;
}
