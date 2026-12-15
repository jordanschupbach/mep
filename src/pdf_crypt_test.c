// PDFIUM_REMOVAL_PLAN.md Phase 12 coverage for pdf_crypt.h/.c's hand-
// rolled MD5/RC4/AES-128 primitives and the Standard Security Handler's
// key derivation + authentication, each checked against a published or
// independently-generated (openssl CLI, used only to build test vectors
// here -- never linked into the module itself, see pdf_crypt.h's own
// "Scoping decision -- no OpenSSL") reference value before ever being
// trusted against a real PDF.

#include "pdf_crypt.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/str.h"
#include "pdf_object.h"

static int g_checks;

static void check(bool condition, const char *expression, int line) {
    g_checks++;
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

static int nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return 0;
}

static Str hex_decode(const char *hex) {
    Str out = STR_INIT;
    size_t n = strlen(hex);
    str_reserve(&out, n / 2);
    for (size_t i = 0; i + 1 < n; i += 2) str_push(&out, (char)(unsigned char)((nibble(hex[i]) << 4) | nibble(hex[i + 1])));
    return out;
}

static Str hex_encode(StrView data) {
    static const char *kDigits = "0123456789abcdef";
    Str out = STR_INIT;
    str_reserve(&out, data.len * 2);
    for (size_t i = 0; i < data.len; ++i) {
        unsigned char c = (unsigned char)data.ptr[i];
        str_push(&out, kDigits[c >> 4]);
        str_push(&out, kDigits[c & 0xF]);
    }
    return out;
}

// Whether hex_encode(data) is `expected`.
static bool hex_is(StrView data, const char *expected) {
    Str h = hex_encode(data);
    bool same = sv_eq_cstr(str_view(&h), expected);
    str_free(&h);
    return same;
}

// The raw 16-byte MD5 digest of `input`, as a Str.
static Str md5(StrView input) {
    unsigned char d[16];
    pdfcrypt_md5(input, d);
    Str out = STR_INIT;
    str_append_n(&out, (const char *)d, 16);
    return out;
}

static bool md5_hex_is(const char *input, const char *expected) {
    Str d = md5(sv_from_cstr(input));
    bool same = hex_is(str_view(&d), expected);
    str_free(&d);
    return same;
}

// -- RFC 1321 Appendix A.5's own published MD5 test suite --
static void test_md5_known_vectors(void) {
    CHECK(md5_hex_is("", "d41d8cd98f00b204e9800998ecf8427e"));
    CHECK(md5_hex_is("abc", "900150983cd24fb0d6963f7d28e17f72"));
    CHECK(md5_hex_is("message digest", "f96b697d7cb7938d525a2f31aaf161d0"));
    CHECK(md5_hex_is("abcdefghijklmnopqrstuvwxyz", "c3fcd3d76192e4007dfb496cca67e13b"));
}

// -- The classic "Key"/"Plaintext" RC4 test vector (widely published,
// e.g. Wikipedia's RC4 article and countless implementation test
// suites) -- also independently re-derived via a from-scratch Python
// RC4 during this phase's own development, both agreeing on
// BBF316E8D940AF0AD3.
static void test_rc4_known_vector(void) {
    Str ct = pdfcrypt_rc4(SV_LIT("Key"), SV_LIT("Plaintext"));
    CHECK(hex_is(str_view(&ct), "bbf316e8d940af0ad3"));
    // RC4 is symmetric: decrypting the ciphertext with the same key
    // reproduces the plaintext.
    Str pt = pdfcrypt_rc4(SV_LIT("Key"), str_view(&ct));
    CHECK(sv_eq_cstr(str_view(&pt), "Plaintext"));
    str_free(&pt);
    str_free(&ct);
}

// -- FIPS-197 Appendix C.1's own published AES-128 test vector (single
// block, no chaining/padding -- exercises pdfcrypt_aes_decrypt_block's round
// transforms directly, independent of pdfcrypt_aes_cbc_decrypt's own CBC/PKCS#7
// wrapper) -- cross-confirmed independently via `openssl enc -aes-128-
// ecb -nopad` during this phase's own development.
static void test_aes_decrypt_block_fips_vector(void) {
    Str key = hex_decode("000102030405060708090a0b0c0d0e0f");
    Str ciphertext = hex_decode("69c4e0d86a7b0430d8cdb78070b4c55a");
    Str expected_plaintext = hex_decode("00112233445566778899aabbccddeeff");
    unsigned char out[16];
    pdfcrypt_aes_decrypt_block(str_view(&key), (const unsigned char *)ciphertext.ptr, out);
    CHECK(sv_eq(sv_make((const char *)out, 16), str_view(&expected_plaintext)));
    str_free(&key);
    str_free(&ciphertext);
    str_free(&expected_plaintext);
}

// -- AES-128-CBC + PKCS#7 unpadding, cross-checked against `openssl enc
// -aes-128-cbc` as an independent oracle (key/iv/plaintext chosen by
// hand, ciphertext is that command's own real output -- see this
// phase's own PDFIUM_REMOVAL_PLAN.md writeup for the exact invocation).
static void test_aes_cbc_decrypt_matches_openssl_oracle(void) {
    Str key = hex_decode("0123456789abcdef0123456789abcdef");
    Str iv = hex_decode("000102030405060708090a0b0c0d0e0f");
    Str ciphertext = hex_decode(
        "6517ea437bb37304796fe951c2a7678e65a7705bd4c8c6397d6cf3b3ea13da6693a3c721ad88124453347b7dd2b5ce81");
    Str plain = STR_INIT;
    CHECK(pdfcrypt_aes_cbc_decrypt(str_view(&key), str_view(&iv), str_view(&ciphertext), &plain));
    CHECK(sv_eq_cstr(str_view(&plain), "Hello, AES-CBC world! This is a test."));
    str_free(&plain);
    str_free(&key);
    str_free(&iv);
    str_free(&ciphertext);
}

static void test_aes_cbc_decrypt_rejects_corrupt_padding(void) {
    Str key = hex_decode("0123456789abcdef0123456789abcdef");
    Str iv = hex_decode("000102030405060708090a0b0c0d0e0f");
    Str ciphertext = hex_decode("00000000000000000000000000000000");  // random garbage: near-certainly bad padding
    Str plain = STR_INIT;
    CHECK(!pdfcrypt_aes_cbc_decrypt(str_view(&key), str_view(&iv), str_view(&ciphertext), &plain));
    str_free(&plain);
    str_free(&key);
    str_free(&iv);
    str_free(&ciphertext);
}

// -- Standard Security Handler: build an /Encrypt dict by hand for a
// revision-3 (128-bit RC4), empty-user-password document, using this
// phase's own now-vector-verified md5/rc4 to independently compute what
// /O and /U "should" be (the same computation
// pdfcrypt_setup_standard_security_handler itself performs internally --
// this test's value is confirming the *wiring* -- Length/P/ID/R handling,
// the dict layout -- not re-deriving the algorithm a second,
// differently-buggy way).
static void put_string(PdfObj *dict, const char *key, StrView s) {
    PdfObj *o = pdf_dict_put(dict, sv_from_cstr(key));
    pdf_obj_free(o);
    o->type = PDF_STRING;
    str_set(&o->str_val, s);
}
static void put_name(PdfObj *dict, const char *key, const char *s) {
    PdfObj *o = pdf_dict_put(dict, sv_from_cstr(key));
    pdf_obj_free(o);
    o->type = PDF_NAME;
    str_set(&o->str_val, sv_from_cstr(s));
}
static void put_int(PdfObj *dict, const char *key, long long v) {
    PdfObj *o = pdf_dict_put(dict, sv_from_cstr(key));
    pdf_obj_free(o);
    o->type = PDF_INT;
    o->int_val = v;
}

// The string value under `key` in `dict` (empty if absent).
static StrView str_at(const PdfObj *dict, const char *key) {
    const PdfObj *o = pdf_obj_find(dict, key);
    return o ? str_view(&o->str_val) : SV_LIT("");
}

static void test_setup_standard_security_handler_r3_rc4(void) {
    StrView id0 = SV_LIT("0123456789abcdef");
    long long p = -3904;  // an arbitrary, realistic-looking permissions bitmask
    int key_len_bytes = 16;

    // Owner password also empty in this fixture -- /O is then just the
    // padding string RC4'd with the (owner-)key derived the same way as
    // the user key when both passwords are empty; a real PDF always has
    // *some* /O, its own exact derivation isn't part of Algorithm 2/6 at
    // all (Algorithm 3 governs /O and isn't needed to authenticate a
    // user password), so any 32-byte string works here -- Algorithm 6
    // only ever feeds /O into the *user* key derivation as opaque bytes.
    Str o = STR_INIT;
    for (size_t i = 0; i < 32; ++i) str_push(&o, (char)(unsigned char)i);

    // Independently reproduce Algorithm 2 + the R>=3 50-round stretch
    // and Algorithm 6's 19-round U computation, using only the already-
    // vector-verified md5/rc4 primitives (not
    // pdfcrypt_setup_standard_security_handler itself), to get the /U
    // this fixture's dict must contain.
    unsigned char p_bytes[4] = {
        (unsigned char)(p & 0xFF),
        (unsigned char)((p >> 8) & 0xFF),
        (unsigned char)((p >> 16) & 0xFF),
        (unsigned char)((p >> 24) & 0xFF),
    };
    StrView pad = sv_make(
        "\x28\xBF\x4E\x5E\x4E\x75\x8A\x41\x64\x00\x4E\x56\xFF\xFA\x01\x08"
        "\x2E\x2E\x00\xB6\xD0\x68\x3E\x80\x2F\x0C\xA9\xFE\x64\x53\x69\x7A",
        32);
    Str input = str_from(pad);
    str_append(&input, str_view(&o));
    str_append_n(&input, (const char *)p_bytes, 4);
    str_append(&input, id0);
    Str digest = md5(str_view(&input));
    for (int i = 0; i < 50; ++i) {
        Str next = md5(sv_sub(str_view(&digest), 0, (size_t)key_len_bytes));
        str_free(&digest);
        digest = next;
    }
    Str file_key = str_from(sv_sub(str_view(&digest), 0, (size_t)key_len_bytes));

    Str pad_id = str_from(pad);
    str_append(&pad_id, id0);
    Str pad_id_md5 = md5(str_view(&pad_id));
    Str enc16 = pdfcrypt_rc4(str_view(&file_key), str_view(&pad_id_md5));
    for (int i = 1; i <= 19; ++i) {
        Str key_i = str_from(str_view(&file_key));
        for (size_t k = 0; k < key_i.len; ++k)
            key_i.ptr[k] = (char)((unsigned char)key_i.ptr[k] ^ (unsigned char)i);
        Str next = pdfcrypt_rc4(str_view(&key_i), str_view(&enc16));
        str_free(&enc16);
        enc16 = next;
        str_free(&key_i);
    }
    Str u = str_from(str_view(&enc16));
    for (int i = 0; i < 16; ++i) str_push(&u, '\0');  // last 16 bytes of /U are arbitrary padding, unchecked by R>=3

    PdfObj dict = PDF_OBJ_INIT;
    dict.type = PDF_DICT;
    put_name(&dict, "Filter", "Standard");
    put_int(&dict, "V", 2);
    put_int(&dict, "R", 3);
    put_string(&dict, "O", str_view(&o));
    put_string(&dict, "U", str_view(&u));
    put_int(&dict, "P", p);
    put_int(&dict, "Length", 128);

    PdfEncryptionState state = PDF_ENCRYPTION_STATE_INIT;
    CHECK(pdfcrypt_setup_standard_security_handler(&dict, id0, 7, &state));
    CHECK(sv_eq(str_view(&state.file_key), str_view(&file_key)));
    CHECK(state.stream_method == PDF_CRYPT_RC4);
    CHECK(state.string_method == PDF_CRYPT_RC4);
    CHECK(state.encrypt_obj_num == 7);

    // A wrong /U (simulating a real, non-empty user password) must fail
    // authentication -- matching PDFium's own FPDF_ERR_PASSWORD outcome.
    PdfObj bad_dict = PDF_OBJ_INIT;
    pdf_obj_copy(&bad_dict, &dict);
    Str bad_u = str_from(str_view(&u));
    bad_u.ptr[0] = (char)((unsigned char)bad_u.ptr[0] ^ 0xFF);
    put_string(&bad_dict, "U", str_view(&bad_u));
    PdfEncryptionState bad_state = PDF_ENCRYPTION_STATE_INIT;
    CHECK(!pdfcrypt_setup_standard_security_handler(&bad_dict, id0, 7, &bad_state));

    pdfcrypt_state_free(&bad_state);
    pdfcrypt_state_free(&state);
    str_free(&bad_u);
    pdf_obj_free(&bad_dict);
    pdf_obj_free(&dict);
    str_free(&u);
    str_free(&enc16);
    str_free(&pad_id_md5);
    str_free(&pad_id);
    str_free(&file_key);
    str_free(&digest);
    str_free(&input);
    str_free(&o);
}

static void test_setup_standard_security_handler_rejects_unsupported(void) {
    PdfObj dict = PDF_OBJ_INIT;
    dict.type = PDF_DICT;
    put_name(&dict, "Filter", "Standard");
    put_int(&dict, "V", 5);
    put_int(&dict, "R", 6);  // AES-256: explicitly out of scope
    put_string(&dict, "O", SV_LIT("xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"));  // 48 x
    put_string(&dict, "U", SV_LIT("yyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyy"));  // 48 y
    PdfEncryptionState state = PDF_ENCRYPTION_STATE_INIT;
    CHECK(!pdfcrypt_setup_standard_security_handler(&dict, SV_LIT("id"), 3, &state));

    PdfObj non_standard = PDF_OBJ_INIT;
    non_standard.type = PDF_DICT;
    put_name(&non_standard, "Filter", "SomeThirdPartyHandler");
    CHECK(!pdfcrypt_setup_standard_security_handler(&non_standard, SV_LIT("id"), 3, &state));

    pdfcrypt_state_free(&state);
    pdf_obj_free(&non_standard);
    pdf_obj_free(&dict);
}

// -- pdfcrypt_decrypt_object_strings/pdfcrypt_decrypt_stream_bytes: the
// Encrypt dict's own object number must never be decrypted (spec 7.6.1),
// everything else must be.
static void test_decrypt_skips_encrypt_dict_object_number(void) {
    PdfEncryptionState state = PDF_ENCRYPTION_STATE_INIT;
    str_set(&state.file_key, SV_LIT("abcde"));  // 5 bytes -> 40-bit RC4, arbitrary for this wiring test
    state.stream_method = PDF_CRYPT_RC4;
    state.string_method = PDF_CRYPT_RC4;
    state.encrypt_obj_num = 9;

    PdfObj dict = PDF_OBJ_INIT;
    dict.type = PDF_DICT;
    put_string(&dict, "A", SV_LIT("secret"));
    PdfObj arr = PDF_OBJ_INIT;
    arr.type = PDF_ARRAY;
    PdfObj nested = PDF_OBJ_INIT;
    nested.type = PDF_STRING;
    str_set(&nested.str_val, SV_LIT("nested"));
    pdf_array_push(&arr, &nested);
    pdf_obj_move(pdf_dict_put(&dict, SV_LIT("B")), &arr);

    PdfObj copy_for_obj9 = PDF_OBJ_INIT;
    pdf_obj_copy(&copy_for_obj9, &dict);
    pdfcrypt_decrypt_object_strings(&state, 9, 0, &copy_for_obj9);
    CHECK(sv_eq_cstr(str_at(&copy_for_obj9, "A"), "secret"));  // unchanged: this IS the Encrypt dict
    CHECK(sv_eq_cstr(str_view(&pdf_obj_find(&copy_for_obj9, "B")->array_val.items[0].str_val),
                     "nested"));  // unchanged too

    PdfObj copy_for_obj10 = PDF_OBJ_INIT;
    pdf_obj_copy(&copy_for_obj10, &dict);
    pdfcrypt_decrypt_object_strings(&state, 10, 0, &copy_for_obj10);
    CHECK(!sv_eq_cstr(str_at(&copy_for_obj10, "A"), "secret"));  // actually ran through RC4
    CHECK(!sv_eq_cstr(str_view(&pdf_obj_find(&copy_for_obj10, "B")->array_val.items[0].str_val), "nested"));

    StrView stream_data = SV_LIT("raw stream bytes");
    Str s9 = pdfcrypt_decrypt_stream_bytes(&state, 9, 0, stream_data);
    CHECK(sv_eq(str_view(&s9), stream_data));  // Encrypt dict object: unchanged
    Str s10 = pdfcrypt_decrypt_stream_bytes(&state, 10, 0, stream_data);
    CHECK(!sv_eq(str_view(&s10), stream_data));

    // NULL state (unencrypted document): always a no-op.
    PdfObj copy_null = PDF_OBJ_INIT;
    pdf_obj_copy(&copy_null, &dict);
    pdfcrypt_decrypt_object_strings(NULL, 10, 0, &copy_null);
    CHECK(sv_eq_cstr(str_at(&copy_null, "A"), "secret"));
    Str s_null = pdfcrypt_decrypt_stream_bytes(NULL, 10, 0, stream_data);
    CHECK(sv_eq(str_view(&s_null), stream_data));

    str_free(&s_null);
    str_free(&s10);
    str_free(&s9);
    pdf_obj_free(&copy_null);
    pdf_obj_free(&copy_for_obj10);
    pdf_obj_free(&copy_for_obj9);
    pdf_obj_free(&dict);
    pdfcrypt_state_free(&state);
}

int main(void) {
    test_md5_known_vectors();
    test_rc4_known_vector();
    test_aes_decrypt_block_fips_vector();
    test_aes_cbc_decrypt_matches_openssl_oracle();
    test_aes_cbc_decrypt_rejects_corrupt_padding();
    test_setup_standard_security_handler_r3_rc4();
    test_setup_standard_security_handler_rejects_unsupported();
    test_decrypt_skips_encrypt_dict_object_number();
    printf("pdf_crypt_test: all checks passed\n");
    return 0;
}
