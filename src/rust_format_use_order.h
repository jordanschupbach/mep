#ifndef RUST_FORMAT_USE_ORDER_H
#define RUST_FORMAT_USE_ORDER_H

#include "base/str.h"
#include "rust_format_shape.h"
#include "rust_format_list_layout.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { RUST_USE_IDENT, RUST_USE_SELF, RUST_USE_SUPER, RUST_USE_CRATE, RUST_USE_GLOB, RUST_USE_LIST };

typedef struct {
    StrView ident, alias;
    const void* list;
    size_t count;
    uint8_t tag, edition;
    bool modern;
} RustFormatUseSegment;

typedef struct { const void* path; size_t count; } RustFormatUsePath;
typedef struct {
    RustFormatUseSegment (*segment)(const void* path, size_t index);
    RustFormatUsePath (*tree)(const void* list, size_t index);
} RustFormatUseOrder;

int rust_format_compare_use_segment(RustFormatUseSegment a, RustFormatUseSegment b,
                                    const RustFormatUseOrder* order);
int rust_format_compare_use_path(RustFormatUsePath a, RustFormatUsePath b, const RustFormatUseOrder* order);

bool rust_format_equal_use_segment(RustFormatUseSegment a, RustFormatUseSegment b,
                                   const RustFormatUseOrder* order);
bool rust_format_equal_use_path(RustFormatUsePath a, RustFormatUsePath b, const RustFormatUseOrder* order);
typedef bool (*RustFormatUseEqualAt)(const void* context, size_t left, size_t right);
typedef void (*RustFormatUseMove)(void* context, size_t to, size_t from);
size_t rust_format_dedup_uses(size_t count, RustFormatUseEqualAt equal, RustFormatUseMove move, void* context);
typedef struct {
    bool (*has_comments)(const void* context, size_t index);
    bool (*rewrite)(void* context, size_t index, RustFormatShape shape, bool defer_error);
    bool (*nested)(const void* context, size_t index);
    RustFormatListMeasureAt measure;
} RustFormatNestedUseOps;
typedef struct {
    RustFormatShape shape;
    size_t width;
    uint8_t tactic;
    bool nested;
} RustFormatNestedUseLayout;
bool rust_format_prepare_nested_uses(RustFormatShape outer, size_t max_width, size_t tab_spaces, size_t count,
                                     const RustFormatNestedUseOps* ops, void* context,
                                     RustFormatNestedUseLayout* out);

uint8_t rust_format_use_name_tag(StrView name);
enum { RUST_USE_ALIAS_NONE, RUST_USE_ALIAS_UNDERSCORE, RUST_USE_ALIAS_EXPLICIT };
uint8_t rust_format_use_alias_action(StrView imported, StrView renamed);
enum { RUST_USE_KEEP, RUST_USE_CLEAR, RUST_USE_DROP_LAST, RUST_USE_MOVE_ALIAS,
       RUST_USE_FLATTEN_LIST, RUST_USE_NORMALIZE_LIST };
uint8_t rust_format_use_normalize(RustFormatUseSegment last, const RustFormatUseSegment* previous,
                                  bool has_attrs, bool has_visibility, bool sole_self, bool sole_comment);

void rust_format_spell_use_segment(Str* out, RustFormatUseSegment segment, const RustFormatUseOrder* order);
void rust_format_spell_use_path(Str* out, RustFormatUsePath path, const RustFormatUseOrder* order);

enum { RUST_USE_RENDER_OK, RUST_USE_RENDER_WIDTH, RUST_USE_RENDER_NESTED, RUST_USE_RENDER_INVALID };
typedef bool (*RustFormatUseNested)(void* context, const void* list, RustFormatShape shape, Str* out);
uint8_t rust_format_render_use_path(Str* out, RustFormatUsePath path, const RustFormatUseOrder* order,
                                    RustFormatShape* shape, RustFormatUseNested nested, void* context);
void rust_format_wrap_use_list(Str* out, StrView body, StrView inner_indent, StrView outer_indent,
                               size_t width, bool vertical);

void rust_format_spell_use_statement(Str* out, StrView visibility, StrView path);
bool rust_format_inline_use_attribute(size_t count, bool doc, size_t width, StrView attrs, StrView statement);

typedef struct {
    void (*missing)(void* context, uint32_t end, bool indent);
    void (*trim_removed_newline)(void* context);
    void (*emit)(void* context, StrView text);
    void (*advance)(void* context, uint32_t end);
} RustFormatUseVisitor;
void rust_format_visit_use(uint32_t lo, uint32_t hi, uint32_t previous, StrView gap, StrView rewritten,
                           const RustFormatUseVisitor* visitor, void* context);

#ifdef __cplusplus
}
#endif

#endif
