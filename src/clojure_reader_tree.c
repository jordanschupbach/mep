#include "clojure_reader_tree.h"

#include "base/map.h"

static bool chosen_feature(CljNodeView node) {
    return node.kind == CLJ_NODE_KEYWORD && node.ns.len == 0 &&
           (sv_eq_cstr(node.name, "clj") || sv_eq_cstr(node.name, "default"));
}

CljNodeIndices clj_effective_kids(const void *ctx, CljGetNode get, int index) {
    CljNodeIndices out = {0};
    CljNodeView parent = get(ctx, index);
    for (size_t i = 0; i < parent.count; i++) {
        int child = parent.kids[i];
        CljNodeView node = get(ctx, child);
        if (node.kind != CLJ_NODE_READ_COND && node.kind != CLJ_NODE_READ_COND_SPLICING) {
            array_push(&out, child);
            continue;
        }
        for (size_t j = 0; j + 1 < node.count; j += 2) {
            if (!chosen_feature(get(ctx, node.kids[j]))) continue;
            int selected = node.kids[j + 1];
            if (node.kind == CLJ_NODE_READ_COND) {
                array_push(&out, selected);
            } else {
                CljNodeView splice = get(ctx, selected);
                for (size_t k = 0; k < splice.count; k++) array_push(&out, splice.kids[k]);
            }
            break;
        }
    }
    return out;
}

bool clj_check_feature(const CljEntryHooks *hooks, int parent, int child) {
    CljNodeView cond = hooks->get(hooks->ctx, parent);
    if (cond.count % 2 == 0) return chosen_feature(hooks->get(hooks->ctx, cond.kids[cond.count - 2]));

    CljNodeView feature = hooks->get(hooks->ctx, child);
    Str message = {0};
    if (feature.kind == CLJ_NODE_KEYWORD) {
        if (feature.ns.len || (!sv_eq_cstr(feature.name, "else") && !sv_eq_cstr(feature.name, "none"))) return false;
        str_append_cstr(&message, "Feature name ");
        str_append(&message, feature.text);
        str_append_cstr(&message, " is reserved.");
    } else {
        Str printed = hooks->printed(hooks->ctx, child);
        StrView first = str_view(&printed);
        size_t newline = sv_find_char(first, '\n', 0);
        if (newline != SV_NPOS) first.len = newline;
        str_append_cstr(&message, "Feature should be a keyword: ");
        str_append(&message, first);
        str_free(&printed);
    }
    hooks->error(hooks->ctx, child, "read-cond", str_view(&message));
    str_free(&message);
    return true;
}

static Str canonical(const CljEntryHooks *hooks, int index) {
    CljNodeView node = hooks->get(hooks->ctx, index);
    Str out = {0};
    switch (node.kind) {
    case CLJ_NODE_ERROR:
    case CLJ_NODE_READ_EVAL:
    case CLJ_NODE_TAGGED:
    case CLJ_NODE_REGEX:
    case CLJ_NODE_FN:
        return out;
    case CLJ_NODE_SYMBOL:
    case CLJ_NODE_KEYWORD:
        str_push(&out, node.kind == CLJ_NODE_SYMBOL ? 's' : node.auto_resolve ? 'K' : 'k');
        str_append(&out, node.ns);
        str_push(&out, '/');
        str_append(&out, node.name);
        return out;
    case CLJ_NODE_STRING:
        str_push(&out, '"');
        str_append(&out, node.name);
        return out;
    case CLJ_NODE_NUMBER:
        if (node.text.len && node.text.ptr[0] == '+') {
            node.text.ptr++;
            node.text.len--;
        }
        if (node.text.len && node.text.ptr[node.text.len - 1] == 'N') node.text.len--;
        str_push(&out, 'n');
        str_append(&out, node.text);
        return out;
    default:
        break;
    }

    str_appendf(&out, "%d(", (int)node.kind);
    str_append(&out, node.text);
    CljNodeIndices kids = clj_effective_kids(hooks->ctx, hooks->get, index);
    for (size_t i = 0; i < kids.len; i++) {
        Str child = canonical(hooks, kids.items[i]);
        if (!child.len) {
            str_free(&out);
            array_free(&kids);
            return (Str){0};
        }
        str_append(&out, str_view(&child));
        str_push(&out, ' ');
        str_free(&child);
    }
    array_free(&kids);
    str_push(&out, ')');
    return out;
}

void clj_check_entries(const CljEntryHooks *hooks, int index) {
    CljNodeView node = hooks->get(hooks->ctx, index);
    CljNodeIndices kids = clj_effective_kids(hooks->ctx, hooks->get, index);
    size_t step = node.kind == CLJ_NODE_SET ? 1 : 2;
    if (kids.len % step != 0) {
        StrView message = node.kind == CLJ_NODE_NS_MAP
            ? SV_LIT("Namespaced map literal must contain an even number of forms")
            : SV_LIT("Map literal must contain an even number of forms");
        hooks->error(hooks->ctx, index, "odd-map", message);
        array_free(&kids);
        return;
    }

    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    for (size_t i = 0; i < kids.len; i += step) {
        int index_key = kids.items[i];
        Str key = canonical(hooks, index_key);
        if (!key.len) continue;
        if (node.kind == CLJ_NODE_NS_MAP) {
            CljNodeView part = hooks->get(hooks->ctx, index_key);
            if ((part.kind == CLJ_NODE_KEYWORD || part.kind == CLJ_NODE_SYMBOL) && !part.auto_resolve) {
                if (sv_eq_cstr(part.ns, "_")) str_append_cstr(&key, "|_");
                else if (!part.ns.len) {
                    str_push(&key, '|');
                    str_append(&key, node.ns);
                }
            }
        }
        bool added;
        strmap_put(&seen, str_view(&key), &added);
        str_free(&key);
        if (!added) {
            Str printed = hooks->printed(hooks->ctx, index_key);
            Str message = str_from_cstr("Duplicate key: ");
            str_append(&message, str_view(&printed));
            hooks->error(hooks->ctx, index_key, "duplicate-key", str_view(&message));
            str_free(&printed);
            str_free(&message);
        }
    }
    strmap_free(&seen);
    array_free(&kids);
}
