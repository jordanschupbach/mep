#ifndef MEP_RUBY_LSP_COMPLETION_H
#define MEP_RUBY_LSP_COMPLETION_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    StrList names;
    size_t start;
    bool found, relative;
} RubyRequireCompletion;

size_t ruby_completion_word_start(StrView line, size_t cursor);
size_t ruby_completion_repair_start(StrView line, size_t cursor);
RubyRequireCompletion ruby_completion_require(StrView line, size_t cursor, StrView path,
                                               const StrView *extra, size_t count);

typedef struct {
    StrView name, element;
    bool meta;
} RubyTypeName;

RubyTypeName ruby_parse_type_name(StrView text);
Str ruby_type_label(RubyTypeName type);

#ifdef __cplusplus
}
#endif
#endif
