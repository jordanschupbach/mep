// The base library from C++ (C_MIGRATION_PLAN.md Stage 1): every header
// must compile as C++ -- the not-yet-converted code includes them through
// its *_cxx.h shims -- and base/cxx_shim.h's conversions must round-trip.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "base/array.h"
#include "base/closure.h"
#include "base/cxx_shim.h"
#include "base/fs.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/sort.h"
#include "base/str.h"
#include "base/thread.h"

namespace {

int g_checks = 0;

void Check(bool ok, const char *expr, int line) {
    g_checks++;
    if (ok) return;
    std::fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    std::abort();
}
#define CHECK(e) Check((e), #e, __LINE__)

}  // namespace

int main() {
    const std::string hello = "hello\0world";  // stops at the NUL: 5 bytes
    const std::string with_nul("a\0b", 3);
    CHECK(mepc::to_std(mepc::sv(with_nul)) == with_nul);
    CHECK(mepc::sv(hello).len == 5);
    CHECK(mepc::view(SV_LIT("xyz")) == "xyz");
    CHECK(mepc::view(sv_make(nullptr, 0)).empty());

    Str s = str_from(mepc::sv(std::string("abc")));
    str_append(&s, SV_LIT("def"));
    CHECK(mepc::view(s) == "abcdef");
    CHECK(mepc::take_std(s) == "abcdef" && s.ptr == nullptr);

    std::vector<std::string> v = {"b", "", "a"};
    StrList l = mepc::to_strlist(v);
    strlist_sort(&l);
    CHECK((mepc::to_std(l) == std::vector<std::string>{"", "a", "b"}));
    strlist_free(&l);

    mepc::OwnedStr owned;
    str_appendf(owned.get(), "%d", 7);
    CHECK(owned.str() == "7");

    StrMap m;
    strmap_init(&m, sizeof(int));
    *static_cast<int *>(strmap_put(&m, mepc::sv("k"), nullptr)) = 3;
    CHECK(*static_cast<int *>(strmap_get(&m, mepc::sv(std::string("k")))) == 3);
    strmap_free(&m);

    std::printf("mep-base-cxx-test: %d checks passed\n", g_checks);
    return 0;
}
