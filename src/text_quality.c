#include "text_quality.h"

TextQuality text_quality_measure(StrView text) {
    TextQuality q = {0, 0, 0, 0};
    bool seen[256] = {false};
    for (size_t i = 0; i < text.len; i++) {
        const unsigned char c = (unsigned char)text.ptr[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v') continue;
        ++q.chars;
        if (!seen[c]) {
            seen[c] = true;
            ++q.distinct;
        }
        if (c >= '0' && c <= '9') ++q.digits;
        if (c >= 0x80) ++q.nonascii;
    }
    return q;
}

bool text_quality_degenerate(const TextQuality *q) {
    return q->chars >= TEXT_QUALITY_MIN_CHARS && q->distinct <= TEXT_QUALITY_MAX_DISTINCT && q->digits * 4 < q->chars &&
           q->nonascii == 0;
}
