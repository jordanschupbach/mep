#ifndef RUST_LSP_INDEX_SCAN_H
#define RUST_LSP_INDEX_SCAN_H

#include "rust_lex_stream.h"
#include "base/str.h"
#include "base/map.h"
#include "base/array.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    RUST_INDEX_Module, RUST_INDEX_Struct, RUST_INDEX_Enum, RUST_INDEX_Union, RUST_INDEX_Trait,
    RUST_INDEX_Impl, RUST_INDEX_Fn, RUST_INDEX_Method, RUST_INDEX_AssocFn, RUST_INDEX_Const,
    RUST_INDEX_Static, RUST_INDEX_TypeAlias, RUST_INDEX_AssocType, RUST_INDEX_AssocConst,
    RUST_INDEX_Macro, RUST_INDEX_Field, RUST_INDEX_Variant,
};

const char* rust_index_kind_name(unsigned kind);
/* Output must have room for size bytes. The returned length excludes a terminator. */
size_t rust_index_collapse(const char* src, size_t size, char* output);

size_t rust_index_skip_angles(const RustLexStreamToken* tokens, size_t start, size_t end);
size_t rust_index_to_semi(const RustLexStreamToken* tokens, size_t start, size_t end);
size_t rust_index_to_body(const RustLexStreamToken* tokens, size_t start, size_t end, bool paren);
typedef void (*RustIndexRangeSink)(void* context, size_t start, size_t end);
void rust_index_split_commas(const RustLexStreamToken* tokens, size_t start, size_t end,
                            RustIndexRangeSink sink, void* context);

/* Returns an owned string. Release it with str_free. */
Str rust_index_documentation(const StrView* lines, size_t count);

typedef struct {
    const RustLexStreamToken* tokens;
    size_t count; /* Excludes the final EOF. */
    StrView text;
} RustIndexTokens;

typedef struct {
    StrMap aliases; /* Values are owned Str records. */
    StrList globs;
} RustIndexImports;

void rust_index_imports_init(RustIndexImports* imports);
void rust_index_imports_free(RustIndexImports* imports);
void rust_index_imports_add(RustIndexImports* imports, RustIndexTokens source, size_t start, size_t end);
StrView rust_index_type_head(RustIndexTokens source, size_t start, size_t end);
StrList rust_index_generic_names(RustIndexTokens source, size_t start, size_t end);

typedef struct { Str name, type, text; } RustIndexParameter;
typedef ARRAY(RustIndexParameter) RustIndexParameterList;
typedef struct { RustIndexParameterList entries; bool has_self; } RustIndexParameters;
RustIndexParameters rust_index_parameters(RustIndexTokens source, size_t start, size_t end);
void rust_index_parameters_free(RustIndexParameters* parameters);

typedef struct {
    size_t name, start, end;
    bool is_pub;
    Str type, signature, documentation;
} RustIndexMember;
typedef ARRAY(RustIndexMember) RustIndexMemberList;
RustIndexMemberList rust_index_members(RustIndexTokens source, size_t start, size_t end, bool variants);
void rust_index_members_free(RustIndexMemberList* members);
size_t rust_index_skip_visibility(RustIndexTokens source, size_t start, size_t end, bool* is_pub);

typedef struct {
    size_t name, generics_start, generics_end;
    size_t params_start, params_end, return_start, return_end;
    size_t body, last, next;
    uint32_t signature_end;
    unsigned kind;
    bool braced;
} RustIndexDeclaration;

typedef enum { RUST_INDEX_NOT_DECL, RUST_INDEX_INCOMPLETE_DECL, RUST_INDEX_DECL } RustIndexDeclStatus;
RustIndexDeclStatus rust_index_named_decl(RustIndexTokens source, size_t start, size_t end,
                                         RustIndexDeclaration* declaration);
size_t rust_index_skip_qualifiers(RustIndexTokens source, size_t start, bool* foreign_block);

enum { RUST_INDEX_SKIP = RUST_INDEX_Variant + 1, RUST_INDEX_USE };
typedef struct {
    unsigned kind;
    size_t name, body, last;
    size_t generics_start, generics_end;
    size_t type_start, type_end;
    size_t signature_end;
    StrView self_name, trait_name;
    bool braced;
} RustIndexOtherDeclaration;

RustIndexOtherDeclaration rust_index_other_decl(RustIndexTokens source, size_t start, size_t end);

typedef struct {
    unsigned kind;
    Str name, owner, trait, module, signature, doc, type;
    RustIndexParameters params;
    StrList generics;
    bool is_pub;
    int line, col, start_line, end_line, depth;
} RustIndexedItem;

typedef ARRAY(RustIndexedItem) RustIndexedItems;

typedef struct {
    Str path, crate, module, module_doc;
    RustIndexedItems items;
    RustIndexImports imports;
} RustIndexedFile;

bool rust_index_extract_file(StrView text, StrView path, StrView crate, StrView module, RustIndexedFile* file);
void rust_index_file_free(RustIndexedFile* file);

#ifdef __cplusplus
}
#endif

#endif
