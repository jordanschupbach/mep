#include "csharp_syntax_text.h"

#include <stdint.h>

void cs_syntax_utf16_to_utf8(const char16_t* text, size_t size, CsSyntaxTextSink sink, void* context) {
    char bytes[256];
    size_t used = 0;
    for (size_t i = 0; i < size; ++i) {
        uint32_t c = text[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < size && text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF) {
            c = 0x10000 + ((c - 0xD800) << 10) + (text[++i] - 0xDC00);
        } else if (c >= 0xD800 && c <= 0xDFFF) {
            c = 0xFFFD;
        }
        if (sizeof(bytes) - used < 4) {
            sink(context, bytes, used);
            used = 0;
        }
        if (c < 0x80) {
            bytes[used++] = (char)c;
        } else if (c < 0x800) {
            bytes[used++] = (char)(0xC0 | (c >> 6));
            bytes[used++] = (char)(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            bytes[used++] = (char)(0xE0 | (c >> 12));
            bytes[used++] = (char)(0x80 | ((c >> 6) & 0x3F));
            bytes[used++] = (char)(0x80 | (c & 0x3F));
        } else {
            bytes[used++] = (char)(0xF0 | (c >> 18));
            bytes[used++] = (char)(0x80 | ((c >> 12) & 0x3F));
            bytes[used++] = (char)(0x80 | ((c >> 6) & 0x3F));
            bytes[used++] = (char)(0x80 | (c & 0x3F));
        }
    }
    if (used) sink(context, bytes, used);
}

size_t cs_syntax_utf8_to_utf16(const char* text, size_t size, char16_t* out) {
    /* Match .NET UTF8Encoding: replace each maximal invalid subsequence once. */
    size_t i = 0;
    size_t used = 0;
    while (i < size) {
        const unsigned char lead = (unsigned char)text[i++];
        if (lead < 0x80) {
            out[used++] = lead;
            continue;
        }
        unsigned need;
        uint32_t c;
        unsigned char low = 0x80, high = 0xBF;
        if (lead >= 0xC2 && lead <= 0xDF) {
            need = 1;
            c = lead & 0x1F;
        } else if (lead >= 0xE0 && lead <= 0xEF) {
            need = 2;
            c = lead & 0x0F;
            if (lead == 0xE0) low = 0xA0;
            if (lead == 0xED) high = 0x9F;
        } else if (lead >= 0xF0 && lead <= 0xF4) {
            need = 3;
            c = lead & 0x07;
            if (lead == 0xF0) low = 0x90;
            if (lead == 0xF4) high = 0x8F;
        } else {
            out[used++] = 0xFFFD;
            continue;
        }
        while (need && i < size) {
            const unsigned char byte = (unsigned char)text[i];
            if (byte < low || byte > high) break;
            c = (c << 6) | (byte & 0x3F);
            ++i;
            --need;
            low = 0x80;
            high = 0xBF;
        }
        if (need) {
            out[used++] = 0xFFFD;
        } else if (c >= 0x10000) {
            c -= 0x10000;
            out[used++] = (char16_t)(0xD800 + (c >> 10));
            out[used++] = (char16_t)(0xDC00 + (c & 0x3FF));
        } else {
            out[used++] = (char16_t)c;
        }
    }
    return used;
}
