#include "go_pkg_doc.h"

#include <ctype.h>

#include "base/mem.h"
#include "go_pkg_resolve.h"

typedef struct PackageRef {
    const GoPkgIndex *index;
    StrView path;
} PackageRef;

typedef ARRAY(GoPkgIndex *) Packages;
typedef ARRAY(StrView) Views;

typedef struct MemberQuery {
    Packages packages;
    GoPkgIndex scope;
    StrView before;
} MemberQuery;

typedef struct NamedType {
    PackageRef package;
    Str name;
} NamedType;

typedef struct ResolvedMember {
    PackageRef owner;
    const GoPkgEntry *entry;
} ResolvedMember;

static StrView trim(StrView text) {
    while (text.len && isspace((unsigned char)text.ptr[0])) text = sv_tail(text, 1);
    while (text.len && isspace((unsigned char)text.ptr[text.len - 1])) text.len--;
    return text;
}

static bool ident_char(char ch) {
    return isalnum((unsigned char)ch) || ch == '_';
}

static bool ident(StrView text) {
    if (!text.len || isdigit((unsigned char)text.ptr[0])) return false;
    for (size_t i = 0; i < text.len; i++) if (!ident_char(text.ptr[i])) return false;
    return true;
}

static bool quote_char(char ch) {
    return ch == '"' || ch == '`' || ch == '\'';
}

static size_t match_open(StrView text, size_t close) {
    char tail = text.ptr[close], head = tail == ')' ? '(' : tail == ']' ? '[' : '{';
    int depth = 0;
    for (size_t i = close + 1; i-- > 0;) {
        char ch = text.ptr[i];
        if (quote_char(ch)) {
            size_t j = i;
            while (j-- > 0) {
                if (text.ptr[j] == ch && (ch == '`' || !j || text.ptr[j - 1] != '\\')) break;
            }
            if (j == SV_NPOS) return SV_NPOS;
            i = j;
        } else if (ch == tail) {
            depth++;
        } else if (ch == head && --depth == 0) {
            return i;
        }
    }
    return SV_NPOS;
}

static bool opens(char ch) {
    return ch == '(' || ch == '[' || ch == '{';
}

static bool closes(char ch) {
    return ch == ')' || ch == ']' || ch == '}';
}

static Views split_values(StrView text) {
    Views out = {0};
    int depth = 0;
    char quote = 0;
    size_t start = 0;
    for (size_t i = 0; i < text.len; i++) {
        char ch = text.ptr[i];
        if (quote) {
            if (ch == '\\' && quote != '`') i++;
            else if (ch == quote) quote = 0;
        } else if (quote_char(ch)) {
            quote = ch;
        } else if (opens(ch)) {
            depth++;
        } else if (closes(ch)) {
            depth--;
        } else if (ch == ',' && !depth) {
            array_push(&out, trim(sv_sub(text, start, i - start)));
            start = i + 1;
        }
    }
    array_push(&out, trim(sv_tail(text, start)));
    return out;
}

static const GoPkgIndex *cached_package(MemberQuery *query, StrView dir) {
    for (size_t i = 0; i < query->packages.len; i++) {
        const GoPkgIndex *index = query->packages.items[i];
        if (sv_eq(str_view(&index->dir), dir)) return index;
    }
    GoPkgIndex *index = xmalloc(sizeof(*index));
    go_pkg_index_directory(index, dir, false);
    array_push(&query->packages, index);
    return index;
}

static PackageRef resolve_package(MemberQuery *query, StrView path, StrView dir) {
    Str resolved = go_pkg_resolve_import(path, dir, NULL);
    PackageRef package = {resolved.len ? cached_package(query, str_view(&resolved)) : NULL, path};
    str_free(&resolved);
    return package;
}

static StrView import_alias(MemberQuery *query, const GoPkgImport *import, StrView dir, bool fallback_empty) {
    StrView alias = str_view(&import->name);
    if (alias.len) return alias;
    StrView path = str_view(&import->path);
    PackageRef package = resolve_package(query, path, dir);
    if (package.index) {
        StrView name = str_view(&package.index->name);
        if (name.len || !fallback_empty) return name;
    }
    return go_pkg_import_basename(path);
}

static void make_scope(MemberQuery *query, StrView dir, const GoLspDocSource *files, size_t count) {
    GoPkgIndex here;
    if (count) go_pkg_index_sources(&here, files, count, true);
    else go_pkg_index_directory(&here, dir, true);
    query->scope.ok = true;
    query->scope.dir = str_from(dir);
    for (size_t i = 0; i < here.imports.len; i++) {
        const GoPkgImport *item = &here.imports.items[i];
        GoPkgImport import = {str_from(import_alias(query, item, dir, true)), str_from(str_view(&item->path))};
        array_push(&query->scope.imports, import);
    }
    go_pkg_index_free(&here);
}

static PackageRef imported_package(MemberQuery *query, const GoPkgIndex *scope, StrView name, bool named_aliases) {
    StrView dir = str_view(&scope->dir);
    for (size_t i = 0; i < scope->imports.len; i++) {
        const GoPkgImport *item = &scope->imports.items[i];
        StrView alias = named_aliases ? str_view(&item->name) : import_alias(query, item, dir, false);
        if (!sv_eq(alias, name)) continue;
        PackageRef package = resolve_package(query, str_view(&item->path), dir);
        if (package.index && package.index->ok) return package;
    }
    return (PackageRef){0};
}

static bool named_ok(const NamedType *type) {
    return type->package.index && type->package.index->ok && type->name.len;
}

static NamedType resolve_type(MemberQuery *query, StrView expr, PackageRef from) {
    expr = trim(expr);
    while (expr.len && (expr.ptr[0] == '*' || expr.ptr[0] == '&')) expr = trim(sv_tail(expr, 1));
    size_t bracket = sv_find_char(expr, '[', 0);
    if (bracket != SV_NPOS && bracket > 0) expr.len = bracket;
    size_t dot = sv_find_char(expr, '.', 0);
    if (dot == SV_NPOS) {
        return ident(expr) ? (NamedType){from, str_from(expr)} : (NamedType){0};
    }
    StrView base = sv_sub(expr, 0, dot), name = sv_tail(expr, dot + 1);
    if (!ident(base) || !ident(name)) return (NamedType){0};
    PackageRef package = imported_package(query, from.index, base, from.index == &query->scope);
    return (NamedType){package, str_from(name)};
}

static StrView first_result(StrView sig, StrView name) {
    size_t at = SV_NPOS;
    for (size_t i = sv_find(sig, name, 0); i != SV_NPOS; i = sv_find(sig, name, i + 1)) {
        size_t after = i + name.len;
        if ((!i || !ident_char(sig.ptr[i - 1])) && after < sig.len && (sig.ptr[after] == '(' || sig.ptr[after] == '[')) {
            at = after;
            break;
        }
    }
    if (at == SV_NPOS) return (StrView){0};
    if (sig.ptr[at] == '[') {
        int depth = 0;
        for (; at < sig.len; at++) {
            if (sig.ptr[at] == '[') depth++;
            else if (sig.ptr[at] == ']' && --depth == 0) { at++; break; }
        }
    }
    if (at >= sig.len || sig.ptr[at] != '(') return (StrView){0};
    int depth = 0;
    size_t end = at;
    for (; end < sig.len; end++) {
        if (sig.ptr[end] == '(') depth++;
        else if (sig.ptr[end] == ')' && --depth == 0) break;
    }
    if (end >= sig.len) return (StrView){0};
    StrView results = trim(sv_tail(sig, end + 1));
    size_t brace = sv_find_char(results, '{', 0);
    if (brace != SV_NPOS) results = trim(sv_sub(results, 0, brace));
    if (!results.len || results.ptr[0] != '(') return results;
    if (results.ptr[results.len - 1] != ')' || match_open(results, results.len - 1) != 0) return (StrView){0};
    Views parts = split_values(sv_sub(results, 1, results.len - 2));
    StrView value = parts.items[0];
    size_t space = 0;
    while (space < value.len && !isspace((unsigned char)value.ptr[space])) space++;
    StrView second = trim(sv_tail(value, space));
    if (second.len) {
        size_t offset = 0;
        while (offset < second.len && !isspace((unsigned char)second.ptr[offset])) offset++;
        if (offset == second.len) value = second;
    }
    array_free(&parts);
    return value;
}

static StrView uncomment(StrView line) {
    return sv_sub(line, 0, sv_find(line, SV_LIT("//"), 0));
}

static ResolvedMember find_member(MemberQuery *query, const NamedType *type, StrView member, int depth) {
    if (!named_ok(type) || depth > 8) return (ResolvedMember){0};
    const GoPkgEntries *entries = &type->package.index->entries;
    StrView name = str_view(&type->name);
    for (size_t i = 0; i < entries->len; i++) {
        const GoPkgEntry *entry = &entries->items[i];
        StrView kind = str_view(&entry->kind), key = str_view(&entry->name);
        if (!(sv_eq_cstr(kind, "method") || sv_eq_cstr(kind, "field")) ||
            key.len <= name.len || key.ptr[name.len] != '.' || !sv_starts_with(key, name) ||
            !sv_eq(sv_tail(key, name.len + 1), member)) continue;
        return (ResolvedMember){type->package, entry};
    }
    for (size_t i = 0; i < entries->len; i++) {
        const GoPkgEntry *entry = &entries->items[i];
        if (!sv_eq_cstr(str_view(&entry->kind), "type") || !sv_eq(str_view(&entry->name), name)) continue;
        StrView signature = str_view(&entry->signature);
        size_t open = sv_find(signature, SV_LIT("struct {"), 0);
        if (open == SV_NPOS) continue;
        StrView body = sv_tail(signature, open + 8), line;
        while (sv_split_next(&body, '\n', &line)) {
            StrView field = trim(uncomment(line));
            if (field.len && field.ptr[0] == '*') field = trim(sv_tail(field, 1));
            size_t dot = sv_find_char(field, '.', 0);
            if (!ident(dot == SV_NPOS ? field : sv_tail(field, dot + 1)) ||
                (dot != SV_NPOS && !ident(sv_sub(field, 0, dot)))) continue;
            NamedType embedded = resolve_type(query, field, type->package);
            ResolvedMember hit = find_member(query, &embedded, member, depth + 1);
            str_free(&embedded.name);
            if (hit.entry) return hit;
        }
    }
    return (ResolvedMember){0};
}

static NamedType type_of_expr(MemberQuery *query, StrView expr, int depth);

static bool word_at(StrView line, size_t at, size_t length) {
    return (!at || !ident_char(line.ptr[at - 1])) && length <= line.len - at &&
           (at + length == line.len || !ident_char(line.ptr[at + length]));
}

static int balance(StrView text) {
    int count = 0;
    char quote = 0;
    for (size_t i = 0; i < text.len; i++) {
        char ch = text.ptr[i];
        if (quote) {
            if (ch == '\\' && quote != '`') i++;
            else if (ch == quote) quote = 0;
        } else if (quote_char(ch)) {
            quote = ch;
        } else if (opens(ch)) {
            count++;
        } else if (closes(ch)) {
            count--;
        }
    }
    return count;
}

static NamedType assignment_type(MemberQuery *query, StrView rhs, const Views *lines, size_t line,
                                 size_t names, int depth) {
    Str joined = str_from(trim(rhs));
    for (size_t i = line + 1; i < lines->len && i - line <= 40; i++) {
        if (balance(str_view(&joined)) <= 0) break;
        str_push(&joined, ' ');
        str_append(&joined, trim(uncomment(lines->items[i])));
    }
    rhs = str_view(&joined);
    NamedType type = {0};
    if (!sv_starts_with(rhs, SV_LIT("range "))) {
        if (names > 1) {
            Views values = split_values(rhs);
            if (values.len == names) rhs = values.items[0];
            array_free(&values);
        }
        if (sv_ends_with(rhs, SV_LIT("{")) && sv_find_char(rhs, '(', 0) == SV_NPOS) rhs.len--;
        rhs = sv_sub(rhs, 0, sv_find_char(rhs, ';', 0));
        type = type_of_expr(query, rhs, depth + 1);
    }
    str_free(&joined);
    return type;
}

static NamedType type_of_var(MemberQuery *query, StrView name, int depth) {
    Views lines = {0};
    StrView text = query->before, line;
    while (sv_split_next(&text, '\n', &line)) array_push(&lines, line);
    PackageRef local = {&query->scope, {0}};
    NamedType result = {0};
    for (size_t i = lines.len; i-- > 0;) {
        line = uncomment(lines.items[i]);
        StrView t = trim(line);
        if (sv_starts_with(t, SV_LIT("var "))) {
            StrView rest = trim(sv_tail(t, 4));
            if (sv_starts_with(rest, name) && word_at(rest, 0, name.len)) {
                StrView after = trim(sv_tail(rest, name.len));
                size_t eq = sv_find_char(after, '=', 0);
                StrView type = trim(sv_sub(after, 0, eq));
                if (type.len) {
                    result = resolve_type(query, type, local);
                    if (named_ok(&result)) break;
                    str_free(&result.name);
                    result = (NamedType){0};
                }
                if (eq != SV_NPOS) {
                    result = type_of_expr(query, sv_tail(after, eq + 1), depth + 1);
                    break;
                }
            }
        }

        bool matched = false;
        for (size_t op = 0; op < 2; op++) {
            StrView token = op ? SV_LIT("=") : SV_LIT(":=");
            size_t at = sv_find(t, token, 0);
            if (at == SV_NPOS) continue;
            if (op && ((at && sv_find_char(SV_LIT("!<>=:+-*/%&|^"), t.ptr[at - 1], 0) != SV_NPOS) ||
                       (at + 1 < t.len && t.ptr[at + 1] == '='))) continue;
            StrView lhs = trim(sv_sub(t, 0, at));
            if (sv_starts_with(lhs, SV_LIT("for ")) || sv_starts_with(lhs, SV_LIT("if "))) {
                lhs = trim(sv_tail(lhs, sv_find_char(lhs, ' ', 0)));
            }
            Views names = split_values(lhs);
            size_t count = names.len;
            matched = count && sv_eq(names.items[0], name);
            array_free(&names);
            if (matched) result = assignment_type(query, sv_tail(t, at + token.len), &lines, i, count, depth);
            break;
        }
        if (matched) break;

        if (sv_find(line, SV_LIT("func"), 0) == SV_NPOS) continue;
        for (size_t at = sv_find(line, name, 0); at != SV_NPOS; at = sv_find(line, name, at + 1)) {
            size_t next = at + name.len;
            if (!word_at(line, at, name.len) || next >= line.len || line.ptr[next] != ' ' || !at) continue;
            char previous = line.ptr[at - 1];
            if (previous != '(' && previous != ' ' && previous != '\t') continue;
            size_t end = next + 1;
            while (end < line.len && (ident_char(line.ptr[end]) || line.ptr[end] == '.' || line.ptr[end] == '*')) end++;
            result = resolve_type(query, sv_sub(line, next + 1, end - next - 1), local);
            if (named_ok(&result)) break;
            str_free(&result.name);
            result = (NamedType){0};
        }
        if (named_ok(&result)) break;
    }
    array_free(&lines);
    return result;
}

static NamedType type_of_expr(MemberQuery *query, StrView expr, int depth) {
    expr = trim(expr);
    if (!expr.len || depth > 12) return (NamedType){0};
    if (ident(expr)) return type_of_var(query, expr, depth);
    if (expr.ptr[0] == '&') {
        size_t brace = sv_find_char(expr, '{', 0);
        return resolve_type(query, sv_sub(expr, 1, brace == SV_NPOS ? SV_NPOS : brace - 1),
                             (PackageRef){&query->scope, {0}});
    }
    if (!sv_ends_with(expr, SV_LIT(")"))) return (NamedType){0};
    size_t open = match_open(expr, expr.len - 1);
    if (open == SV_NPOS || !open) return (NamedType){0};
    StrView callee = trim(sv_sub(expr, 0, open));
    size_t dot = sv_rfind_char(callee, '.');
    StrView name = dot == SV_NPOS ? callee : sv_tail(callee, dot + 1);
    if (!ident(name)) return (NamedType){0};
    if (sv_eq_cstr(name, "Must")) {
        Views args = split_values(sv_sub(expr, open + 1, expr.len - open - 2));
        NamedType type = type_of_expr(query, args.items[0], depth + 1);
        array_free(&args);
        return type;
    }
    if (dot == SV_NPOS) return (NamedType){0};
    StrView prefix = trim(sv_sub(callee, 0, dot));
    if (ident(prefix)) {
        PackageRef package = imported_package(query, &query->scope, prefix, true);
        if (package.index) {
            const GoPkgEntries *entries = &package.index->entries;
            for (size_t i = 0; i < entries->len; i++) {
                const GoPkgEntry *entry = &entries->items[i];
                if (sv_eq_cstr(str_view(&entry->kind), "func") && sv_eq(str_view(&entry->name), name)) {
                    return resolve_type(query, first_result(str_view(&entry->signature), name), package);
                }
            }
            return (NamedType){0};
        }
    }
    NamedType receiver = type_of_expr(query, prefix, depth + 1);
    ResolvedMember method = find_member(query, &receiver, name, 0);
    str_free(&receiver.name);
    if (!method.entry || !sv_eq_cstr(str_view(&method.entry->kind), "method")) return (NamedType){0};
    return resolve_type(query, first_result(str_view(&method.entry->signature), name), method.owner);
}

Str go_pkg_member_doc(StrView receiver, StrView member, StrView dir, const GoLspDocSource *files, size_t count, StrView before) {
    if (!ident(member)) return (Str){0};
    MemberQuery query = {.before = before};
    make_scope(&query, dir, files, count);
    NamedType type = type_of_expr(&query, receiver, 0);
    ResolvedMember found = find_member(&query, &type, member, 0);
    Str result = STR_INIT;
    if (found.entry) {
        const GoPkgEntry *entry = found.entry;
        GoPkgEntryView view = {str_view(&entry->kind), str_view(&entry->signature), str_view(&entry->doc),
                               str_view(&entry->file), entry->line};
        result = go_pkg_entry_markdown(view, found.owner.path.len ? found.owner.path : str_view(&found.owner.index->name));
    }
    str_free(&type.name);
    go_pkg_index_free(&query.scope);
    for (size_t i = 0; i < query.packages.len; i++) {
        go_pkg_index_free(query.packages.items[i]);
        free(query.packages.items[i]);
    }
    array_free(&query.packages);
    return result;
}

void go_lsp_package_member_doc(Str *out, StrView receiver, StrView member, StrView dir, GoLspDocSource file, StrView before) {
    Str result = go_pkg_member_doc(receiver, member, dir, &file, 1, before);
    str_free(out);
    *out = result;
}
