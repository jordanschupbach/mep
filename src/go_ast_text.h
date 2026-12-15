#ifndef MEP_GO_AST_TEXT_H
#define MEP_GO_AST_TEXT_H

#include "base/str.h"
#ifdef __cplusplus
#include <utility>
#include "base/cxx_shim.h"
#endif

/** @brief Owned C text for identifiers, literals and comments. */
typedef struct GoAstText {
    Str value_;
#ifdef __cplusplus
    GoAstText() : value_{} {}
    GoAstText(const GoAstText &other) : value_(str_from(str_view(&other.value_))) {}
    GoAstText(GoAstText &&other) noexcept : value_(std::exchange(other.value_, {})) {}
    ~GoAstText() { str_free(&value_); }

    GoAstText &operator=(const GoAstText &other) {
        if (this != &other) str_set(&value_, str_view(&other.value_));
        return *this;
    }
    GoAstText &operator=(GoAstText &&other) noexcept {
        if (this != &other) {
            str_free(&value_);
            value_ = std::exchange(other.value_, {});
        }
        return *this;
    }
    GoAstText &operator=(std::string_view text) {
        str_set(&value_, mepc::sv(text));
        return *this;
    }

    size_t size() const { return value_.len; }
    bool empty() const { return value_.len == 0; }
    char operator[](size_t i) const { return view()[i]; }
    std::string_view view() const { return mepc::view(value_); }
    std::string str() const { return mepc::to_std(value_); }
    operator std::string_view() const { return view(); }

    friend bool operator==(const GoAstText &a, const GoAstText &b) {
        return sv_eq(str_view(&a.value_), str_view(&b.value_));
    }
    friend bool operator==(const GoAstText &a, std::string_view b) {
        return sv_eq(str_view(&a.value_), mepc::sv(b));
    }

#endif
} GoAstText;

#endif
