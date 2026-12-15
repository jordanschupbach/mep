#include "rust_format_reorder_core.h"

#include "base/sort.h"

enum { REORDER_OTHER, REORDER_EXTERN, REORDER_MOD, REORDER_USE };

static uint8_t reorder_kind(RustFormatReorderItem item) {
    if (item.macro_use || item.skip) return REORDER_OTHER;
    switch (item.kind) {
    case RUST_AST_ITEM_ExternCrate: return REORDER_EXTERN;
    case RUST_AST_ITEM_Mod: return item.module_declaration ? REORDER_MOD : REORDER_OTHER;
    case RUST_AST_ITEM_Use: return REORDER_USE;
    default: return REORDER_OTHER;
    }
}

static bool same_line_group(StrView source, uint32_t previous_end, uint32_t current_start) {
    if (current_start <= previous_end) return true;
    size_t newline = sv_find_char(source, '\n', previous_end);
    if (newline == SV_NPOS || newline >= current_start) return true;
    return sv_find_char(source, '\n', newline + 1) >= current_start;
}

void rust_format_reorder_items(size_t count, StrView source, bool imports, bool modules,
                                const RustFormatReorderOps* ops, void* context) {
    size_t first = 0;
    while (first < count) {
        uint8_t kind = reorder_kind(ops->item(context, first));
        bool reorder = kind == REORDER_MOD ? modules : imports && kind != REORDER_OTHER;
        if (!reorder) {
            ops->visit(context, first++);
            continue;
        }

        RustFormatReorderRange range = ops->range(context, first);
        size_t end = first + 1;
        for (; end < count; ++end) {
            if (reorder_kind(ops->item(context, end)) != kind) break;
            RustFormatReorderRange next = ops->range(context, end);
            if (!same_line_group(source, range.hi, next.lo)) break;
            range.hi = next.hi;
        }
        ops->rewrite(context, first, end, range);
        first = end;
    }
}

bool rust_format_prepare_uses(size_t count, size_t width, const RustFormatReorderUses* ops,
                              void* context, size_t* failed_width) {
    size_t normalized = 0;
    for (size_t i = 0; i < count; ++i) {
        if (ops->normalize(context, i)) ++normalized;
    }
    ops->attach_comments(context, normalized);
    ops->sort(context);

    const size_t prefix = sizeof("use ") - 1;
    if (width < prefix) {
        *failed_width = width;
        return false;
    }
    width -= prefix;
    if (!width) {
        *failed_width = width;
        return false;
    }
    --width; /* Reserve the final semicolon. */
    for (size_t i = 0; i < normalized; ++i) ops->rewrite(context, i, width, prefix);
    return true;
}

enum { CHUNK_UNDERSCORE, CHUNK_TEXT, CHUNK_NUMBER };

typedef struct {
    StrView source;
    size_t value, zeros;
    uint8_t kind;
} VersionChunk;

static bool ascii_digit(unsigned char c) { return c >= '0' && c <= '9'; }

static size_t char_width(unsigned char first) {
    if (first < 0x80) return 1;
    if (first >= 0xf0) return 4;
    return first >= 0xe0 ? 3 : 2;
}

static bool next_chunk(StrView* remaining, VersionChunk* chunk) {
    if (!remaining->len) return false;
    unsigned char first = (unsigned char)remaining->ptr[0];
    *chunk = (VersionChunk){0};
    if (first == '_') {
        *remaining = sv_tail(*remaining, 1);
        chunk->kind = CHUNK_UNDERSCORE;
        return true;
    }

    size_t end = char_width(first);
    if (ascii_digit(first)) {
        while (end < remaining->len && ascii_digit((unsigned char)remaining->ptr[end])) ++end;
        chunk->kind = CHUNK_NUMBER;
    } else {
        while (end < remaining->len) {
            unsigned char c = (unsigned char)remaining->ptr[end];
            if (c == '_' || ascii_digit(c)) break;
            end += char_width(c);
        }
        chunk->kind = CHUNK_TEXT;
    }

    chunk->source = sv_sub(*remaining, 0, end);
    *remaining = sv_tail(*remaining, end);
    if (chunk->kind != CHUNK_NUMBER) return true;

    while (chunk->zeros < end && chunk->source.ptr[chunk->zeros] == '0') ++chunk->zeros;
    for (size_t i = chunk->zeros; i < end; ++i) {
        size_t digit = (size_t)(chunk->source.ptr[i] - '0');
        if (chunk->value > (SIZE_MAX - digit) / 10) {
            /* The original iterator ends permanently on overflow. */
            remaining->len = 0;
            return false;
        }
        chunk->value = chunk->value * 10 + digit;
    }
    return true;
}

int rust_format_version_compare(StrView left, StrView right) {
    int zeros = 0;
    for (;;) {
        VersionChunk a, b;
        bool have_a = next_chunk(&left, &a);
        bool have_b = next_chunk(&right, &b);
        if (have_a != have_b) return have_a ? 1 : -1;
        if (!have_a) return zeros;

        if (a.kind == CHUNK_UNDERSCORE || b.kind == CHUNK_UNDERSCORE) {
            if (a.kind != b.kind) return a.kind == CHUNK_UNDERSCORE ? -1 : 1;
        } else if (a.kind == CHUNK_NUMBER && b.kind == CHUNK_NUMBER) {
            if (a.value != b.value) return a.value < b.value ? -1 : 1;
            if (!zeros && a.zeros != b.zeros) zeros = a.zeros > b.zeros ? -1 : 1;
        } else {
            int cmp = sv_cmp(a.source, b.source);
            if (cmp) return cmp < 0 ? -1 : 1;
        }
    }
}

static int compare_name(StrView a, StrView b, bool version) {
    if (version) return rust_format_version_compare(a, b);
    int cmp = sv_cmp(a, b);
    return (cmp > 0) - (cmp < 0);
}

int rust_format_compare_declarations(RustFormatDeclName a, RustFormatDeclName b, bool version) {
    StrView left = a.aliased ? a.original : a.name;
    StrView right = b.aliased ? b.original : b.name;
    int cmp = compare_name(left, right, version);
    if (cmp) return cmp;
    if (a.aliased != b.aliased) return a.aliased ? 1 : -1;
    return a.aliased ? compare_name(a.name, b.name, version) : 0;
}

typedef struct {
    RustFormatIndexCompare compare;
    const void* context;
} IndexSortContext;

static int compare_index_elements(const void* left, const void* right, void* opaque) {
    const IndexSortContext* ctx = opaque;
    return ctx->compare(ctx->context, *(const size_t*)left, *(const size_t*)right);
}

void rust_format_sort_indices(size_t* order, size_t count, RustFormatIndexCompare compare, const void* context) {
    for (size_t i = 0; i < count; ++i) order[i] = i;
    if (count > 20) {
        IndexSortContext ctx = {compare, context};
        sort_stable(order, count, sizeof(*order), compare_index_elements, &ctx);
        return;
    }

    /* Match rustfmt's insertion-sort comparisons for short runs. */
    for (size_t i = 1; i < count; ++i) {
        if (compare(context, order[i], order[i - 1]) >= 0) continue;
        size_t index = order[i];
        size_t j = i;
        do {
            order[j] = order[j - 1];
            --j;
        } while (j && compare(context, index, order[j - 1]) < 0);
        order[j] = index;
    }
}
