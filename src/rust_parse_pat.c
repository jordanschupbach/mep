// Or-pattern grammar ported from rustc_parse/src/parser/pat.rs (MIT OR Apache-2.0).
#include "rust_parse_pat.h"

void* rust_parse_or_pattern(const RustParseOrOps* ops, void* context, bool* trailing) {
    RustParseOrSeparator leading = ops->separator(context, true);
    *trailing = leading == RUST_PAT_TRAILING_OR;
    void* first = ops->parse_alternative(context, true);
    if (!ops->has_separator(context)) {
        first = ops->recover_colon(context, first);
        if (leading != RUST_PAT_ATE_OR) return first;
        ops->append(context, first);
        return ops->finish(context);
    }
    ops->append(context, first);
    for (;;) {
        RustParseOrSeparator separator = ops->separator(context, false);
        if (separator == RUST_PAT_NO_OR) break;
        if (separator == RUST_PAT_TRAILING_OR) {
            *trailing = true;
            break;
        }
        ops->append(context, ops->parse_alternative(context, false));
    }
    return ops->finish(context);
}
