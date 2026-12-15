#include "clojure_reader.h"

#include "clojure_reader_token.h"

// Follows clojure.lang.LispReader. Errors are recorded and reading continues.
typedef struct Reader {
    StrView source;
    ARRAY(size_t) starts;
    size_t i;
    CljReadResult result;
    int fn_depth;
    CljReaderNesting nesting;
} Reader;

static int one(Reader *reader);
static int atom(Reader *reader, size_t a, StrView t);
static int arg(Reader *reader);
static int read_string(Reader *reader);
static int read_character(Reader *reader);
static int prefix(Reader *reader, CljNodeKind kind, size_t len);
static int syntax_quote(Reader *reader);
static int meta(Reader *reader, size_t len);
static int tagged(Reader *reader);
static int read_regex(Reader *reader);
static int symbolic(Reader *reader);
static int read_cond(Reader *reader);
static int ns_map(Reader *reader);
static int collection(Reader *reader, CljNodeKind kind, size_t a, size_t open_len, char close);
static int operand(Reader *reader, size_t a, size_t len);
static bool check_feature(Reader *reader, int parent, int child);
static void set_start(Reader *reader, int k, size_t a);

static CljNode *node_at(Reader *reader, int index) {
    return &reader->result.nodes.items[(size_t)index];
}

static StrView slice(const Reader *reader, size_t start, size_t end) {
    return sv_make(reader->source.ptr + start, end - start);
}

static bool eof(const Reader *reader, size_t at) {
    return at >= reader->source.len;
}

static char peek(const Reader *reader, size_t ahead) {
    return eof(reader, reader->i + ahead) ? '\0' : reader->source.ptr[reader->i + ahead];
}

static void line_col(const Reader *reader, size_t offset, int *line, int *col) {
    clj_reader_line_col(reader->starts.items, reader->starts.len, offset, line, col);
}

static int line_of(void *ctx, size_t offset) {
    int line, col;
    line_col(ctx, offset, &line, &col);
    return line;
}

static CljRange range(const Reader *reader, size_t start, size_t end) {
    CljRange result;
    line_col(reader, start, &result.line, &result.col);
    line_col(reader, end, &result.end_line, &result.end_col);
    return result;
}

static size_t start_off(Reader *reader, int index) {
    CljRange r = node_at(reader, index)->range;
    return reader->starts.items[(size_t)r.line] + (size_t)r.col;
}

static size_t end_off(Reader *reader, int index) {
    CljRange r = node_at(reader, index)->range;
    return reader->starts.items[(size_t)r.end_line] + (size_t)r.end_col;
}

static void literal_error(void *ctx, size_t start, size_t end, const char *code, StrView message) {
    Reader *reader = ctx;
    CljReadError entry = {range(reader, start, end), code, str_from(message)};
    array_push(&reader->result.errors, entry);
}

static void error(Reader *reader, size_t start, size_t end, const char *code, const char *message) {
    literal_error(reader, start, end, code, sv_from_cstr(message));
}

static void error_suffix(Reader *reader, size_t start, size_t end, const char *code,
                         const char *prefix_text, StrView suffix) {
    Str message = str_from_cstr(prefix_text);
    str_append(&message, suffix);
    literal_error(reader, start, end, code, str_view(&message));
    str_free(&message);
}

static int new_node(Reader *reader, CljNodeKind kind, size_t start, size_t end, StrView text) {
    CljNode node = {.kind = kind, .range = range(reader, start, end), .text = str_from(text), .parent = -1};
    array_push(&reader->result.nodes, node);
    return (int)reader->result.nodes.len - 1;
}

static void adopt(void *ctx, int parent, int child) {
    Reader *reader = ctx;
    node_at(reader, child)->parent = parent;
    CljNode *node = node_at(reader, parent);
    array_push(&node->kids, child);
}

static void set_end(Reader *reader, int index, size_t end) {
    CljRange *r = &node_at(reader, index)->range;
    line_col(reader, end, &r->end_line, &r->end_col);
}

static void skip_ws(Reader *reader) {
    reader->i = clj_reader_skip_ws(reader->source, reader->i);
}

static void read_comment(Reader *reader) {
    size_t start = reader->i;
    while (!eof(reader, reader->i) && peek(reader, 0) != '\n') reader->i++;
    CljComment comment = {range(reader, start, reader->i), str_from(slice(reader, start, reader->i))};
    array_push(&reader->result.comments, comment);
}

static StrView token(Reader *reader) {
    size_t start = reader->i;
    reader->i = clj_reader_token_end(reader->source, start, false);
    return slice(reader, start, reader->i);
}

static CljNodeView node_view(const void *ctx, int index) {
    const Reader *reader = ctx;
    const CljNode *node = &reader->result.nodes.items[(size_t)index];
    return (CljNodeView){node->kind, str_view(&node->text), str_view(&node->ns), str_view(&node->name),
                         node->auto_resolve, node->kids.items, node->kids.len};
}

static Str printed(void *ctx, int index) {
    Reader *reader = ctx;
    const CljNode *node = node_at(reader, index);
    if (node->kind == CLJ_NODE_STRING) return str_from(str_view(&node->name));
    return str_from(slice(reader, start_off(reader, index), end_off(reader, index)));
}

static void entry_error(void *ctx, int index, const char *code, StrView message) {
    literal_error(ctx, start_off(ctx, index), end_off(ctx, index), code, message);
}

static CljEntryHooks entry_hooks(Reader *reader) {
    return (CljEntryHooks){reader, node_view, printed, entry_error};
}

static void check_entries(Reader *reader, int index) {
    CljEntryHooks hooks = entry_hooks(reader);
    clj_check_entries(&hooks, index);
}

static bool feature_hook(void *ctx, int parent, int child) {
    return check_feature(ctx, parent, child);
}

static int read_one(void *ctx) {
    return one(ctx);
}

static bool chosen(const CljNode *node) {
    return node->kind == CLJ_NODE_KEYWORD && node->ns.len == 0 &&
           (sv_eq_cstr(str_view(&node->name), "clj") || sv_eq_cstr(str_view(&node->name), "default"));
}

static int one(Reader *reader) {
    skip_ws(reader);
    const size_t a = reader->i;
    const CljFormStart start = clj_reader_form_start(reader->source, a, reader->fn_depth > 0);
    switch (start.form) {
    case CLJ_FORM_EOF: return CLJ_READ_EOF;
    case CLJ_FORM_COMMENT:
        read_comment(reader);
        return CLJ_READ_NOTHING;
    case CLJ_FORM_CLOSER: return CLJ_READ_CLOSER;
    case CLJ_FORM_LIST: return collection(reader, CLJ_NODE_LIST, a, start.width, ')');
    case CLJ_FORM_VECTOR: return collection(reader, CLJ_NODE_VECTOR, a, start.width, ']');
    case CLJ_FORM_MAP: return collection(reader, CLJ_NODE_MAP, a, start.width, '}');
    case CLJ_FORM_SET: return collection(reader, CLJ_NODE_SET, a, start.width, '}');
    case CLJ_FORM_STRING: return read_string(reader);
    case CLJ_FORM_QUOTE: return prefix(reader, CLJ_NODE_QUOTE, start.width);
    case CLJ_FORM_SYNTAX_QUOTE: return syntax_quote(reader);
    case CLJ_FORM_UNQUOTE: return prefix(reader, CLJ_NODE_UNQUOTE, start.width);
    case CLJ_FORM_UNQUOTE_SPLICING: return prefix(reader, CLJ_NODE_UNQUOTE_SPLICING, start.width);
    case CLJ_FORM_DEREF: return prefix(reader, CLJ_NODE_DEREF, start.width);
    case CLJ_FORM_META: return meta(reader, start.width);
    case CLJ_FORM_CHARACTER: return read_character(reader);
    case CLJ_FORM_VAR: return prefix(reader, CLJ_NODE_VAR, start.width);
    case CLJ_FORM_READ_EVAL: return prefix(reader, CLJ_NODE_READ_EVAL, start.width);
    case CLJ_FORM_REGEX: return read_regex(reader);
    case CLJ_FORM_FN: {
        if (reader->fn_depth > 0) error(reader, a, a + start.width, "nested-fn", "Nested #()s are not allowed");
        reader->fn_depth++;
        const int k = collection(reader, CLJ_NODE_FN, a, start.width, ')');
        reader->fn_depth--;
        return k;
    }
    case CLJ_FORM_UNREADABLE:
        reader->i += start.width;
        error(reader, a, reader->i, "unreadable", "Unreadable form");
        return CLJ_READ_NOTHING;
    case CLJ_FORM_DISCARD: {
        reader->i += start.width;
        const int x = operand(reader, a, start.width);
        if (x >= 0) array_push(&reader->result.discarded, x);
        return CLJ_READ_NOTHING;
    }
    case CLJ_FORM_READ_COND: return read_cond(reader);
    case CLJ_FORM_NS_MAP: return ns_map(reader);
    case CLJ_FORM_SYMBOLIC: return symbolic(reader);
    case CLJ_FORM_TAGGED: return tagged(reader);
    case CLJ_FORM_ARG: return arg(reader);
    case CLJ_FORM_ATOM: return atom(reader, a, token(reader));
    case CLJ_FORM_NUMBER: {
        // LispReader.readNumber stops at any macro character, `#`, `'`
        // and `%` included (a symbol's token does not): `3#?(...)` is a
        // 3 and a reader conditional.
        reader->i = clj_reader_token_end(reader->source, reader->i, true);
        const StrView t = slice(reader, a, reader->i);
        Str message = clj_reader_number_error(t);
        if (message.len) {
            literal_error(reader, a, reader->i, "invalid-number", str_view(&message));
            str_free(&message);
            return new_node(reader, CLJ_NODE_ERROR, a, reader->i, t);
        }
        return new_node(reader, CLJ_NODE_NUMBER, a, reader->i, t);
    }
    }
    return CLJ_READ_NOTHING;
}

static int atom(Reader *reader, size_t a, StrView t) {
    if (sv_eq_cstr(t, "nil")) return new_node(reader, CLJ_NODE_NIL, a, reader->i, t);
    if (sv_eq_cstr(t, "true") || sv_eq_cstr(t, "false")) return new_node(reader, CLJ_NODE_BOOL, a, reader->i, t);
    if (!clj_reader_match_symbol(t)) {
        error_suffix(reader, a, reader->i, "invalid-token", "Invalid token: ", t);
        return new_node(reader, CLJ_NODE_ERROR, a, reader->i, t);
    }
    bool keyword = t.ptr[0] == ':';
    int k = new_node(reader, keyword ? CLJ_NODE_KEYWORD : CLJ_NODE_SYMBOL, a, reader->i, t);
    size_t start = keyword ? 1 : 0;
    if (keyword && start < t.len && t.ptr[start] == ':') {
        node_at(reader, k)->auto_resolve = true;
        start++;
    }
    StrView name = sv_make(t.ptr + start, t.len - start);
    size_t slash = sv_find_char(name, '/', 0);
    if (slash != SV_NPOS && name.len != 1) {
        node_at(reader, k)->ns = str_from(sv_make(name.ptr, slash));
        name = sv_make(name.ptr + slash + 1, name.len - slash - 1);
    }
    node_at(reader, k)->name = str_from(name);
    return k;
}

// %, %&, %n inside #(...).
static int arg(Reader *reader) {
    size_t a = reader->i;
    StrView t = token(reader);
    bool ok = sv_eq_cstr(t, "%") || sv_eq_cstr(t, "%&");
    if (!ok && t.len > 1 && clj_reader_is_digit(t.ptr[1])) {
        size_t n = 1;
        while (n < t.len && clj_reader_is_digit(t.ptr[n])) n++;
        if (n < t.len) {
            error_suffix(reader, a, reader->i, "invalid-number", "Invalid number: ", sv_make(t.ptr + 1, t.len - 1));
            return new_node(reader, CLJ_NODE_ERROR, a, reader->i, t);
        }
        ok = true;
    }
    if (!ok) {
        error(reader, a, reader->i, "arg-literal", "arg literal must be %, %& or %integer");
        return new_node(reader, CLJ_NODE_ERROR, a, reader->i, t);
    }
    int k = new_node(reader, CLJ_NODE_SYMBOL, a, reader->i, t);
    node_at(reader, k)->name = str_from(t);
    return k;
}

static int read_string(Reader *reader) {
    const size_t start = reader->i;
    Str value = clj_reader_string(reader->source, &reader->i, literal_error, reader);
    const int node = new_node(reader, CLJ_NODE_STRING, start, reader->i, slice(reader, start, reader->i));
    node_at(reader, node)->name = value;
    return node;
}

static int read_character(Reader *reader) {
    const size_t start = reader->i;
    const bool ok = clj_reader_character(reader->source, &reader->i, literal_error, reader);
    return new_node(reader, ok ? CLJ_NODE_CHARACTER : CLJ_NODE_ERROR, start, reader->i, slice(reader, start, reader->i));
}

// A reader macro that takes the next form: ' ` ~ ~@ @ #' #=.
static int prefix(Reader *reader, CljNodeKind kind, size_t len) {
    const size_t a = reader->i;
    reader->i += len;
    const int k = new_node(reader, kind, a, reader->i, slice(reader, a, a + len));
    const int x = operand(reader, a, len);
    if (x >= 0) {
        adopt(reader, k, x);
        set_end(reader, k, end_off(reader, x));
    }
    return k;
}

// The form a reader macro applies to; an error when there is none.
static CljReaderHooks reader_hooks(Reader *reader) {
    return (CljReaderHooks){reader, read_one, adopt, feature_hook, line_of, literal_error};
}

static int operand(Reader *reader, size_t a, size_t len) {
    const CljReaderHooks hooks = reader_hooks(reader);
    return clj_reader_operand(&reader->nesting, CLJ_MAX_NESTING, reader->source, &reader->i, a, len, &hooks);
}

static int syntax_quote(Reader *reader) {
    const size_t a = reader->i;
    const int k = prefix(reader, CLJ_NODE_SYNTAX_QUOTE, 1);
    if (node_at(reader, k)->kids.len && node_at(reader, node_at(reader, k)->kids.items[0])->kind == CLJ_NODE_UNQUOTE_SPLICING) {
        error(reader, a, end_off(reader, k), "splice", "splice not in list");
    }
    return k;
}

// ^meta form, #^meta form.
static int meta(Reader *reader, size_t len) {
    const size_t a = reader->i;
    reader->i += len;
    const int m = operand(reader, a, len);
    if (m < 0) return CLJ_READ_NOTHING;
    const CljNodeKind mk = node_at(reader, m)->kind;
    if (mk != CLJ_NODE_SYMBOL && mk != CLJ_NODE_KEYWORD && mk != CLJ_NODE_STRING &&
        mk != CLJ_NODE_MAP && mk != CLJ_NODE_VECTOR && mk != CLJ_NODE_ERROR) {
        error(reader, start_off(reader, m), end_off(reader, m), "bad-metadata", "Metadata must be Symbol,Keyword,String,Vector or Map");
    }
    const int x = operand(reader, a, len);
    if (x < 0) return m;  // keep what was read
    switch (node_at(reader, x)->kind) {
        case CLJ_NODE_NUMBER:
        case CLJ_NODE_STRING:
        case CLJ_NODE_KEYWORD:
        case CLJ_NODE_CHARACTER:
        case CLJ_NODE_NIL:
        case CLJ_NODE_BOOL:
        case CLJ_NODE_REGEX:
        case CLJ_NODE_SYMBOLIC_VALUE:
            error(reader, start_off(reader, x), end_off(reader, x), "metadata-target", "Metadata can only be applied to IMetas");
            break;
        default: break;
    }
    node_at(reader, m)->parent = x;
    array_insert(&node_at(reader, x)->meta, 0, m);
    return x;
}

static int tagged(Reader *reader) {
    size_t a = reader->i;
    if (eof(reader, reader->i + 1)) {
        reader->i++;
        error(reader, a, reader->i, "eof", "EOF while reading character");
        return CLJ_READ_NOTHING;
    }
    reader->i++;
    int tag = operand(reader, a, 1);
    if (tag < 0) return CLJ_READ_NOTHING;
    if (node_at(reader, tag)->kind != CLJ_NODE_SYMBOL) {
        error(reader, start_off(reader, tag), end_off(reader, tag), "reader-tag", "Reader tag must be a symbol");
        return tag;
    }
    size_t end = end_off(reader, tag);
    Str label = str_from_cstr("#");
    str_append(&label, str_view(&node_at(reader, tag)->text));
    int k = new_node(reader, CLJ_NODE_TAGGED, a, end, str_view(&label));
    str_free(&label);
    int x = operand(reader, a, end - a);
    if (x >= 0) {
        adopt(reader, k, x);
        set_end(reader, k, end_off(reader, x));
        StrView t = str_view(&node_at(reader, tag)->text);
        if (node_at(reader, x)->kind != CLJ_NODE_STRING) {
            if (sv_eq_cstr(t, "uuid")) error(reader, start_off(reader, x), end_off(reader, x), "reader-tag", "#uuid data reader expected string");
            if (sv_eq_cstr(t, "inst")) error(reader, start_off(reader, x), end_off(reader, x), "reader-tag",
                                             "Instance literal expects a string for its timestamp.");
        }
    }
    return k;
}

static int read_regex(Reader *reader) {
    const size_t start = reader->i;
    clj_reader_regex(reader->source, &reader->i, literal_error, reader);
    return new_node(reader, CLJ_NODE_REGEX, start, reader->i, slice(reader, start, reader->i));
}

static int symbolic(Reader *reader) {
    size_t a = reader->i;
    reader->i += 2;
    int x = operand(reader, a, 2);
    if (x < 0) return CLJ_READ_NOTHING;
    StrView text = str_view(&node_at(reader, x)->text);
    if (node_at(reader, x)->kind != CLJ_NODE_SYMBOL) {
        error_suffix(reader, a, end_off(reader, x), "symbolic-value", "Invalid token: ##", text);
        return x;
    }
    if (!sv_eq_cstr(text, "Inf") && !sv_eq_cstr(text, "-Inf") && !sv_eq_cstr(text, "NaN")) {
        error_suffix(reader, a, end_off(reader, x), "symbolic-value", "Unknown symbolic value: ##", text);
    }
    Str label = str_from_cstr("##");
    str_append(&label, text);
    int k = new_node(reader, CLJ_NODE_SYMBOLIC_VALUE, a, end_off(reader, x), str_view(&label));
    str_free(&label);
    return k;
}

// #?(...) and #?@(...)
static int read_cond(Reader *reader) {
    const size_t a = reader->i;
    reader->i += 2;
    bool splicing = false;
    if (peek(reader, 0) == '@') {
        splicing = true;
        reader->i++;
    }
    while (!eof(reader, reader->i) && clj_reader_is_ws(peek(reader, 0))) reader->i++;
    if (eof(reader, reader->i)) {
        error(reader, a, reader->i, "eof", "EOF while reading character");
        return CLJ_READ_NOTHING;
    }
    if (peek(reader, 0) != '(') {
        error(reader, a, reader->i, "read-cond", "read-cond body must be a list");
        return CLJ_READ_NOTHING;
    }
    if (splicing && reader->nesting.depth == 0) {
        error(reader, a, reader->i, "read-cond", "Reader conditional splicing not allowed at the top level.");
    }
    const int k = collection(reader, splicing ? CLJ_NODE_READ_COND_SPLICING : CLJ_NODE_READ_COND, a, reader->i + 1 - a, ')');
    set_start(reader, k, a);
    CljNodeIndices kids = node_at(reader, k)->kids;
    bool taken = false;
    for (size_t p = 0; p + 1 < kids.len; p += 2) {
        CljNode *feature = node_at(reader, kids.items[p]);
        if (feature->kind != CLJ_NODE_KEYWORD || chosen(feature)) {
            taken = true;
            break;
        }
    }
    if (!taken && kids.len % 2 != 0 && chosen(node_at(reader, kids.items[kids.len - 1]))) {
        Str message = {0};
        str_appendf(&message, "read-cond starting on line %d requires an even number of forms", line_of(reader, a) + 1);
        literal_error(reader, a, end_off(reader, k), "read-cond", str_view(&message));
        str_free(&message);
    }
    return k;
}

static void set_start(Reader *reader, int k, size_t a) {
    int l = 0, c = 0;
    line_col(reader, a, &l, &c);
    node_at(reader, k)->range.line = l;
    node_at(reader, k)->range.col = c;
}

// A #? feature, as it is read: a keyword, not :else or :none. Returns
// whether checking stops here (a branch taken, or an error reported).
static bool check_feature(Reader *reader, int parent, int child) {
    const CljEntryHooks hooks = entry_hooks(reader);
    return clj_check_feature(&hooks, parent, child);
}

// #:ns{...}, #::{...}, #::alias{...}
static int ns_map(Reader *reader) {
    const size_t a = reader->i;
    reader->i += 2;
    bool autor = false;
    if (peek(reader, 0) == ':') {
        autor = true;
        reader->i++;
    }
    StrView ns = {0};
    bool have_sym = false;
    if (!eof(reader, reader->i) && clj_reader_is_ws(peek(reader, 0))) {
        if (!autor) {
            error(reader, a, reader->i, "ns-map", "Namespaced map must specify a namespace");
            return CLJ_READ_NOTHING;
        }
        skip_ws(reader);
    }
    if (!eof(reader, reader->i) && peek(reader, 0) != '{') {
        const size_t t0 = reader->i;
        const StrView t = token(reader);
        have_sym = true;
        ns = t;
        if (!clj_reader_match_symbol(t) || t.ptr[0] == ':' || (sv_find_char(t, '/', 0) != SV_NPOS && !sv_eq_cstr(t, "/"))) {
            error_suffix(reader, t0, reader->i, "ns-map", "Namespaced map must specify a valid namespace: ", t);
        }
        skip_ws(reader);
    }
    if (eof(reader, reader->i) || peek(reader, 0) != '{') {
        error(reader, a, reader->i, "ns-map", "Namespaced map must specify a map");
        return CLJ_READ_NOTHING;
    }
    if (!autor && !have_sym) error(reader, a, reader->i, "ns-map", "Namespaced map must specify a valid namespace: null");
    StrView prefix = slice(reader, a, reader->i);
    const int k = collection(reader, CLJ_NODE_NS_MAP, reader->i, 1, '}');
    set_start(reader, k, a);
    str_set(&node_at(reader, k)->text, prefix);
    node_at(reader, k)->ns = str_from(ns);
    node_at(reader, k)->auto_resolve = autor;
    return k;
}

// --- collections -------------------------------------------------------

static int collection(Reader *reader, CljNodeKind kind, size_t a, size_t open_len, char close) {
    const int k = new_node(reader, kind, a, a + open_len, slice(reader, a, a + open_len));
    const bool too_deep = reader->nesting.depth >= CLJ_MAX_NESTING;
    const bool conditional = kind == CLJ_NODE_READ_COND || kind == CLJ_NODE_READ_COND_SPLICING;
    const CljReaderHooks hooks = reader_hooks(reader);
    clj_reader_collection(&reader->nesting, CLJ_MAX_NESTING, reader->source, &reader->i,
                          a, open_len, close, k, conditional, &hooks);
    set_end(reader, k, reader->i);
    if (!too_deep && (kind == CLJ_NODE_MAP || kind == CLJ_NODE_NS_MAP || kind == CLJ_NODE_SET)) {
        check_entries(reader, k);
    }
    return k;
}

static void emit_top(void *ctx, int index) {
    Reader *reader = ctx;
    array_push(&reader->result.top, index);
}

CljReadResult clj_read(const StrView *lines, size_t count, bool recover) {
    Reader reader = {0};
    Str text = {0};
    for (size_t i = 0; i < count; i++) {
        array_push(&reader.starts, text.len);
        str_append(&text, lines[i]);
        if (i + 1 < count) str_push(&text, '\n');
    }
    if (!count) array_push(&reader.starts, 0);
    StrView source = str_view(&text);
    reader.source = source;
    CljReaderHooks hooks = reader_hooks(&reader);
    clj_reader_run(source, &reader.i, &hooks, emit_top);
    if (recover && reader.nesting.eof_in_collection) {
        clj_read_result_free(&reader.result);
        reader.i = 0;
        reader.fn_depth = 0;
        reader.nesting = (CljReaderNesting){.recover_col0 = true};
        clj_reader_run(source, &reader.i, &hooks, emit_top);
    }
    array_free(&reader.starts);
    str_free(&text);
    return reader.result;
}

void clj_read_result_free(CljReadResult *result) {
    for (size_t i = 0; i < result->nodes.len; i++) {
        CljNode *node = &result->nodes.items[i];
        str_free(&node->text);
        str_free(&node->ns);
        str_free(&node->name);
        array_free(&node->kids);
        array_free(&node->meta);
    }
    for (size_t i = 0; i < result->comments.len; i++) str_free(&result->comments.items[i].text);
    for (size_t i = 0; i < result->errors.len; i++) str_free(&result->errors.items[i].message);
    array_free(&result->nodes);
    array_free(&result->comments);
    array_free(&result->errors);
    array_free(&result->top);
    array_free(&result->discarded);
}

bool clj_range_contains(CljRange r, int line, int col) {
    if (line < r.line || line > r.end_line) return false;
    if (line == r.line && col < r.col) return false;
    if (line == r.end_line && col >= r.end_col) return false;
    return true;
}

bool clj_range_touches(CljRange r, int line, int col) {
    return clj_range_contains(r, line, col) || (line == r.end_line && col == r.end_col);
}

const CljNode *clj_at(const CljReadResult *r, int index) {
    static const CljNode empty = {.kind = CLJ_NODE_ERROR, .parent = -1};
    if (index < 0 || (size_t)index >= r->nodes.len) return &empty;
    return &r->nodes.items[(size_t)index];
}

static CljNodeView result_view(const void *ctx, int index) {
    const CljNode *node = clj_at(ctx, index);
    CljNodeView view = {node->kind, str_view(&node->text), str_view(&node->ns), str_view(&node->name),
                        node->auto_resolve, node->kids.items, node->kids.len};
    return view;
}

CljNodeIndices clj_read_effective_kids(const CljReadResult *r, int node) {
    return clj_effective_kids(r, result_view, node);
}

bool clj_is_symbol(const CljNode *n, const char *name) {
    return n->kind == CLJ_NODE_SYMBOL && sv_eq_cstr(str_view(&n->name), name) &&
           (n->ns.len == 0 || sv_eq_cstr(str_view(&n->ns), "clojure.core"));
}
