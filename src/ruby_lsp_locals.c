#include "ruby_lsp_locals.h"
#include "ruby_lsp_vocab.h"

#include <ctype.h>
#include <string.h>

static bool is(TSNode node, const char *type) {
    return !ts_node_is_null(node) && strcmp(ts_node_type(node), type) == 0;
}

static TSNode field(TSNode node, const char *name) {
    return ts_node_is_null(node) ? node : ts_node_child_by_field_name(node, name, (uint32_t)strlen(name));
}

static StrView text(StrView source, TSNode node) {
    uint32_t start = ts_node_start_byte(node);
    return sv_sub(source, start, ts_node_end_byte(node) - start);
}

static bool method(TSNode node) { return is(node, "method") || is(node, "singleton_method"); }

static bool hard_scope(TSNode node) {
    return method(node) || is(node, "class") || is(node, "module") || is(node, "singleton_class") || is(node, "program");
}

static bool soft_scope(TSNode node) { return is(node, "block") || is(node, "do_block") || is(node, "lambda"); }

static TSNode hard_scope_at(TSNode root, uint32_t at) {
    TSNode node = ts_node_descendant_for_byte_range(root, at, at);
    for (; !ts_node_is_null(node); node = ts_node_parent(node)) {
        if (hard_scope(node)) return node;
    }
    return root;
}

static void add_local(RubyLocals *out, StrView source, RubyLocalKind kind, TSNode def, TSNode value, TSNode owner) {
    RubyLocal local = {text(source, def), kind, def, value, owner};
    array_push(out, local);
}

static void parameter_names(RubyLocals *out, StrView source, TSNode parameters, RubyLocalKind kind, TSNode owner) {
    if (ts_node_is_null(parameters)) return;
    uint32_t count = ts_node_named_child_count(parameters);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode child = ts_node_named_child(parameters, i);
        if (is(child, "destructured_parameter")) {
            parameter_names(out, source, child, kind, owner);
            continue;
        }
        TSNode name = is(child, "identifier") ? child : field(child, "name");
        if (is(name, "identifier")) add_local(out, source, kind, name, (TSNode){0}, owner);
    }
}

static void assignment_targets(RubyLocals *out, StrView source, TSNode left, TSNode value) {
    if (is(left, "identifier")) {
        add_local(out, source, RUBY_LOCAL_ASSIGNMENT, left, value, (TSNode){0});
    } else if (is(left, "left_assignment_list") || is(left, "destructured_left_assignment") || is(left, "rest_assignment")) {
        uint32_t count = ts_node_named_child_count(left);
        for (uint32_t i = 0; i < count; ++i) {
            assignment_targets(out, source, ts_node_named_child(left, i), (TSNode){0});
        }
    }
}

static void collect_locals(RubyLocals *out, StrView source, TSNode node, uint32_t at, bool top) {
    if (!top && hard_scope(node)) return;
    uint32_t start = ts_node_start_byte(node);
    if (start > at || (!top && soft_scope(node) && ts_node_end_byte(node) < at)) return;
    bool assign = is(node, "assignment");
    if (assign || is(node, "operator_assignment")) {
        TSNode left = field(node, "left");
        if (!ts_node_is_null(left) && ts_node_start_byte(left) < at) {
            assignment_targets(out, source, left, assign ? field(node, "right") : (TSNode){0});
        }
    } else if (soft_scope(node)) {
        parameter_names(out, source, field(node, "parameters"), RUBY_LOCAL_BLOCK, node);
    } else if (is(node, "exception_variable")) {
        TSNode name = ts_node_named_child(node, 0);
        if (is(name, "identifier")) add_local(out, source, RUBY_LOCAL_RESCUE, name, (TSNode){0}, ts_node_parent(node));
    } else if (is(node, "for")) {
        TSNode pattern = field(node, "pattern");
        if (is(pattern, "identifier")) {
            add_local(out, source, RUBY_LOCAL_FOR, pattern, (TSNode){0}, node);
        } else {
            assignment_targets(out, source, pattern, (TSNode){0});
        }
    }
    uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) collect_locals(out, source, ts_node_named_child(node, i), at, false);
}

RubyLocals ruby_lsp_locals(StrView source, TSNode root, uint32_t offset) {
    RubyLocals out = {0};
    if (ts_node_is_null(root)) return out;
    TSNode scope = hard_scope_at(root, offset);
    if (method(scope)) parameter_names(&out, source, field(scope, "parameters"), RUBY_LOCAL_PARAM, scope);
    if (is(scope, "program")) {
        collect_locals(&out, source, scope, offset, true);
    } else {
        uint32_t count = ts_node_named_child_count(scope);
        for (uint32_t i = 0; i < count; ++i) {
            TSNode child = ts_node_named_child(scope, i);
            if (!is(child, "method_parameters")) collect_locals(&out, source, child, offset, false);
        }
    }
    return out;
}

void ruby_lsp_locals_free(RubyLocals *locals) { array_free(locals); }

static bool definition_site(TSNode node) {
    TSNode p = ts_node_parent(node);
    if (is(p, "assignment") || is(p, "operator_assignment")) return ts_node_eq(field(p, "left"), node);
    return is(p, "method_parameters") || is(p, "block_parameters") || is(p, "lambda_parameters") ||
           is(p, "optional_parameter") || is(p, "keyword_parameter") || is(p, "splat_parameter") ||
           is(p, "hash_splat_parameter") || is(p, "block_parameter") || is(p, "exception_variable") ||
           is(p, "left_assignment_list");
}

static bool block_shadows(StrView source, TSNode block, StrView name) {
    RubyLocals names = {0};
    parameter_names(&names, source, field(block, "parameters"), RUBY_LOCAL_BLOCK, block);
    bool shadows = false;
    for (size_t i = 0; i < names.len && !shadows; ++i) shadows = sv_eq(names.items[i].name, name);
    ruby_lsp_locals_free(&names);
    return shadows;
}

static void local_occurrences(RubyOccurrences *out, StrView source, TSNode node, StrView name, bool top) {
    if (!top && (hard_scope(node) || (soft_scope(node) && block_shadows(source, node, name)))) return;
    if (is(node, "identifier") && sv_eq(text(source, node), name)) {
        TSNode p = ts_node_parent(node);
        bool nonlocal = (is(p, "call") && ts_node_eq(field(p, "method"), node)) ||
                        (method(p) && ts_node_eq(field(p, "name"), node));
        if (!nonlocal) {
            RubyOccurrence entry = {node, definition_site(node)};
            array_push(out, entry);
        }
    }
    uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
        local_occurrences(out, source, ts_node_named_child(node, i), name, false);
    }
}

RubyOccurrences ruby_lsp_local_occurrences(StrView source, TSNode root, const RubyLocal *local) {
    RubyOccurrences out = {0};
    if (ts_node_is_null(root) || ts_node_is_null(local->definition)) return out;
    TSNode scope = local->kind == RUBY_LOCAL_BLOCK ? local->owner :
                   hard_scope_at(root, ts_node_start_byte(local->definition));
    if (!ts_node_is_null(scope)) local_occurrences(&out, source, scope, local->name, true);
    return out;
}

static void word_occurrences(RubyOccurrences *out, StrView source, TSNode node, const char *type, StrView name) {
    if (is(node, type) && sv_eq(text(source, node), name)) {
        TSNode p = ts_node_parent(node);
        bool definition = ((method(p) || is(p, "class") || is(p, "module")) && ts_node_eq(field(p, "name"), node)) ||
                          (is(p, "assignment") && ts_node_eq(field(p, "left"), node));
        RubyOccurrence entry = {node, definition};
        array_push(out, entry);
    }
    uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) word_occurrences(out, source, ts_node_named_child(node, i), type, name);
}

RubyOccurrences ruby_lsp_word_occurrences(StrView source, TSNode root, TSNode target) {
    RubyOccurrences out = {0};
    if (is(target, "scope_resolution")) target = field(target, "name");
    if (ts_node_is_null(target) || ts_node_is_null(root)) return out;
    StrView name = text(source, target);
    if (name.len) word_occurrences(&out, source, root, ts_node_type(target), name);
    return out;
}

void ruby_lsp_occurrences_free(RubyOccurrences *occurrences) { array_free(occurrences); }

bool ruby_lsp_valid_local_name(StrView name) {
    if (!name.len || !(islower((unsigned char)name.ptr[0]) || name.ptr[0] == '_')) return false;
    for (size_t i = 0; i < name.len; ++i) {
        unsigned char ch = (unsigned char)name.ptr[i];
        if (!isalnum(ch) && ch != '_' && ch < 0x80) return false;
    }
    size_t count;
    const char *const *keywords = ruby_lsp_keywords(&count);
    for (size_t i = 0; i < count; ++i) {
        if (sv_eq_cstr(name, keywords[i])) return false;
    }
    return true;
}
