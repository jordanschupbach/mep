#include "ocaml_lsp_declaration.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"

static bool node_is(TSNode node, const char *type) {
    return !ts_node_is_null(node) && strcmp(ts_node_type(node), type) == 0;
}

static void pattern_names(TSNode node, OcamlPatternNames *out) {
    if (ts_node_is_null(node)) return;
    const char *type = ts_node_type(node);
    if (!strcmp(type, "value_name") || !strcmp(type, "value_pattern") || !strcmp(type, "parenthesized_operator")) {
        array_push(out, node);
        return;
    }
    const uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
        const TSNode child = ts_node_named_child(node, i);
        const char *kind = ts_node_type(child);
        if (!strcmp(kind, "constructor_path") || !strcmp(kind, "field_path") || !strcmp(kind, "module_path") ||
            strstr(kind, "type")) continue;
        pattern_names(child, out);
    }
}

OcamlPatternNames ocaml_lsp_pattern_names(TSNode pattern) {
    OcamlPatternNames out = {0};
    pattern_names(pattern, &out);
    return out;
}

Str ocaml_lsp_declaration_name(TSNode node, StrView source) {
    const StrView text = ocaml_lsp_node_text(node, source);
    return node_is(node, "parenthesized_operator") ? ocaml_lsp_collapse(text) : str_from(text);
}

Str ocaml_lsp_type_text(TSNode node, StrView source) {
    Str stripped = ocaml_lsp_strip_comments(ocaml_lsp_node_text(node, source));
    Str result = ocaml_lsp_collapse(str_view(&stripped));
    str_free(&stripped);
    return result;
}

bool ocaml_lsp_deprecated_attribute(TSNode node, StrView source, StrView *message) {
    const uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
        const TSNode child = ts_node_named_child(node, i);
        if (!node_is(child, "item_attribute") && !node_is(child, "attribute")) continue;
        const StrView id = ocaml_lsp_node_text(ocaml_lsp_child_of_type(child, "attribute_id"), source);
        if (!sv_eq_cstr(id, "deprecated") && !sv_eq_cstr(id, "ocaml.deprecated")) continue;
        const StrView payload = ocaml_lsp_node_text(ocaml_lsp_child_of_type(child, "attribute_payload"), source);
        const size_t first = sv_find_char(payload, '"', 0), last = sv_rfind_char(payload, '"');
        *message = first != SV_NPOS && last > first ? sv_sub(payload, first + 1, last - first - 1) : (StrView){0};
        return true;
    }
    return false;
}

Str ocaml_lsp_binding_head(TSNode binding, StrView source) {
    const TSNode body = ocaml_lsp_field(binding, "body");
    const uint32_t start = ts_node_start_byte(binding);
    const uint32_t end = ts_node_is_null(body) ? ts_node_end_byte(binding) : ts_node_start_byte(body);
    Str head = ocaml_lsp_collapse(sv_sub(source, start, end - start));
    size_t len = head.len;
    while (len && (head.ptr[len - 1] == '=' || head.ptr[len - 1] == ' ')) --len;
    str_truncate(&head, len);
    return head;
}

StrList ocaml_lsp_binding_parameters(TSNode binding, StrView source) {
    StrList out = STRLIST_INIT;
    const uint32_t count = ts_node_named_child_count(binding);
    for (uint32_t i = 0; i < count; ++i) {
        const TSNode child = ts_node_named_child(binding, i);
        if (!node_is(child, "parameter")) continue;
        Str parameter = ocaml_lsp_collapse(ocaml_lsp_node_text(child, source));
        strlist_push(&out, str_view(&parameter));
        str_free(&parameter);
    }
    return out;
}

typedef struct MemberEntry {
    TSNode node;
    size_t member_index;
} MemberEntry;

typedef ARRAY(MemberEntry) MemberEntries;

static void attach_member_docs(const MemberEntries *entries, OcamlTypeMembers *members, StrView source) {
    // First claim same-line docs, then use indentation to place the remaining docs.
    for (int pass = 1; pass <= 2; ++pass) {
        for (size_t i = 0; i < entries->len; ++i) {
            const TSNode node = entries->items[i].node;
            if (!node_is(node, "comment")) continue;
            const MemberEntry *prev = i > 0 ? &entries->items[i - 1] : NULL;
            const MemberEntry *next = i + 1 < entries->len ? &entries->items[i + 1] : NULL;
            const bool has_prev = prev && prev->member_index != SIZE_MAX;
            const bool has_next = next && next->member_index != SIZE_MAX;
            const TSPoint at = ts_node_start_point(node);
            const bool same_line = has_prev && ts_node_end_point(prev->node).row == at.row;
            const MemberEntry *target = NULL;
            if (pass == 1 && same_line) {
                target = prev;
            } else if (pass == 2 && !same_line) {
                if (has_prev && (!has_next || at.column > ts_node_start_point(next->node).column)) target = prev;
                else if (has_next) target = next;
            }
            if (!target) continue;
            Str *doc = &members->items[target->member_index].doc;
            if (!doc->len) {
                str_free(doc);
                *doc = ocaml_lsp_doc_comment(ocaml_lsp_node_text(node, source));
            }
        }
    }
}

OcamlTypeMembers ocaml_lsp_type_members(TSNode binding, StrView source) {
    OcamlTypeMembers members = {0};
    MemberEntries entries = {0};
    const uint32_t count = ts_node_named_child_count(binding);
    for (uint32_t i = 0; i < count; ++i) {
        const TSNode child = ts_node_named_child(binding, i);
        if (!node_is(child, "variant_declaration") && !node_is(child, "record_declaration")) continue;
        const uint32_t child_count = ts_node_named_child_count(child);
        for (uint32_t k = 0; k < child_count; ++k) {
            const TSNode node = ts_node_named_child(child, k);
            MemberEntry entry = {node, SIZE_MAX};
            const bool field = node_is(node, "field_declaration");
            if (field || node_is(node, "constructor_declaration")) {
                const TSNode name = ocaml_lsp_child_of_type(node, field ? "field_name" : "constructor_name");
                if (!ts_node_is_null(name)) {
                    OcamlTypeMember member = {.node = node, .name = name, .is_field = field};
                    Str collapsed = ocaml_lsp_collapse(ocaml_lsp_node_text(node, source));
                    member.signature = ocaml_lsp_strip_comments(str_view(&collapsed));
                    str_free(&collapsed);
                    if (field) member.type = ocaml_lsp_type_text(ocaml_lsp_field(node, "type"), source);
                    entry.member_index = members.len;
                    array_push(&members, member);
                }
            }
            array_push(&entries, entry);
        }
    }
    attach_member_docs(&entries, &members, source);
    array_free(&entries);
    return members;
}

void ocaml_lsp_type_members_free(OcamlTypeMembers *members) {
    for (size_t i = 0; i < members->len; ++i) {
        OcamlTypeMember *member = &members->items[i];
        str_free(&member->signature);
        str_free(&member->type);
        str_free(&member->doc);
    }
    array_free(members);
}

typedef struct PendingDocs {
    StrView pre, post, inline_doc;
} PendingDocs;

static const OcamlDocEntry *doc_target(const OcamlDocEntry *prev, const OcamlDocEntry *next, TSNode comment,
                                      bool *after, bool *same_line) {
    const uint32_t start = ts_node_start_point(comment).row;
    const uint32_t end = ts_node_end_point(comment).row;
    *same_line = prev && start == ts_node_end_point(prev->node).row;
    const bool adjacent_prev = prev && start <= ts_node_end_point(prev->node).row + 1;
    const bool adjacent_next = next && ts_node_start_point(next->node).row <= end + 1;
    *after = *same_line || (adjacent_prev && !adjacent_next);
    if (*after) return prev;
    return adjacent_next ? next : NULL;
}

static void assign_doc(PendingDocs *pending, const OcamlDocItem *items, const OcamlDocEntry *target,
                       TSNode comment, StrView doc, bool after, bool same_line) {
    const size_t last = target->last - 1;
    // A same-line comment can belong to the last constructor or record field.
    if (same_line && last > target->first && items[last].constructor_or_field &&
        items[last].end_line == (int)ts_node_start_point(comment).row &&
        !items[last].existing.len && !pending[last].inline_doc.len) {
        pending[last].inline_doc = doc;
        return;
    }
    for (size_t j = target->first; j < target->last; ++j) {
        if (j > target->first && items[j].constructor_or_field) continue;
        if (after) pending[j].post = doc;
        else pending[j].pre = doc;
    }
}

static void append_doc(Str *out, StrView doc) {
    if (!doc.len) return;
    if (out->len) str_append_cstr(out, "\n\n");
    str_append(out, doc);
}

static void find_deprecation(OcamlItemDoc *doc) {
    const StrView text = str_view(&doc->text);
    const StrView marker = SV_LIT("@deprecated");
    const size_t at = sv_find(text, marker, 0);
    if (at == SV_NPOS) return;
    StrView message = sv_tail(text, at + marker.len);
    const size_t end = sv_find(message, SV_LIT("\n@"), 0);
    if (end != SV_NPOS) message.len = end;
    while (message.len && isspace((unsigned char)message.ptr[0])) message = sv_tail(message, 1);
    while (message.len && isspace((unsigned char)message.ptr[message.len - 1])) --message.len;
    doc->deprecated = true;
    doc->deprecation = message;
}

OcamlAttachedDocs ocaml_lsp_attach_docs(StrView source, const OcamlDocEntry *entries, size_t entry_count,
                                         const OcamlDocItem *items, size_t item_count) {
    OcamlAttachedDocs out = {0};
    Str *comments = xcalloc(entry_count, sizeof *comments);
    PendingDocs *pending = xcalloc(item_count, sizeof *pending);
    bool seen_item = false;
    for (size_t k = 0; k < entry_count; ++k) {
        const OcamlDocEntry *entry = &entries[k];
        if (!entry->is_comment) {
            if (entry->last > entry->first) seen_item = true;
            continue;
        }
        comments[k] = ocaml_lsp_doc_comment(ocaml_lsp_node_text(entry->node, source));
        if (!comments[k].len) continue;
        const OcamlDocEntry *prev = k > 0 && !entries[k - 1].is_comment ? &entries[k - 1] : NULL;
        const OcamlDocEntry *next = k + 1 < entry_count && !entries[k + 1].is_comment ? &entries[k + 1] : NULL;
        bool after, same_line;
        const OcamlDocEntry *target = doc_target(prev, next, entry->node, &after, &same_line);
        const StrView doc = str_view(&comments[k]);
        if (target && target->last > target->first) {
            assign_doc(pending, items, target, entry->node, doc, after, same_line);
        } else if (!target && !seen_item && !out.preamble.len) {
            str_set(&out.preamble, doc);
        }
    }
    array_reserve(&out.items, item_count);
    for (size_t i = 0; i < item_count; ++i) {
        OcamlItemDoc doc = {0};
        append_doc(&doc.text, pending[i].pre);
        append_doc(&doc.text, pending[i].post);
        append_doc(&doc.text, pending[i].inline_doc.len ? pending[i].inline_doc : items[i].existing);
        if (!items[i].already_deprecated) find_deprecation(&doc);
        array_push(&out.items, doc);
    }
    for (size_t k = 0; k < entry_count; ++k) str_free(&comments[k]);
    free(comments);
    free(pending);
    return out;
}

void ocaml_lsp_attached_docs_free(OcamlAttachedDocs *docs) {
    for (size_t i = 0; i < docs->items.len; ++i) str_free(&docs->items.items[i].text);
    array_free(&docs->items);
    str_free(&docs->preamble);
}
