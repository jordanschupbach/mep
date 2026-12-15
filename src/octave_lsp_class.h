#ifndef MEP_OCTAVE_LSP_CLASS_H
#define MEP_OCTAVE_LSP_CLASS_H

#include "octave_lsp_outline.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OctaveLspClassMethod {
    Str name, signature;
    int line;
    bool is_static;
} OctaveLspClassMethod;

typedef struct OctaveLspClassOutline {
    Str name;
    StrList supers, properties;
    ARRAY(OctaveLspClassMethod) methods;
    bool found;
    int line;
} OctaveLspClassOutline;

typedef struct OctaveLspClassLookup {
    const StrView *dirs;
    size_t dir_count;
    // Loads a cached class outline by file path. The outline remains valid during traversal.
    const OctaveLspClassOutline *(*load)(StrView path, void *context);
    void *context;
} OctaveLspClassLookup;

typedef struct OctaveLspClassHit {
    Str path, qualified, signature;
    int line;
    bool property, is_static;
} OctaveLspClassHit;

typedef struct OctaveLspClassItem {
    Str name, signature;
    bool is_static, property, in_package;
} OctaveLspClassItem;

typedef ARRAY(OctaveLspClassItem) OctaveLspClassItems;

void octave_lsp_class_outline(const OctaveLspOutlineInput *input, OctaveLspClassOutline *outline);
void octave_lsp_class_outline_free(OctaveLspClassOutline *outline);
const OctaveLspClassMethod *octave_lsp_class_method(const OctaveLspClassOutline *outline, StrView name,
                                                      bool constructors);
void octave_lsp_class_help(const OctaveLspClassOutline *outline, const StrView *lines, size_t count, Str *help);
void octave_lsp_class_signature(const OctaveLspClassOutline *outline, Str *out);
bool octave_lsp_class_find(const OctaveLspClassLookup *lookup, StrView class_name, StrView member, int depth,
                            OctaveLspClassHit *hit);
void octave_lsp_class_hit_free(OctaveLspClassHit *hit);
void octave_lsp_class_members(const OctaveLspClassLookup *lookup, StrView class_name, OctaveLspClassItems *items);
void octave_lsp_class_items_free(OctaveLspClassItems *items);

#ifdef __cplusplus
}
#endif
#endif
