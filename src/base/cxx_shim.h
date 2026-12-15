#ifndef MEP_BASE_CXX_SHIM_H
#define MEP_BASE_CXX_SHIM_H

// C++ only, and temporary (C_MIGRATION_PLAN.md section 3): conversions
// between the base library's C types and the std:: types the not yet
// converted C++ code still speaks. Each unit's `foo_cxx.h` shim is built
// from these. Deleted, with the shims, in Stage 12.

#ifndef __cplusplus
#error "base/cxx_shim.h is C++ only"
#endif

#include <string>
#include <string_view>
#include <vector>

#include "base/str.h"

namespace mepc {

inline StrView sv(std::string_view s) { return sv_make(s.data(), s.size()); }
inline StrView sv(const std::string &s) { return sv_make(s.data(), s.size()); }
inline StrView sv(const char *s) { return sv_from_cstr(s); }

inline std::string_view view(StrView v) { return std::string_view(v.ptr ? v.ptr : "", v.len); }
inline std::string_view view(const Str &s) { return std::string_view(str_cstr(&s), s.len); }
inline std::string to_std(StrView v) { return std::string(view(v)); }
inline std::string to_std(const Str &s) { return std::string(view(s)); }

/** @brief Moves a Str's contents into a std::string and frees the Str. */
inline std::string take_std(Str &s) {
    std::string out(view(s));
    str_free(&s);
    return out;
}

/** @brief Views of each string in `v` (valid while `v` is unchanged), for C APIs taking `const StrView *`. */
inline std::vector<StrView> views(const std::vector<std::string> &v) {
    std::vector<StrView> out;
    out.reserve(v.size());
    for (const std::string &s : v) out.push_back(sv(s));
    return out;
}

inline std::vector<StrView> views(const StrList &lines) {
    std::vector<StrView> out;
    out.reserve(lines.len);
    for (size_t i = 0; i < lines.len; ++i) out.push_back(str_view(&lines.items[i]));
    return out;
}

inline std::vector<std::string> to_std(const StrList &l) {
    std::vector<std::string> out;
    out.reserve(l.len);
    for (size_t i = 0; i < l.len; i++) out.push_back(to_std(l.items[i]));
    return out;
}

/** @brief A StrList copy of `v`; the caller frees it with strlist_free. */
inline StrList to_strlist(const std::vector<std::string> &v) {
    StrList l = STRLIST_INIT;
    for (const std::string &s : v) strlist_push(&l, sv(s));
    return l;
}

class OwnedStrList {
public:
    explicit OwnedStrList(StrList lines) : lines_(lines) {}
    ~OwnedStrList() { strlist_free(&lines_); }
    OwnedStrList(const OwnedStrList &) = delete;
    OwnedStrList &operator=(const OwnedStrList &) = delete;
    StrList &get() { return lines_; }
    const StrList &get() const { return lines_; }

private:
    StrList lines_;
};

/** @brief A Str that frees itself: for C++ code holding a C API's result. */
class OwnedStr {
public:
    OwnedStr() { str_init(&s_); }
    ~OwnedStr() { str_free(&s_); }
    OwnedStr(const OwnedStr &) = delete;
    OwnedStr &operator=(const OwnedStr &) = delete;
    Str *get() { return &s_; }
    std::string str() const { return to_std(s_); }

private:
    Str s_;
};

}  // namespace mepc

#endif  // MEP_BASE_CXX_SHIM_H
