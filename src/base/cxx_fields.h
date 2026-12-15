#ifndef MEP_BASE_CXX_FIELDS_H
#define MEP_BASE_CXX_FIELDS_H

// C++ views of C struct fields (C_MIGRATION_PLAN.md, the shared-memory
// shim pattern). A C struct that C++ callers keep editing field by field
// -- a live tree, a document held by value -- stays ONE struct for both
// languages; only the spelling of a field's type differs. C sees Str, an
// {items, len, cap} array, a UMap, a T* it owns; C++ sees one of the
// types below, with the same layout and a std::string / std::vector /
// std::unordered_map / std::unique_ptr-shaped interface, so the callers'
// `node->attrs["id"]`, `cmd.points.size()` and
// `parent->children.push_back(std::make_unique<DomNode>())` still read as
// they did. A header picks the spelling with a macro:
//
//     #ifdef __cplusplus
//     #define MEP_FOO_FIELD(cxx, c) cxx
//     #else
//     #define MEP_FOO_FIELD(cxx, c) c
//     #endif
//     MEP_FOO_FIELD(mep_cxx::StrField, Str) name;
//
// Rules that keep the two views honest:
// - Every type here has the exact layout of its C counterpart (each
//   header static_asserts it) and a trivial destructor: the C side owns
//   every allocation, so the struct holding the field frees it through
//   its C free function (the struct's own C++ destructor calls it).
//   Member destructors running afterwards must not free anything again.
// - None is copyable by construction (no shared buffers); assignment
//   copies deeply through the C functions.
// - Elements live in C arrays and move with memmove (never called with a
//   zero count: an empty field's items is NULL, and memmove(NULL, NULL, 0)
//   is undefined), so element types
//   must not hold pointers into themselves.
// - OwnedPtr is an owning slot, not a value type: take a node out of one
//   with `std::unique_ptr<T> p = std::move(slot);`. `auto p =
//   std::move(slot)` does not compile on purpose (it would leak).
//
// Goes when the last C++ caller of such a struct does.

#ifndef __cplusplus
#error "base/cxx_fields.h is C++ only"
#endif

#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <new>
#include <ostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "base/mem.h"
#include "base/str.h"
#include "base/umap.h"

namespace mep_cxx {

// A C Str field (ptr, len, cap -- always malloc'd by the C side), read
// and edited like a std::string.
struct StrField {
    char *ptr;
    size_t len;
    size_t cap;

    static constexpr size_t npos = std::string::npos;

    StrField() = default;
    StrField(const StrField &) = delete;
    StrField &operator=(const StrField &o) {
        if (this != &o) str_set(c(), sv_make(o.data(), o.len));
        return *this;
    }
    StrField &operator=(std::string_view s) {
        str_set(c(), sv_make(s.data(), s.size()));
        return *this;
    }
    StrField &operator=(const std::string &s) { return *this = std::string_view(s); }
    StrField &operator=(const char *s) { return *this = std::string_view(s); }
    StrField &operator=(char ch) { return *this = std::string_view(&ch, 1); }
    StrField &operator+=(std::string_view s) {
        str_append(c(), sv_make(s.data(), s.size()));
        return *this;
    }
    StrField &operator+=(const std::string &s) { return *this += std::string_view(s); }
    StrField &operator+=(const char *s) { return *this += std::string_view(s); }
    StrField &operator+=(const StrField &s) { return *this += s.view(); }
    StrField &operator+=(char ch) {
        str_push(c(), ch);
        return *this;
    }
    StrField &append(std::string_view s) { return *this += s; }
    StrField &append(std::string_view s, size_t pos, size_t n) { return *this += s.substr(pos, n); }
    StrField &append(size_t n, char ch) {
        for (size_t i = 0; i < n; i++) str_push(c(), ch);
        return *this;
    }
    StrField &assign(std::string_view s) { return *this = s; }
    void push_back(char ch) { str_push(c(), ch); }
    void pop_back() { str_truncate(c(), len - 1); }
    void clear() { str_clear(c()); }
    void resize(size_t n, char ch = '\0') {
        if (n <= len) str_truncate(c(), n);
        else append(n - len, ch);
    }
    void reserve(size_t n) { str_reserve(c(), n); }
    StrField &erase(size_t pos = 0, size_t n = npos) {
        if (pos > len) throw std::out_of_range("StrField::erase");
        str_erase(c(), pos, n);
        return *this;
    }
    char *erase(char *it) {
        const size_t pos = static_cast<size_t>(it - ptr);
        str_erase(c(), pos, 1);
        return ptr + pos;
    }
    char *erase(char *first, char *last) {
        const size_t pos = static_cast<size_t>(first - ptr);
        str_erase(c(), pos, static_cast<size_t>(last - first));
        return ptr + pos;
    }
    StrField &insert(size_t pos, std::string_view s) {
        if (pos > len) throw std::out_of_range("StrField::insert");
        str_insert(c(), pos, sv_make(s.data(), s.size()));
        return *this;
    }
    StrField &insert(size_t pos, size_t n, char ch) { return insert(pos, std::string(n, ch)); }
    StrField &replace(size_t pos, size_t n, std::string_view s) {
        std::string t = str();
        t.replace(pos, n, s);
        return *this = t;
    }

    const char *c_str() const { return ptr ? ptr : ""; }
    const char *data() const { return c_str(); }
    char *data() { return ptr ? ptr : const_cast<char *>(""); }
    size_t size() const { return len; }
    size_t length() const { return len; }
    bool empty() const { return len == 0; }
    char operator[](size_t i) const { return i < len ? ptr[i] : '\0'; }
    char &operator[](size_t i) { return ptr[i]; }
    char at(size_t i) const {
        if (i >= len) throw std::out_of_range("StrField::at");
        return ptr[i];
    }
    char front() const { return ptr[0]; }
    char back() const { return ptr[len - 1]; }
    char &front() { return ptr[0]; }
    char &back() { return ptr[len - 1]; }
    const char *begin() const { return c_str(); }
    const char *end() const { return c_str() + len; }
    char *begin() { return data(); }
    char *end() { return data() + len; }
    std::reverse_iterator<const char *> rbegin() const { return std::reverse_iterator<const char *>(end()); }
    std::reverse_iterator<const char *> rend() const { return std::reverse_iterator<const char *>(begin()); }

    std::string str() const { return std::string(c_str(), len); }
    std::string_view view() const { return std::string_view(c_str(), len); }
    operator std::string() const { return str(); }
    operator std::string_view() const { return view(); }

    std::string substr(size_t pos = 0, size_t n = npos) const { return std::string(view().substr(pos, n)); }
    size_t find(std::string_view s, size_t pos = 0) const { return view().find(s, pos); }
    size_t find(char ch, size_t pos = 0) const { return view().find(ch, pos); }
    size_t find(const char *s, size_t pos = 0) const { return view().find(s, pos); }
    size_t find(const char *s, size_t pos, size_t n) const { return view().find(s, pos, n); }
    size_t rfind(std::string_view s, size_t pos = npos) const { return view().rfind(s, pos); }
    size_t rfind(char ch, size_t pos = npos) const { return view().rfind(ch, pos); }
    size_t rfind(const char *s, size_t pos = npos) const { return view().rfind(s, pos); }
    size_t find_first_of(std::string_view s, size_t pos = 0) const { return view().find_first_of(s, pos); }
    size_t find_first_of(char ch, size_t pos = 0) const { return view().find_first_of(ch, pos); }
    size_t find_first_of(const char *s, size_t pos = 0) const { return view().find_first_of(s, pos); }
    size_t find_first_not_of(std::string_view s, size_t pos = 0) const { return view().find_first_not_of(s, pos); }
    size_t find_first_not_of(char ch, size_t pos = 0) const { return view().find_first_not_of(ch, pos); }
    size_t find_first_not_of(const char *s, size_t pos = 0) const { return view().find_first_not_of(s, pos); }
    size_t find_last_of(std::string_view s, size_t pos = npos) const { return view().find_last_of(s, pos); }
    size_t find_last_of(char ch, size_t pos = npos) const { return view().find_last_of(ch, pos); }
    size_t find_last_of(const char *s, size_t pos = npos) const { return view().find_last_of(s, pos); }
    size_t find_last_not_of(std::string_view s, size_t pos = npos) const { return view().find_last_not_of(s, pos); }
    size_t find_last_not_of(char ch, size_t pos = npos) const { return view().find_last_not_of(ch, pos); }
    size_t find_last_not_of(const char *s, size_t pos = npos) const { return view().find_last_not_of(s, pos); }
    int compare(std::string_view s) const { return view().compare(s); }
    int compare(size_t pos, size_t n, std::string_view s) const { return view().compare(pos, n, s); }
    int compare(size_t pos, size_t n, std::string_view s, size_t pos2, size_t n2 = npos) const {
        return view().compare(pos, n, s, pos2, n2);
    }
    int compare(const char *s) const { return view().compare(s); }
    int compare(size_t pos, size_t n, const char *s) const { return view().compare(pos, n, s); }
    bool starts_with(std::string_view s) const { return view().starts_with(s); }
    bool starts_with(char ch) const { return view().starts_with(ch); }
    bool ends_with(std::string_view s) const { return view().ends_with(s); }
    bool ends_with(char ch) const { return view().ends_with(ch); }

    Str *c() { return reinterpret_cast<Str *>(this); }
    const Str *c() const { return reinterpret_cast<const Str *>(this); }
};
inline bool operator==(const StrField &a, std::string_view b) { return a.view() == b; }
inline bool operator==(const StrField &a, const char *b) { return a.view() == b; }
inline bool operator==(const StrField &a, const std::string &b) { return a.view() == b; }
inline bool operator==(const StrField &a, const StrField &b) { return a.view() == b.view(); }
inline bool operator!=(const StrField &a, std::string_view b) { return a.view() != b; }
inline bool operator!=(const StrField &a, const char *b) { return a.view() != b; }
inline bool operator!=(const StrField &a, const std::string &b) { return a.view() != b; }
inline bool operator!=(const StrField &a, const StrField &b) { return a.view() != b.view(); }
inline bool operator==(std::string_view a, const StrField &b) { return a == b.view(); }
inline bool operator==(const char *a, const StrField &b) { return a == b.view(); }
inline bool operator==(const std::string &a, const StrField &b) { return a == b.view(); }
inline bool operator!=(std::string_view a, const StrField &b) { return a != b.view(); }
inline bool operator!=(const char *a, const StrField &b) { return a != b.view(); }
inline bool operator!=(const std::string &a, const StrField &b) { return a != b.view(); }
inline bool operator<(const StrField &a, const StrField &b) { return a.view() < b.view(); }
inline bool operator<(const StrField &a, std::string_view b) { return a.view() < b; }
inline bool operator<(std::string_view a, const StrField &b) { return a < b.view(); }
inline std::string operator+(const StrField &a, std::string_view b) { return a.str().append(b); }
inline std::string operator+(std::string_view a, const StrField &b) { return std::string(a).append(b.view()); }
inline std::string operator+(const StrField &a, const char *b) { return a.str().append(b); }
inline std::string operator+(const char *a, const StrField &b) { return std::string(a).append(b.view()); }
inline std::string operator+(const StrField &a, const std::string &b) { return a.str().append(b); }
inline std::string operator+(const std::string &a, const StrField &b) { return std::string(a).append(b.view()); }
inline std::string operator+(std::string &&a, const StrField &b) { return std::move(a.append(b.view())); }
inline std::string operator+(const StrField &a, const StrField &b) { return a.str().append(b.view()); }
inline std::string operator+(const StrField &a, char b) { return a.str() + b; }
inline std::string operator+(char a, const StrField &b) { return std::string(1, a).append(b.view()); }
inline std::ostream &operator<<(std::ostream &os, const StrField &s) { return os << s.view(); }

// A C StrList field, read and edited like a std::vector<std::string>.
struct StrListField {
    StrField *items;
    size_t len;
    size_t cap;

    StrListField() = default;
    StrListField(const StrListField &) = delete;
    StrListField &operator=(const StrListField &o) {
        if (this != &o) {
            clear();
            for (size_t i = 0; i < o.len; i++) push_back(o.items[i].view());
        }
        return *this;
    }
    StrListField &operator=(const std::vector<std::string> &v) {
        clear();
        for (const std::string &s : v) push_back(s);
        return *this;
    }
    size_t size() const { return len; }
    bool empty() const { return len == 0; }
    const StrField &operator[](size_t i) const { return items[i]; }
    StrField &operator[](size_t i) { return items[i]; }
    const StrField &at(size_t i) const {
        if (i >= len) throw std::out_of_range("StrListField::at");
        return items[i];
    }
    const StrField *begin() const { return items; }
    const StrField *end() const { return items + len; }
    StrField *begin() { return items; }
    StrField *end() { return items + len; }
    const StrField &front() const { return items[0]; }
    const StrField &back() const { return items[len - 1]; }
    StrField &back() { return items[len - 1]; }
    void push_back(std::string_view s) { strlist_push(c(), sv_make(s.data(), s.size())); }
    void push_back(const std::string &s) { push_back(std::string_view(s)); }
    void push_back(const char *s) { push_back(std::string_view(s)); }
    void emplace_back(std::string_view s) { push_back(s); }
    // Inserts `s` before `pos`; returns where it now is.
    StrField *insert(const StrField *pos, std::string_view s) {
        const size_t at = len ? static_cast<size_t>(pos - items) : 0;
        push_back(s);
        Str moved;
        std::memcpy(static_cast<void *>(&moved), static_cast<const void *>(items + len - 1), sizeof moved);
        if ((len - 1 - at) * sizeof(StrField)) std::memmove(static_cast<void *>(items + at + 1), static_cast<const void *>(items + at), (len - 1 - at) * sizeof(StrField));
        std::memcpy(static_cast<void *>(items + at), static_cast<const void *>(&moved), sizeof moved);
        return items + at;
    }
    void pop_back() { str_free(items[--len].c()); }
    void clear() {
        for (size_t i = 0; i < len; i++) str_free(items[i].c());
        len = 0;
    }
    operator std::vector<std::string>() const {
        std::vector<std::string> out;
        out.reserve(len);
        for (size_t i = 0; i < len; i++) out.push_back(items[i].str());
        return out;
    }
    StrList *c() { return reinterpret_cast<StrList *>(this); }
    const StrList *c() const { return reinterpret_cast<const StrList *>(this); }
};

inline bool operator==(const StrListField &a, const std::vector<std::string> &b) {
    if (a.len != b.size()) return false;
    for (size_t i = 0; i < a.len; i++)
        if (a.items[i].view() != b[i]) return false;
    return true;
}
inline bool operator==(const std::vector<std::string> &a, const StrListField &b) { return b == a; }
inline bool operator!=(const StrListField &a, const std::vector<std::string> &b) { return !(a == b); }
inline bool operator!=(const std::vector<std::string> &a, const StrListField &b) { return !(b == a); }

// A C {items, len, cap} array field, read and edited like a
// std::vector<T>. Inserting copies with T's copy constructor and
// erase/clear run T's destructor, so an element type that owns memory
// gives itself C++ special members that call its C init/copy/free.
template <class T> struct ListField {
    T *items;
    size_t len;
    size_t cap;

    using value_type = T;
    using iterator = T *;
    using const_iterator = const T *;

    ListField() = default;
    ListField(const ListField &) = delete;
    ListField &operator=(const ListField &o) {
        if (this != &o) assign(o.begin(), o.end());
        return *this;
    }
    ListField &operator=(const std::vector<T> &v) {
        assign(v.begin(), v.end());
        return *this;
    }
    ListField &operator=(std::initializer_list<T> l) {
        assign(l.begin(), l.end());
        return *this;
    }
    size_t size() const { return len; }
    bool empty() const { return len == 0; }
    const T &operator[](size_t i) const { return items[i]; }
    T &operator[](size_t i) { return items[i]; }
    const T &at(size_t i) const {
        if (i >= len) throw std::out_of_range("ListField::at");
        return items[i];
    }
    T *data() { return items; }
    const T *data() const { return items; }
    T *begin() { return items; }
    T *end() { return items + len; }
    const T *begin() const { return items; }
    const T *end() const { return items + len; }
    std::reverse_iterator<const T *> rbegin() const { return std::reverse_iterator<const T *>(end()); }
    std::reverse_iterator<const T *> rend() const { return std::reverse_iterator<const T *>(begin()); }
    const T &front() const { return items[0]; }
    const T &back() const { return items[len - 1]; }
    T &front() { return items[0]; }
    T &back() { return items[len - 1]; }
    void reserve(size_t n) {
        if (n <= cap) return;
        size_t ncap = cap ? cap * 2 : 4;
        if (ncap < n) ncap = n;
        items = static_cast<T *>(xrealloc(static_cast<void *>(items), xmul(ncap, sizeof(T))));
        cap = ncap;
    }
    void push_back(const T &v) {
        if (len == cap) {
            T copy(v);  // `v` may live in this array
            reserve(len + 1);
            new (static_cast<void *>(items + len)) T(copy);
        } else {
            new (static_cast<void *>(items + len)) T(v);
        }
        len++;
    }
    template <class... A> T &emplace_back(A &&...args) {
        T v(std::forward<A>(args)...);
        push_back(v);
        return back();
    }
    void pop_back() { items[--len].~T(); }
    T *insert(const T *pos, const T &v) {
        const size_t i = static_cast<size_t>(pos - items);
        T copy(v);
        reserve(len + 1);
        if ((len - i) * sizeof(T)) std::memmove(static_cast<void *>(items + i + 1), static_cast<const void *>(items + i), (len - i) * sizeof(T));
        new (static_cast<void *>(items + i)) T(copy);
        len++;
        return items + i;
    }
    T *insert(const T *pos, size_t n, const T &v) {
        const size_t i = static_cast<size_t>(pos - items);
        T copy(v);
        reserve(len + n);
        if ((len - i) * sizeof(T)) std::memmove(static_cast<void *>(items + i + n), static_cast<const void *>(items + i), (len - i) * sizeof(T));
        for (size_t k = 0; k < n; k++) new (static_cast<void *>(items + i + k)) T(copy);
        len += n;
        return items + i;
    }
    template <class It, class = std::enable_if_t<!std::is_integral<It>::value>> T *insert(const T *pos, It first, It last) {
        const size_t i = static_cast<size_t>(pos - items);
        std::vector<T> tmp(first, last);
        reserve(len + tmp.size());
        if ((len - i) * sizeof(T)) std::memmove(static_cast<void *>(items + i + tmp.size()), static_cast<const void *>(items + i), (len - i) * sizeof(T));
        for (size_t k = 0; k < tmp.size(); k++) new (static_cast<void *>(items + i + k)) T(tmp[k]);
        len += tmp.size();
        return items + i;
    }
    T *erase(const T *pos) { return erase(pos, pos + 1); }
    T *erase(const T *first, const T *last) {
        const size_t i = static_cast<size_t>(first - items), n = static_cast<size_t>(last - first);
        for (size_t k = i; k < i + n; k++) items[k].~T();
        if ((len - i - n) * sizeof(T)) std::memmove(static_cast<void *>(items + i), static_cast<const void *>(items + i + n), (len - i - n) * sizeof(T));
        len -= n;
        return items + i;
    }
    void clear() {
        for (size_t i = 0; i < len; i++) items[i].~T();
        len = 0;
    }
    void resize(size_t n) {
        while (len > n) pop_back();
        reserve(n);
        while (len < n) new (static_cast<void *>(items + len++)) T();
    }
    void resize(size_t n, const T &v) {
        while (len > n) pop_back();
        while (len < n) push_back(v);
    }
    template <class It> void assign(It first, It last) {
        std::vector<T> tmp(first, last);  // the range may alias this array
        clear();
        reserve(tmp.size());
        for (const T &v : tmp) new (static_cast<void *>(items + len++)) T(v);
    }
    void assign(size_t n, const T &v) {
        T copy(v);
        clear();
        resize(n, copy);
    }
    operator std::vector<T>() const { return std::vector<T>(begin(), end()); }
};
template <class T> inline bool operator==(const ListField<T> &a, const ListField<T> &b) {
    return a.len == b.len && std::equal(a.begin(), a.end(), b.begin());
}
template <class T> inline bool operator==(const ListField<T> &a, const std::vector<T> &b) {
    return a.len == b.size() && std::equal(a.begin(), a.end(), b.begin());
}
template <class T> inline bool operator==(const std::vector<T> &a, const ListField<T> &b) { return b == a; }

// One owning pointer slot (C: `T *field;`, freed by the C side), used like
// a std::unique_ptr<T>: get/->/*, bool, reset, assignment from a
// unique_ptr (or another slot) takes ownership. T is deleted with
// `delete`, so it needs C++ operator new/delete that match the C
// allocator (xmalloc/free) and a destructor calling its C free.
template <class T> struct OwnedPtr {
    T *p;

    OwnedPtr() = default;
    OwnedPtr(const OwnedPtr &) = delete;
    OwnedPtr(OwnedPtr &&) = delete;
    OwnedPtr &operator=(const OwnedPtr &) = delete;
    OwnedPtr &operator=(OwnedPtr &&o) {
        if (this != &o) {
            T *old = p;
            p = o.p;
            o.p = nullptr;
            delete old;
        }
        return *this;
    }
    OwnedPtr &operator=(std::unique_ptr<T> &&u) {
        T *old = p;
        p = u.release();
        delete old;
        return *this;
    }
    OwnedPtr &operator=(std::nullptr_t) {
        reset();
        return *this;
    }
    T *get() const { return p; }
    T *operator->() const { return p; }
    T &operator*() const { return *p; }
    explicit operator bool() const { return p != nullptr; }
    void reset(T *np = nullptr) {
        T *old = p;
        p = np;
        delete old;
    }
    T *release() {
        T *r = p;
        p = nullptr;
        return r;
    }
    operator std::unique_ptr<T>() && { return std::unique_ptr<T>(release()); }
};
template <class T> inline bool operator==(const OwnedPtr<T> &a, std::nullptr_t) { return a.p == nullptr; }
template <class T> inline bool operator==(const OwnedPtr<T> &a, const T *b) { return a.p == b; }
template <class T> inline bool operator==(const OwnedPtr<T> &a, const std::unique_ptr<T> &b) { return a.p == b.get(); }
template <class T> inline bool operator!=(const OwnedPtr<T> &a, std::nullptr_t) { return a.p != nullptr; }
template <class T> inline bool operator!=(const OwnedPtr<T> &a, const T *b) { return a.p != b; }

// A C {T **items, len, cap} array of owned pointers, used like a
// std::vector<std::unique_ptr<T>>: elements are OwnedPtr<T> slots;
// erase/clear/assignment delete what they drop.
template <class T> struct OwnedPtrList {
    OwnedPtr<T> *items;
    size_t len;
    size_t cap;

    using value_type = OwnedPtr<T>;
    using iterator = OwnedPtr<T> *;
    using const_iterator = const OwnedPtr<T> *;

    OwnedPtrList() = default;
    OwnedPtrList(const OwnedPtrList &) = delete;
    OwnedPtrList &operator=(const OwnedPtrList &) = delete;
    OwnedPtrList &operator=(std::vector<std::unique_ptr<T>> &&v) {
        clear();
        reserve(v.size());
        for (auto &u : v) items[len++].p = u.release();
        v.clear();
        return *this;
    }
    size_t size() const { return len; }
    bool empty() const { return len == 0; }
    OwnedPtr<T> &operator[](size_t i) { return items[i]; }
    const OwnedPtr<T> &operator[](size_t i) const { return items[i]; }
    OwnedPtr<T> &at(size_t i) {
        if (i >= len) throw std::out_of_range("OwnedPtrList::at");
        return items[i];
    }
    OwnedPtr<T> *begin() { return items; }
    OwnedPtr<T> *end() { return items + len; }
    const OwnedPtr<T> *begin() const { return items; }
    const OwnedPtr<T> *end() const { return items + len; }
    std::reverse_iterator<OwnedPtr<T> *> rbegin() { return std::reverse_iterator<OwnedPtr<T> *>(end()); }
    std::reverse_iterator<OwnedPtr<T> *> rend() { return std::reverse_iterator<OwnedPtr<T> *>(begin()); }
    std::reverse_iterator<const OwnedPtr<T> *> rbegin() const { return std::reverse_iterator<const OwnedPtr<T> *>(end()); }
    std::reverse_iterator<const OwnedPtr<T> *> rend() const { return std::reverse_iterator<const OwnedPtr<T> *>(begin()); }
    OwnedPtr<T> &front() { return items[0]; }
    OwnedPtr<T> &back() { return items[len - 1]; }
    const OwnedPtr<T> &front() const { return items[0]; }
    const OwnedPtr<T> &back() const { return items[len - 1]; }
    void reserve(size_t n) {
        if (n <= cap) return;
        size_t ncap = cap ? cap * 2 : 4;
        if (ncap < n) ncap = n;
        items = static_cast<OwnedPtr<T> *>(xrealloc(static_cast<void *>(items), xmul(ncap, sizeof(OwnedPtr<T>))));
        cap = ncap;
    }
    void push_back(T *raw) {
        reserve(len + 1);
        items[len++].p = raw;
    }
    void push_back(std::unique_ptr<T> &&u) { push_back(u.release()); }
    void push_back(OwnedPtr<T> &&o) { push_back(o.release()); }
    void emplace_back(std::unique_ptr<T> &&u) { push_back(u.release()); }
    void emplace_back(OwnedPtr<T> &&o) { push_back(o.release()); }
    OwnedPtr<T> *insert(const OwnedPtr<T> *pos, std::unique_ptr<T> &&u) {
        const size_t i = static_cast<size_t>(pos - items);
        reserve(len + 1);
        if ((len - i) * sizeof(OwnedPtr<T>)) std::memmove(static_cast<void *>(items + i + 1), static_cast<const void *>(items + i), (len - i) * sizeof(OwnedPtr<T>));
        items[i].p = u.release();
        len++;
        return items + i;
    }
    OwnedPtr<T> *insert(const OwnedPtr<T> *pos, OwnedPtr<T> &&o) { return insert(pos, std::unique_ptr<T>(o.release())); }
    // A range of unique_ptr<T>&& (std::make_move_iterator over a vector).
    template <class It> OwnedPtr<T> *insert(const OwnedPtr<T> *pos, It first, It last) {
        size_t i = static_cast<size_t>(pos - items);
        const size_t at = i;
        for (; first != last; ++first) {
            std::unique_ptr<T> u = *first;
            insert(items + i, std::move(u));
            i++;
        }
        return items + at;
    }
    // Moves every node out (std::vector<std::unique_ptr<T>> v = std::move(list)).
    operator std::vector<std::unique_ptr<T>>() && {
        std::vector<std::unique_ptr<T>> out;
        out.reserve(len);
        for (size_t k = 0; k < len; k++) out.emplace_back(items[k].release());
        len = 0;
        return out;
    }
    OwnedPtr<T> *erase(const OwnedPtr<T> *pos) { return erase(pos, pos + 1); }
    OwnedPtr<T> *erase(const OwnedPtr<T> *first, const OwnedPtr<T> *last) {
        const size_t i = static_cast<size_t>(first - items), n = static_cast<size_t>(last - first);
        for (size_t k = i; k < i + n; k++) items[k].reset();
        if ((len - i - n) * sizeof(OwnedPtr<T>)) std::memmove(static_cast<void *>(items + i), static_cast<const void *>(items + i + n), (len - i - n) * sizeof(OwnedPtr<T>));
        len -= n;
        return items + i;
    }
    void pop_back() { items[--len].reset(); }
    void clear() {
        for (size_t i = 0; i < len; i++) items[i].reset();
        len = 0;
    }
};

// A C UMap field, used like a std::unordered_map<std::string, std::string>
// (same iteration order: see base/umap.h). Entries read as {first,
// second} references, so `it->second`, `kv.first` and structured bindings
// work as they did.
struct UMapField {
    UMapNode *before_begin;
    UMapNode **buckets;
    size_t bucket_count_;
    size_t size_;
    size_t next_resize;

    struct Entry {
        const StrField &first;
        StrField &second;
    };
    class iterator {
    public:
        using iterator_category = std::forward_iterator_tag;
        using value_type = Entry;
        using difference_type = std::ptrdiff_t;
        using pointer = void;
        using reference = Entry;
        struct Arrow {
            Entry e;
            const Entry *operator->() const { return &e; }
        };
        iterator() : n_(nullptr) {}
        explicit iterator(UMapNode *n) : n_(n) {}
        Entry operator*() const {
            return Entry{*reinterpret_cast<const StrField *>(&n_->key), *reinterpret_cast<StrField *>(&n_->value)};
        }
        Arrow operator->() const { return Arrow{**this}; }
        iterator &operator++() {
            n_ = n_->next;
            return *this;
        }
        iterator operator++(int) {
            iterator old = *this;
            n_ = n_->next;
            return old;
        }
        bool operator==(const iterator &o) const { return n_ == o.n_; }
        bool operator!=(const iterator &o) const { return n_ != o.n_; }
        UMapNode *node() const { return n_; }

    private:
        UMapNode *n_;
    };
    using const_iterator = iterator;

    UMapField() = default;
    UMapField(const UMapField &) = delete;
    UMapField &operator=(const UMapField &o) {
        umap_assign(c(), o.c());
        return *this;
    }
    size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    iterator begin() const { return iterator(umap_first(c())); }
    iterator end() const { return iterator(); }
    iterator find(std::string_view k) const { return iterator(umap_find(c(), sv_make(k.data(), k.size()))); }
    size_t count(std::string_view k) const { return umap_find(c(), sv_make(k.data(), k.size())) ? 1 : 0; }
    bool contains(std::string_view k) const { return count(k) != 0; }
    const StrField &at(std::string_view k) const {
        Str *v = umap_get(c(), sv_make(k.data(), k.size()));
        if (!v) throw std::out_of_range("UMapField::at");
        return *reinterpret_cast<const StrField *>(v);
    }
    StrField &at(std::string_view k) {
        Str *v = umap_get(c(), sv_make(k.data(), k.size()));
        if (!v) throw std::out_of_range("UMapField::at");
        return *reinterpret_cast<StrField *>(v);
    }
    StrField &operator[](std::string_view k) { return *reinterpret_cast<StrField *>(umap_put(c(), sv_make(k.data(), k.size()), nullptr)); }
    std::pair<iterator, bool> emplace(std::string_view k, std::string_view v) {
        const bool added = umap_insert(c(), sv_make(k.data(), k.size()), sv_make(v.data(), v.size()));
        return {find(k), added};
    }
    std::pair<iterator, bool> insert(const std::pair<std::string, std::string> &kv) { return emplace(kv.first, kv.second); }
    size_t erase(std::string_view k) { return umap_erase(c(), sv_make(k.data(), k.size())) ? 1 : 0; }
    iterator erase(iterator it) { return iterator(umap_erase_node(c(), it.node())); }
    void clear() { umap_clear(c()); }
    UMap *c() { return reinterpret_cast<UMap *>(this); }
    const UMap *c() const { return reinterpret_cast<const UMap *>(this); }
};

}  // namespace mep_cxx

static_assert(sizeof(mep_cxx::StrField) == sizeof(Str), "StrField must match Str");
static_assert(sizeof(mep_cxx::StrListField) == sizeof(StrList), "StrListField must match StrList");
static_assert(sizeof(mep_cxx::UMapField) == sizeof(UMap), "UMapField must match UMap");
static_assert(sizeof(mep_cxx::OwnedPtr<int>) == sizeof(int *), "OwnedPtr must match T *");
static_assert(std::is_trivially_destructible_v<mep_cxx::StrField>, "fields never free on their own");
static_assert(std::is_trivially_destructible_v<mep_cxx::UMapField>, "fields never free on their own");

#endif  // MEP_BASE_CXX_FIELDS_H
