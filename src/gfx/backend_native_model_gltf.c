// glTF 2.0 (.gltf / .glb) importer for Stage B8 -- the last and, per the
// plan, hardest of the five import formats. Hand-written rather than
// vendored (e.g. cgltf.h, which raylib itself uses): the JSON half of
// this problem is already solved in-house by src/json.h (originally built
// for LSP/config, general enough to reuse here), which removes the one
// piece that would otherwise have made vendoring the pragmatic choice.
//
// Reads geometry only, same scope as this file's OBJ/IQM/VOX/M3D
// siblings -- materials, textures, images, animations and skins are all
// read by nothing downstream of LoadModel (see model3d_doc.cpp's own
// "decode, copy geometry out, discard" note), so none of that is parsed
// here. What IS implemented, because skipping it would make many
// ordinary glTF files come out visibly wrong: the scene node hierarchy is
// walked and each node's world transform (TRS or explicit matrix,
// composed through parents) is baked directly into its mesh's vertex
// positions/normals -- unlike this importer's siblings, glTF files
// routinely place their actual mesh data in node-local space and expect
// the scene graph to place it, especially anything exported from
// Blender.
//
// Container support: plain-JSON .gltf (buffers as external files or
// base64 data: URIs) and binary .glb (JSON + BIN chunks in one file),
// auto-detected by magic bytes rather than trusted from the extension.
// Only triangle-list primitives (mode 4, the default) are read, matching
// this importer's siblings' "triangles only" scoping.

#include "gfx/model_loaders.h"

#include <ctype.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/str.h"
#include "gfx/model_read_util.h"
#include "gfx/renderer2d.h"
#include "gfx/vecmath.h"
#include "image_codec.h"
#include "json.h"

typedef ARRAY(float) GltfFloatArray;
typedef ARRAY(uint32_t) GltfU32Array;
typedef ARRAY(Str) GltfBufferArray;
typedef ARRAY(int) GltfIntArray;
typedef ARRAY(GfxMaterial) GltfMaterialArray;

// ---- JSON access, as the C++ Json value type answered it ---------------

static const JsonValue gltf_json_null;  // zeroed: JSON_NULL

// Json::get: the first member named `key`, or null.
static const JsonValue *gltf_get(const JsonValue *v, const char *key) {
    const JsonValue *m = json_object_get(v, sv_from_cstr(key));
    return m ? m : &gltf_json_null;
}
static bool gltf_contains(const JsonValue *v, const char *key) { return json_object_get(v, sv_from_cstr(key)) != NULL; }
// Json::size: an array's elements, an object's members, else 0.
static size_t gltf_size(const JsonValue *v) { return json_size(v); }
// Json::items(): an array's elements (none for anything else -- not even
// an object, whose gltf_size can still be nonzero).
static size_t gltf_items_len(const JsonValue *v) { return v->type == JSON_ARRAY ? v->len : 0; }
// Element `i` of an array. Null when there is none: callers check an
// index against gltf_size, which counts an object's members too, and the
// C++ original then indexed the object's (empty) element list out of
// bounds.
static const JsonValue *gltf_item(const JsonValue *v, size_t i) {
    return i < gltf_items_len(v) ? &v->items[i] : &gltf_json_null;
}
static double gltf_as_double(const JsonValue *v, double fallback) {
    return v->type == JSON_NUMBER ? v->number : fallback;
}
static bool gltf_as_bool(const JsonValue *v, bool fallback) { return v->type == JSON_BOOL ? v->boolean : fallback; }
// Json::as_int's static_cast<int>(double), which is undefined for a value
// outside int's range: that gives INT_MIN here, what x86-64's conversion
// instruction produced for it.
static int gltf_as_int(const JsonValue *v, int fallback) {
    if (v->type != JSON_NUMBER) return fallback;
    double d = v->number;
    if (!(d > -2147483649.0 && d < 2147483648.0)) return INT_MIN;
    return (int)d;
}
// Json::as_string("") as a view (a string may hold NUL bytes).
static StrView gltf_as_string(const JsonValue *v) {
    return v->type == JSON_STRING ? str_view(&v->string) : sv_make("", 0);
}

// ---- small self-contained utilities (base64, URI decode) ---------------

static void gltf_url_decode(StrView s, Str *out) {
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] == '%' && i + 2 < s.len && isxdigit((unsigned char)s.ptr[i + 1]) &&
            isxdigit((unsigned char)s.ptr[i + 2])) {
            char hex[3] = {s.ptr[i + 1], s.ptr[i + 2], '\0'};
            str_push(out, (char)strtol(hex, NULL, 16));
            i += 2;
        } else {
            str_push(out, s.ptr[i]);
        }
    }
}

static void gltf_base64_decode(StrView s, Str *out) {
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    // Unsigned: the C++ int's left shifts wrapped (C++20), which a C int's
    // may not; only the low 12 bits are ever read back out either way.
    uint32_t val = 0;
    int bits = -8;
    for (size_t i = 0; i < s.len; i++) {
        char c = s.ptr[i];
        if (c == '=' || c == '\n' || c == '\r' || c == '\0') continue;
        const char *hit = strchr(alphabet, c);
        if (hit == NULL) continue;
        val = (val << 6) + (uint32_t)(hit - alphabet);
        bits += 6;
        if (bits >= 0) {
            str_push(out, (char)((val >> bits) & 0xFF));
            bits -= 8;
        }
    }
}

// Resolves a glTF "uri" (buffer or image) to raw bytes: either a base64
// data: URI, or a path relative to the .gltf file itself.
static void gltf_resolve_uri(StrView uri, StrView base_dir, Str *out) {
    str_clear(out);
    if (sv_starts_with(uri, SV_LIT("data:"))) {
        size_t comma = sv_find_char(uri, ',', 0);
        if (comma == SV_NPOS) return;
        gltf_base64_decode(sv_tail(uri, comma + 1), out);
        return;
    }
    Str path = str_from(base_dir);
    gltf_url_decode(uri, &path);
    if (!model_read_file(str_cstr(&path), out)) str_clear(out);
    str_free(&path);
}

// ---- glTF accessor decoding ---------------------------------------

static int gltf_component_size(int component_type) {
    switch (component_type) {
        case 5120: case 5121: return 1;  // BYTE, UNSIGNED_BYTE
        case 5122: case 5123: return 2;  // SHORT, UNSIGNED_SHORT
        case 5125: case 5126: return 4;  // UNSIGNED_INT, FLOAT
        default: return 0;
    }
}
static int gltf_type_component_count(StrView type) {
    if (sv_eq_cstr(type, "SCALAR")) return 1;
    if (sv_eq_cstr(type, "VEC2")) return 2;
    if (sv_eq_cstr(type, "VEC3")) return 3;
    if (sv_eq_cstr(type, "VEC4")) return 4;
    if (sv_eq_cstr(type, "MAT2")) return 4;
    if (sv_eq_cstr(type, "MAT3")) return 9;
    if (sv_eq_cstr(type, "MAT4")) return 16;
    return 0;
}

typedef struct GltfDoc {
    JsonValue root;
    GltfBufferArray buffers;  // resolved raw bytes, indexed like root["buffers"]
    // One flag per nodes[] entry: set while that node is being walked, so
    // a node that is its own ancestor (a cycle, which glTF forbids but a
    // corrupt file can have -- the C++ original recursed until the stack
    // overflowed) is skipped instead.
    bool *walking;
} GltfDoc;

// An accessor's elements located within their bufferView/buffer,
// honoring bufferView.byteStride for interleaved attributes.
typedef struct GltfAccessorView {
    const Str *buf;
    size_t base;  // bufferView.byteOffset + accessor.byteOffset
    size_t stride;
    size_t element_size;
} GltfAccessorView;

// False if anything the accessor references is out of range (malformed
// file) or it has no bufferView (sparse/zero-filled accessor: unsupported).
static bool gltf_accessor_view(const GltfDoc *doc, const JsonValue *accessor, int component_size,
                               int component_count, GltfAccessorView *out) {
    if (!gltf_contains(accessor, "bufferView")) return false;
    int bv_index = gltf_as_int(gltf_get(accessor, "bufferView"), -1);
    const JsonValue *buffer_views = gltf_get(&doc->root, "bufferViews");
    if (bv_index < 0 || (size_t)bv_index >= gltf_size(buffer_views)) return false;
    const JsonValue *bv = gltf_item(buffer_views, (size_t)bv_index);
    int buf_index = gltf_as_int(gltf_get(bv, "buffer"), -1);
    if (buf_index < 0 || (size_t)buf_index >= doc->buffers.len) return false;
    out->buf = &doc->buffers.items[buf_index];

    // Negative offsets/strides wrap around, as the C++'s size_t casts did.
    size_t bv_offset = (size_t)gltf_as_int(gltf_get(bv, "byteOffset"), 0);
    size_t acc_offset = (size_t)gltf_as_int(gltf_get(accessor, "byteOffset"), 0);
    out->element_size = (size_t)component_size * (size_t)component_count;
    out->stride = (size_t)gltf_as_int(gltf_get(bv, "byteStride"), 0);
    if (out->stride == 0) out->stride = out->element_size;
    out->base = bv_offset + acc_offset;
    return true;
}

// Element `elem` (0-based) of `view`, or NULL if it isn't wholly inside
// the buffer. (Checked without the wrap-around the C++'s `offset +
// element_size > size` allowed, which let a huge wrapped offset through.)
static const uint8_t *gltf_element_ptr(const GltfAccessorView *view, int elem) {
    size_t offset = view->base + view->stride * (size_t)elem;
    if (offset > view->buf->len || view->element_size > view->buf->len - offset) return NULL;
    return (const uint8_t *)view->buf->ptr + offset;
}

static float gltf_read_component(const uint8_t *p, int component_type, bool normalized) {
    switch (component_type) {
        case 5120: {  // BYTE
            int8_t v = (int8_t)p[0];
            float q = (float)v / 127.0f;  // std::max(q, -1.0f)
            return normalized ? (q < -1.0f ? -1.0f : q) : (float)v;
        }
        case 5121: {  // UNSIGNED_BYTE
            uint8_t v = p[0];
            return normalized ? (float)v / 255.0f : (float)v;
        }
        case 5122: {  // SHORT
            int16_t v;
            memcpy(&v, p, 2);
            float q = (float)v / 32767.0f;
            return normalized ? (q < -1.0f ? -1.0f : q) : (float)v;
        }
        case 5123: {  // UNSIGNED_SHORT
            uint16_t v;
            memcpy(&v, p, 2);
            return normalized ? (float)v / 65535.0f : (float)v;
        }
        case 5125: {  // UNSIGNED_INT
            uint32_t v;
            memcpy(&v, p, 4);
            return (float)v;
        }
        case 5126: {  // FLOAT
            float v;
            memcpy(&v, p, 4);
            return v;
        }
        default:
            return 0.0f;
    }
}

// static_cast<uint32_t>(float), which is only defined for 0 <= f < 2^32,
// done the way x86-64 compiles it everywhere else (truncate to 64 bits,
// keep the low 32; NaN and |f| >= 2^63 give 0) -- so a negative or
// out-of-range index means what it meant to the C++ original.
static uint32_t gltf_index_from_float(float f) {
    if (f >= 0.0f && f < 4294967296.0f) return (uint32_t)f;
    if (f >= -9223372036854775808.0f && f < 9223372036854775808.0f) return (uint32_t)(uint64_t)(int64_t)f;
    return 0;
}

// Reads a POSITION/NORMAL/TEXCOORD-shaped accessor into a flat float
// array (count * component_count floats). Leaves `out` empty on any
// unsupported/malformed accessor -- callers treat that as "attribute
// absent".
static void gltf_read_accessor_floats(const GltfDoc *doc, int accessor_index, int expected_components,
                                      GltfFloatArray *out) {
    array_clear(out);
    const JsonValue *accessors = gltf_get(&doc->root, "accessors");
    if (accessor_index < 0 || (size_t)accessor_index >= gltf_size(accessors)) return;
    const JsonValue *acc = gltf_item(accessors, (size_t)accessor_index);
    int count = gltf_as_int(gltf_get(acc, "count"), 0);
    int component_type = gltf_as_int(gltf_get(acc, "componentType"), 0);
    int component_count = gltf_type_component_count(gltf_as_string(gltf_get(acc, "type")));
    int component_size = gltf_component_size(component_type);
    if (count <= 0 || component_size == 0 || component_count != expected_components) return;
    bool normalized = gltf_as_bool(gltf_get(acc, "normalized"), false);

    GltfAccessorView view;
    if (!gltf_accessor_view(doc, acc, component_size, component_count, &view)) return;
    for (int i = 0; i < count; i++) {
        const uint8_t *p = gltf_element_ptr(&view, i);
        if (p == NULL) {
            array_clear(out);
            return;
        }
        for (int c = 0; c < component_count; c++) {
            array_push(out, gltf_read_component(p + (size_t)c * (size_t)component_size, component_type, normalized));
        }
    }
}

// Reads an "indices" accessor (always SCALAR, an unsigned integer type,
// never normalized) into a plain uint32 index list.
static void gltf_read_accessor_indices(const GltfDoc *doc, int accessor_index, GltfU32Array *out) {
    array_clear(out);
    const JsonValue *accessors = gltf_get(&doc->root, "accessors");
    if (accessor_index < 0 || (size_t)accessor_index >= gltf_size(accessors)) return;
    const JsonValue *acc = gltf_item(accessors, (size_t)accessor_index);
    int count = gltf_as_int(gltf_get(acc, "count"), 0);
    int component_type = gltf_as_int(gltf_get(acc, "componentType"), 0);
    int component_size = gltf_component_size(component_type);
    if (count <= 0 || component_size == 0 || !sv_eq_cstr(gltf_as_string(gltf_get(acc, "type")), "SCALAR")) return;

    GltfAccessorView view;
    if (!gltf_accessor_view(doc, acc, component_size, 1, &view)) return;
    for (int i = 0; i < count; i++) {
        const uint8_t *p = gltf_element_ptr(&view, i);
        if (p == NULL) {
            array_clear(out);
            return;
        }
        array_push(out, gltf_index_from_float(gltf_read_component(p, component_type, false)));
    }
}

// ---- scene-graph transform baking ----------------------------------

static GfxMatrix gltf_matrix_from_quaternion(float x, float y, float z, float w) {
    GfxMatrix m = gfx_matrix_identity();
    m.m0 = 1.0f - 2.0f * (y * y + z * z); m.m4 = 2.0f * (x * y - w * z);        m.m8 = 2.0f * (x * z + w * y);
    m.m1 = 2.0f * (x * y + w * z);        m.m5 = 1.0f - 2.0f * (x * x + z * z); m.m9 = 2.0f * (y * z - w * x);
    m.m2 = 2.0f * (x * z - w * y);        m.m6 = 2.0f * (y * z + w * x);        m.m10 = 1.0f - 2.0f * (x * x + y * y);
    return m;
}

// Direction transform (no translation) -- used for normals. Not an
// inverse-transpose, so non-uniform scale skews normals slightly; the
// renderer has no lighting model to expose that, so this is deliberately
// not worth the extra complexity (matches this codebase's general "no
// lighting model" simplification, see backend_native_renderer3d.cpp).
static GfxVector3 gltf_transform_direction(GfxVector3 v, GfxMatrix m) {
    GfxVector3 r = {m.m0 * v.x + m.m4 * v.y + m.m8 * v.z, m.m1 * v.x + m.m5 * v.y + m.m9 * v.z,
                    m.m2 * v.x + m.m6 * v.y + m.m10 * v.z};
    return r;
}

static float gltf_item_float(const JsonValue *a, size_t i, double fallback) {
    return (float)gltf_as_double(gltf_item(a, i), fallback);
}

static GfxMatrix gltf_node_local_matrix(const JsonValue *node) {
    if (gltf_contains(node, "matrix")) {
        const JsonValue *a = gltf_get(node, "matrix");
        if (a->type == JSON_ARRAY && gltf_size(a) == 16) {
            // Element i fills the i-th float of GfxMatrix (m0, m4, m8, ...),
            // glTF's column-major order.
            float f[16];
            for (size_t i = 0; i < 16; i++) f[i] = gltf_item_float(a, i, 0.0);
            GfxMatrix m;
            memcpy(&m, f, sizeof m);
            return m;
        }
    }
    GfxVector3 t = {0, 0, 0};
    if (gltf_contains(node, "translation")) {
        const JsonValue *a = gltf_get(node, "translation");
        if (gltf_size(a) == 3) {
            t.x = gltf_item_float(a, 0, 0.0);
            t.y = gltf_item_float(a, 1, 0.0);
            t.z = gltf_item_float(a, 2, 0.0);
        }
    }
    float qx = 0, qy = 0, qz = 0, qw = 1;
    if (gltf_contains(node, "rotation")) {
        const JsonValue *a = gltf_get(node, "rotation");
        if (gltf_size(a) == 4) {
            qx = gltf_item_float(a, 0, 0.0);
            qy = gltf_item_float(a, 1, 0.0);
            qz = gltf_item_float(a, 2, 0.0);
            qw = gltf_item_float(a, 3, 1.0);
        }
    }
    GfxVector3 s = {1, 1, 1};
    if (gltf_contains(node, "scale")) {
        const JsonValue *a = gltf_get(node, "scale");
        if (gltf_size(a) == 3) {
            s.x = gltf_item_float(a, 0, 1.0);
            s.y = gltf_item_float(a, 1, 1.0);
            s.z = gltf_item_float(a, 2, 1.0);
        }
    }
    // glTF: M = T * R * S, i.e. scale first, then rotate, then translate.
    GfxMatrix sm = gfx_matrix_scale(s.x, s.y, s.z);
    GfxMatrix rm = gltf_matrix_from_quaternion(qx, qy, qz, qw);
    GfxMatrix tm = gfx_matrix_translate(t.x, t.y, t.z);
    return gfx_matrix_multiply(gfx_matrix_multiply(sm, rm), tm);
}

// One (node, primitive) instance, geometry already baked into world
// space -- becomes one GfxMesh in the output model.
typedef struct GltfBuiltPrimitive {
    GltfFloatArray positions, texcoords, normals;
    int material_index;  // glTF materials[] index, -1 for none
} GltfBuiltPrimitive;

typedef ARRAY(GltfBuiltPrimitive) GltfBuiltArray;

// Resolves a glTF image (by images[] index) to raw encoded bytes -- either
// a uri (external file or base64 data: URI, same as buffers) or a GLB-
// embedded bufferView -- then decodes it via image_codec. Empty texture
// (id 0) on any failure; model3d_doc.cpp already treats that as "no
// texture", same as an untextured material.
static GfxTexture2D gltf_load_image_texture(const GltfDoc *doc, int image_index, StrView base_dir) {
    const GfxTexture2D none = {0, 0, 0, 1, 0};
    const JsonValue *images = gltf_get(&doc->root, "images");
    if (image_index < 0 || (size_t)image_index >= gltf_size(images)) return none;
    const JsonValue *img = gltf_item(images, (size_t)image_index);

    Str owned = STR_INIT;
    const unsigned char *bytes = NULL;
    size_t len = 0;
    if (gltf_contains(img, "uri")) {
        gltf_resolve_uri(gltf_as_string(gltf_get(img, "uri")), base_dir, &owned);
        bytes = (const unsigned char *)owned.ptr;
        len = owned.len;
    } else if (gltf_contains(img, "bufferView")) {
        int bv_index = gltf_as_int(gltf_get(img, "bufferView"), -1);
        const JsonValue *bvs = gltf_get(&doc->root, "bufferViews");
        if (bv_index < 0 || (size_t)bv_index >= gltf_size(bvs)) return none;
        const JsonValue *bv = gltf_item(bvs, (size_t)bv_index);
        int buf_index = gltf_as_int(gltf_get(bv, "buffer"), -1);
        if (buf_index < 0 || (size_t)buf_index >= doc->buffers.len) return none;
        const Str *buf = &doc->buffers.items[buf_index];
        size_t offset = (size_t)gltf_as_int(gltf_get(bv, "byteOffset"), 0);
        size_t length = (size_t)gltf_as_int(gltf_get(bv, "byteLength"), 0);
        // (Without the C++'s `offset + length > size` wrap-around, which
        // let a huge wrapped range through.)
        if (offset > buf->len || length > buf->len - offset) return none;
        bytes = (const unsigned char *)buf->ptr + offset;
        len = length;
    } else {
        return none;
    }
    if (len == 0) {
        str_free(&owned);
        return none;
    }

    int w = 0, h = 0;
    Str error = STR_INIT;
    unsigned char *pixels = image_codec_decode(bytes, len, &w, &h, &error);
    str_free(&error);
    str_free(&owned);
    if (pixels == NULL) return none;
    GfxImage image = {pixels, w, h, 1, GFX_PIXEL_FORMAT_R8G8B8A8};
    // Same "decode then upload, model3d_doc.cpp reads it back with
    // LoadImageFromTexture" dance the OBJ importer's map_Kd path uses.
    GfxTexture2D tex = gfx_load_texture_from_image(image);
    free(pixels);
    return tex;
}

// std::clamp(v, 0.0, 1.0).
static double gltf_unit_clamp(double v) { return v < 0.0 ? 0.0 : (1.0 < v ? 1.0 : v); }

static unsigned char gltf_to_byte(const JsonValue *v) {
    return (unsigned char)(gltf_unit_clamp(gltf_as_double(v, 1.0)) * 255.0);
}

// The texture a textureInfo object ({"index": n}) names, or none.
static GfxTexture2D gltf_load_texture_info(const GltfDoc *doc, const JsonValue *info, StrView base_dir,
                                           GfxTexture2D current) {
    int tex_index = gltf_as_int(gltf_get(info, "index"), -1);
    const JsonValue *textures = gltf_get(&doc->root, "textures");
    if (tex_index >= 0 && (size_t)tex_index < gltf_size(textures)) {
        int image_index = gltf_as_int(gltf_get(gltf_item(textures, (size_t)tex_index), "source"), -1);
        return gltf_load_image_texture(doc, image_index, base_dir);
    }
    return current;
}

// Reads materials[material_index].pbrMetallicRoughness.baseColorFactor/
// baseColorTexture (Object3D's flat tint + albedo texture) plus, since
// CHESS_SET_BENCHMARK_PLAN.md Phase 1 gave Object3D real roughness/
// metallic scalars and a normal-map slot to put them in,
// pbrMetallicRoughness.roughnessFactor/metallicFactor and
// material.normalTexture. Default white, semi-matte, non-metal,
// textureless material for material_index < 0 (no material on the
// primitive) or any missing/malformed field, matching glTF's own
// defaults (baseColorFactor opaque white, roughnessFactor/metallicFactor
// both 1.0 per spec).
//
// Deliberately NOT read: pbrMetallicRoughness.metallicRoughnessTexture.
// glTF packs that as ONE image (G channel = roughness, B channel =
// metallic, "ORM" convention) -- unpacking it into this app's two
// independent single-channel roughness/metallic texture slots would mean
// decoding and re-splitting the source image at import time, real extra
// work for a case the benchmark task this plan targets (procedurally-
// generated or scalar-driven materials, not glTF ORM textures) doesn't
// need. The *scalar* factors are read regardless of whether the source
// asset also has that texture -- per spec they're always present as the
// texture's multiplier (or the material's own value when there's no
// texture), so this is never "silently wrong," only "doesn't pick up
// per-pixel roughness/metallic variation from that one packed texture."
static GfxMaterial gltf_load_material(const GltfDoc *doc, int material_index, StrView base_dir) {
    GfxMaterial mat;
    memset(&mat, 0, sizeof mat);
    GfxMaterialMap *maps = gfx_material_maps_new(GFX_MAX_MATERIAL_MAPS);
    GfxColor white = GFX_WHITE_INIT;
    maps[GFX_MATERIAL_MAP_ALBEDO].color = white;
    maps[GFX_MATERIAL_MAP_ROUGHNESS].value = 1.0f;
    maps[GFX_MATERIAL_MAP_METALNESS].value = 1.0f;
    mat.maps = maps;
    if (material_index < 0) return mat;

    const JsonValue *materials = gltf_get(&doc->root, "materials");
    if ((size_t)material_index >= gltf_size(materials)) return mat;
    const JsonValue *m = gltf_item(materials, (size_t)material_index);
    const JsonValue *pbr = gltf_get(m, "pbrMetallicRoughness");

    if (gltf_contains(pbr, "baseColorFactor")) {
        const JsonValue *bc = gltf_get(pbr, "baseColorFactor");
        if (gltf_size(bc) == 4) {
            GfxColor c = {gltf_to_byte(gltf_item(bc, 0)), gltf_to_byte(gltf_item(bc, 1)), gltf_to_byte(gltf_item(bc, 2)),
                          gltf_to_byte(gltf_item(bc, 3))};
            maps[GFX_MATERIAL_MAP_ALBEDO].color = c;
        }
    }
    if (gltf_contains(pbr, "baseColorTexture")) {
        maps[GFX_MATERIAL_MAP_ALBEDO].texture = gltf_load_texture_info(doc, gltf_get(pbr, "baseColorTexture"), base_dir,
                                                                       maps[GFX_MATERIAL_MAP_ALBEDO].texture);
    }
    if (gltf_contains(pbr, "roughnessFactor")) {
        maps[GFX_MATERIAL_MAP_ROUGHNESS].value = (float)gltf_unit_clamp(gltf_as_double(gltf_get(pbr, "roughnessFactor"), 1.0));
    }
    if (gltf_contains(pbr, "metallicFactor")) {
        maps[GFX_MATERIAL_MAP_METALNESS].value = (float)gltf_unit_clamp(gltf_as_double(gltf_get(pbr, "metallicFactor"), 1.0));
    }
    if (gltf_contains(m, "normalTexture")) {
        maps[GFX_MATERIAL_MAP_NORMAL].texture = gltf_load_texture_info(doc, gltf_get(m, "normalTexture"), base_dir,
                                                                       maps[GFX_MATERIAL_MAP_NORMAL].texture);
    }
    return mat;
}

static void gltf_built_free(GltfBuiltPrimitive *prim) {
    array_free(&prim->positions);
    array_free(&prim->texcoords);
    array_free(&prim->normals);
}

static void gltf_build_primitive_mesh(const GltfDoc *doc, const JsonValue *primitive, GfxMatrix world,
                                      GltfBuiltArray *out) {
    int mode = gltf_contains(primitive, "mode") ? gltf_as_int(gltf_get(primitive, "mode"), 4) : 4;
    if (mode != 4) return;  // triangle lists only, see this file's top comment
    if (!gltf_contains(primitive, "attributes")) return;
    const JsonValue *attrs = gltf_get(primitive, "attributes");
    if (!gltf_contains(attrs, "POSITION")) return;

    GltfFloatArray positions = ARRAY_INIT, normals = ARRAY_INIT, texcoords = ARRAY_INIT;
    GltfU32Array indices = ARRAY_INIT;
    GltfBuiltPrimitive prim = {ARRAY_INIT, ARRAY_INIT, ARRAY_INIT, -1};

    gltf_read_accessor_floats(doc, gltf_as_int(gltf_get(attrs, "POSITION"), -1), 3, &positions);
    if (positions.len == 0) goto discard;
    if (gltf_contains(attrs, "NORMAL")) gltf_read_accessor_floats(doc, gltf_as_int(gltf_get(attrs, "NORMAL"), -1), 3, &normals);
    if (gltf_contains(attrs, "TEXCOORD_0")) {
        gltf_read_accessor_floats(doc, gltf_as_int(gltf_get(attrs, "TEXCOORD_0"), -1), 2, &texcoords);
    }

    size_t vertex_count = positions.len / 3;
    if (gltf_contains(primitive, "indices")) {
        gltf_read_accessor_indices(doc, gltf_as_int(gltf_get(primitive, "indices"), -1), &indices);
        if (indices.len == 0) goto discard;
    } else {
        array_resize(&indices, vertex_count);
        for (size_t i = 0; i < vertex_count; i++) indices.items[i] = (uint32_t)i;
    }
    if (indices.len % 3 != 0) goto discard;

    array_reserve(&prim.positions, indices.len * 3);
    array_reserve(&prim.texcoords, indices.len * 2);
    array_reserve(&prim.normals, indices.len * 3);
    bool has_normals = normals.len == vertex_count * 3;
    bool has_texcoords = texcoords.len == vertex_count * 2;

    for (size_t k = 0; k < indices.len; k++) {
        uint32_t idx32 = indices.items[k];
        if (idx32 >= vertex_count) goto discard;  // malformed index, bail on this primitive
        size_t idx = idx32;
        GfxVector3 in = {positions.items[idx * 3], positions.items[idx * 3 + 1], positions.items[idx * 3 + 2]};
        GfxVector3 p = gfx_vector3_transform(in, world);
        array_push(&prim.positions, p.x);
        array_push(&prim.positions, p.y);
        array_push(&prim.positions, p.z);

        if (has_normals) {
            GfxVector3 nin = {normals.items[idx * 3], normals.items[idx * 3 + 1], normals.items[idx * 3 + 2]};
            GfxVector3 n = gfx_vector3_normalize(gltf_transform_direction(nin, world));
            array_push(&prim.normals, n.x);
            array_push(&prim.normals, n.y);
            array_push(&prim.normals, n.z);
        } else {
            array_push(&prim.normals, 0.0f);
            array_push(&prim.normals, 1.0f);
            array_push(&prim.normals, 0.0f);
        }

        if (has_texcoords) {
            array_push(&prim.texcoords, texcoords.items[idx * 2]);
            array_push(&prim.texcoords, texcoords.items[idx * 2 + 1]);
        } else {
            array_push(&prim.texcoords, 0.0f);
            array_push(&prim.texcoords, 0.0f);
        }
    }
    prim.material_index = gltf_contains(primitive, "material") ? gltf_as_int(gltf_get(primitive, "material"), -1) : -1;
    array_push(out, prim);
    prim.positions.items = prim.texcoords.items = prim.normals.items = NULL;

discard:
    gltf_built_free(&prim);
    array_free(&positions);
    array_free(&normals);
    array_free(&texcoords);
    array_free(&indices);
}

static void gltf_build_mesh_primitives(const GltfDoc *doc, const JsonValue *mesh, GfxMatrix world,
                                       GltfBuiltArray *out) {
    const JsonValue *prims = gltf_get(mesh, "primitives");
    for (size_t i = 0; i < gltf_items_len(prims); i++) gltf_build_primitive_mesh(doc, &prims->items[i], world, out);
}

static void gltf_walk_node(const GltfDoc *doc, int node_index, GfxMatrix parent_world, GltfBuiltArray *out) {
    const JsonValue *nodes = gltf_get(&doc->root, "nodes");
    if (node_index < 0 || (size_t)node_index >= gltf_size(nodes)) return;
    if (doc->walking[node_index]) return;  // a cycle, see GltfDoc::walking
    doc->walking[node_index] = true;
    const JsonValue *node = gltf_item(nodes, (size_t)node_index);
    GfxMatrix world = gfx_matrix_multiply(gltf_node_local_matrix(node), parent_world);

    if (gltf_contains(node, "mesh")) {
        int mesh_index = gltf_as_int(gltf_get(node, "mesh"), -1);
        const JsonValue *meshes = gltf_get(&doc->root, "meshes");
        if (mesh_index >= 0 && (size_t)mesh_index < gltf_size(meshes)) {
            gltf_build_mesh_primitives(doc, gltf_item(meshes, (size_t)mesh_index), world, out);
        }
    }
    if (gltf_contains(node, "children")) {
        const JsonValue *children = gltf_get(node, "children");
        for (size_t i = 0; i < gltf_items_len(children); i++) {
            gltf_walk_node(doc, gltf_as_int(&children->items[i], -1), world, out);
        }
    }
    doc->walking[node_index] = false;
}

static void gltf_doc_free(GltfDoc *doc) {
    json_free(&doc->root);
    for (size_t i = 0; i < doc->buffers.len; i++) str_free(&doc->buffers.items[i]);
    array_free(&doc->buffers);
    free(doc->walking);
}

GfxModel gfx_load_gltf_model(const char *file_name) {
    GfxModel model;
    memset(&model, 0, sizeof model);
    Str raw = STR_INIT;
    if (!model_read_file(file_name, &raw) || raw.len == 0) {
        fprintf(stderr, "gfx native: glTF import: couldn't open '%s'\n", file_name);
        str_free(&raw);
        return model;
    }

    GltfDoc doc;
    memset(&doc, 0, sizeof doc);
    json_init(&doc.root);
    StrView json_text = str_view(&raw);
    StrView glb_bin = {NULL, 0};
    bool have_glb_bin = false;
    GltfBuiltArray built = ARRAY_INIT;

    if (raw.len >= 12 && memcmp(raw.ptr, "glTF", 4) == 0) {
        // GLB container: 12-byte header, then a JSON chunk and an
        // optional BIN chunk.
        json_text = sv_make("", 0);
        uint32_t total_length = model_read_u32(raw.ptr, 8);
        size_t pos = 12;
        while (pos + 8 <= raw.len && pos + 8 <= total_length) {
            uint32_t chunk_length = model_read_u32(raw.ptr, pos);
            size_t data_start = pos + 8;
            if (data_start + chunk_length > raw.len) break;
            if (memcmp(raw.ptr + pos + 4, "JSON", 4) == 0) {
                json_text = sv_make(raw.ptr + data_start, chunk_length);
            } else if (memcmp(raw.ptr + pos + 4, "BIN\0", 4) == 0) {
                glb_bin = sv_make(raw.ptr + data_start, chunk_length);
                have_glb_bin = true;
            }
            pos = data_start + chunk_length;
        }
        if (json_text.len == 0) {
            fprintf(stderr, "gfx native: glTF import: '%s' is a GLB file with no JSON chunk\n", file_name);
            goto done;
        }
    }

    if (!json_parse(json_text, &doc.root) || doc.root.type != JSON_OBJECT) {
        fprintf(stderr, "gfx native: glTF import: '%s' isn't valid JSON\n", file_name);
        goto done;
    }

    StrView path = sv_from_cstr(file_name);
    StrView base_dir = sv_make(path.ptr, model_dir_len(path.ptr, path.len));
    const JsonValue *buffers = gltf_get(&doc.root, "buffers");
    for (size_t i = 0; i < gltf_items_len(buffers); i++) {
        const JsonValue *buf = &buffers->items[i];
        Str bytes = STR_INIT;
        if (gltf_contains(buf, "uri")) {
            gltf_resolve_uri(gltf_as_string(gltf_get(buf, "uri")), base_dir, &bytes);
        } else if (have_glb_bin) {
            str_set(&bytes, glb_bin);
        }
        array_push(&doc.buffers, bytes);
    }
    doc.walking = (bool *)xcalloc(gltf_size(gltf_get(&doc.root, "nodes")), sizeof(bool));

    if (gltf_contains(&doc.root, "scenes") && gltf_contains(&doc.root, "nodes")) {
        int scene_index = gltf_as_int(gltf_get(&doc.root, "scene"), 0);
        const JsonValue *scenes = gltf_get(&doc.root, "scenes");
        if (scene_index >= 0 && (size_t)scene_index < gltf_size(scenes)) {
            const JsonValue *nodes = gltf_get(gltf_item(scenes, (size_t)scene_index), "nodes");
            for (size_t i = 0; i < gltf_items_len(nodes); i++) {
                gltf_walk_node(&doc, gltf_as_int(&nodes->items[i], -1), gfx_matrix_identity(), &built);
            }
        }
    } else if (gltf_contains(&doc.root, "meshes")) {
        // No scene graph (rare -- e.g. a bare mesh/material library):
        // import every mesh's primitives at identity transform.
        const JsonValue *meshes = gltf_get(&doc.root, "meshes");
        for (size_t i = 0; i < gltf_items_len(meshes); i++) {
            gltf_build_mesh_primitives(&doc, &meshes->items[i], gfx_matrix_identity(), &built);
        }
    }

    if (built.len == 0) {
        fprintf(stderr, "gfx native: glTF import: '%s' has no triangle mesh data\n", file_name);
        goto done;
    }

    GfxMesh *meshes = gfx_meshes_new((int)built.len);
    int *mesh_material = (int *)xmalloc(xmul(built.len, sizeof(int)));
    // Resolve each distinct glTF material index at most once (a texture
    // used by several primitives shouldn't be decoded/uploaded more than
    // once) -- "no material" (-1) is its own entry too, the shared
    // default-white material every materialless primitive points at.
    GltfIntArray unique_gltf_indices = ARRAY_INIT;
    GltfMaterialArray resolved_materials = ARRAY_INIT;
    for (size_t i = 0; i < built.len; i++) {
        GltfBuiltPrimitive *prim = &built.items[i];
        GfxMesh *mesh = &meshes[i];
        int vcount = (int)(prim->positions.len / 3);
        mesh->vertexCount = vcount;
        mesh->triangleCount = vcount / 3;
        // The arrays become the mesh's own (malloc'd, as UnloadMesh frees
        // them; never NULL, as the C++'s new[] never was).
        mesh->vertices = prim->positions.items ? prim->positions.items : (float *)xmalloc(sizeof(float));
        mesh->texcoords = prim->texcoords.items ? prim->texcoords.items : (float *)xmalloc(sizeof(float));
        mesh->normals = prim->normals.items ? prim->normals.items : (float *)xmalloc(sizeof(float));
        prim->positions.items = prim->texcoords.items = prim->normals.items = NULL;

        size_t found = 0;
        while (found < unique_gltf_indices.len && unique_gltf_indices.items[found] != prim->material_index) found++;
        if (found == unique_gltf_indices.len) {
            mesh_material[i] = (int)resolved_materials.len;
            array_push(&unique_gltf_indices, prim->material_index);
            array_push(&resolved_materials, gltf_load_material(&doc, prim->material_index, base_dir));
        } else {
            mesh_material[i] = (int)found;
        }
    }

    GfxMaterial *materials = gfx_materials_new((int)resolved_materials.len);
    memcpy(materials, resolved_materials.items, resolved_materials.len * sizeof(GfxMaterial));

    model.transform = gfx_matrix_identity();
    model.meshCount = (int)built.len;
    model.materialCount = (int)resolved_materials.len;
    model.materials = materials;
    model.meshMaterial = mesh_material;
    model.meshes = meshes;
    array_free(&unique_gltf_indices);
    array_free(&resolved_materials);

done:
    for (size_t i = 0; i < built.len; i++) gltf_built_free(&built.items[i]);
    array_free(&built);
    gltf_doc_free(&doc);
    str_free(&raw);
    return model;
}
