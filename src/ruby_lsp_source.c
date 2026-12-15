#include "ruby_lsp_source.h"
#include "ruby_lsp_yard.h"

#include <ctype.h>
#include <string.h>

extern const TSLanguage *tree_sitter_ruby(void);

TSTree *ruby_lsp_parse_tree(StrView text) {
    if (text.len > UINT32_MAX) return NULL;
    TSParser *parser = ts_parser_new();
    TSTree *tree = NULL;
    if (ts_parser_set_language(parser, tree_sitter_ruby())) {
        tree = ts_parser_parse_string(parser, NULL, text.ptr ? text.ptr : "", (uint32_t)text.len);
    }
    ts_parser_delete(parser);
    return tree;
}

static StrView after(StrView text, size_t offset) {
    return sv_sub(text, offset, text.len - offset);
}

static RubyParam parse_param(StrView part) {
    StrView name = part, value = {0};
    RubyParamKind kind = RUBY_PARAM_REQ;
    if (sv_eq_cstr(part, "...")) {
        kind = RUBY_PARAM_FORWARD;
    } else if (sv_starts_with(part, sv_from_cstr("**"))) {
        kind = RUBY_PARAM_KEY_REST;
        name = after(part, 2);
    } else if (part.len && part.ptr[0] == '*') {
        kind = RUBY_PARAM_REST;
        name = after(part, 1);
    } else if (part.len && part.ptr[0] == '&') {
        kind = RUBY_PARAM_BLOCK;
        name = after(part, 1);
    } else if (part.len && part.ptr[0] == '(') {
        kind = RUBY_PARAM_DESTRUCTURED;
    } else {
        size_t colon = sv_find_char(part, ':', 0);
        size_t equals = sv_find_char(part, '=', 0);
        if (colon < equals && (colon + 1 == part.len || part.ptr[colon + 1] != ':')) {
            name = sv_trim(sv_sub(part, 0, colon));
            value = sv_trim(after(part, colon + 1));
            kind = value.len ? RUBY_PARAM_KEY : RUBY_PARAM_KEY_REQ;
        } else if (equals != SV_NPOS) {
            name = sv_trim(sv_sub(part, 0, equals));
            value = sv_trim(after(part, equals + 1));
            kind = RUBY_PARAM_OPT;
        }
    }
    return (RubyParam){.name = str_from(name), .def = str_from(value), .kind = kind};
}

RubyParams ruby_lsp_parse_params(StrView text) {
    text = sv_trim(text);
    if (text.len && text.ptr[0] == '(') {
        int depth = 1;
        for (size_t i = 1; i < text.len; ++i) {
            if (text.ptr[i] == '(') ++depth;
            if (text.ptr[i] == ')' && --depth == 0) {
                text = sv_sub(text, 1, i - 1);
                break;
            }
        }
    }

    RubyParams params = {0};
    size_t start = 0;
    int depth = 0;
    char quote = 0;
    for (size_t i = 0; i < text.len; ++i) {
        char ch = text.ptr[i];
        if (quote) {
            if (ch == quote) quote = 0;
            continue;
        }
        if (ch == '"' || ch == '\'') quote = ch;
        if (ch == '(' || ch == '[' || ch == '{') ++depth;
        if (ch == ')' || ch == ']' || ch == '}') --depth;
        if (ch == ',' && depth == 0) {
            array_push(&params, parse_param(sv_trim(sv_sub(text, start, i - start))));
            start = i + 1;
        }
    }
    StrView last = sv_trim(after(text, start));
    if (last.len) array_push(&params, parse_param(last));
    return params;
}

void ruby_lsp_params_free(RubyParams *params) {
    for (size_t i = 0; i < params->len; ++i) {
        str_free(&params->items[i].name);
        str_free(&params->items[i].def);
    }
    array_free(params);
}

Str ruby_lsp_param_label(RubyParamKind kind, StrView name, StrView value) {
    const char *prefix = "", *separator = "";
    switch (kind) {
    case RUBY_PARAM_REST: prefix = "*"; break;
    case RUBY_PARAM_KEY_REST: prefix = "**"; break;
    case RUBY_PARAM_BLOCK: prefix = "&"; break;
    case RUBY_PARAM_FORWARD: return str_from(sv_from_cstr("..."));
    case RUBY_PARAM_OPT: separator = " = "; break;
    case RUBY_PARAM_KEY_REQ: separator = ":"; break;
    case RUBY_PARAM_KEY: separator = ": "; break;
    case RUBY_PARAM_REQ:
    case RUBY_PARAM_DESTRUCTURED: break;
    }
    Str label = str_from(sv_from_cstr(prefix));
    str_append(&label, name);
    str_append_cstr(&label, separator);
    if (kind == RUBY_PARAM_OPT || kind == RUBY_PARAM_KEY) str_append(&label, value);
    return label;
}

Str ruby_lsp_signature(StrView name, const RubyParamView *params, size_t count) {
    Str signature = str_from(name);
    if (!count) return signature;
    str_push(&signature, '(');
    for (size_t i = 0; i < count; ++i) {
        if (i) str_append_cstr(&signature, ", ");
        Str label = ruby_lsp_param_label(params[i].kind, params[i].name, params[i].value);
        str_append(&signature, str_view(&label));
        str_free(&label);
    }
    str_push(&signature, ')');
    return signature;
}

bool ruby_lsp_magic_comment(StrView body) {
    static const char *const prefixes[] = {
        "frozen_string_literal:", "encoding:", "coding:", "warn_indent:", "shareable_constant_value:",
        "typed:", "rubocop:", "-*-", "!/", "CMD:", "standard:",
    };
    body = sv_trim(body);
    for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); ++i) {
        if (sv_starts_with(body, sv_from_cstr(prefixes[i]))) return true;
    }
    return false;
}

static bool node_is(TSNode node, const char *type) {
    return !ts_node_is_null(node) && strcmp(ts_node_type(node), type) == 0;
}

static TSNode field(TSNode node, const char *name) {
    return ts_node_child_by_field_name(node, name, (uint32_t)strlen(name));
}

static StrView node_text(StrView source, TSNode node) {
    if (ts_node_is_null(node)) return (StrView){0};
    uint32_t start = ts_node_start_byte(node), end = ts_node_end_byte(node);
    return end > start ? sv_sub(source, start, end - start) : (StrView){0};
}

static void mark_comments(RubySource *source, TSNode node) {
    if (node_is(node, "comment")) {
        TSPoint position = ts_node_start_point(node);
        if (position.row < source->lines.len) {
            RubySourceLine *line = &source->lines.items[position.row];
            size_t i = 0;
            while (i < line->text.len && (line->text.ptr[i] == ' ' || line->text.ptr[i] == '\t')) ++i;
            line->comment = i == position.column && i < line->text.len && line->text.ptr[i] == '#';
        }
        return;
    }
    uint32_t count = ts_node_child_count(node);
    for (uint32_t i = 0; i < count; ++i) mark_comments(source, ts_node_child(node, i));
}

RubySource ruby_source_init(StrView text, TSNode root) {
    RubySource source = {.text = text};
    size_t start = 0;
    for (size_t i = 0; i < text.len; ++i) {
        if (text.ptr[i] != '\n') continue;
        size_t end = i > start && text.ptr[i - 1] == '\r' ? i - 1 : i;
        RubySourceLine line = {.text = sv_sub(text, start, end - start)};
        array_push(&source.lines, line);
        start = i + 1;
    }
    RubySourceLine last = {.text = after(text, start)};
    array_push(&source.lines, last);
    mark_comments(&source, root);
    return source;
}

void ruby_source_free(RubySource *source) {
    array_free(&source->lines);
}

static StrView comment_body(const RubySourceLine *line) {
    size_t hash = sv_find_char(line->text, '#', 0);
    StrView body = after(line->text, hash + 1);
    return body.len && body.ptr[0] == ' ' ? after(body, 1) : body;
}

YardDoc *ruby_source_doc_above(const RubySource *source, size_t row) {
    if (row > source->lines.len) return NULL;
    size_t start = row;
    while (start > 0 && source->lines.items[start - 1].comment) {
        if (ruby_lsp_magic_comment(comment_body(&source->lines.items[start - 1]))) break;
        --start;
    }
    while (start < row) {
        StrView body = sv_trim(comment_body(&source->lines.items[start]));
        if (body.len && !sv_eq_cstr(body, "#")) break;
        ++start;
    }
    if (start == row) return NULL;
    ARRAY(StrView) body = {0};
    for (size_t i = start; i < row; ++i) array_push(&body, comment_body(&source->lines.items[i]));
    YardDoc *doc = ruby_yard_parse(body.items, body.len);
    array_free(&body);
    if (!ruby_yard_empty(doc)) return doc;
    ruby_yard_free(doc);
    return NULL;
}

RubyParams ruby_source_node_params(StrView source, TSNode node) {
    RubyParams params = {0};
    if (ts_node_is_null(node)) return params;
    uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode child = ts_node_named_child(node, i);
        StrView name = node_text(source, field(child, "name")), value = {0};
        RubyParamKind kind = RUBY_PARAM_REQ;
        if (node_is(child, "identifier")) {
            name = node_text(source, child);
        } else if (node_is(child, "optional_parameter")) {
            kind = RUBY_PARAM_OPT;
            value = node_text(source, field(child, "value"));
        } else if (node_is(child, "splat_parameter")) {
            kind = RUBY_PARAM_REST;
        } else if (node_is(child, "keyword_parameter")) {
            TSNode default_value = field(child, "value");
            kind = ts_node_is_null(default_value) ? RUBY_PARAM_KEY_REQ : RUBY_PARAM_KEY;
            value = node_text(source, default_value);
        } else if (node_is(child, "hash_splat_parameter")) {
            kind = RUBY_PARAM_KEY_REST;
        } else if (node_is(child, "hash_splat_nil")) {
            kind = RUBY_PARAM_KEY_REST;
            name = sv_from_cstr("nil");
        } else if (node_is(child, "block_parameter")) {
            kind = RUBY_PARAM_BLOCK;
        } else if (node_is(child, "forward_parameter")) {
            kind = RUBY_PARAM_FORWARD;
            name = sv_from_cstr("...");
        } else if (node_is(child, "destructured_parameter")) {
            kind = RUBY_PARAM_DESTRUCTURED;
            name = node_text(source, child);
        } else {
            continue;
        }
        RubyParam param = {.kind = kind, .name = str_from(name)};
        if (value.len > 40) {
            param.def = str_from(sv_sub(value, 0, 37));
            str_append_cstr(&param.def, "...");
        } else {
            param.def = str_from(value);
        }
        array_push(&params, param);
    }
    return params;
}

static bool load_path_name(StrView text) {
    return sv_eq_cstr(text, "$LOAD_PATH") || sv_eq_cstr(text, "$:");
}

static bool conditional_require(TSNode node) {
    for (TSNode parent = ts_node_parent(node); !ts_node_is_null(parent); parent = ts_node_parent(parent)) {
        if (node_is(parent, "program")) break;
        if (!node_is(parent, "body_statement") && !node_is(parent, "parenthesized_statements")) return true;
    }
    return false;
}

static void collect_require(RubyDependencies *result, StrView source, TSNode node, StrView method, TSNode args) {
    bool autoload = sv_eq_cstr(method, "autoload");
    bool relative = sv_eq_cstr(method, "require_relative");
    if (!relative && !autoload && !sv_eq_cstr(method, "require") && !sv_eq_cstr(method, "load")) return;
    if (ts_node_is_null(args) || ts_node_named_child_count(args) <= (autoload ? 1u : 0u)) return;
    TSNode literal = ts_node_named_child(args, autoload ? 1u : 0u);
    if (!node_is(literal, "string") || ts_node_named_child_count(literal) != 1) return;
    TSNode content = ts_node_named_child(literal, 0);
    if (!node_is(content, "string_content")) return;
    RubySourceRequire dependency = {
        .name = node_text(source, content), .location = literal,
        .relative = relative, .conditional = conditional_require(node),
    };
    array_push(&result->required_files, dependency);
}

static void collect_dependencies(RubyDependencies *result, StrView source, TSNode node) {
    if (node_is(node, "call")) {
        TSNode receiver = field(node, "receiver");
        TSNode args = field(node, "arguments");
        StrView method = node_text(source, field(node, "method"));
        if (ts_node_is_null(receiver)) {
            collect_require(result, source, node, method, args);
        } else if (load_path_name(node_text(source, receiver)) &&
                   (sv_eq_cstr(method, "unshift") || sv_eq_cstr(method, "push") || sv_eq_cstr(method, "<<") ||
                    sv_eq_cstr(method, "prepend") || sv_eq_cstr(method, "append")) &&
                   !ts_node_is_null(args) && ts_node_named_child_count(args)) {
            array_push(&result->load_paths, ts_node_named_child(args, 0));
        }
    } else if (node_is(node, "binary") && load_path_name(node_text(source, field(node, "left"))) &&
               sv_eq_cstr(node_text(source, field(node, "operator")), "<<")) {
        array_push(&result->load_paths, field(node, "right"));
    }
    uint32_t count = ts_node_child_count(node);
    for (uint32_t i = 0; i < count; ++i) collect_dependencies(result, source, ts_node_child(node, i));
}

RubyDependencies ruby_source_dependencies(StrView source, TSNode root) {
    RubyDependencies result = {0};
    collect_dependencies(&result, source, root);
    return result;
}

void ruby_source_dependencies_free(RubyDependencies *dependencies) {
    array_free(&dependencies->required_files);
    array_free(&dependencies->load_paths);
}

StrList ruby_source_cmd_paths(const RubySource *source) {
    StrList paths = {0};
    for (size_t i = 0; i < source->lines.len && i < 15; ++i) {
        StrView line = source->lines.items[i].text;
        size_t cmd = sv_find(line, sv_from_cstr("CMD:"), 0);
        if (cmd == SV_NPOS || sv_find_char(line, '#', 0) == SV_NPOS) continue;
        StrView args = sv_trim_left(after(line, cmd + 4));
        bool next = false;
        while (args.len) {
            size_t end = 0;
            while (end < args.len && !isspace((unsigned char)args.ptr[end])) ++end;
            StrView word = sv_sub(args, 0, end);
            if (next) {
                strlist_push(&paths, word);
                next = false;
            } else if (sv_eq_cstr(word, "-I")) {
                next = true;
            } else if (sv_starts_with(word, sv_from_cstr("-I"))) {
                strlist_push(&paths, after(word, 2));
            }
            args = sv_trim_left(after(args, end));
        }
    }
    return paths;
}
