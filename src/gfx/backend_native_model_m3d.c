// Model 3D (.m3d) importer for Stage B8. Hand-written from bzt's public
// binary format spec (https://gitlab.com/bztsrc/model3d) -- a chunked
// binary format ("3DMO" file wrapper, then a HEAD chunk declaring
// per-field integer widths, then CMAP/TMAP/VRTS/BONE/MTRL/MESH/... sibling
// chunks) whose defining trait is that most integer fields (vertex/color/
// texcoord/string-offset indices) are *variable width* -- 1, 2 or 4 bytes,
// chosen per-file by 2-bit fields packed into the HEAD chunk's `types`
// word -- to keep small models small.
//
// Reads geometry only, same scope as this file's OBJ/IQM/VOX siblings:
// every MESH chunk's triangle stream is flattened into one GfxMesh
// (M3D's per-material multi-mesh split and its BONE/skin/ACTN animation
// data are read by nothing downstream of LoadModel -- see this codebase's
// own note on model3d_doc.cpp's "decode, copy geometry out, discard"
// pattern -- so neither is worth the added complexity here). M3D's own
// voxel-chunk encoding (VOXT/VOXD, an alternate way to store what's
// already this codebase's dedicated VOX importer's job) is skipped for
// the same reason: out of scope, not the common case for this format.
//
// M3D's "distribution" flavor deflate-compresses everything after the
// HEAD lookup point; decoded via deflate.h's zlib-wrapped inflate (mep's
// own in-house DEFLATE codec -- see MINIZ_REMOVAL_PLAN.md) since M3D's
// compressed body uses the same zlib framing (RFC 1950) PNG's IDAT
// chunks do, not ZIP's -- one shared codec for both, not a separate
// implementation per container.

#include "gfx/model_loaders.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/str.h"
#include "deflate.h"
#include "gfx/model_read_util.h"
#include "gfx/vecmath.h"

#define M3D_UNDEF 0xFFFFFFFFu

// A byte buffer the chunk readers below work on (the file, or its
// inflated body).
typedef struct M3dBuf {
    const char *data;
    size_t size;
} M3dBuf;

static double m3d_read_f64(M3dBuf buf, size_t offset) {
    double v = 0.0;
    memcpy(&v, buf.data + offset, sizeof(v));
    return v;
}

static bool m3d_chunk_is(M3dBuf buf, size_t offset, const char *magic) {
    return offset + 4 <= buf.size && memcmp(buf.data + offset, magic, 4) == 0;
}

// A variable-width (1/2/4-byte) index field: values near the top of the
// field's range mean "undefined", matching m3d.h's own _m3d_getidx().
// A field running past the end of the buffer (a truncated MESH chunk's
// last face) reads as undefined too -- the C++ original read past the
// end of its buffer there.
static uint32_t m3d_read_idx(M3dBuf buf, size_t offset, int width) {
    if (offset > buf.size || (size_t)width > buf.size - offset) return M3D_UNDEF;
    switch (width) {
        case 1: {
            uint8_t b = (uint8_t)buf.data[offset];
            return b >= 254 ? M3D_UNDEF : b;
        }
        case 2: {
            uint16_t v = model_read_u16(buf.data, offset);
            return v >= 65534 ? M3D_UNDEF : v;
        }
        case 4:
            return model_read_u32(buf.data, offset);
        default:
            return M3D_UNDEF;
    }
}

// Vertex/texcoord coordinates are quantized to 1/2/4/8 bytes; signed
// (vertex positions, normals -- range roughly [-1,1]) vs. unsigned
// (texcoords -- range [0,1]) use different fixed-point conventions.
static float m3d_read_signed_norm(M3dBuf buf, size_t offset, int width) {
    switch (width) {
        case 1: return (float)(int8_t)buf.data[offset] / 127.0f;
        case 2: return (float)(int16_t)model_read_u16(buf.data, offset) / 32767.0f;
        case 4: return model_read_f32(buf.data, offset);
        case 8: return (float)m3d_read_f64(buf, offset);
        default: return 0.0f;
    }
}
static float m3d_read_unsigned_norm(M3dBuf buf, size_t offset, int width) {
    switch (width) {
        case 1: return (float)(uint8_t)buf.data[offset] / 255.0f;
        case 2: return (float)model_read_u16(buf.data, offset) / 65535.0f;
        case 4: return model_read_f32(buf.data, offset);
        case 8: return (float)m3d_read_f64(buf, offset);
        default: return 0.0f;
    }
}

typedef struct M3dVertex {
    float x, y, z;
    unsigned char color[4];
    bool has_color;
} M3dVertex;

typedef struct M3dFace {
    uint32_t vertex[3];
    uint32_t texcoord[3];
    uint32_t normal[3];
} M3dFace;

typedef struct M3dTexcoord {
    float u, v;
} M3dTexcoord;

typedef ARRAY(uint32_t) M3dU32Array;
typedef ARRAY(M3dVertex) M3dVertexArray;
typedef ARRAY(M3dTexcoord) M3dTexcoordArray;
typedef ARRAY(M3dFace) M3dFaceArray;
typedef ARRAY(float) M3dFloatArray;
typedef ARRAY(unsigned char) M3dByteArray;

GfxModel gfx_load_m3d_model(const char *file_name) {
    GfxModel model;
    memset(&model, 0, sizeof model);
    Str file = STR_INIT;
    if (!model_read_file(file_name, &file)) {
        fprintf(stderr, "gfx native: M3D import: couldn't open '%s'\n", file_name);
        return model;
    }
    const M3dBuf file_buf = {file.ptr, file.len};

    if (file_buf.size < 8 || memcmp(file_buf.data, "3DMO", 4) != 0) {
        fprintf(stderr, "gfx native: M3D import: '%s' isn't a valid M3D file\n", file_name);
        str_free(&file);
        return model;
    }
    size_t declared_len = model_read_u32(file_buf.data, 4);
    if (declared_len > file_buf.size) declared_len = file_buf.size;
    size_t pos = 8;

    if (m3d_chunk_is(file_buf, pos, "PRVW")) {
        // A PRVW tag with no room for its length (the C++ original read
        // past the end here) counts as a zero length.
        uint32_t prvw_len = pos + 8 <= file_buf.size ? model_read_u32(file_buf.data, pos + 4) : 0;
        if (prvw_len < 8) prvw_len = 8;
        pos += prvw_len;
    }
    if (pos > declared_len) {
        fprintf(stderr, "gfx native: M3D import: '%s' has a malformed preview chunk\n", file_name);
        str_free(&file);
        return model;
    }

    // From here on, everything is read out of `work` -- either the
    // original file bytes (uncompressed body) or an inflated copy
    // (compressed "distribution" body), always starting at the HEAD
    // chunk so the rest of this function doesn't need to know which.
    Str inflated = STR_INIT;
    M3dBuf work = file_buf;
    size_t head_start = pos;

    if (!m3d_chunk_is(file_buf, pos, "HEAD")) {
        size_t comp_len = declared_len - pos;
        bool ok = deflate_inflate_zlib((const unsigned char *)file_buf.data + pos, comp_len, &inflated);
        if (!ok) {
            fprintf(stderr, "gfx native: M3D import: '%s' body isn't valid HEAD or zlib data\n", file_name);
            str_free(&inflated);
            str_free(&file);
            return model;
        }
        work.data = inflated.ptr;
        work.size = inflated.len;
        if (!m3d_chunk_is(work, 0, "HEAD")) {
            fprintf(stderr, "gfx native: M3D import: '%s' decompressed body has no HEAD chunk\n", file_name);
            str_free(&inflated);
            str_free(&file);
            return model;
        }
        head_start = 0;
    }

    M3dU32Array cmap = ARRAY_INIT;
    M3dVertexArray vertices = ARRAY_INIT;
    M3dTexcoordArray tmap = ARRAY_INIT;
    M3dFaceArray faces = ARRAY_INIT;
    M3dFloatArray positions = ARRAY_INIT, texcoords = ARRAY_INIT, normals = ARRAY_INIT;
    M3dByteArray colors = ARRAY_INIT;

    if (head_start + 16 > work.size) {
        fprintf(stderr, "gfx native: M3D import: '%s' HEAD chunk is truncated\n", file_name);
        goto done;
    }
    uint32_t head_length = model_read_u32(work.data, head_start + 4);
    float scale = model_read_f32(work.data, head_start + 8);
    if (scale <= 0.0f) scale = 1.0f;
    uint32_t types = model_read_u32(work.data, head_start + 12);
    // Field widths, decoded the same way m3d.h's own loader does: a 2-bit
    // field per index kind, 1<<field gives the byte width; several kinds
    // (color/texcoord/string/skin index here -- others exist for
    // bones/actions/shapes/voxels, unused since those chunks are skipped)
    // use width 8 to mean "0: field doesn't exist in the file at all".
    int vc_s = 1 << ((types >> 0) & 3);
    int vi_s = 1 << ((types >> 2) & 3);
    int si_s = 1 << ((types >> 4) & 3);
    int ci_s = 1 << ((types >> 6) & 3);
    int ti_s = 1 << ((types >> 8) & 3);
    int sk_s = 1 << ((types >> 14) & 3);
    if (ci_s == 8) ci_s = 0;
    if (ti_s == 8) ti_s = 0;
    if (sk_s == 8) sk_s = 0;
    if (vi_s > 4 || si_s > 4 || vc_s > 8) {
        fprintf(stderr, "gfx native: M3D import: '%s' uses an index/coordinate width this importer doesn't support\n",
                file_name);
        goto done;
    }

    size_t next_chunk = head_start + head_length;
    if (next_chunk > work.size) {
        fprintf(stderr, "gfx native: M3D import: '%s' HEAD chunk length overruns the file\n", file_name);
        goto done;
    }

    size_t chunk_pos = next_chunk;
    while (chunk_pos + 8 <= work.size && !m3d_chunk_is(work, chunk_pos, "OMD3")) {
        uint32_t chunk_len = model_read_u32(work.data, chunk_pos + 4);
        if (chunk_len < 8 || chunk_pos + chunk_len > work.size) break;
        size_t content_start = chunk_pos + 8;
        size_t content_len = chunk_len - 8;

        if (m3d_chunk_is(work, chunk_pos, "CMAP")) {
            array_resize(&cmap, content_len / 4);
            for (size_t i = 0; i < cmap.len; i++) cmap.items[i] = model_read_u32(work.data, content_start + i * 4);
        } else if (m3d_chunk_is(work, chunk_pos, "TMAP") && vc_s <= 4) {
            size_t reclen = (size_t)vc_s * 2;
            if (reclen > 0) {
                size_t count = content_len / reclen;
                for (size_t i = 0; i < count; i++) {
                    size_t p = content_start + i * reclen;
                    M3dTexcoord tc;
                    tc.u = m3d_read_unsigned_norm(work, p, vc_s);
                    tc.v = m3d_read_unsigned_norm(work, p + (size_t)vc_s, vc_s);
                    array_push(&tmap, tc);
                }
            }
        } else if (m3d_chunk_is(work, chunk_pos, "VRTS")) {
            size_t reclen = (size_t)ci_s + (size_t)sk_s + 4 * (size_t)vc_s;
            if (reclen > 0) {
                size_t count = content_len / reclen;
                size_t p = content_start;
                for (size_t i = 0; i < count; i++) {
                    M3dVertex v = {0, 0, 0, {255, 255, 255, 255}, false};
                    v.x = m3d_read_signed_norm(work, p, vc_s);
                    v.y = m3d_read_signed_norm(work, p + (size_t)vc_s, vc_s);
                    v.z = m3d_read_signed_norm(work, p + 2 * (size_t)vc_s, vc_s);
                    // vertex.w (4th quantized field) is a bone-blend weight, unused here.
                    p += 4 * (size_t)vc_s;
                    if (ci_s > 0) {
                        uint32_t packed;
                        if (ci_s == 4) packed = model_read_u32(work.data, p);
                        else if (ci_s == 2) packed = cmap.len == 0 ? 0 : cmap.items[model_read_u16(work.data, p) % cmap.len];
                        else packed = cmap.len == 0 ? 0 : cmap.items[(uint8_t)work.data[p] % cmap.len];
                        memcpy(v.color, &packed, 4);
                        v.has_color = (v.color[3] != 0);
                        p += (size_t)ci_s;
                    }
                    p += (size_t)sk_s;  // skin (bone weights) index -- unused, skipped
                    array_push(&vertices, v);
                }
            }
        } else if (m3d_chunk_is(work, chunk_pos, "MESH")) {
            size_t p = content_start;
            size_t chunk_end = chunk_pos + chunk_len;
            while (p < chunk_end) {
                uint8_t ctrl = (uint8_t)work.data[p++];
                int n = ctrl >> 4;
                int k = ctrl & 15;
                if (n == 0) {
                    // "use material" / "use parameter" control record --
                    // both just carry a string-table offset (si_s bytes)
                    // this geometry-only importer has no use for.
                    p += (size_t)si_s;
                    continue;
                }
                if (n != 3) {
                    fprintf(stderr, "gfx native: M3D import: '%s' has a non-triangle MESH primitive, skipping rest\n",
                            file_name);
                    break;
                }
                M3dFace face = {{M3D_UNDEF, M3D_UNDEF, M3D_UNDEF},
                                {M3D_UNDEF, M3D_UNDEF, M3D_UNDEF},
                                {M3D_UNDEF, M3D_UNDEF, M3D_UNDEF}};
                for (int j = 0; j < 3 && p + (size_t)vi_s <= chunk_end; j++) {
                    face.vertex[j] = m3d_read_idx(work, p, vi_s);
                    p += (size_t)vi_s;
                    if (k & 1) {
                        face.texcoord[j] = ti_s > 0 ? m3d_read_idx(work, p, ti_s) : M3D_UNDEF;
                        p += (size_t)ti_s;
                    }
                    if (k & 2) {
                        face.normal[j] = m3d_read_idx(work, p, vi_s);
                        p += (size_t)vi_s;
                    }
                    if (k & 4) p += (size_t)vi_s;  // morph-target vertex index, unused
                }
                array_push(&faces, face);
            }
        }
        // BONE/MTRL/ACTN/LBLS/ASET/SHPE/VOXT/VOXD/PRVW and any unknown
        // chunk: intentionally skipped, see this file's own top comment.
        chunk_pos += chunk_len;
    }

    if (faces.len == 0 || vertices.len == 0) {
        fprintf(stderr, "gfx native: M3D import: '%s' has no triangle mesh data\n", file_name);
        goto done;
    }

    for (size_t fi = 0; fi < faces.len; fi++) {
        const M3dFace *face = &faces.items[fi];
        bool valid = true;
        GfxVector3 pos3[3];
        for (int j = 0; j < 3; j++) {
            if (face->vertex[j] == M3D_UNDEF || face->vertex[j] >= vertices.len) {
                valid = false;
                break;
            }
            const M3dVertex *v = &vertices.items[face->vertex[j]];
            GfxVector3 scaled = {v->x * scale, v->y * scale, v->z * scale};
            pos3[j] = scaled;
        }
        if (!valid) continue;

        // Flat fallback normal (this face's own plane), used for any
        // corner that has no explicit normal index.
        GfxVector3 flat = gfx_vector3_normalize(gfx_vector3_cross_product(gfx_vector3_subtract(pos3[1], pos3[0]),
                                                                          gfx_vector3_subtract(pos3[2], pos3[0])));

        for (int j = 0; j < 3; j++) {
            array_push(&positions, pos3[j].x);
            array_push(&positions, pos3[j].y);
            array_push(&positions, pos3[j].z);

            const M3dVertex *v = &vertices.items[face->vertex[j]];
            for (int c = 0; c < 4; c++) array_push(&colors, v->has_color ? v->color[c] : (unsigned char)255);

            if (face->texcoord[j] != M3D_UNDEF && face->texcoord[j] < tmap.len) {
                array_push(&texcoords, tmap.items[face->texcoord[j]].u);
                array_push(&texcoords, 1.0f - tmap.items[face->texcoord[j]].v);
            } else {
                array_push(&texcoords, 0.0f);
                array_push(&texcoords, 0.0f);
            }

            if (face->normal[j] != M3D_UNDEF && face->normal[j] < vertices.len) {
                const M3dVertex *nv = &vertices.items[face->normal[j]];
                array_push(&normals, nv->x);
                array_push(&normals, nv->y);
                array_push(&normals, nv->z);
            } else {
                array_push(&normals, flat.x);
                array_push(&normals, flat.y);
                array_push(&normals, flat.z);
            }
        }
    }

    if (positions.len == 0) {
        fprintf(stderr, "gfx native: M3D import: '%s' has no usable triangles\n", file_name);
        goto done;
    }

    GfxMesh *meshes = gfx_meshes_new(1);
    int vcount = (int)(positions.len / 3);
    meshes[0].vertexCount = vcount;
    meshes[0].triangleCount = vcount / 3;
    // The arrays become the mesh's own (malloc'd, as UnloadMesh frees them).
    meshes[0].vertices = positions.items;
    meshes[0].texcoords = texcoords.items;
    meshes[0].normals = normals.items;
    meshes[0].colors = colors.items;
    positions.items = texcoords.items = normals.items = NULL;
    colors.items = NULL;

    model.transform = gfx_matrix_identity();
    model.meshCount = 1;
    model.meshes = meshes;

done:
    array_free(&cmap);
    array_free(&vertices);
    array_free(&tmap);
    array_free(&faces);
    array_free(&positions);
    array_free(&texcoords);
    array_free(&normals);
    array_free(&colors);
    str_free(&inflated);
    str_free(&file);
    return model;
}
