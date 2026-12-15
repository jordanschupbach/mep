#include "ruby_lsp_cursor.h"

#include <ctype.h>
#include <string.h>

static bool is(TSNode node, const char *type) {
    return !ts_node_is_null(node) && strcmp(ts_node_type(node), type) == 0;
}

static TSNode field(TSNode node, const char *name) {
    return ts_node_child_by_field_name(node, name, (uint32_t)strlen(name));
}

static TSNode child_at(TSNode node, uint32_t at) {
    uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode child = ts_node_named_child(node, i);
        uint32_t end = ts_node_end_byte(child);
        if (ts_node_start_byte(child) > at || at > end) continue;
        if (at == end && i + 1 < count && ts_node_start_byte(ts_node_named_child(node, i + 1)) == at) continue;
        return child;
    }
    return (TSNode){0};
}

RubyCursorContext ruby_lsp_cursor_context(StrView source, TSNode root, uint32_t at) {
    RubyCursorContext context = {0};
    bool singleton = false;
    for (TSNode node = root; !ts_node_is_null(node); node = child_at(node, at)) {
        if (is(node, "module") || is(node, "class")) {
            TSNode name = field(node, "name");
            if (ts_node_is_null(name) || at <= ts_node_end_byte(name)) continue;
            uint32_t start = ts_node_start_byte(name);
            StrView suffix = sv_sub(source, start, ts_node_end_byte(name) - start);
            Str owner = {0};
            if (sv_starts_with(suffix, SV_LIT("::"))) {
                suffix = sv_tail(suffix, 2);
            } else if (context.nesting.len) {
                str_append(&owner, str_view(&context.nesting.items[context.nesting.len - 1]));
                str_append_cstr(&owner, "::");
            }
            str_append(&owner, suffix);
            array_push(&context.nesting, owner);
            context.self_meta = true;
            context.in_method = false;
            singleton = false;
        } else if (is(node, "singleton_class") && is(field(node, "value"), "self")) {
            context.self_meta = true;
            singleton = true;
        } else if (is(node, "method") || is(node, "singleton_method")) {
            context.method = node;
            context.in_method = true;
            context.self_meta = singleton || is(node, "singleton_method");
        }
    }
    if (!context.nesting.len && !context.in_method) context.self_meta = false;
    return context;
}

static bool word(TSNode node) {
    return is(node, "identifier") || is(node, "constant") || is(node, "instance_variable") ||
           is(node, "class_variable") || is(node, "global_variable") || is(node, "self") ||
           is(node, "string_content");
}

TSNode ruby_lsp_cursor_word(TSNode root, uint32_t at) {
    if (ts_node_is_null(root)) return root;
    TSNode node = ts_node_descendant_for_byte_range(root, at, at);
    if (!word(node) && at) {
        TSNode previous = ts_node_descendant_for_byte_range(root, at - 1, at - 1);
        if (word(previous)) return previous;
    }
    return node;
}

static bool ident(char ch) {
    unsigned char c = (unsigned char)ch;
    return isalnum(c) || c == '_' || c >= 0x80;
}

StrView ruby_lsp_receiver_text(StrView line, size_t end) {
    if (end > line.len) end = line.len;
    size_t i = end;
    int depth = 0;
    while (i > 0) {
        char c = line.ptr[i - 1];
        if (c == ')' || c == ']' || c == '}') {
            ++depth;
        } else if (c == '(' || c == '[' || c == '{') {
            if (!depth) break;
            --depth;
        } else if (c == '"' || c == '\'') {
            --i;
            while (i && line.ptr[i - 1] != c) --i;
            if (!i) break;
        } else if (depth || ident(c) || c == '.' || c == '@' || c == '$' || c == '?' || c == '!' ||
                   (c == '&' && i < line.len && line.ptr[i] == '.')) {
            /* Part of the receiver. */
        } else if (c == ':' && i >= 2 && line.ptr[i - 2] == ':') {
            --i;
        } else {
            break;
        }
        --i;
    }
    while (i < end && (line.ptr[i] == '.' || line.ptr[i] == '?' || line.ptr[i] == '!')) ++i;
    return sv_sub(line, i, end - i);
}

typedef struct { char open; size_t pos, arg; int commas; } Frame;

static size_t skip_space_back(StrView source, size_t at) {
    while (at && (source.ptr[at - 1] == ' ' || source.ptr[at - 1] == '\t')) --at;
    return at;
}

static bool preceding_def(StrView source, size_t start) {
    size_t end = skip_space_back(source, start);
    if (end >= 3 && sv_eq_cstr(sv_sub(source, end - 3, 3), "def") &&
        (end == 3 || !ident(source.ptr[end - 4]))) return true;
    if (end < 5 || !sv_eq_cstr(sv_sub(source, end - 5, 5), "self.")) return false;
    end = skip_space_back(source, end - 5);
    return end >= 3 && sv_eq_cstr(sv_sub(source, end - 3, 3), "def");
}

static bool call_name(StrView name) {
    static const char *const reserved[] = {
        "if", "unless", "while", "until", "and", "or", "not", "return", "when", "in", "elsif", "case", "def",
    };
    if (!name.len || isdigit((unsigned char)name.ptr[0])) return false;
    for (size_t i = 0; i < sizeof(reserved) / sizeof(reserved[0]); ++i) {
        if (sv_eq_cstr(name, reserved[i])) return false;
    }
    return true;
}

RubyCallSite ruby_lsp_find_call(StrView source, size_t start, size_t at) {
    ARRAY(Frame) stack = {0};
    if (at > source.len) at = source.len;
    for (size_t i = start; i < at; ++i) {
        char c = source.ptr[i];
        if (c == '#') {
            while (i < at && source.ptr[i] != '\n') ++i;
        } else if (c == '"' || c == '\'' || c == '`') {
            while (++i < at && source.ptr[i] != c) {
                if (source.ptr[i] == '\\' && i + 1 < at) ++i;
            }
        } else if (c == '(' || c == '[' || c == '{') {
            Frame frame = {c, i, i + 1, 0};
            array_push(&stack, frame);
        } else if (c == ')' || c == ']' || c == '}') {
            if (stack.len) --stack.len;
        } else if (c == ',' && stack.len) {
            Frame *frame = &stack.items[stack.len - 1];
            ++frame->commas;
            frame->arg = i + 1;
        }
    }
    Frame frame = stack.len ? stack.items[stack.len - 1] : (Frame){0};
    array_free(&stack);
    RubyCallSite result = {0};
    if (frame.open != '(') return result;
    size_t b = frame.pos;
    while (b && (ident(source.ptr[b - 1]) || source.ptr[b - 1] == '?' || source.ptr[b - 1] == '!')) --b;
    result.name = sv_sub(source, b, frame.pos - b);
    if (!call_name(result.name) || preceding_def(source, b)) return result;
    size_t lb = b;
    while (lb && source.ptr[lb - 1] != '\n') --lb;
    if (b > lb && source.ptr[b - 1] == '.') {
        size_t dot = b - 1;
        if (dot > lb && source.ptr[dot - 1] == '&') --dot;
        result.receiver = ruby_lsp_receiver_text(sv_sub(source, lb, dot - lb), dot - lb);
        if (!result.receiver.len) return result;
    } else if (b - lb >= 2 && source.ptr[b - 1] == ':' && source.ptr[b - 2] == ':') {
        result.receiver = ruby_lsp_receiver_text(sv_sub(source, lb, b - 2 - lb), b - 2 - lb);
    }
    result.commas = frame.commas;
    StrView arg = sv_trim(sv_sub(source, frame.arg, at - frame.arg));
    size_t k = 0;
    while (k < arg.len && ident(arg.ptr[k])) ++k;
    if (k && k < arg.len && arg.ptr[k] == ':' && (k + 1 == arg.len || arg.ptr[k + 1] != ':')) {
        result.keyword = sv_sub(arg, 0, k);
    }
    result.found = true;
    return result;
}

int ruby_lsp_active_parameter(const RubyParamView *params, size_t count, int commas, StrView keyword) {
    if (keyword.len) {
        for (size_t i = 0; i < count; ++i) {
            RubyParamKind kind = params[i].kind;
            if ((kind == RUBY_PARAM_KEY || kind == RUBY_PARAM_KEY_REQ) && sv_eq(params[i].name, keyword)) return (int)i;
        }
        for (size_t i = 0; i < count; ++i) {
            if (params[i].kind == RUBY_PARAM_KEY_REST) return (int)i;
        }
    }
    int position = 0, rest = -1;
    for (size_t i = 0; i < count; ++i) {
        RubyParamKind kind = params[i].kind;
        if (kind == RUBY_PARAM_REST) rest = (int)i;
        if (kind == RUBY_PARAM_REQ || kind == RUBY_PARAM_OPT || kind == RUBY_PARAM_REST || kind == RUBY_PARAM_DESTRUCTURED) {
            if (position++ == commas) return (int)i;
        }
    }
    if (rest >= 0) return rest;
    for (size_t i = 0; i < count; ++i) {
        RubyParamKind kind = params[i].kind;
        if (kind == RUBY_PARAM_KEY || kind == RUBY_PARAM_KEY_REQ || kind == RUBY_PARAM_KEY_REST) return (int)i;
    }
    return commas;
}
