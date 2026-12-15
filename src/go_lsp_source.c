// Go language server source coordinates and import names.

#include "go_lsp_source.h"

#include <ctype.h>
#include <stdlib.h>

#include "base/mem.h"
#include "base/sort.h"
#include "go_lsp_vocab.h"
#include "go_scan.h"

static void join(const StrView *lines, size_t count, Str *out, GoLspSourceLine *offsets) {
    str_clear(out);
    for (size_t i = 0; i < count; ++i) {
        if (i) str_push(out, '\n');
        if (offsets) offsets[i] = (GoLspSourceLine){out->len, lines[i].len};
        str_append(out, lines[i]);
    }
}

void go_lsp_join_lines(const StrView *lines, size_t count, Str *out) {
    join(lines, count, out, NULL);
}

void go_lsp_source_init(GoLspSource *source, const StrView *lines, size_t count) {
    *source = (GoLspSource){0};
    source->count = count ? count : 1;
    source->lines = xcalloc(source->count, sizeof(*source->lines));
    join(lines, count, &source->text, source->lines);
    go_parse_file(str_view(&source->text), (GoParseOptions){true, true, GO_PARSE_DEFAULT_MAX_NEST}, &source->parse);
}

void go_lsp_source_free(GoLspSource *source) {
    go_parse_result_free(&source->parse);
    str_free(&source->text);
    free(source->lines);
    source->lines = NULL;
    source->count = 0;
}

StrView go_lsp_source_line(const GoLspSource *source, size_t line) {
    if (line >= source->count) return (StrView){0};
    GoLspSourceLine span = source->lines[line];
    return sv_sub(str_view(&source->text), span.offset, span.length);
}

GoAstPos go_lsp_source_pos(const GoLspSource *source, int line, int col) {
    if (!source->count) return 1;
    size_t index = line < 0 ? 0 : (size_t)line;
    if (index >= source->count) index = source->count - 1;
    GoLspSourceLine span = source->lines[index];
    size_t column = col < 0 ? 0 : (size_t)col;
    if (column > span.length) column = span.length;
    return (GoAstPos)(span.offset + column) + 1;
}

static size_t clamped_offset(GoAstPos pos, size_t size) {
    if (pos <= 1) return 0;
    size_t offset = (size_t)(pos - 1);
    return offset > size ? size : offset;
}

StrView go_lsp_source_slice(const GoLspSource *source, GoAstPos from, GoAstPos to) {
    StrView text = str_view(&source->text);
    size_t start = clamped_offset(from, text.len), end = clamped_offset(to, text.len);
    return end < start ? (StrView){0} : sv_sub(text, start, end - start);
}

int go_lsp_source_physical_line(const GoLspSource *source, GoAstPos pos) {
    return go_line_position(source->parse.lines.items, source->parse.lines.len, pos).line;
}

static int zero_based(int one_based) {
    return one_based > 0 ? one_based - 1 : 0;
}

GoLspSourceRange go_lsp_source_range(const GoLspSource *source, GoAstPos from, GoAstPos to) {
    if (to < from) to = from;
    const GoLineOffsets *lines = &source->parse.lines;
    GoSourcePosition a = go_line_position(lines->items, lines->len, from);
    GoSourcePosition b = go_line_position(lines->items, lines->len, to);
    return (GoLspSourceRange){zero_based(a.line), zero_based(a.column), zero_based(b.line), zero_based(b.column)};
}

GoLspSourceRange go_lsp_syntax_range(const GoLspSource *source, const GoParseError *error) {
    int line = error->line - 1, col = error->column - 1;
    size_t index = line < 0 ? 0 : (size_t)line;
    if (source->count && index >= source->count) index = source->count - 1;
    StrView text = go_lsp_source_line(source, index);
    size_t start = col < 0 ? 0 : (size_t)col;
    size_t end = start;
    while (end < text.len && (isalnum((unsigned char)text.ptr[end]) || text.ptr[end] == '_')) ++end;
    if (end == start && start < text.len) ++end;
    return (GoLspSourceRange){line, col, line, (int)end};
}

void go_lsp_refs_free(GoLspRefArray *refs) {
    array_free(refs);
}

void go_lsp_ref_push(GoLspRefArray *refs, GoLspRef ref) {
    array_push(refs, ref);
}

static int compare_ref_pos(const void *a, const void *b, void *ctx) {
    (void)ctx;
    GoAstPos left = ((const GoLspRef *)a)->pos;
    GoAstPos right = ((const GoLspRef *)b)->pos;
    return (left > right) - (left < right);
}

void go_lsp_refs_sort(GoLspRefArray *refs) {
    sort_stable(refs->items, refs->len, sizeof(*refs->items), compare_ref_pos, NULL);
}

const GoLspRef *go_lsp_ref_at(const GoLspRef *refs, size_t count, GoAstPos pos) {
    size_t lo = 0, hi = count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (refs[mid].pos <= pos) lo = mid + 1;
        else hi = mid;
    }
    if (!lo) return NULL;
    const GoLspRef *ref = &refs[lo - 1];
    return (int64_t)pos <= (int64_t)ref->pos + ref->len ? ref : NULL;
}

bool go_lsp_is_universe(StrView name) {
    static const char *const names[] = {
        "any", "append", "bool", "byte", "cap", "clear", "close", "comparable", "complex", "complex128", "complex64",
        "copy", "delete", "error", "false", "float32", "float64", "imag", "int", "int16", "int32", "int64", "int8",
        "iota", "len", "make", "max", "min", "new", "nil", "panic", "print", "println", "real", "recover", "rune",
        "string", "true", "uint", "uint16", "uint32", "uint64", "uint8", "uintptr",
    };
    size_t lo = 0, hi = sizeof(names) / sizeof(names[0]);
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int order = sv_cmp(name, sv_from_cstr(names[mid]));
        if (!order) return true;
        if (order < 0) hi = mid;
        else lo = mid + 1;
    }
    return false;
}

StrView go_lsp_std_package_name(StrView path) {
    const GoVocabEntry *entry = go_vocab_find(path, SV_LIT(""));
    if (!entry) return (StrView){0};
    StrView signature = sv_from_cstr(entry->signature);
    return sv_starts_with(signature, SV_LIT("package ")) ? sv_tail(signature, 8) : (StrView){0};
}

static bool major_version(StrView component) {
    if (component.len < 2 || component.ptr[0] != 'v') return false;
    for (size_t i = 1; i < component.len; ++i) {
        if (!isdigit((unsigned char)component.ptr[i])) return false;
    }
    return true;
}

static size_t component_start(StrView path) {
    size_t start = path.len;
    while (start && path.ptr[start - 1] != '/') --start;
    return start;
}

void go_lsp_guess_import_name(StrView path, bool *certain, Str *out) {
    StrView known = go_lsp_std_package_name(path);
    *certain = known.len != 0;
    if (*certain) {
        str_set(out, known);
        return;
    }

    size_t start = component_start(path);
    StrView last = sv_tail(path, start);
    if (start && major_version(last)) {
        StrView parent = sv_sub(path, 0, start - 1);
        last = sv_tail(parent, component_start(parent));
    }
    size_t dot = sv_find(last, SV_LIT(".v"), 0);
    if (dot != SV_NPOS && major_version(sv_tail(last, dot + 1))) last.len = dot;
    if (sv_starts_with(last, SV_LIT("go-"))) last = sv_tail(last, 3);
    if (last.len > 3 && sv_ends_with(last, SV_LIT("-go"))) last.len -= 3;
    if (last.len > 3 && sv_ends_with(last, SV_LIT(".go"))) last.len -= 3;
    str_clear(out);
    for (size_t i = 0; i < last.len; ++i) {
        unsigned char ch = (unsigned char)last.ptr[i];
        if (isalnum(ch) || ch == '_') str_push(out, (char)ch);
    }
}

void go_lsp_imports_free(GoLspImports *imports) {
    for (size_t i = 0; i < imports->len; i++) {
        str_free(&imports->items[i].path);
        str_free(&imports->items[i].name);
    }
    array_free(imports);
}

GoLspImport *go_lsp_import_push(GoLspImports *imports, GoAstImportSpec *spec) {
    GoLspImport import = {.spec = spec, .sym = -1};
    if (!go_unquote(str_view(&spec->Path->Value.value_), &import.path)) {
        str_free(&import.path);
        return NULL;
    }
    if (spec->Name) {
        import.name = str_from(str_view(&spec->Name->Name.value_));
        import.certain = true;
    } else {
        go_lsp_guess_import_name(str_view(&import.path), &import.certain, &import.name);
    }
    array_push(imports, import);
    return &imports->items[imports->len - 1];
}

bool go_lsp_import_binds(const GoLspImport *import) {
    StrView name = str_view(&import->name);
    return name.len > 0 && !sv_eq_cstr(name, "_") && !sv_eq_cstr(name, ".") &&
           !sv_eq_cstr(str_view(&import->path), "C");
}

// The standard-library vocabulary describes linux/amd64 with cgo.
static bool host_tag(StrView tag) {
    return sv_eq_cstr(tag, "linux") || sv_eq_cstr(tag, "amd64") || sv_eq_cstr(tag, "unix") ||
           sv_eq_cstr(tag, "gc") || sv_eq_cstr(tag, "cgo") || sv_starts_with(tag, SV_LIT("go1."));
}

typedef struct BuildConstraint {
    StrView rest;
    bool valid;
} BuildConstraint;

static bool constraint_take(BuildConstraint *expr, StrView token) {
    while (expr->rest.len && (expr->rest.ptr[0] == ' ' || expr->rest.ptr[0] == '\t')) {
        expr->rest = sv_tail(expr->rest, 1);
    }
    if (!sv_starts_with(expr->rest, token)) return false;
    expr->rest = sv_tail(expr->rest, token.len);
    return true;
}

static bool constraint_or(BuildConstraint *expr);

static bool constraint_term(BuildConstraint *expr) {
    if (constraint_take(expr, SV_LIT("!"))) return !constraint_term(expr);
    if (constraint_take(expr, SV_LIT("("))) {
        bool value = constraint_or(expr);
        if (!constraint_take(expr, SV_LIT(")"))) expr->valid = false;
        return value;
    }
    size_t len = 0;
    while (len < expr->rest.len) {
        unsigned char ch = (unsigned char)expr->rest.ptr[len];
        if (!isalnum(ch) && ch != '_' && ch != '.') break;
        len++;
    }
    if (!len) {
        expr->valid = false;
        return true;
    }
    bool value = host_tag(sv_sub(expr->rest, 0, len));
    expr->rest = sv_tail(expr->rest, len);
    return value;
}

static bool constraint_and(BuildConstraint *expr) {
    bool value = constraint_term(expr);
    while (constraint_take(expr, SV_LIT("&&"))) {
        bool right = constraint_term(expr);
        value = value && right;
    }
    return value;
}

static bool constraint_or(BuildConstraint *expr) {
    bool value = constraint_and(expr);
    while (constraint_take(expr, SV_LIT("||"))) {
        bool right = constraint_and(expr);
        value = value || right;
    }
    return value;
}

static bool has_tag(StrView tag, const char *const *tags, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (sv_eq_cstr(tag, tags[i])) return true;
    }
    return false;
}

static bool filename_builds_on_host(StrView path) {
    static const char *const goos[] = {
        "aix", "android", "darwin", "dragonfly", "freebsd", "hurd", "illumos", "ios", "js", "linux",
        "nacl", "netbsd", "openbsd", "plan9", "solaris", "wasip1", "windows", "zos",
    };
    static const char *const goarch[] = {
        "386", "amd64", "arm", "arm64", "loong64", "mips", "mipsle", "mips64", "mips64le",
        "ppc64", "ppc64le", "riscv64", "s390x", "wasm", "sparc64",
    };
    size_t basename = path.len;
    while (basename && path.ptr[basename - 1] != '/' && path.ptr[basename - 1] != '\\') basename--;
    StrView stem = sv_tail(path, basename);
    if (stem.len <= 3 || !sv_ends_with(stem, SV_LIT(".go"))) return true;
    stem.len -= 3;
    if (sv_ends_with(stem, SV_LIT("_test"))) stem.len -= 5;

    size_t last_separator = sv_rfind_char(stem, '_');
    if (last_separator == SV_NPOS) return true;
    StrView last = sv_tail(stem, last_separator + 1);
    if (has_tag(last, goos, sizeof(goos) / sizeof(*goos))) return sv_eq_cstr(last, "linux");
    if (!has_tag(last, goarch, sizeof(goarch) / sizeof(*goarch))) return true;
    if (!sv_eq_cstr(last, "amd64")) return false;
    stem.len = last_separator;
    size_t previous_separator = sv_rfind_char(stem, '_');
    if (previous_separator == SV_NPOS) return true;
    StrView previous = sv_tail(stem, previous_separator + 1);
    return !has_tag(previous, goos, sizeof(goos) / sizeof(*goos)) || sv_eq_cstr(previous, "linux");
}

bool go_lsp_builds_on_host(const GoAstFile *file, StrView path) {
    if (!filename_builds_on_host(path)) return false;
    const GoAstList *groups = &file->Comments.list_;
    GoAstCommentGroup *const *group_items = groups->items;
    const StrView directive = SV_LIT("//go:build ");
    for (size_t i = 0; i < groups->len; i++) {
        const GoAstCommentGroup *group = group_items[i];
        if (file->Package != 0 && go_ast_node_start(group) > file->Package) break;
        const GoAstList *comments = &group->List.list_;
        GoAstComment *const *comment_items = comments->items;
        for (size_t j = 0; j < comments->len; j++) {
            const GoAstComment *comment = comment_items[j];
            StrView text = str_view(&comment->Text.value_);
            if (!sv_starts_with(text, directive)) continue;
            BuildConstraint expr = {.rest = sv_tail(text, directive.len), .valid = true};
            if (!constraint_or(&expr) && expr.valid) return false;
        }
    }
    return true;
}
