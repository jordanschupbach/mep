#ifndef MEP_CSHARP_GREEN_WALK_H
#define MEP_CSHARP_GREEN_WALK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline int cs_green_separated_count(int slots, bool separators) {
    return separators ? slots / 2 : slots / 2 + slots % 2;
}

static inline int cs_green_separated_index(int index, bool separator) {
    return index * 2 + (separator ? 1 : 0);
}

int cs_green_separated_range_end(int count, int slots);

typedef struct {
    int width;
    uint16_t flags;
} CsGreenMetadata;
CsGreenMetadata cs_green_merge_metadata(CsGreenMetadata parent, CsGreenMetadata child, uint16_t inherit_mask);
enum {
    CS_GREEN_NOT_MISSING = 1 << 0,
    CS_GREEN_DIAGNOSTICS = 1 << 1,
    CS_GREEN_STRUCTURED_TRIVIA = 1 << 2,
    CS_GREEN_DIRECTIVES = 1 << 3,
    CS_GREEN_SKIPPED_TEXT = 1 << 4,
    CS_GREEN_INHERIT_MASK = (1 << 5) - 1
};
uint16_t cs_green_node_flags(uint16_t kind, bool list, uint16_t inherited);
CsGreenMetadata cs_green_trivia_metadata(uint16_t kind, int text_width);
CsGreenMetadata cs_green_token_metadata(int text_width, bool missing, bool diagnostics,
                                        CsGreenMetadata leading, CsGreenMetadata trailing);

#ifdef __cplusplus
}
#endif

#endif
