#include "gap_lsp_diagnostics.h"

#include "gap_lsp_names.h"
#include "gap_lsp_source.h"

#include <ctype.h>
#include <stdlib.h>

enum { ERROR = 1, WARNING = 2, INFORMATION = 3, HINT = 4 };

typedef struct Diagnostic {
    GapNativeDiagnostic view;
    Str message;
    size_t ordinal;
} Diagnostic;

typedef ARRAY(Diagnostic) Diagnostics;

static bool hpc_name(StrView name) {
    static const char *const names[] = {
        "AdoptObj", "AdoptSingleObj", "AtThreadExit", "CreateBarrier", "CreateChannel", "CreateSemaphore",
        "CreateSyncVar", "CreateThread", "CurrentThread", "DeserializeNativeString", "DestroyChannel",
        "HaveReadAccess", "HaveWriteAccess", "InspectChannel", "IsPublic", "IsShared", "IsThreadLocal",
        "KillThread", "LOCK", "MakeReadOnlyObj", "MakeReadOnlySingleObj", "MakeThreadLocal", "MigrateObj",
        "MigrateSingleObj", "MultiReceiveChannel", "MultiSendChannel", "NewRegion", "PauseThread", "READ_LOCK",
        "ReceiveAnyChannel", "ReceiveChannel", "RegionOf", "ResumeThread", "SendChannel",
        "SerializeToNativeString", "ShareObj", "ShareSingleObj", "SignalSemaphore", "StartBarrier", "SyncRead",
        "SyncWrite", "ThreadID", "TryReceiveChannel", "TrySendChannel", "TryWaitSemaphore", "UNLOCK",
        "WRITE_LOCK", "WaitBarrier", "WaitSemaphore", "WaitThread"};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        if (sv_eq_cstr(name, names[i])) return true;
    }
    return false;
}

static bool bound_plain(StrView name, GapContextContains contains, const void *context) {
    return gap_lsp_known_global(name) || hpc_name(name) || gap_lsp_documented(name) || (contains && contains(context, name));
}

static bool bound_name(StrView name, GapContextContains contains, const void *context) {
    for (size_t i = 0; i < name.len; i++) {
        unsigned char c = (unsigned char)name.ptr[i];
        if (!gap_lsp_ident_char(c) || c == '@') return true;
    }
    if (gap_scan_keyword(name) != GAP_TOKEN_Ident || bound_plain(name, contains, context)) return true;
    return name.len > 3 && (sv_starts_with(name, SV_LIT("Has")) || sv_starts_with(name, SV_LIT("Set"))) &&
           isupper((unsigned char)name.ptr[3]) && bound_plain(sv_sub(name, 3, name.len - 3), contains, context);
}

static void append(Diagnostics *out, GapNativeRange range, int severity, StrView code, Str message, bool unnecessary) {
    Diagnostic diagnostic = {{range, severity, code, str_view(&message), unnecessary}, message, out->len};
    array_push(out, diagnostic);
}

static GapNativeRange token_range(const GapCursor *cursor, int token) {
    const GapScanToken *item = &cursor->tokens.items[token];
    return gap_lsp_range(cursor, item->begin, item->end);
}

static void syntax_errors(const GapCursor *cursor, Diagnostics *out) {
    StrView text = cursor->scanner.text;
    for (size_t i = 0; i < cursor->errors.len; i++) {
        const GapParseError *error = &cursor->errors.items[i];
        uint32_t offset = error->offset < text.len ? error->offset : (uint32_t)text.len;
        uint32_t end = offset;
        int token = gap_lsp_token_at(cursor, offset);
        if (token >= 0 && cursor->tokens.items[token].begin == offset) end = cursor->tokens.items[token].end;
        if (end == offset && end < text.len && text.ptr[end] != '\n') end++;
        append(out, gap_lsp_range(cursor, offset, end), ERROR, SV_LIT("syntax-error"),
               str_from(str_view(&error->message)), false);
    }
}

static void locals(const GapCursor *cursor, const GapBindings *bindings, Diagnostics *out) {
    for (size_t i = 0; i < bindings->records.len; i++) {
        const GapBinding *binding = &bindings->records.items[i];
        if (binding->kind != 'l' || binding->decl_tok < 0) continue;
        const char *name = str_cstr(&binding->name);
        GapNativeRange range = token_range(cursor, binding->decl_tok);
        if (!binding->reads && !binding->writes && !binding->isbound && !binding->unbinds) {
            append(out, range, HINT, SV_LIT("unused-local"), str_printf("local '%s' is never used", name), true);
        } else if (!binding->reads && !binding->isbound && binding->writes > binding->loop_writes) {
            append(out, range, HINT, SV_LIT("unused-local"), str_printf("local '%s' is assigned but never read", name), true);
        } else if (!binding->writes && binding->reads > 0) {
            append(out, range, WARNING, SV_LIT("unassigned-local"),
                   str_printf("local '%s' is read but never assigned (\"Variable: '%s' must have an assigned value\")", name, name),
                   false);
        }
    }
}

static void unbound_globals(const GapCursor *cursor, const GapBindings *bindings, GapContextContains contains,
                            const void *context, Diagnostics *out) {
    size_t reported = 0;
    for (size_t i = 0; i < bindings->occurrences.len && reported < 500; i++) {
        const GapOccurrence *occurrence = &bindings->occurrences.items[i];
        if (occurrence->func < 0 || occurrence->binding < 0) continue;
        char how = occurrence->how;
        if (how != 'r' && how != 'w' && how != 'u') continue;
        const GapBinding *binding = &bindings->records.items[occurrence->binding];
        if (binding->kind != 'g') continue;
        StrView name = str_view(&binding->name);
        int from = gap_binding_bound_from(bindings, name);
        if ((from >= 0 && from <= occurrence->tok) || bound_name(name, contains, context)) continue;
        GapNativeRange range = token_range(cursor, occurrence->tok);
        Str message;
        int severity;
        if (from >= 0) {
            int token = (size_t)from < cursor->tokens.len ? from : occurrence->tok;
            int line, col;
            gap_lsp_position(&cursor->scanner, cursor->tokens.items[token].begin, &line, &col);
            message = str_printf("unbound global variable '%s' when this function is read: it is bound later, at line %d"
                                 " (GAP warns; declare it first with DeclareGlobalFunction or move the definition up)",
                                 str_cstr(&binding->name), line + 1);
            severity = INFORMATION;
        } else {
            message = str_printf("unbound global variable '%s'", str_cstr(&binding->name));
            if (how == 'w') str_append(&message, SV_LIT(" (assigned in a function but not declared local)"));
            severity = WARNING;
        }
        append(out, range, severity, SV_LIT("unbound-global"), message, false);
        reported++;
    }
}

static int compare(const void *left, const void *right) {
    const Diagnostic *a = left, *b = right;
    if (a->view.range.line != b->view.range.line) return a->view.range.line < b->view.range.line ? -1 : 1;
    if (a->view.range.col != b->view.range.col) return a->view.range.col < b->view.range.col ? -1 : 1;
    return (a->ordinal > b->ordinal) - (a->ordinal < b->ordinal);
}

void gap_lsp_diagnostics(const GapNativeParse *parse, const GapBindings *bindings, bool opaque,
                         GapContextContains contains, const void *context, GapDiagnosticEmit emit, void *out) {
    Diagnostics diagnostics = ARRAY_INIT;
    syntax_errors(&parse->cursor, &diagnostics);
    locals(&parse->cursor, bindings, &diagnostics);
    if (!opaque) unbound_globals(&parse->cursor, bindings, contains, context, &diagnostics);
    if (diagnostics.len > 1) qsort(diagnostics.items, diagnostics.len, sizeof(*diagnostics.items), compare);
    for (size_t i = 0; i < diagnostics.len; i++) {
        emit(out, diagnostics.items[i].view);
        str_free(&diagnostics.items[i].message);
    }
    array_free(&diagnostics);
}

Str gap_lsp_format_diagnostic(StrView path, GapNativeDiagnostic diagnostic) {
    const char *severity = diagnostic.severity == ERROR ? "error" : diagnostic.severity == WARNING ? "warning" :
                           diagnostic.severity == INFORMATION ? "info" : "hint";
    Str text = str_from(path);
    str_appendf(&text, ":%d:%d: %s: ", diagnostic.range.line + 1, diagnostic.range.col + 1, severity);
    str_append(&text, diagnostic.message);
    str_append(&text, SV_LIT(" ["));
    str_append(&text, diagnostic.code);
    str_push(&text, ']');
    return text;
}

bool gap_lsp_diagnostic_fails(int severity) { return severity == ERROR || severity == WARNING; }
