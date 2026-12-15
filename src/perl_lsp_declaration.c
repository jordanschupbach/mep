#include "perl_lsp_declaration.h"

#include <ctype.h>
#include <string.h>

#include "perl_lsp_pod.h"
#include "tree_sitter/api.h"

static bool ident_char(unsigned char c) { return isalnum(c) || c == '_' || c >= 0x80; }

static bool ident_start(unsigned char c) { return isalpha(c) || c == '_' || c >= 0x80; }

bool perl_lsp_package_name(StrView name) {
    if (!name.len || !ident_start((unsigned char)name.ptr[0])) return false;
    for (size_t i = 0; i < name.len; ++i) {
        if (name.ptr[i] == ':') {
            if (i + 2 >= name.len || name.ptr[i + 1] != ':') return false;
            ++i;
        } else if (!ident_char((unsigned char)name.ptr[i])) {
            return false;
        }
    }
    return true;
}

static void add_package(StrList *words, StrView word) {
    if (!perl_lsp_package_name(word)) return;
    for (size_t i = 0; i < words->len; ++i) {
        if (sv_eq(str_view(&words->items[i]), word)) return;
    }
    strlist_push(words, word);
}

static StrList package_words(StrView text) {
    StrList words = {0};
    for (size_t i = 0; i < text.len; ++i) {
        const char c = text.ptr[i];
        if (c == '\'' || c == '"') {
            const size_t end = sv_find_char(text, c, i + 1);
            if (end == SV_NPOS) break;
            add_package(&words, sv_trim(sv_sub(text, i + 1, end - i - 1)));
            i = end;
        } else if (sv_starts_with(sv_tail(text, i), SV_LIT("qw")) &&
                   (!i || !ident_char((unsigned char)text.ptr[i - 1]))) {
            const StrView rest = sv_trim_left(sv_tail(text, i + 2));
            if (!rest.len || ident_char((unsigned char)rest.ptr[0])) continue;
            char close = rest.ptr[0];
            switch (close) {
                case '(': close = ')'; break;
                case '[': close = ']'; break;
                case '{': close = '}'; break;
                case '<': close = '>'; break;
                default: break;
            }
            const size_t end = sv_find_char(rest, close, 1);
            if (end == SV_NPOS) break;
            const StrView list = sv_sub(rest, 1, end - 1);
            size_t start = 0;
            while (start < list.len) {
                size_t stop = start;
                while (stop < list.len && !isspace((unsigned char)list.ptr[stop])) ++stop;
                add_package(&words, sv_sub(list, start, stop - start));
                start = stop + 1;
            }
            i = (size_t)(rest.ptr - text.ptr) + end;
        }
    }
    return words;
}

static bool node_is(TSNode node, const char *type) {
    return !ts_node_is_null(node) && strcmp(ts_node_type(node), type) == 0;
}

static StrView node_text(TSNode node, StrView source) {
    const uint32_t start = ts_node_start_byte(node);
    const uint32_t end = ts_node_end_byte(node);
    if (end <= start || end > source.len) return SV_LIT("");
    return sv_sub(source, start, end - start);
}

static Str collapse(StrView text) {
    Str out = STR_INIT;
    bool space = false;
    for (size_t i = 0; i < text.len; ++i) {
        const char c = text.ptr[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            space = out.len != 0;
        } else {
            if (space) str_push(&out, ' ');
            str_push(&out, c);
            space = false;
        }
    }
    return out;
}

static bool body_param(StrList *params, StrView text) {
    if (sv_starts_with(text, SV_LIT("my (")) && sv_find(text, SV_LIT(") = @_"), 0) != SV_NPOS) {
        const size_t close = sv_find_char(text, ')', 0);
        StrView rest = sv_sub(text, 4, close - 4);
        StrView param;
        while (sv_split_next(&rest, ',', &param)) {
            param = sv_trim(param);
            if (param.len) strlist_push(params, param);
        }
    } else if (sv_starts_with(text, SV_LIT("my $")) && sv_find(text, SV_LIT("= shift"), 0) != SV_NPOS) {
        size_t end = 3;
        while (end < text.len && text.ptr[end] != ' ' && text.ptr[end] != '=') ++end;
        strlist_push(params, sv_sub(text, 3, end - 3));
        return true;
    }
    return false;
}

static StrList sub_params(TSNode sub, StrView source, StrView pod, StrView name, bool *is_method) {
    StrList params = {0};
    bool has_signature = false;
    const uint32_t count = ts_node_named_child_count(sub);
    for (uint32_t i = 0; i < count; ++i) {
        const TSNode child = ts_node_named_child(sub, i);
        if (!node_is(child, "signature")) continue;
        has_signature = true;
        const uint32_t param_count = ts_node_named_child_count(child);
        for (uint32_t j = 0; j < param_count; ++j) {
            Str param = collapse(node_text(ts_node_named_child(child, j), source));
            if (param.len) strlist_push(&params, str_view(&param));
            str_free(&param);
        }
    }
    if (!has_signature) {
        const TSNode body = ts_node_child_by_field_name(sub, "body", 4);
        const uint32_t statements = ts_node_is_null(body) ? 0 : ts_node_named_child_count(body);
        for (uint32_t i = 0; i < statements && i < 8; ++i) {
            const TSNode stmt = ts_node_named_child(body, i);
            if (node_is(stmt, "comment")) continue;
            if (!node_is(stmt, "expression_statement")) break;
            Str text = collapse(node_text(stmt, source));
            const bool more = body_param(&params, str_view(&text));
            str_free(&text);
            if (!more) break;
        }
    }
    if (params.len) {
        const StrView first = str_view(&params.items[0]);
        if (sv_eq_cstr(first, "$self") || sv_eq_cstr(first, "$class") || sv_eq_cstr(first, "$this") ||
            sv_eq_cstr(first, "$proto") || sv_eq_cstr(first, "$pkg")) {
            *is_method = true;
            str_free(&params.items[0]);
            --params.len;
            memmove(params.items, params.items + 1, params.len * sizeof(*params.items));
        }
    }
    if (!params.len && pod.len) {
        strlist_free(&params);
        bool found = false;
        return perl_pod_usage_params(pod, name, &found);
    }
    return params;
}

static Str sub_returns(TSNode sub, StrView source, StrView pod, StrView name, bool *returns_self) {
    Str package = perl_pod_returns_package(pod);
    const TSNode body = ts_node_child_by_field_name(sub, "body", 4);
    const StrView text = ts_node_is_null(body) ? SV_LIT("") : node_text(body, source);
    *returns_self = sv_eq_cstr(name, "new");
    if (text.len >= 20000) return package;
    *returns_self = *returns_self || sv_find(text, SV_LIT("bless"), 0) != SV_NPOS ||
                    sv_find(text, SV_LIT("return $self;"), 0) != SV_NPOS ||
                    sv_find(text, SV_LIT("return $self }"), 0) != SV_NPOS;
    if (package.len) return package;
    const StrView keyword = SV_LIT("return ");
    for (size_t pos = sv_find(text, keyword, 0); pos != SV_NPOS; pos = sv_find(text, keyword, pos + keyword.len)) {
        const size_t start = pos + keyword.len;
        size_t end = start;
        while (end < text.len && (ident_char((unsigned char)text.ptr[end]) || text.ptr[end] == ':')) ++end;
        const StrView word = sv_sub(text, start, end - start);
        if (word.len && isupper((unsigned char)word.ptr[0]) && sv_starts_with(sv_tail(text, end), SV_LIT("->new")) &&
            perl_lsp_package_name(word)) {
            str_free(&package);
            return str_from(word);
        }
    }
    return package;
}

typedef void (*ConstantVisitor)(void *context, StrView name, PerlLspRange selection);

typedef struct {
    ConstantVisitor visit;
    void *context;
    StrView text;
    size_t offset;
    int line;
    int column;
} ConstantScan;

static void emit_constant(ConstantScan *scan, StrView name) {
    if (!name.len) return;
    const size_t start = (size_t)(name.ptr - scan->text.ptr);
    while (scan->offset < start) {
        if (scan->text.ptr[scan->offset++] == '\n') {
            ++scan->line;
            scan->column = 0;
        } else {
            ++scan->column;
        }
    }
    const PerlLspRange selection = {scan->line, scan->column, scan->line, scan->column + (int)name.len};
    scan->visit(scan->context, name, selection);
}

static size_t identifier_end(StrView text, size_t start) {
    while (start < text.len && ident_char((unsigned char)text.ptr[start])) ++start;
    return start;
}

static void visit_constants(TSNode stmt, StrView source, ConstantVisitor visit, void *context) {
    const StrView text = node_text(stmt, source);
    const size_t constant = sv_find(text, SV_LIT("constant"), 0);
    if (constant == SV_NPOS) return;
    const StrView rest = sv_trim_left(sv_tail(text, constant + 8));
    if (!rest.len) return;
    const TSPoint point = ts_node_start_point(stmt);
    ConstantScan scan = {visit, context, text, 0, (int)point.row, (int)point.column};
    if (rest.ptr[0] == '{') {
        int depth = 1;
        for (size_t i = 1; i < rest.len; ++i) {
            const char c = rest.ptr[i];
            if (c == '{' || c == '[' || c == '(') {
                ++depth;
            } else if (c == '}' || c == ']' || c == ')') {
                --depth;
            } else if (depth == 1 && ident_start((unsigned char)c) && !ident_char((unsigned char)rest.ptr[i - 1])) {
                const size_t end = identifier_end(rest, i);
                if (sv_starts_with(sv_trim_left(sv_tail(rest, end)), SV_LIT("=>"))) {
                    emit_constant(&scan, sv_sub(rest, i, end - i));
                }
                i = end - 1;
            }
        }
    } else if (rest.ptr[0] == '\'' || rest.ptr[0] == '"') {
        const size_t end = sv_find_char(rest, rest.ptr[0], 1);
        if (end != SV_NPOS) emit_constant(&scan, sv_sub(rest, 1, end - 1));
    } else {
        emit_constant(&scan, sv_sub(rest, 0, identifier_end(rest, 0)));
    }
}

static PerlLspRange node_range(TSNode node) {
    const TSPoint start = ts_node_start_point(node);
    const TSPoint end = ts_node_end_point(node);
    return (PerlLspRange){(int)start.row, (int)start.column, (int)end.row, (int)end.column};
}

static bool has_word(const StrList *list, StrView word) {
    for (size_t i = 0; i < list->len; ++i) {
        if (sv_eq(str_view(&list->items[i]), word)) return true;
    }
    return false;
}

static void add_bases(PerlDecls *file, StrView package, StrView text) {
    for (size_t i = file->declarations.len; i-- > 0;) {
        PerlDecl *decl = &file->declarations.items[i];
        if (decl->kind != PERL_DECL_PACKAGE || !sv_eq(str_view(&decl->name), package)) continue;
        StrList words = package_words(text);
        for (size_t j = 0; j < words.len; ++j) {
            const StrView word = str_view(&words.items[j]);
            if (!sv_eq(word, package) && !has_word(&decl->bases, word)) strlist_push(&decl->bases, word);
        }
        strlist_free(&words);
        return;
    }
}

static StrView package_pod(StrView pod, StrView package) {
    Str heading = str_from_cstr("=head1 ");
    str_append(&heading, package);
    str_push(&heading, '\n');
    const size_t own = sv_find(pod, str_view(&heading), 0);
    str_free(&heading);
    if (own != SV_NPOS && (!own || pod.ptr[own - 1] == '\n')) pod = sv_tail(pod, own);
    const StrView marker = SV_LIT("=head1 ");
    bool first = true;
    for (size_t pos = sv_find(pod, marker, 0); pos != SV_NPOS; pos = sv_find(pod, marker, pos + marker.len)) {
        if (pos && pod.ptr[pos - 1] != '\n') continue;
        const size_t begin = pos + marker.len;
        const size_t end = sv_find_char(pod, '\n', begin);
        const StrView title = sv_trim(sv_sub(pod, begin, end == SV_NPOS ? SV_NPOS : end - begin));
        if (!first && sv_find(title, SV_LIT("::"), 0) != SV_NPOS && !sv_eq(title, package) &&
            perl_lsp_package_name(title)) {
            return sv_sub(pod, 0, pos);
        }
        first = false;
    }
    return pod;
}

static int package_parent(const PerlDecls *file, int index, StrView name) {
    return index >= 0 && sv_eq(str_view(&file->declarations.items[index].name), name) ? index : -1;
}

static size_t package_separator(StrView name) {
    size_t separator = SV_NPOS;
    for (size_t pos = sv_find(name, SV_LIT("::"), 0); pos != SV_NPOS;
         pos = sv_find(name, SV_LIT("::"), pos + 1)) {
        separator = pos;
    }
    return separator;
}

static Str qualified_name(StrView package, StrView name) {
    Str qualified = str_from(package);
    str_append_cstr(&qualified, "::");
    str_append(&qualified, name);
    return qualified;
}

typedef struct {
    PerlDecls *file;
    StrView package, pod, comment;
    PerlLspRange range;
    int depth, parent;
} DeclContext;

static void add_constant(void *context, StrView name, PerlLspRange selection) {
    const DeclContext *ctx = context;
    PerlDecl decl = {
        .kind = PERL_DECL_CONSTANT,
        .name = str_from(name),
        .container = str_from(ctx->package),
        .qualified = qualified_name(ctx->package, name),
        .pod = str_from(ctx->pod),
        .comment = str_from(ctx->comment),
        .range = ctx->range,
        .selection = selection,
        .depth = ctx->depth,
        .parent = package_parent(ctx->file, ctx->parent, ctx->package),
    };
    decl.signature = str_from_cstr("use constant ");
    str_append(&decl.signature, name);
    array_push(&ctx->file->declarations, decl);
}

static Str sub_signature(bool method, StrView name, const StrList *params) {
    Str signature = str_from_cstr(method ? "method " : "sub ");
    str_append(&signature, name);
    str_push(&signature, '(');
    for (size_t i = 0; i < params->len; ++i) {
        if (i) str_append_cstr(&signature, ", ");
        str_append(&signature, str_view(&params->items[i]));
    }
    str_push(&signature, ')');
    return signature;
}

static void add_sub(DeclContext *ctx, TSNode stmt, StrView source, bool method) {
    const TSNode node = ts_node_child_by_field_name(stmt, "name", 4);
    if (ts_node_is_null(node)) return;
    StrView name = node_text(node, source);
    StrView package = ctx->package;
    const size_t separator = package_separator(name);
    if (separator != SV_NPOS) {
        package = sv_sub(name, 0, separator);
        name = sv_tail(name, separator + 2);
    }
    PerlDecl decl = {
        .kind = PERL_DECL_SUB,
        .name = str_from(name),
        .container = str_from(package),
        .qualified = qualified_name(package, name),
        .pod = str_from(ctx->pod),
        .comment = str_from(ctx->comment),
        .range = ctx->range,
        .selection = node_range(node),
        .depth = ctx->depth,
        .parent = package_parent(ctx->file, ctx->parent, package),
        .is_method = method,
    };
    decl.params = sub_params(stmt, source, ctx->pod, name, &decl.is_method);
    decl.returns = sub_returns(stmt, source, ctx->pod, name, &decl.returns_self);
    decl.signature = sub_signature(method, name, &decl.params);
    array_push(&ctx->file->declarations, decl);
}

static int add_package_decl(DeclContext *ctx, TSNode stmt, TSNode node, StrView source, bool is_class) {
    const StrView name = node_text(node, source);
    PerlDecl decl = {
        .kind = PERL_DECL_PACKAGE,
        .name = str_from(name),
        .qualified = str_from(name),
        .pod = str_from(package_pod(ctx->pod, name)),
        .comment = str_from(ctx->pod.len ? SV_LIT("") : ctx->comment),
        .range = ctx->range,
        .selection = node_range(node),
        .depth = ctx->depth,
        .parent = -1,
        .is_class = is_class,
    };
    decl.signature = str_from_cstr(is_class ? "class " : "package ");
    str_append(&decl.signature, name);
    if (is_class) {
        const StrView text = sv_sub(node_text(stmt, source), 0, 400);
        const size_t isa = sv_find(text, SV_LIT(":isa("), 0);
        const size_t end = isa == SV_NPOS ? SV_NPOS : sv_find_char(text, ')', isa);
        if (end != SV_NPOS) {
            const StrView words = sv_trim_left(sv_sub(text, isa + 5, end - isa - 5));
            size_t stop = 0;
            while (stop < words.len && !isspace((unsigned char)words.ptr[stop])) ++stop;
            const StrView base = sv_sub(words, 0, stop);
            if (perl_lsp_package_name(base)) strlist_push(&decl.bases, base);
        }
    }
    const int index = (int)ctx->file->declarations.len;
    array_push(&ctx->file->declarations, decl);
    return index;
}

static void close_package(PerlDecls *file, int *index, int line, int column) {
    if (*index < 0) return;
    PerlLspRange *range = &file->declarations.items[*index].range;
    if (line > range->end_line || (line == range->end_line && column > range->end_col)) {
        range->end_line = line;
        range->end_col = column;
    }
    *index = -1;
}

static void append_comment(Str *comment, StrView text) {
    if (sv_starts_with(text, SV_LIT("#!"))) return;
    size_t start = 0;
    while (start < text.len && text.ptr[start] == '#') ++start;
    if (start < text.len && text.ptr[start] == ' ') ++start;
    if (comment->len) str_push(comment, '\n');
    str_append(comment, sv_trim(sv_tail(text, start)));
}

static void visit_use(DeclContext *ctx, TSNode stmt, StrView source) {
    const TSNode mod = ts_node_child_by_field_name(stmt, "module", 6);
    if (ts_node_is_null(mod)) return;
    const StrView name = node_text(mod, source);
    if (sv_eq_cstr(name, "parent") || sv_eq_cstr(name, "base")) {
        add_bases(ctx->file, ctx->package, sv_tail(node_text(stmt, source),
                  ts_node_end_byte(mod) - ts_node_start_byte(stmt)));
    } else if (sv_eq_cstr(name, "constant")) {
        visit_constants(stmt, source, add_constant, ctx);
    } else if (name.len && !sv_eq_cstr(name, "strict") && !sv_eq_cstr(name, "warnings") &&
               !sv_eq_cstr(name, "lib") && !sv_eq_cstr(name, "utf8") && !sv_eq_cstr(name, "feature") &&
               !sv_eq_cstr(name, "vars") && !has_word(&ctx->file->uses, name)) {
        strlist_push(&ctx->file->uses, name);
    }
}

static void visit_block(PerlDecls *file, StrList *pods, TSNode block, StrView source, StrView package, int parent, int depth) {
    int pending_pod = -1;
    int awaiting_doc = -1;
    int open_package = -1;
    int comment_end = -2;
    int member_depth = depth;
    int last_line = 0, last_column = 0;
    Str comment = STR_INIT;
    const uint32_t count = ts_node_named_child_count(block);
    for (uint32_t i = 0; i < count; ++i) {
        const TSNode stmt = ts_node_named_child(block, i);
        const char *type = ts_node_type(stmt);
        const int line = (int)ts_node_start_point(stmt).row;
        if (strcmp(type, "pod") == 0) {
            const StrView pod = node_text(stmt, source);
            pending_pod = (int)pods->len;
            strlist_push(pods, pod);
            if (awaiting_doc >= 0) {
                PerlDecl *decl = &file->declarations.items[awaiting_doc];
                if (!decl->pod.len && !sv_starts_with(pod, SV_LIT("=head2")) &&
                    !sv_starts_with(pod, SV_LIT("=head3")) && !sv_starts_with(pod, SV_LIT("=item"))) {
                    str_append(&decl->pod, package_pod(pod, str_view(&decl->name)));
                }
                awaiting_doc = -1;
            }
            str_clear(&comment);
            continue;
        }
        if (strcmp(type, "comment") == 0) {
            if (line != comment_end + 1) str_clear(&comment);
            append_comment(&comment, node_text(stmt, source));
            comment_end = line;
            continue;
        }
        const PerlLspRange range = node_range(stmt);
        last_line = range.end_line;
        last_column = range.end_col;
        DeclContext ctx = {
            .file = file,
            .package = package,
            .pod = pending_pod < 0 ? SV_LIT("") : str_view(&pods->items[pending_pod]),
            .comment = comment_end == line - 1 ? str_view(&comment) : SV_LIT(""),
            .range = range,
            .depth = parent >= 0 ? member_depth : depth,
            .parent = parent,
        };
        const bool is_class = strcmp(type, "class_statement") == 0;
        const bool is_method = strcmp(type, "method_declaration_statement") == 0;
        if (is_class || strcmp(type, "package_statement") == 0) {
            const TSNode name = ts_node_child_by_field_name(stmt, "name", 4);
            if (ts_node_is_null(name)) continue;
            const StrView declared_package = node_text(name, source);
            TSNode body = {0};
            const uint32_t children = ts_node_named_child_count(stmt);
            for (uint32_t j = 0; j < children; ++j) {
                const TSNode child = ts_node_named_child(stmt, j);
                if (node_is(child, "block")) body = child;
            }
            close_package(file, &open_package, line > 0 ? line - 1 : 0, 0);
            ctx.depth = depth;
            const int index = add_package_decl(&ctx, stmt, name, source, is_class);
            if (!ts_node_is_null(body)) {
                visit_block(file, pods, body, source, declared_package, index, depth + 1);
            } else {
                package = declared_package;
                parent = open_package = index;
                awaiting_doc = file->declarations.items[index].pod.len ? -1 : index;
                member_depth = depth + 1;
            }
            str_clear(&comment);
        } else if (is_method || strcmp(type, "subroutine_declaration_statement") == 0) {
            add_sub(&ctx, stmt, source, is_method);
            awaiting_doc = -1;
            str_clear(&comment);
        } else if (strcmp(type, "use_statement") == 0) {
            visit_use(&ctx, stmt, source);
        } else if (strcmp(type, "expression_statement") == 0) {
            const StrView text = node_text(stmt, source);
            if (text.len < 2000) {
                const size_t isa = sv_find(text, SV_LIT("@ISA"), 0);
                if (isa != SV_NPOS) add_bases(file, package, sv_tail(text, isa + 4));
            }
        } else if (strcmp(type, "block_statement") == 0) {
            visit_block(file, pods, stmt, source, package, parent, depth);
        }
        pending_pod = -1;
    }
    close_package(file, &open_package, last_line, last_column);
    str_free(&comment);
}

typedef struct {
    int level;
    StrView title, section;
} PodHeading;

typedef ARRAY(PodHeading) PodHeadings;

static int heading_level(StrView line) {
    if (sv_starts_with(line, SV_LIT("=head")) && line.len > 6 && isdigit((unsigned char)line.ptr[5])) {
        return line.ptr[5] - '0';
    }
    if (sv_starts_with(line, SV_LIT("=item"))) return 9;
    if (sv_starts_with(line, SV_LIT("=back")) || sv_starts_with(line, SV_LIT("=cut"))) return 10;
    return 0;
}

static void collect_headings(PodHeadings *headings, StrView pod) {
    const size_t start = headings->len;
    for (size_t pos = 0; pos < pod.len;) {
        const size_t nl = sv_find_char(pod, '\n', pos);
        const size_t end = nl == SV_NPOS ? pod.len : nl;
        const StrView line = sv_sub(pod, pos, end - pos);
        const int level = heading_level(line);
        if (level) {
            const StrView title = level <= 9 ? sv_trim(sv_tail(line, level == 9 ? 5 : 6)) : SV_LIT("");
            array_push(headings, ((PodHeading){level, title, sv_tail(pod, pos)}));
        }
        pos = end + 1;
    }
    size_t dest = start;
    for (size_t i = start; i < headings->len; ++i) {
        PodHeading heading = headings->items[i];
        if (heading.level > 9) continue;
        for (size_t j = i + 1; j < headings->len; ++j) {
            const PodHeading next = headings->items[j];
            const bool ends = heading.level == 9 ? next.level >= 9 || next.level <= 4 : next.level <= heading.level;
            if (ends) {
                heading.section.len = (size_t)(next.section.ptr - heading.section.ptr);
                break;
            }
        }
        headings->items[dest++] = heading;
    }
    headings->len = dest;
}

static void fill_package_doc(PerlDecl *decl, const PodHeadings *headings, const StrMap *by_title, bool first) {
    const size_t *index = strmap_get(by_title, str_view(&decl->name));
    if (index && headings->items[*index].level == 1) {
        str_append(&decl->pod, headings->items[*index].section);
    } else if (first) {
        for (size_t i = 0; i < headings->len; ++i) {
            const PodHeading h = headings->items[i];
            if (h.level == 1 && (sv_eq_cstr(h.title, "NAME") || sv_eq_cstr(h.title, "DESCRIPTION") ||
                                 sv_eq_cstr(h.title, "SYNOPSIS"))) {
                str_append(&decl->pod, h.section);
                str_push(&decl->pod, '\n');
            }
        }
    }
}

static void fill_member_doc(PerlDecl *decl, const PodHeadings *headings, const StrMap *by_name) {
    const StrView name = str_view(&decl->name);
    const size_t *index = strmap_get(by_name, name);
    if (!index) return;
    str_append(&decl->pod, headings->items[*index].section);
    if (!decl->returns.len) {
        str_free(&decl->returns);
        decl->returns = perl_pod_returns_package(str_view(&decl->pod));
    }
    if (!decl->params.len) {
        bool found = false;
        StrList params = perl_pod_usage_params(str_view(&decl->pod), name, &found);
        if (found) {
            const bool method = sv_starts_with(str_view(&decl->signature), SV_LIT("method "));
            strlist_free(&decl->params);
            str_free(&decl->signature);
            decl->params = params;
            decl->signature = sub_signature(method, name, &params);
        } else {
            strlist_free(&params);
        }
    }
}

static void fill_docs(PerlDecls *file, const StrList *pods) {
    if (!pods->len) return;
    bool missing = false;
    for (size_t i = 0; i < file->declarations.len; ++i) {
        const PerlDecl *decl = &file->declarations.items[i];
        if (!decl->pod.len && !decl->comment.len) {
            missing = true;
            break;
        }
    }
    if (!missing) return;

    PodHeadings headings = ARRAY_INIT;
    for (size_t i = 0; i < pods->len; ++i) collect_headings(&headings, str_view(&pods->items[i]));
    StrMap by_name, by_title;
    strmap_init(&by_name, sizeof(size_t));
    strmap_init(&by_title, sizeof(size_t));
    for (size_t i = 0; i < headings.len; ++i) {
        const PodHeading h = headings.items[i];
        Str title = perl_pod_inline(h.title, true);
        // libstdc++ inserted equivalent keys after the first match while the
        // table had at most 20 entries, and before the first match thereafter.
        bool new_title = false;
        size_t *title_index = strmap_put(&by_title, str_view(&title), &new_title);
        if (new_title || i > 20) *title_index = i;
        str_free(&title);
        if (h.level >= 2) {
            Str name = perl_pod_heading_name(h.title);
            bool added = false;
            size_t *index = strmap_put(&by_name, str_view(&name), &added);
            if (added) *index = i;
            str_free(&name);
        }
    }
    bool first_package = true;
    for (size_t i = 0; i < file->declarations.len; ++i) {
        PerlDecl *decl = &file->declarations.items[i];
        const bool needs_doc = !decl->pod.len && !decl->comment.len;
        if (decl->kind == PERL_DECL_PACKAGE) {
            if (needs_doc) fill_package_doc(decl, &headings, &by_title, first_package);
            first_package = false;
        } else if (needs_doc) {
            fill_member_doc(decl, &headings, &by_name);
        }
    }
    strmap_free(&by_name);
    strmap_free(&by_title);
    array_free(&headings);
}

static void index_declaration(StrMap *map, StrView name, int index) {
    PerlDeclIndices *indices = strmap_put(map, name, NULL);
    array_push(indices, index);
}

static void index_declarations(PerlDecls *file) {
    for (size_t i = 0; i < PERL_DECL_MAP_COUNT; ++i) strmap_init(&file->maps[i], sizeof(PerlDeclIndices));
    for (size_t i = 0; i < file->declarations.len; ++i) {
        const PerlDecl *decl = &file->declarations.items[i];
        const StrView name = str_view(&decl->name);
        index_declaration(&file->maps[PERL_DECL_BY_NAME], name, (int)i);
        if (decl->kind == PERL_DECL_PACKAGE) {
            index_declaration(&file->maps[PERL_DECL_BY_PACKAGE], name, (int)i);
            const size_t separator = package_separator(name);
            if (separator != SV_NPOS) {
                index_declaration(&file->maps[PERL_DECL_BY_NAME], sv_tail(name, separator + 2), (int)i);
            }
        } else {
            index_declaration(&file->maps[PERL_DECL_BY_CONTAINER], str_view(&decl->container), (int)i);
        }
    }
}

const PerlDeclIndices *perl_lsp_declaration_lookup(const PerlDecls *file, PerlDeclMap map, StrView name) {
    return strmap_get(&file->maps[map], name);
}

const PerlDecl *perl_lsp_declaration_at(const PerlDecls *file, PerlDeclKind kind, int line) {
    const PerlDecl *best = NULL;
    for (size_t i = 0; i < file->declarations.len; ++i) {
        const PerlDecl *decl = &file->declarations.items[i];
        if (decl->kind != kind || line < decl->range.line || line > decl->range.end_line) continue;
        if (!best || decl->range.line >= best->range.line) best = decl;
    }
    return best;
}

PerlDecls perl_lsp_extract_declarations(TSNode root, StrView source) {
    PerlDecls file = {0};
    StrList pods = {0};
    visit_block(&file, &pods, root, source, SV_LIT("main"), -1, 0);
    fill_docs(&file, &pods);
    strlist_free(&pods);
    index_declarations(&file);
    return file;
}

void perl_lsp_declarations_free(PerlDecls *file) {
    for (size_t i = 0; i < file->declarations.len; ++i) {
        PerlDecl *decl = &file->declarations.items[i];
        str_free(&decl->name);
        str_free(&decl->container);
        str_free(&decl->qualified);
        str_free(&decl->signature);
        str_free(&decl->pod);
        str_free(&decl->comment);
        str_free(&decl->returns);
        strlist_free(&decl->params);
        strlist_free(&decl->bases);
    }
    array_free(&file->declarations);
    strlist_free(&file->uses);
    for (size_t i = 0; i < PERL_DECL_MAP_COUNT; ++i) {
        StrMap *map = &file->maps[i];
        for (size_t j = 0; j < strmap_len(map); ++j) {
            PerlDeclIndices *indices = strmap_value_at(map, j);
            array_free(indices);
        }
        strmap_free(map);
    }
}

static void add_assignment(PerlLspAssignments *assignments, TSNode variable, StrView source,
                           StrView rhs, int index, int first, int last) {
    const TSPoint point = ts_node_start_point(variable);
    const PerlLspAssignment assignment = {
        node_text(variable, source), rhs, (int)point.row, (int)point.column, index, first, last,
    };
    array_push(assignments, assignment);
}

static void collect_assignment(PerlLspAssignments *assignments, TSNode node, StrView source, int first, int last) {
    const TSNode left = ts_node_child_by_field_name(node, "left", 4);
    const TSNode right = ts_node_child_by_field_name(node, "right", 5);
    if (ts_node_is_null(left) || ts_node_is_null(right)) return;
    StrView rhs = node_text(right, source);
    const bool params = sv_eq_cstr(sv_trim(rhs), "@_");
    if (params) rhs = SV_LIT("@_");
    if (node_is(left, "scalar")) {
        add_assignment(assignments, left, source, rhs, -1, first, last);
    } else if (node_is(left, "variable_declaration")) {
        const bool list = sv_find_char(node_text(left, source), '(', 0) != SV_NPOS;
        if (list && !params) return;
        int index = 0;
        const uint32_t count = ts_node_named_child_count(left);
        for (uint32_t i = 0; i < count; ++i) {
            const TSNode var = ts_node_named_child(left, i);
            if (node_is(var, "scalar") || node_is(var, "array") || node_is(var, "hash")) {
                add_assignment(assignments, var, source, rhs, list ? index : -1, first, last);
                ++index;
            }
        }
    }
}

static void walk_assignments(PerlLspAssignments *assignments, TSNode node, StrView source, int first, int last) {
    const char *type = ts_node_type(node);
    if (strcmp(type, "pod") == 0 || strcmp(type, "heredoc_content") == 0 || strcmp(type, "comment") == 0) return;
    if (strcmp(type, "block") == 0 || strcmp(type, "block_statement") == 0) {
        first = (int)ts_node_start_point(node).row;
        last = (int)ts_node_end_point(node).row;
    }
    if (strcmp(type, "assignment_expression") == 0) collect_assignment(assignments, node, source, first, last);
    const uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
        walk_assignments(assignments, ts_node_named_child(node, i), source, first, last);
    }
}

PerlLspAssignments perl_lsp_collect_assignments(const TSTree *tree, StrView source) {
    PerlLspAssignments assignments = ARRAY_INIT;
    if (tree) walk_assignments(&assignments, ts_tree_root_node(tree), source, 0, 1 << 30);
    return assignments;
}

void perl_lsp_assignments_free(PerlLspAssignments *assignments) {
    array_free(assignments);
}

const PerlLspAssignment *perl_lsp_assignment_at(const PerlLspAssignments *assignments, StrView variable,
                                                int line, int column) {
    const PerlLspAssignment *best = NULL;
    for (size_t i = 0; i < assignments->len; ++i) {
        const PerlLspAssignment *a = &assignments->items[i];
        if (!sv_eq(a->variable, variable) || a->line > line || (a->line == line && a->column >= column) ||
            line < a->scope_start || line > a->scope_end) {
            continue;
        }
        if (!best || a->line > best->line || (a->line == best->line && a->column > best->column)) best = a;
    }
    return best;
}
