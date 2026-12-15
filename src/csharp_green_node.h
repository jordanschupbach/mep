#ifndef MEP_CSHARP_GREEN_NODE_H
#define MEP_CSHARP_GREEN_NODE_H

#include "csharp_syntax_arena.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <uchar.h>

enum { CS_GREEN_NODE, CS_GREEN_LIST, CS_GREEN_TOKEN, CS_GREEN_TRIVIA };

typedef struct {
    const char16_t* data;
    size_t size;
} CsGreenText;

#ifdef __cplusplus
namespace csharp {

/** A diagnostic offset is relative to the node start after leading trivia. */
struct SyntaxDiagnosticInfo {
    int offset = 0;
    int width = 0;
    ErrorCode code = ErrorCode::Void;
    uint8_t arg_count = 0;
    CsGreenText args[4]{};

    void SetArg(size_t index, Text value) { args[index] = {value.data(), value.size()}; }
    Text Arg(size_t index) const { return {args[index].data, args[index].size}; }
};

struct GreenNode {
    SyntaxKind kind;
    GreenType type;
#else
typedef struct CsGreenDiagnostic {
    int offset;
    int width;
    uint16_t code;
    uint8_t arg_count;
    CsGreenText args[4];
} CsGreenDiagnostic;

typedef struct CsGreenNode {
    uint16_t kind;
    uint8_t type;
#endif
    uint16_t flags;
    uint8_t bool_fields;
    int full_width;
    int slot_count;
#ifdef __cplusplus
    GreenNode** slots;
    SyntaxKind contextual_kind;
#else
    struct CsGreenNode** slots;
    uint16_t contextual_kind;
#endif
    CsGreenText text;
    CsGreenText value_text;
#ifdef __cplusplus
    GreenNode* leading;
    GreenNode* trailing;
    const LiteralValue* value;
    const SyntaxDiagnosticInfo* diags;
#else
    struct CsGreenNode* leading;
    struct CsGreenNode* trailing;
    const struct CsGreenLiteralValue* value;
    const struct CsGreenDiagnostic* diags;
#endif
    int diag_count;

#ifdef __cplusplus
    bool IsToken() const { return type == GreenType::Token; }
    bool IsTrivia() const { return type == GreenType::Trivia; }
    bool IsList() const { return type == GreenType::List; }
    bool IsNode() const { return type == GreenType::Node; }
    bool IsMissing() const { return (flags & kIsNotMissing) == 0; }
    bool ContainsDiagnostics() const { return (flags & kContainsDiagnostics) != 0; }
    bool ContainsSkippedText() const { return (flags & kContainsSkippedText) != 0; }
    bool ContainsStructuredTrivia() const { return (flags & kContainsStructuredTrivia) != 0; }
    bool ContainsDirectives() const { return (flags & kContainsDirectives) != 0; }
    bool IsStructuredTrivia() const;
    bool IsDirective() const;
    bool IsSkippedTokensTrivia() const { return kind == SyntaxKind::SkippedTokensTrivia; }

    int SlotCount() const { return slot_count; }
    GreenNode *GetSlot(int i) const { return i < slot_count ? slots[i] : nullptr; }

    /** @brief The token's own text, or the trivia's. */
    Text Text_() const { return {text.data, text.size}; }
    Text ValueText_() const { return {value_text.data, value_text.size}; }
    /** @brief Width without the leading trivia of the first token and the trailing trivia of the last. */
    int Width() const { return full_width - GetLeadingTriviaWidth() - GetTrailingTriviaWidth(); }
    int GetLeadingTriviaWidth() const;
    int GetTrailingTriviaWidth() const;
    /** @brief A token's leading (trailing) trivia; nullptr for anything else, as in Roslyn. */
    GreenNode *GetLeadingTrivia() const;
    GreenNode *GetTrailingTrivia() const;
    /** @brief The first / last token (or trivia leaf) below this node, missing ones included; nullptr if none. */
    const GreenNode *GetFirstTerminal() const;
    const GreenNode *GetLastTerminal() const;
    /** @brief The first / last token below this node (Roslyn's CSharpSyntaxNode.GetFirstToken / GetLastToken). */
    GreenNode *GetFirstToken() const;
    GreenNode *GetLastToken() const;
    GreenNode *GetLastNonmissingToken() const;
};

}  // namespace csharp
typedef csharp::GreenNode CsGreenNode;
typedef csharp::SyntaxDiagnosticInfo CsGreenDiagnostic;
extern "C" {
#else
} CsGreenNode;
#endif

const CsGreenNode* cs_green_terminal(const CsGreenNode* node, bool last, bool skip_missing);
int cs_green_trivia_width(const CsGreenNode* node, bool trailing);
bool cs_green_preorder(CsGreenNode* root, CsSyntaxBuilder* output);
bool cs_green_list_any(const CsGreenNode* list, uint16_t kind);
bool cs_green_builder_any(const CsSyntaxBuilder* builder, uint16_t kind);
bool cs_green_builder_add(CsSyntaxBuilder* builder, CsGreenNode* item);
bool cs_green_builder_add_range(CsSyntaxBuilder* builder, CsGreenNode* list, int offset, int end);
bool cs_green_builder_append(CsSyntaxBuilder* builder, const CsSyntaxBuilder* source);
bool cs_green_builder_list(CsSyntaxArena* arena, const CsSyntaxBuilder* builder, CsGreenNode** result);

CsGreenNode* cs_green_make_slots(CsSyntaxArena* arena, uint16_t kind, bool list,
                                 CsGreenNode* const* slots, int count);
CsGreenNode* cs_green_make_trivia(CsSyntaxArena* arena, uint16_t kind, CsGreenText text);
CsGreenNode* cs_green_space(void);
CsGreenNode* cs_green_make_comment(CsSyntaxArena* arena, CsGreenText text);
CsGreenNode* cs_green_default_token(CsSyntaxArena* arena, uint16_t kind, CsGreenNode* leading,
                                    CsGreenNode* trailing);
CsGreenNode* cs_green_missing_token(CsSyntaxArena* arena, uint16_t kind, CsGreenNode* leading,
                                    CsGreenNode* trailing);
CsGreenNode* cs_green_text_token(CsSyntaxArena* arena, uint16_t kind, CsGreenText text, CsGreenText value,
                                 CsGreenNode* leading, CsGreenNode* trailing);
CsGreenNode* cs_green_identifier(CsSyntaxArena* arena, uint16_t contextual_kind, CsGreenText text, CsGreenText value,
                                 CsGreenNode* leading, CsGreenNode* trailing);
CsGreenNode* cs_green_value_token(CsSyntaxArena* arena, uint16_t kind, CsGreenText text, CsGreenText value,
                                  const void* literal, CsGreenNode* leading, CsGreenNode* trailing);
CsGreenNode* cs_green_replace_trivia(CsSyntaxArena* arena, const CsGreenNode* token, CsGreenNode* trivia,
                                     bool trailing);
CsGreenNode* cs_green_replace_slot(CsSyntaxArena* arena, const CsGreenNode* node, int index, CsGreenNode* child,
                                   size_t diagnostic_size, size_t diagnostic_alignment);
CsGreenNode* cs_green_with_diagnostics(CsSyntaxArena* arena, const CsGreenNode* node, const void* records,
                                       int count, const void* extra, size_t record_size, size_t alignment);

#ifdef __cplusplus
}
#endif

#endif
