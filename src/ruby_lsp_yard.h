#ifndef MEP_RUBY_LSP_YARD_H
#define MEP_RUBY_LSP_YARD_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
#include "base/cxx_fields.h"
#include "base/cxx_shim.h"
#define YARD_FIELD(cxx, c) cxx
#else
#define YARD_FIELD(cxx, c) c
#endif

typedef struct {
    YARD_FIELD(mep_cxx::StrField, Str) name, types, text;
} YardParam;
typedef struct {
    YARD_FIELD(mep_cxx::StrField, Str) hash, key, types, def, text;
} YardOption;
typedef struct {
    YARD_FIELD(mep_cxx::StrField, Str) types, text;
} YardTyped;
typedef struct {
    YARD_FIELD(mep_cxx::StrField, Str) title, code;
} YardExample;
typedef struct YardDoc YardDoc;
typedef struct {
    YARD_FIELD(mep_cxx::StrField, Str) signature;
    YardDoc *doc;
} YardOverload;

typedef YARD_FIELD(mep_cxx::ListField<YardParam>, ARRAY(YardParam)) YardParams;
typedef YARD_FIELD(mep_cxx::ListField<YardOption>, ARRAY(YardOption)) YardOptions;
typedef YARD_FIELD(mep_cxx::ListField<YardTyped>, ARRAY(YardTyped)) YardTypes;
typedef YARD_FIELD(mep_cxx::ListField<YardExample>, ARRAY(YardExample)) YardExamples;
typedef YARD_FIELD(mep_cxx::ListField<YardOverload>, ARRAY(YardOverload)) YardOverloads;
typedef YARD_FIELD(mep_cxx::ListField<mep_cxx::StrField>, ARRAY(Str)) YardStrings;

struct YardDoc {
    YARD_FIELD(mep_cxx::StrField, Str) text, yield;
    YardParams params, yieldparams;
    YardOptions options;
    YardTypes returns, raises, yieldreturn;
    YardExamples examples;
    YardOverloads overloads;
    YardStrings notes, see, todo;
    YARD_FIELD(mep_cxx::StrField, Str) deprecated, since, api, author, version;
    bool deprecated_tag, private_tag, abstract_tag;
#ifdef __cplusplus
    bool Empty() const;
    std::string Summary() const;
#endif
};

#undef YARD_FIELD

#ifdef __cplusplus
extern "C" {
#endif

YardDoc *ruby_yard_parse(const StrView *lines, size_t count);
void ruby_yard_free(YardDoc *doc);
bool ruby_yard_empty(const YardDoc *doc);
Str ruby_yard_summary(const YardDoc *doc);
Str ruby_yard_first_type(StrView types);
Str ruby_yard_markdown(const YardDoc *doc, StrView highlight);

#ifdef __cplusplus
}

inline bool YardDoc::Empty() const { return ruby_yard_empty(this); }

inline std::string YardDoc::Summary() const {
    Str summary = ruby_yard_summary(this);
    return mepc::take_std(summary);
}
#endif
#endif
