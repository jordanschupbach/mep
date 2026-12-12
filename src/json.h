#ifndef MEP_JSON_H
#define MEP_JSON_H

// Minimal JSON value type + parser + serializer (NVIM_PARITY_PLAN.md Part I
// Phase 2). Hand-rolled rather than vendored: mep only ever needs to parse/
// build small documents (persisted state files, and later LSP/DAP wire
// messages), and a few hundred lines here keeps compile times far lower
// than pulling in a general-purpose library for that. Header-only, no
// external dependencies, works on both the native and wasm builds.
//
// Not a strict/validating parser: it accepts standard JSON (objects,
// arrays, strings with the common escapes, numbers, true/false/null) and
// is deliberately lenient about trailing garbage after the top-level value
// (callers pass exactly one document, e.g. one file's contents or one
// Content-Length-framed message body).

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum JsonType { JSON_NULL, JSON_BOOL, JSON_NUMBER, JSON_STRING, JSON_ARRAY, JSON_OBJECT } JsonType;

typedef struct JsonMember JsonMember;

/**
 * @brief A JSON value. A zeroed one (json_init) is null; json_free releases
 * everything it owns and leaves it null. Objects keep their members in
 * insertion order (and keep duplicate keys a parse met), so dumping is
 * deterministic.
 */
typedef struct JsonValue {
    JsonType type;
    bool boolean;  // JSON_BOOL
    double number; // JSON_NUMBER
    Str string;    // JSON_STRING
    struct JsonValue *items;  // JSON_ARRAY
    size_t len, cap;
    JsonMember *members;      // JSON_OBJECT
    size_t nmembers, members_cap;
} JsonValue;

struct JsonMember {
    Str key;
    JsonValue value;
};

void json_init(JsonValue *v);
void json_free(JsonValue *v);
void json_set_null(JsonValue *v);
/** @brief Replaces `*dst` (freeing what it held) with a deep copy of `*src`. */
void json_copy(JsonValue *dst, const JsonValue *src);
void json_set_bool(JsonValue *v, bool b);
void json_set_number(JsonValue *v, double n);
void json_set_string(JsonValue *v, StrView s);
/** @brief Makes `v` an empty array / object. */
void json_set_array(JsonValue *v);
void json_set_object(JsonValue *v);
/** @brief Appends a null element and returns it (making `arr` an array first if it is not one). */
JsonValue *json_array_push(JsonValue *arr);
/** @brief The member `key`, appended as null if absent (making `obj` an object first if it is not one). */
JsonValue *json_object_set(JsonValue *obj, StrView key);
/** @brief Appends a member, even if `key` is already present, moving `*value` in (it is left null). */
void json_object_append(JsonValue *obj, StrView key, JsonValue *value);
/** @brief The member `key`, or NULL (also when `obj` is not an object). */
const JsonValue *json_object_get(const JsonValue *obj, StrView key);
/** @brief Elements of an array, members of an object, 0 otherwise. */
size_t json_size(const JsonValue *v);

/**
 * @brief Parses one JSON document. Trailing text after the value is
 * ignored (see the note above). On success replaces `*out` (freeing what it
 * held); on failure leaves it untouched.
 */
bool json_parse(StrView text, JsonValue *out);
/** @brief Appends `v`'s compact JSON text to `out`. */
void json_dump(Str *out, const JsonValue *v);
/**
 * @brief Appends a number as json_dump writes it: an integer below 1e15
 * plainly, a non-finite value as null, anything else in the shortest form
 * that reads back exactly (std::to_chars's choice of fixed or scientific).
 */
void json_format_number(Str *out, double x);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The C++ value type stays (its accessors and implicit conversions are
// what the 69 including units are written against); its parse and dump
// go through the C ones above.
// <cctype>/<charconv>/<cmath>/<cstdlib> are no longer needed here, but the
// C++ json.h included them and some includers use them through it.
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"

class Json {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };

    /** @brief Constructs a null JSON value. */
    Json() : type_(Type::Null) {}
    /** @brief Constructs a null JSON value from a `nullptr`.
     *  @param unnamed nullptr tag selecting this overload (unused). */
    Json(std::nullptr_t) : type_(Type::Null) {}
    // These single-argument constructors are deliberately implicit (not
    // explicit, despite cppcheck's noExplicitConstructor) -- same
    // rationale as nlohmann::json's own converting constructors: Json is
    // used as a value type throughout the codebase precisely so callers
    // can write `obj["key"] = 42;` or `return "some string";` from a
    // Json-returning function without an explicit Json(...) wrapper at
    // every call site. Marking these explicit would be a purely
    // mechanical, ergonomics-destroying change across every caller for
    // no safety benefit -- there's no ambiguity these overloads could be
    // confused with elsewhere in the type's own use.
    /** @brief Constructs a boolean JSON value.
     *  @param b the boolean value to store. */
    // cppcheck-suppress noExplicitConstructor
    Json(bool b) : type_(Type::Bool), bool_(b) {}
    /** @brief Constructs a numeric JSON value from an int.
     *  @param n the integer value, stored internally as a double. */
    // cppcheck-suppress noExplicitConstructor
    Json(int n) : type_(Type::Number), num_(n) {}
    /** @brief Constructs a numeric JSON value from a long long.
     *  @param n the integer value, converted to and stored as a double. */
    // cppcheck-suppress noExplicitConstructor
    Json(long long n) : type_(Type::Number), num_(static_cast<double>(n)) {}
    /** @brief Constructs a numeric JSON value from a double.
     *  @param n the numeric value to store. */
    // cppcheck-suppress noExplicitConstructor
    Json(double n) : type_(Type::Number), num_(n) {}
    /** @brief Constructs a string JSON value from a C string.
     *  @param s the null-terminated string to copy in. */
    // cppcheck-suppress noExplicitConstructor
    Json(const char *s) : type_(Type::String), str_(s) {}
    /** @brief Constructs a string JSON value from a std::string.
     *  @param s the string to move in. */
    // cppcheck-suppress noExplicitConstructor
    Json(std::string s) : type_(Type::String), str_(std::move(s)) {}

    /** @brief Creates a new empty JSON array value.
     *  @return the constructed array-typed Json. */
    static Json Array() {
        Json j;
        j.type_ = Type::Array;
        return j;
    }
    /** @brief Creates a new empty JSON object value.
     *  @return the constructed object-typed Json. */
    static Json Object() {
        Json j;
        j.type_ = Type::Object;
        return j;
    }

    /** @brief Returns this value's JSON type tag.
     *  @return the current Type. */
    Type type() const { return type_; }
    /** @brief Checks whether this value is JSON null.
     *  @return true if the type is Null. */
    bool is_null() const { return type_ == Type::Null; }
    /** @brief Checks whether this value is a JSON boolean.
     *  @return true if the type is Bool. */
    bool is_bool() const { return type_ == Type::Bool; }
    /** @brief Checks whether this value is a JSON number.
     *  @return true if the type is Number. */
    bool is_number() const { return type_ == Type::Number; }
    /** @brief Checks whether this value is a JSON string.
     *  @return true if the type is String. */
    bool is_string() const { return type_ == Type::String; }
    /** @brief Checks whether this value is a JSON array.
     *  @return true if the type is Array. */
    bool is_array() const { return type_ == Type::Array; }
    /** @brief Checks whether this value is a JSON object.
     *  @return true if the type is Object. */
    bool is_object() const { return type_ == Type::Object; }

    /** @brief Reads this value as a bool.
     *  @param fallback value to return if this is not a Bool.
     *  @return the stored boolean, or `fallback` if the type doesn't match. */
    bool as_bool(bool fallback = false) const { return type_ == Type::Bool ? bool_ : fallback; }
    /** @brief Reads this value as a double.
     *  @param fallback value to return if this is not a Number.
     *  @return the stored number, or `fallback` if the type doesn't match. */
    double as_double(double fallback = 0.0) const { return type_ == Type::Number ? num_ : fallback; }
    /** @brief Reads this value as an int, truncating any fractional part.
     *  @param fallback value to return if this is not a Number.
     *  @return the stored number cast to int, or `fallback` if the type doesn't match. */
    int as_int(int fallback = 0) const { return type_ == Type::Number ? static_cast<int>(num_) : fallback; }
    /** @brief Reads this value as a string reference, without a caller-supplied fallback.
     *  @return the stored string, or a shared empty string if this is not a String. */
    const std::string &as_string() const {
        static const std::string kEmpty;
        return type_ == Type::String ? str_ : kEmpty;
    }
    /** @brief Reads this value as a string, with a caller-supplied fallback.
     *  @param fallback value to return if this is not a String.
     *  @return a copy of the stored string, or `fallback` if the type doesn't match. */
    std::string as_string(const std::string &fallback) const { return type_ == Type::String ? str_ : fallback; }

    /** @brief Returns the underlying array elements (read-only).
     *  @return const reference to the element vector; empty if this is not an Array. */
    const std::vector<Json> &items() const { return arr_; }
    /** @brief Returns the underlying array elements (mutable).
     *  @return mutable reference to the element vector. */
    std::vector<Json> &items() { return arr_; }
    /** @brief Returns the number of elements/fields this value holds.
     *  @return the array length, the object field count, or 0 for any other type. */
    size_t size() const { return type_ == Type::Array ? arr_.size() : (type_ == Type::Object ? obj_.size() : 0); }

    /** @brief Appends a value to this array, converting this value to an array first if needed.
     *  @param v the value to append (moved in). */
    void push_back(Json v) {
        if (type_ != Type::Array) {
            type_ = Type::Array;
            arr_.clear();
        }
        arr_.push_back(std::move(v));
    }

    // Object field access. `operator[]` creates the key (object semantics)
    // if absent; `get`/`contains` are read-only lookups.
    /** @brief Accesses (or creates) an object field by key, converting this value to an object first if needed.
     *  @param key the field name to look up or insert.
     *  @return reference to the field's value, newly-inserted (as null) if it was absent. */
    Json &operator[](const std::string &key) {
        if (type_ != Type::Object) {
            type_ = Type::Object;
            obj_.clear();
        }
        // cppcheck-suppress constVariableReference
        // kv can't be const: this loop returns kv.second by non-const
        // Json& (operator[] semantics -- callers mutate the result), which
        // cppcheck's analysis here doesn't trace through to the return.
        for (auto &kv : obj_) {
            if (kv.first == key) return kv.second;
        }
        obj_.emplace_back(key, Json());
        return obj_.back().second;
    }

    /** @brief Checks whether this object has a field with the given key.
     *  @param key the field name to look up.
     *  @return true if this is an Object and `key` is present. */
    bool contains(const std::string &key) const {
        if (type_ != Type::Object) return false;
        for (const auto &kv : obj_) {
            if (kv.first == key) return true;
        }
        return false;
    }

    /** @brief Looks up an object field without creating it if absent.
     *  @param key the field name to look up.
     *  @return the field's value, or a shared null Json if this is not an Object or `key` is absent. */
    const Json &get(const std::string &key) const {
        static const Json kNull;
        if (type_ == Type::Object) {
            for (const auto &kv : obj_) {
                if (kv.first == key) return kv.second;
            }
        }
        return kNull;
    }

    /** @brief Returns the underlying object fields in insertion order (read-only).
     *  @return const reference to the key/value pair vector; empty if this is not an Object. */
    const std::vector<std::pair<std::string, Json>> &fields() const { return obj_; }

    // Serializes to compact JSON text (no pretty-printing -- this is meant
    // for persisted state files and wire messages, not human editing).
    /** @brief Serializes this value to compact JSON text.
     *  @return the serialized JSON document, with no pretty-printing. */
    std::string dump() const {
        JsonValue c = ToC();
        Str out = STR_INIT;
        json_dump(&out, &c);
        json_free(&c);
        return mepc::take_std(out);
    }

    // Parses `text` into `out`. Returns false (leaving `out` untouched) on
    // malformed input rather than throwing -- callers (persisted state
    // files, network/process input) should treat a parse failure as "no
    // data" rather than crash the editor.
    /** @brief Parses `text` into `out`, without throwing on malformed input.
     *  @param text the JSON document text to parse.
     *  @param out receives the parsed value on success; left untouched on failure.
     *  @return true if `text` parsed as a valid JSON value, false otherwise. */
    static bool Parse(const std::string &text, Json *out) {
        JsonValue c;
        json_init(&c);
        if (!json_parse(mepc::sv(text), &c)) return false;
        *out = FromC(c);
        json_free(&c);
        return true;
    }

    // The C tree <-> this C++ value (C_MIGRATION_PLAN.md shim plumbing;
    // public so other units' shims can hand a Json to C and back).
    JsonValue ToC() const {
        JsonValue v;
        json_init(&v);
        FillC(&v);
        return v;
    }
    void FillC(JsonValue *v) const {
        switch (type_) {
            case Type::Null: break;
            case Type::Bool: json_set_bool(v, bool_); break;
            case Type::Number: json_set_number(v, num_); break;
            case Type::String: json_set_string(v, mepc::sv(str_)); break;
            case Type::Array:
                json_set_array(v);
                for (const Json &item : arr_) item.FillC(json_array_push(v));
                break;
            case Type::Object:
                json_set_object(v);
                // Appended, not json_object_set: a duplicate key (which
                // parsing keeps) survives the round trip.
                for (const auto &kv : obj_) {
                    JsonValue member;
                    json_init(&member);
                    kv.second.FillC(&member);
                    json_object_append(v, mepc::sv(kv.first), &member);
                }
                break;
        }
    }
    static Json FromC(const JsonValue &v) {
        switch (v.type) {
            case JSON_NULL: return Json();
            case JSON_BOOL: return Json(v.boolean);
            case JSON_NUMBER: return Json(v.number);
            case JSON_STRING: return Json(mepc::to_std(v.string));
            case JSON_ARRAY: {
                Json a = Json::Array();
                a.arr_.reserve(v.len);
                for (size_t i = 0; i < v.len; i++) a.arr_.push_back(FromC(v.items[i]));
                return a;
            }
            case JSON_OBJECT: {
                Json o = Json::Object();
                o.obj_.reserve(v.nmembers);
                for (size_t i = 0; i < v.nmembers; i++)
                    o.obj_.emplace_back(mepc::to_std(v.members[i].key), FromC(v.members[i].value));
                return o;
            }
        }
        return Json();
    }

private:
    Type type_ = Type::Null;
    bool bool_ = false;
    double num_ = 0.0;
    std::string str_;
    std::vector<Json> arr_;
    std::vector<std::pair<std::string, Json>> obj_;

};
#endif

#endif  // MEP_JSON_H
