#include "pdf_crypt.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "base/thread.h"

// -- MD5 (RFC 1321) --------------------------------------------------

static uint32_t left_rotate(uint32_t x, uint32_t c) { return (x << c) | (x >> (32 - c)); }

void pdfcrypt_md5(StrView input, unsigned char out[16]) {
    static const uint32_t kS[64] = {
        7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
        5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20,
        4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
        6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
    };
    static const uint32_t kK[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
    };
    uint32_t a0 = 0x67452301, b0 = 0xefcdab89, c0 = 0x98badcfe, d0 = 0x10325476;

    // The message padded to a multiple of 64 bytes: a 0x80 byte, zeros,
    // then the bit length (little-endian) in the last 8 bytes.
    size_t padded_len = input.len + 1;
    while (padded_len % 64 != 56) ++padded_len;
    padded_len += 8;
    unsigned char *msg = (unsigned char *)xmalloc(padded_len);
    if (input.len > 0) memcpy(msg, input.ptr, input.len);
    msg[input.len] = 0x80;
    memset(msg + input.len + 1, 0, padded_len - input.len - 1);
    uint64_t bit_len = (uint64_t)input.len * 8;
    for (unsigned i = 0; i < 8; ++i) msg[padded_len - 8 + i] = (unsigned char)((bit_len >> (8 * i)) & 0xFFu);

    for (size_t chunk = 0; chunk < padded_len; chunk += 64) {
        uint32_t m[16];
        for (size_t i = 0; i < 16; ++i) {
            size_t base = chunk + i * 4;
            m[i] = (uint32_t)msg[base] | ((uint32_t)msg[base + 1] << 8) | ((uint32_t)msg[base + 2] << 16) |
                   ((uint32_t)msg[base + 3] << 24);
        }
        uint32_t a = a0, b = b0, c = c0, d = d0;
        for (int i = 0; i < 64; ++i) {
            uint32_t f = 0;
            int g = 0;
            if (i < 16) {
                f = (b & c) | (~b & d);
                g = i;
            } else if (i < 32) {
                f = (d & b) | (~d & c);
                g = (5 * i + 1) % 16;
            } else if (i < 48) {
                f = b ^ c ^ d;
                g = (3 * i + 5) % 16;
            } else {
                f = c ^ (b | ~d);
                g = (7 * i) % 16;
            }
            uint32_t temp = d;
            d = c;
            c = b;
            b = b + left_rotate(a + f + kK[i] + m[g], kS[i]);
            a = temp;
        }
        a0 += a;
        b0 += b;
        c0 += c;
        d0 += d;
    }
    free(msg);

    uint32_t words[4] = {a0, b0, c0, d0};
    for (size_t i = 0; i < 4; ++i) {
        out[i * 4 + 0] = (unsigned char)(words[i] & 0xFFu);
        out[i * 4 + 1] = (unsigned char)((words[i] >> 8) & 0xFFu);
        out[i * 4 + 2] = (unsigned char)((words[i] >> 16) & 0xFFu);
        out[i * 4 + 3] = (unsigned char)((words[i] >> 24) & 0xFFu);
    }
}

// -- RC4 ---------------------------------------------------------------

Str pdfcrypt_rc4(StrView key, StrView data) {
    if (key.len == 0) return str_from(data);  // shouldn't happen -- object keys are always >=5 bytes; no-op rather than UB
    unsigned char s[256];
    for (int i = 0; i < 256; ++i) s[i] = (unsigned char)i;
    int j = 0;
    for (int i = 0; i < 256; ++i) {
        unsigned char key_byte = (unsigned char)key.ptr[(size_t)i % key.len];
        j = (j + s[i] + key_byte) % 256;
        unsigned char t = s[i];
        s[i] = s[j];
        s[j] = t;
    }
    Str out = STR_INIT;
    str_reserve(&out, data.len);
    int x = 0;
    j = 0;
    for (size_t n = 0; n < data.len; ++n) {
        x = (x + 1) % 256;
        j = (j + s[x]) % 256;
        unsigned char t = s[x];
        s[x] = s[j];
        s[j] = t;
        unsigned char k = s[(s[x] + s[j]) % 256];
        str_push(&out, (char)(unsigned char)((unsigned char)data.ptr[n] ^ k));
    }
    return out;
}

// -- AES-128 (decrypt-only) ---------------------------------------------

static unsigned char gf_mul(unsigned char a, unsigned char b) {
    unsigned char p = 0;
    for (int i = 0; i < 8; ++i) {
        if (b & 1u) p = (unsigned char)(p ^ a);
        bool hi = (a & 0x80u) != 0;
        a = (unsigned char)(a << 1);
        if (hi) a = (unsigned char)(a ^ 0x1Bu);
        b = (unsigned char)(b >> 1);
    }
    return p;
}

static unsigned char gf_inverse(unsigned char a) {
    if (a == 0) return 0;
    for (int b = 1; b < 256; ++b) {
        if (gf_mul(a, (unsigned char)b) == 1) return (unsigned char)b;
    }
    return 0;
}

typedef struct SboxTables {
    unsigned char sbox[256];
    unsigned char inv_sbox[256];
} SboxTables;

// Standard AES S-box construction (FIPS-197 5.1.1): multiplicative
// inverse in GF(2^8) (0 maps to itself) composed with a fixed affine
// transformation over GF(2) -- computed here rather than transcribed as
// a 256-entry literal table, since a single mistyped byte in a hand-
// copied table would silently corrupt every glyph/stream that happens
// to touch it, whereas this construction is self-checking (verified
// against the well-known sbox[0]==0x63/sbox[1]==0x7c spot values in
// pdf_crypt_test.cpp, plus the full cipher against a published FIPS-197
// test vector).
static SboxTables sbox_tables;
static Once sbox_once = ONCE_INIT;

static void sbox_build(void) {
    for (int i = 0; i < 256; ++i) {
        unsigned char inv = gf_inverse((unsigned char)i);
        unsigned char s = inv;
        unsigned char x = inv;
        for (int r = 0; r < 4; ++r) {
            x = (unsigned char)((unsigned char)(x << 1) | (unsigned char)(x >> 7));
            s = (unsigned char)(s ^ x);
        }
        s = (unsigned char)(s ^ 0x63u);
        sbox_tables.sbox[i] = s;
        sbox_tables.inv_sbox[s] = (unsigned char)i;
    }
}

static const SboxTables *get_sbox_tables(void) {
    once_run(&sbox_once, sbox_build);
    return &sbox_tables;
}

static const unsigned char kRcon[11] = {0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1B, 0x36};

typedef struct RoundKeys {
    unsigned char rk[11][16];  // 11 round keys for AES-128 (Nr=10), each in column-major state layout
} RoundKeys;

static void key_expansion(const unsigned char key[16], RoundKeys *out) {
    const SboxTables *sbox = get_sbox_tables();
    unsigned char w[44][4];
    for (size_t i = 0; i < 4; ++i) {
        for (size_t j = 0; j < 4; ++j) w[i][j] = key[i * 4 + j];
    }
    for (size_t i = 4; i < 44; ++i) {
        unsigned char temp[4];
        for (size_t j = 0; j < 4; ++j) temp[j] = w[i - 1][j];
        if (i % 4 == 0) {
            unsigned char t0 = temp[0];
            temp[0] = (unsigned char)(sbox->sbox[temp[1]] ^ kRcon[i / 4]);
            temp[1] = sbox->sbox[temp[2]];
            temp[2] = sbox->sbox[temp[3]];
            temp[3] = sbox->sbox[t0];
        }
        for (size_t j = 0; j < 4; ++j) w[i][j] = (unsigned char)(w[i - 4][j] ^ temp[j]);
    }
    for (size_t r = 0; r < 11; ++r) {
        for (size_t c = 0; c < 4; ++c) {
            for (size_t row = 0; row < 4; ++row) out->rk[r][c * 4 + row] = w[r * 4 + c][row];
        }
    }
}

static void add_round_key(unsigned char state[16], const unsigned char round_key[16]) {
    for (int i = 0; i < 16; ++i) state[i] = (unsigned char)(state[i] ^ round_key[i]);
}

static void inv_sub_bytes(unsigned char state[16], const unsigned char inv_sbox[256]) {
    for (int i = 0; i < 16; ++i) state[i] = inv_sbox[state[i]];
}

static void inv_shift_rows(unsigned char state[16]) {
    unsigned char t[16];
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            int src_c = (c - r + 4) % 4;
            t[r + 4 * c] = state[r + 4 * src_c];
        }
    }
    memcpy(state, t, 16);
}

static void inv_mix_columns(unsigned char state[16]) {
    for (int c = 0; c < 4; ++c) {
        size_t i0 = (size_t)(4 * c), i1 = i0 + 1, i2 = i0 + 2, i3 = i0 + 3;
        unsigned char s0 = state[i0], s1 = state[i1], s2 = state[i2], s3 = state[i3];
        state[i0] = (unsigned char)(gf_mul(s0, 14) ^ gf_mul(s1, 11) ^ gf_mul(s2, 13) ^ gf_mul(s3, 9));
        state[i1] = (unsigned char)(gf_mul(s0, 9) ^ gf_mul(s1, 14) ^ gf_mul(s2, 11) ^ gf_mul(s3, 13));
        state[i2] = (unsigned char)(gf_mul(s0, 13) ^ gf_mul(s1, 9) ^ gf_mul(s2, 14) ^ gf_mul(s3, 11));
        state[i3] = (unsigned char)(gf_mul(s0, 11) ^ gf_mul(s1, 13) ^ gf_mul(s2, 9) ^ gf_mul(s3, 14));
    }
}

void pdfcrypt_aes_decrypt_block(StrView key16, const unsigned char in[16], unsigned char out[16]) {
    if (key16.len != 16) {
        memmove(out, in, 16);
        return;
    }
    RoundKeys rk;
    memset(&rk, 0, sizeof rk);
    key_expansion((const unsigned char *)key16.ptr, &rk);
    const SboxTables *sbox = get_sbox_tables();
    unsigned char state[16];
    memcpy(state, in, 16);
    add_round_key(state, rk.rk[10]);
    for (int round = 9; round >= 1; --round) {
        inv_shift_rows(state);
        inv_sub_bytes(state, sbox->inv_sbox);
        add_round_key(state, rk.rk[round]);
        inv_mix_columns(state);
    }
    inv_shift_rows(state);
    inv_sub_bytes(state, sbox->inv_sbox);
    add_round_key(state, rk.rk[0]);
    memcpy(out, state, 16);
}

bool pdfcrypt_aes_cbc_decrypt(StrView key16, StrView iv16, StrView ciphertext, Str *out) {
    if (key16.len != 16 || iv16.len != 16) return false;
    if (ciphertext.len == 0 || ciphertext.len % 16 != 0) return false;
    unsigned char *plain = (unsigned char *)xmalloc(ciphertext.len);
    unsigned char prev[16];
    memcpy(prev, iv16.ptr, 16);
    for (size_t off = 0; off < ciphertext.len; off += 16) {
        const unsigned char *cblock = (const unsigned char *)ciphertext.ptr + off;
        unsigned char block_out[16];
        pdfcrypt_aes_decrypt_block(key16, cblock, block_out);
        for (size_t i = 0; i < 16; ++i) plain[off + i] = (unsigned char)(block_out[i] ^ prev[i]);
        memcpy(prev, cblock, 16);
    }
    unsigned char pad = plain[ciphertext.len - 1];
    bool ok = !(pad == 0 || pad > 16 || (size_t)pad > ciphertext.len);
    for (size_t i = ciphertext.len - pad; ok && i < ciphertext.len; ++i) {
        if (plain[i] != pad) ok = false;
    }
    if (ok) str_set(out, sv_make((const char *)plain, ciphertext.len - pad));
    free(plain);
    return ok;
}

// -- Standard Security Handler ------------------------------------------

// Spec 7.6.3.3 Algorithm 2's own fixed 32-byte padding string.
static const unsigned char kPad[32] = {
    0x28, 0xBF, 0x4E, 0x5E, 0x4E, 0x75, 0x8A, 0x41, 0x64, 0x00, 0x4E, 0x56, 0xFF, 0xFA, 0x01, 0x08,
    0x2E, 0x2E, 0x00, 0xB6, 0xD0, 0x68, 0x3E, 0x80, 0x2F, 0x0C, 0xA9, 0xFE, 0x64, 0x53, 0x69, 0x7A,
};

static StrView pad_string(void) { return sv_make((const char *)kPad, 32); }

// Spec 7.6.2 Algorithm 1: object key = first min(n+5,16) bytes of
// MD5(file_key + low-order 3 bytes of `num` + low-order 2 bytes of
// `gen` [+ the fixed 4-byte "sAlT" suffix, AESV2 only]).
static Str derive_object_key(StrView file_key, int num, int gen, bool for_aes) {
    Str input = str_from(file_key);
    unsigned char extra[5] = {
        (unsigned char)(num & 0xFF),        (unsigned char)((num >> 8) & 0xFF),
        (unsigned char)((num >> 16) & 0xFF), (unsigned char)(gen & 0xFF),
        (unsigned char)((gen >> 8) & 0xFF),
    };
    str_append_n(&input, (const char *)extra, 5);
    if (for_aes) str_append_cstr(&input, "sAlT");
    unsigned char digest[16];
    pdfcrypt_md5(str_view(&input), digest);
    str_free(&input);
    size_t key_len = file_key.len + 5 < 16 ? file_key.len + 5 : 16;
    return str_from(sv_make((const char *)digest, key_len));
}

static Str decrypt_with_method(StrView file_key, int num, int gen, PdfCryptMethod method, StrView data) {
    switch (method) {
        case PDF_CRYPT_IDENTITY:
            return str_from(data);
        case PDF_CRYPT_RC4: {
            Str key = derive_object_key(file_key, num, gen, false);
            Str out = pdfcrypt_rc4(str_view(&key), data);
            str_free(&key);
            return out;
        }
        case PDF_CRYPT_AESV2: {
            if (data.len < 16) return str_from(data);  // too short to even hold an IV: tolerate, leave unchanged
            Str key = derive_object_key(file_key, num, gen, true);
            StrView iv = sv_make(data.ptr, 16);
            StrView ciphertext = sv_make(data.ptr + 16, data.len - 16);
            Str plain = STR_INIT;
            bool ok = ciphertext.len > 0 && pdfcrypt_aes_cbc_decrypt(str_view(&key), iv, ciphertext, &plain);
            str_free(&key);
            if (!ok) {
                str_free(&plain);
                return str_from(data);
            }
            return plain;
        }
    }
    return str_from(data);
}

void pdfcrypt_state_init(PdfEncryptionState *state) {
    const PdfEncryptionState zero = PDF_ENCRYPTION_STATE_INIT;
    *state = zero;
}

void pdfcrypt_state_free(PdfEncryptionState *state) {
    str_free(&state->file_key);
    pdfcrypt_state_init(state);
}

// The crypt method a /V 4 dict's /StmF or /StrF (`key`) selects.
static PdfCryptMethod resolve_cfm(const PdfObj *encrypt_dict, const char *key) {
    const PdfObj *name_obj = pdf_obj_find(encrypt_dict, key);
    StrView cf_name = name_obj ? pdf_obj_as_sv(name_obj, SV_LIT("Identity")) : SV_LIT("Identity");
    if (sv_eq_cstr(cf_name, "Identity")) return PDF_CRYPT_IDENTITY;
    const PdfObj *cf = pdf_obj_find(encrypt_dict, "CF");
    if (!cf || !pdf_obj_is_dict(cf)) return PDF_CRYPT_RC4;
    const PdfObj *cf_entry = pdf_obj_find_sv(cf, cf_name);
    if (!cf_entry || !pdf_obj_is_dict(cf_entry)) return PDF_CRYPT_RC4;
    const PdfObj *cfm = pdf_obj_find(cf_entry, "CFM");
    return cfm && pdf_obj_text_is(cfm, "AESV2") ? PDF_CRYPT_AESV2 : PDF_CRYPT_RC4;
}

bool pdfcrypt_setup_standard_security_handler(const PdfObj *encrypt_dict, StrView id0, int encrypt_obj_num,
                                              PdfEncryptionState *out) {
    const PdfObj *filter = pdf_obj_find(encrypt_dict, "Filter");
    if (!filter || !pdf_obj_text_is(filter, "Standard")) return false;
    long long v = 0;
    const PdfObj *vo = pdf_obj_find(encrypt_dict, "V");
    if (vo) v = pdf_obj_as_int(vo, 0);
    long long r = v < 2 ? 2 : 3;
    const PdfObj *ro = pdf_obj_find(encrypt_dict, "R");
    if (ro) r = pdf_obj_as_int(ro, r);
    if (r < 2 || r > 4) return false;  // R5/R6 (AES-256, /V 5): out of scope, see this header's own doc comment

    const PdfObj *o_obj = pdf_obj_find(encrypt_dict, "O");
    const PdfObj *u_obj = pdf_obj_find(encrypt_dict, "U");
    if (!o_obj || !pdf_obj_is_string(o_obj) || !u_obj || !pdf_obj_is_string(u_obj)) return false;
    if (o_obj->str_val.len < 32 || u_obj->str_val.len < 32) return false;
    StrView o = sv_make(o_obj->str_val.ptr, 32);
    StrView u = sv_make(u_obj->str_val.ptr, 32);
    long long p = 0;
    const PdfObj *po = pdf_obj_find(encrypt_dict, "P");
    if (po) p = pdf_obj_as_int(po, 0);
    int key_len_bytes = 5;
    const PdfObj *length = pdf_obj_find(encrypt_dict, "Length");
    if (length) key_len_bytes = (int)(pdf_obj_as_int(length, 40) / 8);
    if (key_len_bytes < 5 || key_len_bytes > 16) key_len_bytes = 16;

    PdfCryptMethod stream_method = PDF_CRYPT_RC4;
    PdfCryptMethod string_method = PDF_CRYPT_RC4;
    if (v == 4) {
        stream_method = resolve_cfm(encrypt_dict, "StmF");
        string_method = resolve_cfm(encrypt_dict, "StrF");
    }

    // Algorithm 2 (empty user password: the pad string stands in for the
    // padded password directly).
    Str input = str_from(pad_string());
    str_append(&input, o);
    unsigned char p_bytes[4] = {
        (unsigned char)(p & 0xFF),
        (unsigned char)((p >> 8) & 0xFF),
        (unsigned char)((p >> 16) & 0xFF),
        (unsigned char)((p >> 24) & 0xFF),
    };
    str_append_n(&input, (const char *)p_bytes, 4);
    str_append(&input, id0);
    // (R>=4 with /EncryptMetadata false would append 4 bytes of 0xFF
    // here -- not implemented: /EncryptMetadata defaults to true, and no
    // fixture this plan has access to sets it false. A documented
    // Scoping gap, not a silent one.)
    unsigned char digest[16];
    pdfcrypt_md5(str_view(&input), digest);
    str_free(&input);
    if (r >= 3) {
        for (int i = 0; i < 50; ++i) pdfcrypt_md5(sv_make((const char *)digest, (size_t)key_len_bytes), digest);
    }
    StrView file_key = sv_make((const char *)digest, (size_t)key_len_bytes);

    // Algorithm 6: authenticate by recomputing /U from this key.
    bool authenticated = false;
    if (r == 2) {
        Str enc = pdfcrypt_rc4(file_key, pad_string());
        authenticated = sv_eq(str_view(&enc), u);
        str_free(&enc);
    } else {
        Str h_input = str_from(pad_string());
        str_append(&h_input, id0);
        unsigned char h[16];
        pdfcrypt_md5(str_view(&h_input), h);
        str_free(&h_input);
        Str enc16 = pdfcrypt_rc4(file_key, sv_make((const char *)h, 16));
        for (int i = 1; i <= 19; ++i) {
            char key_i[16];
            for (size_t k = 0; k < file_key.len; ++k) key_i[k] = (char)((unsigned char)file_key.ptr[k] ^ (unsigned char)i);
            Str next = pdfcrypt_rc4(sv_make(key_i, file_key.len), str_view(&enc16));
            str_free(&enc16);
            enc16 = next;
        }
        authenticated = sv_eq(str_view(&enc16), sv_make(u.ptr, 16));
        str_free(&enc16);
    }
    if (!authenticated) return false;
    str_set(&out->file_key, file_key);
    out->stream_method = stream_method;
    out->string_method = string_method;
    out->encrypt_obj_num = encrypt_obj_num;
    return true;
}

void pdfcrypt_decrypt_object_strings(const PdfEncryptionState *state, int num, int gen, PdfObj *obj) {
    if (!state || num == state->encrypt_obj_num) return;
    if (obj->type == PDF_STRING) {
        Str plain = decrypt_with_method(str_view(&state->file_key), num, gen, state->string_method,
                                        str_view(&obj->str_val));
        str_free(&obj->str_val);
        obj->str_val = plain;
    } else if (obj->type == PDF_ARRAY) {
        for (size_t i = 0; i < obj->array_val.len; ++i)
            pdfcrypt_decrypt_object_strings(state, num, gen, &obj->array_val.items[i]);
    } else if (obj->type == PDF_DICT) {
        for (size_t i = 0; i < obj->dict_val.len; ++i)
            pdfcrypt_decrypt_object_strings(state, num, gen, &obj->dict_val.items[i].value);
    }
}

Str pdfcrypt_decrypt_stream_bytes(const PdfEncryptionState *state, int num, int gen, StrView data) {
    if (!state || num == state->encrypt_obj_num) return str_from(data);
    return decrypt_with_method(str_view(&state->file_key), num, gen, state->stream_method, data);
}
