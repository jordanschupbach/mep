#ifndef MEP_CSHARP_TEXT_SPAN_H
#define MEP_CSHARP_TEXT_SPAN_H

typedef struct CsTextSpan {
#ifdef __cplusplus
    int start = 0;
    int end = 0;
    int Length() const { return end - start; }
    bool Contains(int pos) const { return pos >= start && pos < end; }
    bool IntersectsOrTouches(int pos) const { return pos >= start && pos <= end; }
#else
    int start;
    int end;
#endif
} CsTextSpan;

#endif
