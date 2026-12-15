#ifndef MEP_AGENT_RPC_INTERNAL_H
#define MEP_AGENT_RPC_INTERNAL_H

// Shared by the agent_rpc_*.c method files (agent_rpc.h is the public
// side): one call's context, the lenient param getters every handler
// reads its arguments with, and the JSON builders.
//
// The getters reproduce the C++ Json accessors the handlers were written
// against: a missing key, or a value of the wrong type, reads as the
// fallback (0 / "" / false unless the handler names one), and a number
// read as an int truncates the way static_cast<int> does on x86 (NaN and
// out-of-range values become INT_MIN). Builders set object members in
// the order the handler writes them, which is the order on the wire.

#include <stdbool.h>
#include <stddef.h>

#include "agent_transport.h"
#include "base/str.h"
#include "json.h"

#ifdef __cplusplus
extern "C" {
#endif

struct EditorState;
struct Model3DVec3;
struct Model3DScene;
struct Model3DObject;
struct Pane;
struct SplitNode;
struct Project;
struct Workspace;
struct CadSketchDiagnosis;

/** @brief One request being dispatched. A handler fills `result`, or fails through arpc_fail*(). */
typedef struct AgentRpcCall {
    struct EditorState *editor;
    AgentConn *conn;
    StrView method;
    const JsonValue *params;
    JsonValue *result;
    int *error_code;
    Str *error_message;
} AgentRpcCall;

typedef bool (*AgentRpcHandler)(AgentRpcCall *call);

typedef struct AgentRpcMethod {
    const char *name;
    AgentRpcHandler handler;
} AgentRpcMethod;

// Each area's method table (agent_rpc_<area>.c), terminated by {NULL, NULL}.
extern const AgentRpcMethod agent_rpc_core_methods[];
extern const AgentRpcMethod agent_rpc_cad_methods[];
extern const AgentRpcMethod agent_rpc_model_methods[];
extern const AgentRpcMethod agent_rpc_image_methods[];

/** @brief state.dump's `areas` entry `area` into `out`; false (an RPC error set) for an unknown area. */
bool agent_rpc_dump_area(AgentRpcCall *call, StrView area, JsonValue *out);

// --- Errors (always return false, for `return arpc_fail(...)`) ---
bool arpc_fail(AgentRpcCall *call, int code, const char *message);
bool arpc_fail_sv(AgentRpcCall *call, int code, const char *prefix, StrView detail);
bool arpc_fail_int(AgentRpcCall *call, int code, const char *prefix, int value);

// --- Params ---
/** @brief The member `key` of `obj`, or NULL (also when `obj` is not an object). */
const JsonValue *arpc_get(const JsonValue *obj, const char *key);
bool arpc_has(const JsonValue *obj, const char *key);
/** @brief static_cast<int>(d) as x86 computes it: INT_MIN for NaN and out-of-range values. */
int arpc_d2i(double d);
int arpc_as_int(const JsonValue *value, int fallback);
double arpc_as_num(const JsonValue *value, double fallback);
bool arpc_as_bool(const JsonValue *value, bool fallback);
StrView arpc_as_str(const JsonValue *value);
StrView arpc_as_str_or(const JsonValue *value, const char *fallback);
bool arpc_is_number(const JsonValue *value);
bool arpc_is_string(const JsonValue *value);
bool arpc_is_array(const JsonValue *value);
bool arpc_is_object(const JsonValue *value);
/** @brief An array's elements (len in *count); NULL/0 for anything else. */
const JsonValue *arpc_items(const JsonValue *value, size_t *count);
int arpc_int(const JsonValue *obj, const char *key, int fallback);
double arpc_num(const JsonValue *obj, const char *key, double fallback);
bool arpc_bool(const JsonValue *obj, const char *key, bool fallback);
StrView arpc_str(const JsonValue *obj, const char *key);
StrView arpc_str_or(const JsonValue *obj, const char *key, const char *fallback);
/** @brief Appends each element of the array member `key`, read as an int (fallback -1), to `*out`. */
typedef struct AgentRpcInts {
    int *items;
    size_t len, cap;
} AgentRpcInts;
void arpc_ints(const JsonValue *obj, const char *key, AgentRpcInts *out);

// --- Results ---
/** @brief The member `key` of `obj` (created as null if absent, `obj` made an object first). */
JsonValue *arpc_set(JsonValue *obj, const char *key);
void arpc_set_num(JsonValue *obj, const char *key, double value);
void arpc_set_bool(JsonValue *obj, const char *key, bool value);
void arpc_set_str(JsonValue *obj, const char *key, StrView value);
void arpc_set_cstr(JsonValue *obj, const char *key, const char *value);
void arpc_set_null(JsonValue *obj, const char *key);
/** @brief Moves `*value` into member `key` (whatever that held is freed); `*value` is left null. */
void arpc_put(JsonValue *obj, const char *key, JsonValue *value);
/** @brief Moves `*value` onto the end of array `arr`. */
void arpc_push(JsonValue *arr, JsonValue *value);
void arpc_push_num(JsonValue *arr, double value);
void arpc_push_str(JsonValue *arr, StrView value);
/** @brief A number for a numeric field, a bool for a bool one (as the C++ Json constructors chose). */
#define ARPC_SET(obj, key, value) _Generic((value), bool: arpc_set_bool, default: arpc_set_num)((obj), (key), (value))

// --- Shared shapes ---
/** @brief {row, col}. */
void arpc_cursor_json(JsonValue *out, int row, int col);
struct Pane;
struct SplitNode;
void arpc_pane_json(JsonValue *out, const struct Pane *pane);
void arpc_split_node_json(JsonValue *out, const struct SplitNode *node);
/** @brief {id, filename, modified, line_count, workspace_id}. */
void arpc_buffer_summary_json(JsonValue *out, struct EditorState *editor, int buffer_id);
void arpc_vec3_json(JsonValue *out, const struct Model3DVec3 *v);
struct Model3DScene;
struct Model3DObject;
void arpc_object_json(JsonValue *out, const struct Model3DScene *scene, const struct Model3DObject *obj);
struct CadSketchDiagnosis;
void arpc_sketch_diagnosis_json(JsonValue *out, const struct CadSketchDiagnosis *d);

// --- The editor's layout, as Editor's accessors read it ---
struct Project;
struct Workspace;
const struct Project *arpc_active_project(const struct EditorState *editor);
const struct Workspace *arpc_active_workspace(const struct EditorState *editor);
int arpc_buffer_count(const struct EditorState *editor);
/** @brief Editor::CurPane(): the floating pane while one is open, else the active tab's active pane. */
const struct Pane *arpc_cur_pane(const struct EditorState *editor);

#ifdef __cplusplus
}
#endif

#endif  // MEP_AGENT_RPC_INTERNAL_H
