#include "base64.h"

void base64_encode(Str *out, const unsigned char *data, size_t len) {
    static const char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    str_reserve(out, out->len + (len + 2) / 3 * 4);
    size_t i = 0;
    for (; i + 2 < len; i += 3) {
        const unsigned int n = ((unsigned int)data[i] << 16) | ((unsigned int)data[i + 1] << 8) | (unsigned int)data[i + 2];
        str_push(out, kTable[(n >> 18) & 0x3F]);
        str_push(out, kTable[(n >> 12) & 0x3F]);
        str_push(out, kTable[(n >> 6) & 0x3F]);
        str_push(out, kTable[n & 0x3F]);
    }
    const size_t rem = len - i;
    if (rem == 1) {
        const unsigned int n = (unsigned int)data[i] << 16;
        str_push(out, kTable[(n >> 18) & 0x3F]);
        str_push(out, kTable[(n >> 12) & 0x3F]);
        str_append_cstr(out, "==");
    } else if (rem == 2) {
        const unsigned int n = ((unsigned int)data[i] << 16) | ((unsigned int)data[i + 1] << 8);
        str_push(out, kTable[(n >> 18) & 0x3F]);
        str_push(out, kTable[(n >> 12) & 0x3F]);
        str_push(out, kTable[(n >> 6) & 0x3F]);
        str_push(out, '=');
    }
}
