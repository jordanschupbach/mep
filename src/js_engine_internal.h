#ifndef MEP_JS_ENGINE_INTERNAL_H
#define MEP_JS_ENGINE_INTERNAL_H

// Shared declarations of the embedded JavaScript engine's C files
// (js_gc.c, js_value.c, js_lex.c, js_parse_engine.c, js_interp.c,
// js_dom.c, js_globals.c, js_runtime.c). Not a public header: callers use
// js_engine.h.
//
// Memory: every JS heap thing -- objects, environments, strings, value
// arrays, property tables, native-closure capture blocks, coroutine
// records -- is a cell of the mark-sweep collector in js_gc.c. JsValue is
// a plain copyable struct; nothing is reference counted. Marking is
// conservative (see js_gc.c), so a GC pointer may live anywhere on the C
// stack, in a register, in another cell or in a registered root range --
// but never only in malloc'd memory, which the collector does not scan.
// Malloc'd resources a cell owns (a MepRegex, a CanvasGradient's stops)
// live in small finalized cells (JsRegexBox, JsGradientBox).

#include "base/tls.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "base/array.h"
#include "base/str.h"
#include "html_doc.h"
#include "js_engine.h"
#include "regex.h"

// A hand-rolled tokenizer + recursive-descent/precedence-climbing parser +
// tree-walking interpreter for a *subset* of JS -- not spec-compliant, not
// aiming to run real-world scripts, only small hand-written ones against a
// page's DOM (see js_engine.h for the use case this was scoped to).
//
// Supported: var/let/const (all three are plain mutable bindings in the
// current function/global scope -- no let/const block-scoping or temporal-
// dead-zone semantics, since nothing this is meant to run depends on that
// distinction); function declarations/expressions and arrow functions,
// all with real closures; if/else, while, for(;;), return, break,
// continue, blocks; number/string/boolean/null/undefined/array/object
// literals; template literals (`...${expr}...`); +-*/%, comparisons
// (== and != behave like === and !== -- no ToPrimitive/type-coercion
// ladder, since every value this engine's own DOM bindings hand back is
// already a definite type), && || ! (short-circuiting), unary -/+/typeof,
// = and compound assignment, ?:, member/index access, calls.
//
// Not supported at all: `this`, `new`, prototypes/classes, generators/
// async, destructuring, spread/rest, labeled statements, getters/setters
// on plain objects (only the DOM bindings below have magic properties),
// regex literals, try/catch (a script that would use it just throws
// itself instead -- see js_run_scripts's own per-script catch-all).
//
// DOM binding surface -- deliberately this small, see js_engine.h:
// document.getElementById(id), document.title (get/set), a DOM-wrapping
// object's .textContent (get/set), console.log(...args), and a bare
// `window` object scripts can assign arbitrary properties onto (no BOM
// methods -- setTimeout/location/etc. aren't implemented) so the common
// "window.Foo = {...}" config-stashing pattern doesn't throw
// ReferenceError.
//
// (Both lists are the original scope; most of the "not supported" items
// have since been implemented -- classes, generators, async, destructuring,
// try/catch, regex literals, timers, location, modules -- see the
// evaluator in js_eval.c and the globals in js_globals.c.)

// Generators and async/await run each body on its own native stack (see
// the coroutine section of js_interp.c for why a tree-walking evaluator
// needs that). The mechanism is ucontext over an mmap'd stack, which exists
// on neither of the two platforms excluded here, so both build without it
// -- generators and async functions then report that they are unsupported
// instead of running, exactly as the wasm build has always done.
//
// Windows has a direct equivalent in fibers (CreateFiber/SwitchToFiber
// replacing makecontext/swapcontext, with the system allocating the stack
// instead of mmap), so this is a gap that can be closed in the same shape
// the POSIX path already has rather than a limit of the platform. Not
// done here: it is a self-contained change to the coroutine record and
// its three call sites, and wiring it up blind -- without being able to
// exercise async JS in the web pane -- is how you ship a stack switcher
// that corrupts memory under a condition nobody tested.
#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)
#define MEP_JS_COROUTINES 1
#endif

#if defined(_MSC_VER)
#define JS_NOINLINE __declspec(noinline)
#else
#define JS_NOINLINE __attribute__((noinline))
#endif

// ---------------------------------------------------------------------
// Collector (js_gc.c)
// ---------------------------------------------------------------------

enum {
    JS_GC_SCANNED = 0,  // conservatively scanned for pointers
    JS_GC_ATOMIC = 1,   // never scanned (string bytes, number arrays)
};
typedef void (*JsFinalizer)(void *cell);

/** @brief A zeroed cell of `size` bytes. */
void *js_gc_alloc(size_t size, int flags);
/** @brief A zeroed, scanned cell whose `fin` runs when it is swept (or the heap is torn down). */
void *js_gc_alloc_finalized(size_t size, JsFinalizer fin);
/** @brief A cell's usable size (what it was allocated with, rounded up). */
size_t js_gc_size(const void *cell);
/** @brief Grows (or allocates, when `cell` is NULL) a cell, keeping its contents; new bytes are zeroed. */
void *js_gc_realloc(void *cell, size_t size, int flags);
/** @brief Registers [start, start+len) as a root range scanned on every collection. */
void js_gc_add_root(void *start, size_t len);
void js_gc_remove_root(void *start);
/**
 * @brief Brackets one entry into engine code from outside. `marker` is the address of a local in
 * the caller's frame, above every frame that will hold a GC pointer; the outermost entry's marker
 * is where stack scanning stops. Under __EMSCRIPTEN__ (no stack scan) collections happen only here,
 * when no engine frame is live.
 */
void js_gc_enter(void *marker);
void js_gc_leave(void);
/** @brief Collects now (only valid where a collection could happen anyway: during an allocation's caller). */
void js_gc_collect(void);
/** @brief Collects every N allocations (0 = off): the stress mode the differential harness runs under. */
void js_gc_set_stress(unsigned every);
/** @brief Called when the last root went away: frees every cell (running finalizers). */
void js_gc_teardown_if_unrooted(void);
/** @brief Statistics, for tests. */
size_t js_gc_live_bytes(void);
size_t js_gc_collections(void);

// Coroutine stacks the collector must scan while their coroutine is suspended (js_gc.c).
typedef struct JsStackSeg {
    char *top;       // highest address (exclusive) of the stack's used part
    char *saved_sp;  // lowest live address while this stack is not running
    struct JsStackSeg *resumer;
} JsStackSeg;
/** @brief The segment currently executing (the main stack's at top level). */
JsStackSeg *js_gc_current_seg(void);
void js_gc_set_current_seg(JsStackSeg *seg);
/** @brief Registers a suspended coroutine's stack, scanned while `owner` (its record cell) is reachable. */
void js_gc_register_coroutine(void *owner, JsStackSeg *seg);
void js_gc_unregister_coroutine(void *owner);

// ---------------------------------------------------------------------
// Values
// ---------------------------------------------------------------------

typedef enum JsType { JS_UNDEFINED, JS_NULL, JS_NUMBER, JS_STRING, JS_BOOLEAN, JS_OBJECT } JsType;

typedef struct JsStr JsStr;
typedef struct JsObject JsObject;
typedef struct JsEnv JsEnv;
typedef struct JsAst JsAst;
typedef struct JsPattern JsPattern;
typedef struct JsInterp JsInterp;

// One field per payload kind, as the C++ Value had (its `str`/`obj` read
// back empty/null on a value of another type): str NULL is "", obj NULL is
// a null object reference.
typedef struct JsValue {
    JsType type;
    bool boolean;
    double num;
    JsStr *str;
    JsObject *obj;
} JsValue;

// Strings are immutable cells. A flat string holds its bytes (NUL
// terminated); `a + b` makes a rope (a concat cell) that is flattened on
// first read, so building a string in a loop stays linear.
struct JsStr {
    size_t len;
    uint32_t hash;  // 0 = not computed yet
    bool rope;
    // rope only:
    JsStr *left, *right, *flat;
    char data[];  // flat only
};

/** @brief A new flat string. */
JsStr *js_str_new(const char *p, size_t len);
JsStr *js_str_from_sv(StrView v);
JsStr *js_str_from_cstr(const char *c);
JsStr *js_str_from_str(const Str *s);
/** @brief a + b without copying (a rope above a small size). NULL operands are "". */
JsStr *js_str_concat(JsStr *a, JsStr *b);
/** @brief The bytes (flattening a rope); valid while the string is reachable. NULL is "". */
const char *js_str_chars(JsStr *s);
StrView js_sv(JsStr *s);
static inline size_t js_str_len(const JsStr *s) { return s ? s->len : 0; }
bool js_str_eq(JsStr *a, JsStr *b);
uint32_t js_str_hash(JsStr *s);
uint32_t js_hash_bytes(const char *p, size_t len);
/** @brief Copies into a malloc'd Str. */
Str js_str_to_str(JsStr *s);

static inline JsValue js_undef(void) {
    JsValue v = {JS_UNDEFINED, false, 0, NULL, NULL};
    return v;
}
static inline JsValue js_null(void) {
    JsValue v = {JS_NULL, false, 0, NULL, NULL};
    return v;
}
static inline JsValue js_num(double d) {
    JsValue v = {JS_NUMBER, false, d, NULL, NULL};
    return v;
}
static inline JsValue js_bool(bool b) {
    JsValue v = {JS_BOOLEAN, b, 0, NULL, NULL};
    return v;
}
static inline JsValue js_str_val(JsStr *s) {
    JsValue v = {JS_STRING, false, 0, s, NULL};
    return v;
}
static inline JsValue js_obj_val(JsObject *o) {
    JsValue v = {JS_OBJECT, false, 0, NULL, o};
    return v;
}
JsValue js_strv(StrView s);
JsValue js_strc(const char *c);
JsValue js_strs(const Str *s);
/** @brief Takes `s` (freed). */
JsValue js_str_take(Str *s);
bool js_truthy(JsValue v);

// A growable value list whose items live in a GC cell (std::vector<Value>).
typedef struct JsVals {
    JsValue *items;
    size_t len, cap;
} JsVals;
void js_vals_push(JsVals *a, JsValue v);
void js_vals_reserve(JsVals *a, size_t n);
void js_vals_insert(JsVals *a, size_t at, JsValue v);
void js_vals_erase(JsVals *a, size_t at);
void js_vals_copy(JsVals *dst, const JsVals *src);
/** @brief A GC-allocated JsVals header (for lists shared between closures). */
JsVals *js_vals_new(void);

// A GC list of plain pointers (std::vector<ObjectPtr> and friends).
typedef struct JsPtrs {
    void **items;
    size_t len, cap;
} JsPtrs;
void js_ptrs_push(JsPtrs *a, void *p);
void js_ptrs_erase(JsPtrs *a, size_t at);
void js_ptrs_insert(JsPtrs *a, size_t at, void *p);

// Own properties in insertion order -- what Object.keys, for...in,
// JSON.stringify and spread are specified to observe -- with O(1) lookup.
// Erased slots become tombstones (compacted once they outnumber the live
// entries) so array shift/pop churn stays cheap. A slot pointer is valid
// only until the next insertion or erase.
typedef struct JsPropEntry {
    JsStr *key;
    JsValue value;
    bool alive;
} JsPropEntry;
typedef struct JsProps {
    JsPropEntry *entries;  // GC cell
    size_t len, cap;       // entries in use (live + tombstones) / allocated
    size_t live;
    uint32_t *index;  // GC atomic cell: open addressing, 0 empty, UINT32_MAX deleted, else entry + 1
    size_t index_cap;
    size_t index_used;
} JsProps;
JsValue *js_props_get(const JsProps *p, StrView key);
static inline bool js_props_has(const JsProps *p, StrView key) { return js_props_get(p, key) != NULL; }
/** @brief operator[]: the slot for `key`, inserted as undefined if new. */
JsValue *js_props_slot(JsProps *p, StrView key);
void js_props_set(JsProps *p, StrView key, JsValue v);
/** @brief Same, with the key already a string cell (no copy). */
JsValue *js_props_slot_str(JsProps *p, JsStr *key);
bool js_props_erase(JsProps *p, StrView key);
void js_props_clear(JsProps *p);
void js_props_copy(JsProps *dst, const JsProps *src);
/** @brief Entry index of `key` (SIZE_MAX if absent), for find()-style iteration. */
size_t js_props_find(const JsProps *p, StrView key);
static inline size_t js_props_size(const JsProps *p) { return p->live; }

// A string set (std::unordered_set<std::string>): a JsProps whose values are unused.
typedef JsProps JsStrSet;

typedef struct JsRegexBox {
    MepRegex re;
} JsRegexBox;
typedef struct JsGradientBox {
    CanvasGradient g;
} JsGradientBox;
JsGradientBox *js_gradient_box_new(void);

// CanvasRenderingContext2D state (ObjectData's canvas_* fields).
typedef struct JsFloats {
    float *items;  // GC atomic cell
    size_t len, cap;
} JsFloats;
void js_floats_push(JsFloats *a, float f);
typedef struct JsCanvas {
    unsigned char r, g, b, a;  // fillStyle
    unsigned char stroke_r, stroke_g, stroke_b, stroke_a;
    float line_width;
    float font_size;
    float global_alpha;
    float transform[6];  // CTM: a b c d e f
    JsObject *fill_gradient, *stroke_gradient;
    JsPtrs subpaths;              // JsFloats* each: x,y list per subpath, already transformed
    JsPtrs state_stack;           // JsFloats* each: save()'s flattened numeric state
    JsPtrs gradient_stack;        // pairs: fill, stroke (JsObject*, may be NULL)
} JsCanvas;

typedef struct JsNativeCall JsNativeCall;
// A native function: its captures block (`cap`, any cell) and arguments.
// `args` may be modified (natives took std::vector<Value>&). A failure is
// reported by setting *threw and the message in *err.
typedef JsValue (*JsNativeFn)(void *cap, JsVals *args, bool *threw, Str *err);

// A single "kind" field serves plain objects, arrays (numeric string keys
// in `props`, plus a maintained "length"), user-defined functions/arrow
// functions (`fn_node`+`closure`), native/builtin functions (`native`),
// and DOM element wrappers (`dom_node`) -- a real engine would split these
// into a class hierarchy; one struct is simpler here since nothing but
// property get/set (below) ever needs to branch on which kind it is.
// A hash table over a Map/Set's keys (js_collection_find).
typedef struct JsCollectionIndex {
    uint32_t *slots;  // open-addressed: 0 empty, UINT32_MAX deleted, else pair number + 1
    size_t cap;       // a power of two
    size_t used;      // live + deleted slots
    size_t pairs;     // the leading pairs of collection_entries that are in it
    bool duplicates;  // a pair was left out because an earlier one has its key
} JsCollectionIndex;

struct JsObject {
    JsProps props;
    JsProps *getters;  // key -> function object (values are Obj); NULL until used
    JsProps *setters;
    JsPtrs private_field_names;  // JsStr*
    JsObject *prototype;
    bool is_array;
    bool is_function;
    bool is_generator_function;
    bool is_async_function;
    bool is_arrow_function;  // no own `this`/`arguments`/`prototype`
    bool is_date;            // a Date; date_ms is its time value
    bool is_regexp;
    bool is_promise;
    bool regexp_global;
    bool is_symbol;
    bool is_location;
    bool is_window;
    bool is_map;
    bool is_set;
    bool is_class;
    bool frozen;
    bool is_document;
    bool is_list_iterator;  // MakeListIterator: its own [Symbol.iterator]() is itself
    bool is_canvas_context;
    bool is_canvas_gradient;
    double date_ms;
    // 0 pending, 1 fulfilled, 2 rejected. Reactions retain their paired
    // fulfillment/rejection handlers and downstream promise (3 JsObject* each).
    int promise_state;
    JsValue promise_value;
    JsPtrs promise_reactions;
    JsRegexBox *regexp;
    // A literal mep_regex can't compile still makes its object (its
    // source and flags are fine to read); matching with it throws this.
    JsStr *regexp_error;
    JsPtrs regexp_group_names;  // JsStr*; index = capture group number; NULL/"" for unnamed
    long regexp_last_index;
    JsObject *location_object;
    JsObject *proxy_target;
    JsObject *proxy_handler;
    JsVals collection_entries;  // Map/Set: key, value pairs, flattened
    JsCollectionIndex *collection_index;  // finds a key in them; NULL while small
    JsObject *super_class;      // set on methods declared by an extends class

    const JsAst *fn_node;  // function/arrow AST node (params+body); owned by the runtime's programs
    const JsAst *class_node;
    JsEnv *closure;

    JsNativeFn native;
    void *native_cap;

    DomNode *dom_node;
    DomNode *style_node;    // non-null only for element.style wrappers
    DomNode *dataset_node;  // non-null only for element.dataset wrappers
    JsStr *symbol_key;      // a Symbol's unique property key (see PropertyKey)
    JsStrSet *non_enumerable;  // own keys defineProperty hid from enumeration; NULL = none
    HtmlDoc *owner_doc;     // only set on the `document` object, for .title
    DomNode *canvas_node;
    JsCanvas *canvas;            // is_canvas_context
    JsGradientBox *gradient;     // is_canvas_gradient
};

JsObject *js_obj_new(void);
/** @brief std::make_shared<ObjectData>(*src): a member-wise copy with its own containers. */
JsObject *js_obj_clone(const JsObject *src);
JsValue js_make_native(JsNativeFn fn, void *cap);
/** @brief A zeroed captures block of `size` bytes. */
void *js_cap_new(size_t size);
#define JS_CAP(T) ((T *)js_cap_new(sizeof(T)))
bool js_nonenum_has(const JsObject *o, StrView key);
void js_nonenum_add(JsObject *o, StrView key);
void js_nonenum_erase(JsObject *o, StrView key);
JsObject *js_accessor_get(JsProps *m, StrView key);
void js_accessor_set(JsProps **m, StrView key, JsObject *fn);

// Property shorthands on an object's own table.
static inline JsValue *js_own(const JsObject *o, const char *key) { return js_props_get(&o->props, sv_from_cstr(key)); }
static inline void js_put(JsObject *o, const char *key, JsValue v) { js_props_set(&o->props, sv_from_cstr(key), v); }
static inline void js_putv(JsObject *o, StrView key, JsValue v) { js_props_set(&o->props, key, v); }
static inline bool js_has_own(const JsObject *o, const char *key) { return js_own(o, key) != NULL; }

// A binding of an environment: its own cell, so a pointer to its value
// stays valid however the scope grows (as unordered_map node values did).
typedef struct JsBinding {
    struct JsBinding *next;
    JsStr *name;
    JsValue value;
} JsBinding;
typedef struct JsAlias {
    struct JsAlias *next;
    JsStr *name;
    JsEnv *env;
    JsStr *target;
} JsAlias;

struct JsEnv {
    JsBinding **buckets;  // GC cell
    size_t nbuckets, count;
    JsEnv *parent;
    // A function's (or the program's) own scope -- where `var` declarations
    // land, however deeply nested the block that contains them.
    bool is_function_scope;
    // An imported name is not a copy: it reads (and `counter++` in the
    // exporter updates) the exporting module's own binding.
    JsAlias *aliases;
};
JsEnv *js_env_new(JsEnv *parent);
/** @brief The nearest enclosing function/program scope (this one included). */
JsEnv *js_env_function_scope(JsEnv *e);
/** @brief Looks up a binding by name, walking outward through parent scopes. */
JsValue *js_env_find(JsEnv *e, StrView name);
JsValue *js_env_find_own(JsEnv *e, StrView name, int depth);
/** @brief This scope's own binding (aliases not followed), or NULL. */
JsValue *js_env_vars_get(JsEnv *e, StrView name);
/** @brief Creates or overwrites a binding in this scope (not any ancestor). */
void js_env_define(JsEnv *e, StrView name, JsValue v);
void js_env_add_alias(JsEnv *e, StrView name, JsEnv *target_env, StrView target);
/** @brief Copies `src`'s own bindings (not aliases) into `dst` as fresh bindings. */
void js_env_copy_vars(JsEnv *dst, const JsEnv *src);

// ---------------------------------------------------------------------
// Conversions and helpers (js_value.c)
// ---------------------------------------------------------------------

/** @brief Appends what JS's Number-to-String gives for `d`. */
void js_number_append(Str *out, double d);
JsStr *js_number_to_jsstr(double d);
/** @brief std::to_string(long). */
void js_append_long(Str *out, long v);
/** @brief A property key for an array index ("0", "1", ...), in a static buffer-free view. */
StrView js_index_key(long i, char buf[24]);
/** @brief ToString as this engine renders values (template literals, +, console.log). */
void js_display_append(Str *out, JsValue v);
JsStr *js_display(JsValue v);
double js_to_number(JsValue v);
bool js_strict_equals(JsValue a, JsValue b);
/** @brief Where in a Map/Set's collection_entries `key` first is, or SIZE_MAX. */
size_t js_collection_find(JsObject *collection, JsValue key);
/** @brief Removes the pair at `at` (from js_collection_find). */
void js_collection_erase(JsObject *collection, size_t at);
long js_array_length(const JsObject *obj);
StrView js_property_key(JsValue v, Str *scratch);
JsStr *js_property_key_str(JsValue v);
bool js_is_hidden_key(StrView key);
bool js_is_array_index_key(StrView key, long *idx);
/** @brief Own enumerable string keys in specification order (JsStr* each, in a fresh list). */
void js_enumerable_keys(const JsObject *obj, JsPtrs *out);
JsValue js_make_array(const JsValue *values, size_t n);
/** @brief The `this` a native was called with (natives take only their arguments). */
JsValue js_native_this(void);
MEP_TLS_DECLARE(const JsValue *, g_js_native_this);
#ifdef __TINYC__
#define g_js_native_this (*g_js_native_this_slot())
#endif
JsValue js_make_list_iterator(JsVals *values);
JsValue js_new_regexp(JsObject *prototype, StrView pattern, StrView flags, bool defer_errors, bool *threw, Str *err);
void js_date_to_iso(Str *out, double ms);
JsValue js_make_iter_result(JsValue value, bool done);

// double -> integer conversions with the answer x86-64 clang gives where C
// leaves the conversion undefined (NaN, infinities, out of range): LONG_MIN /
// INT_MIN, and for size_t 2^63 (exact for [2^63, 2^64), two's complement of
// the long conversion below that). The C++ cast `static_cast<long>(d)` etc.
// did exactly this in the shipped build; the C makes it defined.
long js_d2l(double d);
int js_d2i(double d);
size_t js_d2size(double d);
time_t js_d2time(double d);

// Array-length arithmetic that the C++ did in plain `long`, where an array
// whose `length` is NaN (read as LONG_MIN) overflowed: wrapping, as x86 did.
static inline long js_wadd(long a, long b) { return (long)((unsigned long)a + (unsigned long)b); }
static inline long js_wsub(long a, long b) { return (long)((unsigned long)a - (unsigned long)b); }

// std::max / std::min as the C++ called them: (a < b) ? b : a and
// (b < a) ? b : a -- which, unlike fmax/fmin, can return a NaN.
static inline double js_maxd(double a, double b) { return a < b ? b : a; }
static inline double js_mind(double a, double b) { return b < a ? b : a; }
static inline float js_maxf(float a, float b) { return a < b ? b : a; }
static inline float js_minf(float a, float b) { return b < a ? b : a; }

// Bounds on a run (see JsInterp).
#define JS_MAX_STEPS 20000000L
#define JS_MAX_CALL_DEPTH 300

// ---------------------------------------------------------------------
// Lexer (js_lex.c)
// ---------------------------------------------------------------------

typedef enum JsTok {
    TOK_END,
    TOK_NUM,
    TOK_STR,
    TOK_TEMPLATE_STR,
    TOK_IDENT,
    TOK_KW_VAR,
    TOK_KW_LET,
    TOK_KW_CONST,
    TOK_KW_FUNCTION,
    TOK_KW_CLASS,
    TOK_KW_EXTENDS,
    TOK_KW_NEW,
    TOK_KW_SUPER,
    TOK_KW_YIELD,
    TOK_PRIVATE_IDENT,
    TOK_KW_RETURN,
    TOK_KW_IF,
    TOK_KW_ELSE,
    TOK_KW_WHILE,
    TOK_KW_FOR,
    TOK_KW_OF,
    TOK_KW_IN,
    TOK_KW_SWITCH,
    TOK_KW_CASE,
    TOK_KW_DEFAULT,
    TOK_KW_TRUE,
    TOK_KW_FALSE,
    TOK_KW_NULL,
    TOK_KW_UNDEFINED,
    TOK_KW_BREAK,
    TOK_KW_CONTINUE,
    TOK_KW_TRY,
    TOK_KW_CATCH,
    TOK_KW_FINALLY,
    TOK_KW_THROW,
    TOK_KW_ASYNC,
    TOK_KW_AWAIT,
    TOK_KW_TYPEOF,
    TOK_KW_INSTANCEOF,
    TOK_KW_DELETE,
    TOK_KW_VOID,
    TOK_KW_DO,
    TOK_KW_DEBUGGER,
    TOK_REGEX,
    TOK_LPAREN,
    TOK_RPAREN,
    TOK_LBRACE,
    TOK_RBRACE,
    TOK_LBRACKET,
    TOK_RBRACKET,
    TOK_SEMICOLON,
    TOK_COMMA,
    TOK_DOT,
    TOK_COLON,
    TOK_QUESTION,
    TOK_QUESTION_DOT,
    TOK_ELLIPSIS,
    TOK_ARROW,
    TOK_PLUS,
    TOK_MINUS,
    TOK_STAR,
    TOK_SLASH,
    TOK_PERCENT,
    TOK_PLUS_EQ,
    TOK_MINUS_EQ,
    TOK_STAR_EQ,
    TOK_SLASH_EQ,
    TOK_ASSIGN,
    TOK_EQ_EQ,
    TOK_EQ_EQ_EQ,
    TOK_NOT_EQ,
    TOK_NOT_EQ_EQ,
    TOK_LT,
    TOK_GT,
    TOK_LT_EQ,
    TOK_GT_EQ,
    TOK_AND_AND,
    TOK_OR_OR,
    TOK_NULLISH,
    TOK_BANG,
    TOK_PLUS_PLUS,
    TOK_MINUS_MINUS,
    TOK_PERCENT_EQ,
    TOK_STAR_STAR,
    TOK_STAR_STAR_EQ,
    TOK_AMP,
    TOK_PIPE,
    TOK_CARET,
    TOK_TILDE,
    TOK_SHL,
    TOK_SHR,
    TOK_USHR,
    TOK_AMP_EQ,
    TOK_PIPE_EQ,
    TOK_CARET_EQ,
    TOK_SHL_EQ,
    TOK_SHR_EQ,
    TOK_USHR_EQ,
    TOK_AND_AND_EQ,
    TOK_OR_OR_EQ,
    TOK_NULLISH_EQ,
} JsTok;

typedef struct JsToken {
    JsTok type;
    Str text;  // identifier name, string literal's decoded value, or raw text for TemplateStr (re-scanned by the parser -- see parse_template_literal)
    double num;
    int pos;    // byte offset in source, for error messages
    Str flags;  // TOK_REGEX only: the literal's flags ("gi")
} JsToken;
void js_token_free(JsToken *t);
void js_token_copy(JsToken *dst, const JsToken *src);

typedef struct JsLexer {
    Str src;
    size_t i;
    // Whether a '/' at the next token position begins a regex literal
    // rather than a division: true at the start of input and after any
    // token that cannot end an operand (an operator, '(', ',', a keyword
    // like `return`), false after one that can (a literal, an identifier,
    // ')' or ']'). '}' counts as "can't end an operand" -- a block's
    // closing brace is followed by a statement far more often than an
    // object literal is divided. Maintained by js_lex_next().
    bool regex_allowed;
    // True when a line terminator was skipped before the token
    // js_lex_next() just returned -- what `return`/`break`/`continue`/
    // postfix ++ need for automatic semicolon insertion.
    bool newline_before;
} JsLexer;
void js_lex_init(JsLexer *lex, StrView src);
void js_lex_free(JsLexer *lex);
/** @brief Scans the next token into `t` (freed first). */
void js_lex_next(JsLexer *lex, JsToken *t);
void js_lex_sync_after(JsLexer *lex, const JsToken *t);

// ---------------------------------------------------------------------
// AST (js_parse_engine.c)
// ---------------------------------------------------------------------

typedef enum JsAstKind {
    AST_NUMBER_LIT,
    AST_STRING_LIT,
    AST_BOOL_LIT,
    AST_NULL_LIT,
    AST_UNDEFINED_LIT,
    AST_TEMPLATE_LIT,
    AST_ARRAY_LIT,
    AST_OBJECT_LIT,
    AST_IDENT,
    AST_UNARY,
    AST_UPDATE,
    AST_BINARY,
    AST_LOGICAL,
    AST_ASSIGN,
    AST_MEMBER,
    AST_CALL,
    AST_CONDITIONAL,
    AST_FUNCTION_EXPR,
    AST_EXPR_STMT,
    AST_VAR_DECL,
    AST_BLOCK,
    AST_IF,
    AST_WHILE,
    AST_FOR,
    AST_SWITCH,
    AST_LABEL,
    AST_RETURN,
    AST_BREAK,
    AST_CONTINUE,
    AST_THROW,
    AST_TRY,
    AST_YIELD,
    AST_AWAIT,
    AST_FUNCTION_DECL,
    AST_CLASS,
    AST_NEW,
    AST_TAGGED_CALL,
    AST_PROGRAM,
    AST_SEQUENCE,
    AST_IMPORT_DECL,     // a no-op at run time: bindings are made when the module is linked
    AST_EXPORT_DEFAULT,  // export default <expr>;  a = the expression
    AST_DYNAMIC_IMPORT,  // import(<a>)
    AST_IMPORT_META,     // import.meta
    AST_REGEX_LIT,
    AST_DO_WHILE,
} JsAstKind;

typedef ARRAY(JsAst *) JsAstList;
typedef ARRAY(JsPattern *) JsPatternList;
typedef ARRAY(bool) JsBoolList;
typedef ARRAY(int) JsIntList;
typedef struct JsAstNamed {
    Str name;
    JsAst *node;
} JsAstNamed;
typedef ARRAY(JsAstNamed) JsAstNamedList;
typedef struct JsPatternNamed {
    Str name;
    JsPattern *pattern;
} JsPatternNamed;
typedef ARRAY(JsPatternNamed) JsPatternNamedList;
typedef struct JsPatternInit {
    JsPattern *pattern;
    JsAst *init;
} JsPatternInit;
typedef ARRAY(JsPatternInit) JsPatternInitList;
typedef struct JsSwitchCase {
    JsAst *test;  // NULL = default
    JsAstList body;
} JsSwitchCase;
typedef ARRAY(JsSwitchCase) JsSwitchCaseList;
typedef struct JsModuleImport {
    Str specifier, imported, local;  // imported: "default", "*", a name; "" = side effect only
} JsModuleImport;
typedef ARRAY(JsModuleImport) JsModuleImportList;
typedef struct JsModuleExport {
    Str exported, local, from_specifier, from_name;  // exported "*" = export * from; from_name "*" = export * as ns from
} JsModuleExport;
typedef ARRAY(JsModuleExport) JsModuleExportList;

typedef enum JsPatternKind { PAT_IDENT, PAT_ARRAY, PAT_OBJECT } JsPatternKind;
// A declaration/assignment binding pattern.  Nodes are deliberately
// separate from expression AST nodes: `[a, {b: c = 1}]` names destinations,
// it is not an array/object value expression.
struct JsPattern {
    JsPatternKind kind;
    Str name;
    JsPatternList elements;  // NULL = array hole
    JsPatternNamedList properties;
    JsAst *default_value;
    // `...rest`: for an Array pattern the remaining elements, for an Object
    // pattern the properties not named by `properties`. NULL = no rest.
    JsPattern *rest;
};

// Every node and pattern a runtime parses, freed with it (the C++ kept
// them in unique_ptr trees owned by JsRuntime::programs).
typedef struct JsAstPool {
    JsAst **nodes;
    size_t nnodes, nodes_cap;
    JsPattern **patterns;
    size_t npatterns, patterns_cap;
} JsAstPool;
void js_ast_pool_free(JsAstPool *pool);

struct JsAst {
    JsAstKind kind;
    const Str *source;  // owned by the runtime (JsRuntime sources)
    // Program (module): what it imports and exports, gathered while parsing.
    JsModuleImportList module_imports;
    JsModuleExportList module_exports;
    // VarDecl: source order across the two declarator lists (true = next pattern declarator).
    JsBoolList declarator_order;
    int pos;
    // Literals
    double num;
    Str str;
    bool boolean;  // BoolLit's value, or (reused) Update's prefix-vs-postfix flag -- true means prefix
    // TemplateLit: alternating literal-text parts (is_expr_part[k]==false) and expr parts (true)
    JsBoolList is_expr_part;
    StrList template_texts;
    JsAstList template_exprs;
    // ArrayLit
    JsAstList elements;
    JsBoolList element_spread;
    // ObjectLit
    JsAstNamedList obj_props;
    // Aligned with obj_props: NULL is a static key, otherwise evaluates to
    // the computed key for `{[expr]: value}`.
    JsAstList obj_prop_key_exprs;
    JsBoolList obj_prop_spread;
    // Aligned with obj_props: 0 = data property/method, 1 = getter, 2 = setter.
    JsIntList obj_prop_accessor;
    // Ident
    Str name;
    // Unary/Binary/Logical/Assign
    Str op;
    JsAst *a, *b, *c;  // generic operand slots (unary: a; binary/logical/assign: a,b; conditional: a=cond,b=then,c=else)
    // Member
    bool computed;  // obj[expr] vs obj.prop
    bool optional;  // optional member/call (`?.`)
    Str prop_name;
    // Call
    JsAstList args;
    JsBoolList arg_spread;
    // FunctionExpr / FunctionDecl
    StrList params;
    JsAstList param_defaults;  // aligned with params; NULL = no default
    // Also aligned with params; NULL denotes an ordinary identifier parameter.
    JsPatternList param_patterns;
    Str rest_param;
    bool is_generator;
    bool is_async;
    JsAstList body;  // Block's statement list, or a single implicit-return expr for a concise arrow body (see arrow_expr_body)
    bool arrow_expr_body;
    bool is_arrow;        // arrow function: no own `this`/`arguments`
    bool is_strict;       // defined in strict code: a plain call gets `this` undefined, not the window
    bool uses_arguments;  // the body mentions `arguments` (worth materializing it)
    // `var` names declared anywhere in this function/program body (not in
    // nested functions), computed once on first call -- what hoisting defines
    // up front. Filled lazily by js_hoist_vars().
    StrList hoisted_vars;
    bool hoisted_computed;
    // VarDecl
    JsAstNamedList declarators;
    JsPatternInitList pattern_declarators;
    // If/While/For/Block share a/b/c/body loosely; kept explicit per-kind below for clarity at eval time
    JsAst *init, *cond, *update, *then_branch, *else_branch;
    // Switch cases: a NULL test denotes default; each body owns statements
    // until the next case/default label.
    JsSwitchCaseList switch_cases;
    // Class: `a` is the optional base-class expression; body holds method
    // FunctionExpr nodes and names contains their corresponding names.
    StrList class_method_names;
    JsBoolList class_method_static;
    // 0 = ordinary method, 1 = getter, 2 = setter.
    JsIntList class_method_accessor;
    StrList class_private_fields;
    JsAstList class_private_initializers;
    JsAstNamedList class_static_fields;
    // Public instance fields (`x = 1;`), initialized per instance in order.
    JsAstNamedList class_instance_fields;
};

static inline bool js_ast_op_is(const JsAst *n, const char *op) { return strcmp(str_cstr(&n->op), op) == 0; }
static inline StrView js_ast_name(const JsAst *n) { return str_view(&n->name); }

// Where the parser currently is, stamped onto each node it creates so a
// runtime error can quote the source it came from.
MEP_TLS_DECLARE(const Str *, g_js_parse_source);
#ifdef __TINYC__
#define g_js_parse_source (*g_js_parse_source_slot())
#endif
MEP_TLS_DECLARE(int, g_js_parse_pos);
#ifdef __TINYC__
#define g_js_parse_pos (*g_js_parse_pos_slot())
#endif
// Where nodes are allocated (the active runtime's pool).
MEP_TLS_DECLARE(JsAstPool *, g_js_ast_pool);
#ifdef __TINYC__
#define g_js_ast_pool (*g_js_ast_pool_slot())
#endif

typedef struct JsParser JsParser;
JsParser *js_parser_new(StrView src);
void js_parser_free(JsParser *p);
JsAst *js_parser_parse_program(JsParser *p);
bool js_parser_ok(const JsParser *p);
/** @brief Parses as strict code from here on (module code). */
void js_parser_set_strict(JsParser *p);
const Str *js_parser_error(const JsParser *p);

// ---------------------------------------------------------------------
// Interpreter (js_interp.c)
// ---------------------------------------------------------------------

typedef enum JsCompletionType { JS_C_NORMAL, JS_C_RETURN, JS_C_BREAK, JS_C_CONTINUE, JS_C_THROW } JsCompletionType;

typedef struct JsCompletion {
    JsCompletionType type;
    JsValue value;
    JsStr *label;
} JsCompletion;

static inline JsCompletion js_c_norm(JsValue v) {
    JsCompletion c = {JS_C_NORMAL, v, NULL};
    return c;
}
static inline JsCompletion js_c_norm0(void) { return js_c_norm(js_undef()); }
static inline JsCompletion js_c_ret(JsValue v) {
    JsCompletion c = {JS_C_RETURN, v, NULL};
    return c;
}
static inline JsCompletion js_c_thr_val(JsValue v) {
    JsCompletion c = {JS_C_THROW, v, NULL};
    return c;
}
JsCompletion js_c_thr(const char *msg);
JsCompletion js_c_thr_sv(StrView msg);
/** @brief A Throw of the message in `msg`, which is freed. */
JsCompletion js_c_thr_take(Str *msg);
static inline bool js_c_abrupt(JsCompletion c) { return c.type != JS_C_NORMAL; }

typedef struct JsTimer {
    long id;
    JsObject *callback;
    JsVals args;
    int64_t deadline_ns;  // steady clock
    int64_t interval_ms;
    bool repeat;
    bool animation_frame;
    bool canceled;
} JsTimer;

typedef JsCompletion (*JsLoadModuleFn)(void *ctx, StrView url);

// Bounds both "how many statements/loop-iterations/calls has this one
// script run" (an infinite `while(true){}` or unbounded recursion would
// otherwise hang mep -- it's single-threaded and synchronous, see
// js_engine.h) and native call-stack depth independently, since the two
// fail differently: a tight loop with no recursion never grows the C
// stack at all, while deep recursion can blow it long before the step
// count above gets anywhere near its own limit. Both bounds are generous
// (a legitimate small script won't come close) but finite.
struct JsInterp {
    // A native reports failure as a message string; when the failure was a
    // script-thrown value passing through it (a generator's throw, a callback
    // that threw an Error object), the value itself rides along here.
    JsValue pending_throw;
    bool has_pending_throw;
    // import(): loads (or finds) the module at an absolute URL and returns its namespace object.
    JsLoadModuleFn load_module;
    void *load_module_ctx;
    Str document_url;
    // Suspended async bodies, kept alive until they run to completion (coroutine records).
    JsPtrs live_coroutines;
    // Set by a Member read that produced a script function: the object it was read from, for the enclosing Call's `this`.
    JsValue member_receiver;
    const JsObject *member_receiver_fn;
    // Engine-raised failures travel as plain strings; script code expects
    // `e.message`/`e instanceof Error`, so catch sites box them here.
    JsObject *wrap_thrown;  // the Error constructor's boxing native, or NULL
    long steps;
    int call_depth;
    JsEnv *global;
    JsVals *yield_values;
    JsPtrs microtasks;  // JsObject* each
    JsTimer *timers;    // GC cell
    size_t ntimers, timers_cap;
    long next_timer_id;
    // `window`: a bare identifier that isn't a declared binding resolves to
    // a property of this object (`window.React = ...` then `React`), and
    // top-level `this` is this object.
    JsObject *window_object;
};

JsValue js_wrap_thrown(JsInterp *interp, JsValue thrown);
/** @brief Increments the step counter; true (with *out set to a Throw) once past the limit. */
bool js_step_guard(JsInterp *interp, JsCompletion *out);
void js_timers_push(JsInterp *interp, const JsTimer *t);
void js_timers_erase(JsInterp *interp, size_t at);

// The document being scripted and its interpreter, for DOM natives that
// have to call back into script (click() -> listeners) or retire nodes.
MEP_TLS_DECLARE(JsInterp *, g_js_active_interp);
#ifdef __TINYC__
#define g_js_active_interp (*g_js_active_interp_slot())
#endif
MEP_TLS_DECLARE(HtmlDoc *, g_js_active_doc);
#ifdef __TINYC__
#define g_js_active_doc (*g_js_active_doc_slot())
#endif

// Steady/system clocks in nanoseconds (std::chrono's two clocks); the
// differential harness replaces them to make timers deterministic.
typedef int64_t (*JsClockFn)(void);
extern JsClockFn g_js_steady_clock;
extern JsClockFn g_js_system_clock;
int64_t js_steady_now_ns(void);
int64_t js_system_now_ns(void);

JsCompletion js_eval_expr(JsInterp *interp, const JsAst *n, JsEnv *env);
JsCompletion js_exec_stmt(JsInterp *interp, const JsAst *n, JsEnv *env);
JsCompletion js_exec_block_body(JsInterp *interp, const JsAstList *stmts, JsEnv *env);
JsCompletion js_bind_pattern(JsInterp *interp, const JsPattern *pattern, JsValue value, JsEnv *env);
JsCompletion js_call_function(JsInterp *interp, JsObject *fn, JsVals *args, const JsValue *this_value);
void js_rethrow_from_native(JsInterp *interp, JsCompletion abrupt, bool *threw, Str *err);
JsCompletion js_drain_microtasks(JsInterp *interp);
JsCompletion js_run_due_timers(JsInterp *interp, bool *ran_any);
void js_settle_promise(JsInterp *interp, JsObject *promise, int state, JsValue value);
void js_schedule_promise_reaction(JsInterp *interp, JsObject *promise, JsObject *on_fulfilled, JsObject *on_rejected, JsObject *next);
void js_hoist_vars(const JsAst *owner, const JsAstList *body, JsEnv *scope);
void js_describe_expr(const JsAst *n, Str *out);
JsCompletion js_member_get(JsInterp *interp, JsValue base, StrView key);
bool js_iterate_values(JsInterp *interp, JsValue source, JsVals *out, Str *error);
bool js_json_stringify(JsInterp *interp, JsValue input, StrView indent, StrView current, Str *out, bool *threw, Str *error, int depth);
void js_json_quote(StrView text, Str *out);
JsValue js_builtin_proto_lookup(JsInterp *interp, const char *ctor_name, StrView key);
JsValue js_builtin_proto_lookup_object(JsInterp *interp, const char *ctor_name);
bool js_instance_of(JsValue value, JsValue ctor);
bool js_loose_equals(JsValue a, JsValue b);
bool js_has_property(JsObject *obj, StrView key);
JsCompletion js_apply_binary(const char *op, JsValue lv, JsValue rv);
int32_t js_to_int32(double d);
uint32_t js_to_uint32(double d);
bool js_date_member(JsObject *date, StrView key, JsValue *out);
void js_source_excerpt(const JsAst *n, Str *out);

#if defined(MEP_JS_COROUTINES)
typedef struct JsCoroutine JsCoroutine;
typedef JsCompletion (*JsCoroutineBody)(void *ctx);
JsCoroutine *js_coroutine_new(JsCoroutineBody body, void *ctx);
void js_resume_coroutine(JsInterp *interp, JsCoroutine *co);
void js_suspend_coroutine(JsCoroutine *co);
MEP_TLS_DECLARE(JsCoroutine *, g_js_current_coroutine);
#ifdef __TINYC__
#define g_js_current_coroutine (*g_js_current_coroutine_slot())
#endif
bool js_coroutine_is_async(const JsCoroutine *co);
JsValue js_coroutine_sent(const JsCoroutine *co, int *mode);
void js_coroutine_send(JsCoroutine *co, JsValue value, int mode);
void js_coroutine_yield_value(JsCoroutine *co, JsValue value);
/** @brief If the coroutine finished and has an on-finish hook, runs it (once). */
void js_coroutine_run_on_finish(JsCoroutine *co);
#endif

// ---------------------------------------------------------------------
// DOM (js_dom.c)
// ---------------------------------------------------------------------

typedef struct JsListener {
    JsObject *callback;
    bool capture;
    bool once;
} JsListener;
// The listeners one node has for one event type: a cell, so a dispatch
// loop keeps its list while listeners are added (node stability, as the
// C++ unordered_map gave).
typedef struct JsListenerList {
    JsListener *items;  // GC cell
    size_t len, cap;
} JsListenerList;

typedef struct JsNodeMapEntry JsNodeMapEntry;
// DomNode* -> cell pointer map (GC table; entries are stable cells).
typedef struct JsNodeMap {
    JsNodeMapEntry **buckets;
    size_t nbuckets, count;
} JsNodeMap;
void **js_node_map_slot(JsNodeMap *m, const DomNode *node, bool create);
void js_node_map_erase(JsNodeMap *m, const DomNode *node);

// Per-document event state (HtmlDoc.js_event_state): a malloc'd struct
// registered as a GC root range for as long as the document holds it.
typedef struct JsDomEventState {
    JsNodeMap listeners;          // node -> JsProps* (type -> Obj JsListenerList-box)
    JsNodeMap property_handlers;  // node -> JsProps* (type -> function Obj)
    // One wrapper per node for the life of the page: `a === b` for the same
    // element, and expando properties a script parks on a node survive.
    JsNodeMap wrappers;  // node -> JsObject*
    // The key window-level listeners hang off; last stop of every bubble path.
    DomNode window_node;
    JsObject *document_object;  // what element.ownerDocument answers
    // Interface prototypes (HTMLInputElement.prototype, ...) by interface name; a wrapper's [[Prototype]].
    JsProps interface_protos;
} JsDomEventState;
JsDomEventState *js_dom_event_state(HtmlDoc *doc);
JsListenerList *js_listener_list(JsDomEventState *state, DomNode *node, StrView type, bool create);
void js_listener_push(JsListenerList *l, JsListener listener);
/** @brief A form control's value as the interface `value` getter reads it (select/option aware). */
JsValue js_dom_form_value(DomNode *n);
void js_dom_set_form_value(DomNode *n, StrView text);

void js_set_dom_event_handler(JsObject *obj, StrView key, JsValue value);
/** @brief The style-cascade dirty flag (js_engine.h's js_mark_html_style_dirty). */
void js_mark_html_style_dirty(void);
JsValue js_get_prop(JsObject *obj, StrView key);
void js_set_prop(JsObject *obj, StrView key, JsValue val);
static inline JsValue js_get(JsObject *obj, const char *key) { return js_get_prop(obj, sv_from_cstr(key)); }
static inline void js_set(JsObject *obj, const char *key, JsValue v) { js_set_prop(obj, sv_from_cstr(key), v); }
JsObject *js_find_accessor(JsObject *obj, StrView key, bool setter);
JsValue js_wrap_dom_node(HtmlDoc *doc, DomNode *node);
void js_get_text_content(const DomNode *n, Str *out);
void js_serialize_dom_node(const DomNode *node, Str *out);
void js_set_text_content(DomNode *n, StrView text);
void js_replace_inner_html(DomNode *node, StrView html);
void js_retire_children(DomNode *node);
DomNode *js_find_by_id(DomNode *n, StrView id);
DomNode *js_find_by_tag(DomNode *n, const char *tag);
JsValue js_dispatch_dom_event(JsInterp *interp, HtmlDoc *doc, DomNode *target, JsVals *args, bool *threw, Str *error);
JsValue js_make_synthetic_event(StrView type, bool bubbles, bool cancelable);
/** @brief getElementsByTagName / getElementsByClassName under `root` (a static snapshot). */
JsValue js_elements_by(HtmlDoc *doc, DomNode *root, bool by_class, StrView what);
/** @brief element.click(): the click event, then the control's default action; false if cancelled or threw. */
bool js_activate_dom_node(HtmlDoc *doc, DomNode *node, bool *threw, Str *error);
/** @brief Dispatches a synthetic event at `node`; false when a listener called preventDefault(). */
bool js_fire_dom_event(HtmlDoc *doc, DomNode *node, StrView type, bool bubbles, bool *threw, Str *error);
DomNode *js_take_dom_node(HtmlDoc *doc, DomNode *node);
bool js_resolve_document_resource(StrView base_dir, StrView url, Str *out);
void js_lower_ascii(Str *s);
bool js_is_reflected_attr(StrView key);
bool js_is_reflected_bool_attr(StrView key);
void js_dataset_attr_name(StrView key, Str *out);
bool js_dom_image_size(HtmlDoc *doc, DomNode *node, int *width, int *height);
bool js_sniff_image_size(StrView bytes, int *width, int *height);
bool js_read_file(const char *path, Str *out);
/** @brief The DOM attribute `name` as a view ("" when absent). */
StrView js_attr_view(const DomNode *n, const char *name);
static inline bool js_tag_is(const DomNode *n, const char *tag) { return strcmp(str_cstr(&n->tag), tag) == 0; }

// ---------------------------------------------------------------------
// Globals (js_globals.c) and runtime (js_runtime.c)
// ---------------------------------------------------------------------

/** @brief Installs the builtin globals (console, Math, JSON, Promise, DOM document/window, ...). */
void js_install_globals(JsInterp *interp, HtmlDoc *doc, JsEnv *global, JsLineFn log, void *log_ctx);

#endif
