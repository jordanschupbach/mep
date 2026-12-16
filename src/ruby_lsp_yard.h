#ifndef MEP_RUBY_LSP_YARD_H
#define MEP_RUBY_LSP_YARD_H

#include "base/array.h"
#include "base/str.h"



typedef struct {
    Str name, types, text;
} YardParam;
typedef struct {
    Str hash, key, types, def, text;
} YardOption;
typedef struct {
    Str types, text;
} YardTyped;
typedef struct {
    Str title, code;
} YardExample;
typedef struct YardDoc YardDoc;
typedef struct {
    Str signature;
    YardDoc *doc;
} YardOverload;

typedef ARRAY(YardParam) YardParams;
typedef ARRAY(YardOption) YardOptions;
typedef ARRAY(YardTyped) YardTypes;
typedef ARRAY(YardExample) YardExamples;
typedef ARRAY(YardOverload) YardOverloads;
typedef ARRAY(Str) YardStrings;

struct YardDoc {
    Str text, yield;
    YardParams params, yieldparams;
    YardOptions options;
    YardTypes returns, raises, yieldreturn;
    YardExamples examples;
    YardOverloads overloads;
    YardStrings notes, see, todo;
    Str deprecated, since, api, author, version;
    bool deprecated_tag, private_tag, abstract_tag;
};


YardDoc *ruby_yard_parse(const StrView *lines, size_t count);
void ruby_yard_free(YardDoc *doc);
bool ruby_yard_empty(const YardDoc *doc);
Str ruby_yard_summary(const YardDoc *doc);
Str ruby_yard_first_type(StrView types);
Str ruby_yard_markdown(const YardDoc *doc, StrView highlight);

#endif
