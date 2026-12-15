// Attribute grammar ported from rustc_parse/src/parser/attr.rs (MIT OR Apache-2.0).
#include "rust_parse_attr.h"
#include "rust_lex_scan.h"

bool rust_parse_attribute(const RustParseAttrOps* ops, void* parser, void* attribute) {
    ops->eat(parser, RUST_TOK_Pound);
    bool inner = ops->eat(parser, RUST_TOK_Bang);
    ops->expect(parser, RUST_TOK_OpenBracket);
    ops->parse_item(parser, attribute);
    ops->expect(parser, RUST_TOK_CloseBracket);
    return inner;
}

bool rust_parse_attribute_item(const RustParseAttrOps* ops, void* parser, void* attribute,
                               RustParseAttrSpan* safety_span) {
    bool unsafe = ops->eat_keyword(parser, RUST_KW_Unsafe);
    if (unsafe) {
        *safety_span = ops->previous_span(parser);
        ops->expect(parser, RUST_TOK_OpenParen);
    }
    ops->parse_path(parser, attribute);
    ops->parse_args(parser, attribute);
    if (unsafe) ops->expect(parser, RUST_TOK_CloseParen);
    return unsafe;
}

const char* rust_parse_forbidden_inner_attribute(bool after_doc, bool after_attribute) {
    if (after_doc) return "an inner attribute is not permitted following an outer doc comment";
    if (after_attribute) return "an inner attribute is not permitted following an outer attribute";
    return "an inner attribute is not permitted in this context";
}

void rust_parse_attribute_list(const RustParseAttrListOps* ops, void* parser, void* list, bool inner) {
    bool kept = false;
    bool just_doc = false;
    for (;;) {
        if (ops->check_pound(parser) && (!inner || ops->next_is_bang(parser))) {
            RustParseInnerPolicy mode = RUST_ATTR_FORBIDDEN;
            if (inner) mode = RUST_ATTR_PERMITTED;
            else if (kept) mode = just_doc ? RUST_ATTR_AFTER_OUTER_DOC : RUST_ATTR_AFTER_OUTER_ATTRIBUTE;
            kept |= ops->append_attribute(parser, list, mode);
            just_doc = false;
            continue;
        }
        uint8_t doc = ops->doc_style(parser);
        if (doc == RAW_DOC_NONE || (inner && doc != RAW_DOC_INNER)) return;
        ops->append_doc(parser, list, inner, !inner && doc != RAW_DOC_OUTER ? "expected outer doc comment" : NULL);
        kept = true;
        just_doc = true;
    }
}
