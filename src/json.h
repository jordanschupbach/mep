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

#endif  // MEP_JSON_H
