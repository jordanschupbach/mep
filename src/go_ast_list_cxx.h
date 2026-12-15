#ifndef MEP_GO_AST_LIST_CXX_H
#define MEP_GO_AST_LIST_CXX_H

#include <initializer_list>
#include <utility>

// Typed compatibility methods on the C records declared in go_ast_nodes.h.
#define GO_AST_LIST_METHODS(Name, T) \
    using Pointee = T; \
    Name() : list_{} {} \
    Name(std::initializer_list<T *> values) : Name() { \
        go_ast_list_assign(&list_, values.begin(), values.size(), sizeof(T *)); \
    } \
    Name(const Name &other) : Name() { *this = other; } \
    Name(Name &&other) noexcept : list_(std::exchange(other.list_, GoAstList{})) {} \
    ~Name() { go_ast_list_free(&list_); } \
    \
    Name &operator=(const Name &other) { \
        if (this != &other) go_ast_list_assign(&list_, other.data(), other.size(), sizeof(T *)); \
        return *this; \
    } \
    \
    Name &operator=(Name &&other) noexcept { \
        if (this != &other) { \
            go_ast_list_free(&list_); \
            list_ = std::exchange(other.list_, GoAstList{}); \
        } \
        return *this; \
    } \
    \
    size_t size() const { return list_.len; } \
    bool empty() const { return list_.len == 0; } \
    T **data() { return static_cast<T **>(list_.items); } \
    T *const *data() const { return static_cast<T *const *>(list_.items); } \
    T **begin() { return data(); } \
    T *const *begin() const { return data(); } \
    T **end() { return empty() ? data() : data() + size(); } \
    T *const *end() const { return empty() ? data() : data() + size(); } \
    T *&operator[](size_t index) { return data()[index]; } \
    T *const &operator[](size_t index) const { return data()[index]; } \
    T *front() const { return data()[0]; } \
    T *back() const { return data()[size() - 1]; } \
    \
    void reserve(size_t count) { \
        if (count > list_.cap) go_ast_list_reserve(&list_, count, sizeof(T *)); \
    } \
    \
    void push_back(T *node) { \
        reserve(list_.len + 1); \
        data()[list_.len++] = node; \
    } \
    \
    void resize(size_t count) { \
        reserve(count); \
        for (size_t i = list_.len; i < count; ++i) data()[i] = nullptr; \
        list_.len = count; \
    } \
    \
    void clear() { list_.len = 0; }

#endif
