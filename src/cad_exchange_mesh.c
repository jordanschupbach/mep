// STL, OBJ and glTF: Part B.5's mesh, spelled three ways (Part F.4).

#include "cad_exchange.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"

static void mesh_reset(CadTessellationMesh *m) {
    cad_tessellation_mesh_free(m);
    memset(m, 0, sizeof *m);
}

static bool build_mesh(const CadModel *model, const CadEntityId *bodies, size_t body_count,
                       const CadMeshExportOptions *options, CadTessellationMesh *out, Str *error) {
    str_clear(error);
    if (body_count == 0) {
        str_set(error, SV_LIT("there are no bodies to export"));
        return false;
    }
    for (size_t b = 0; b < body_count; ++b) {
        CadTessellationMesh one;
        memset(&one, 0, sizeof one);
        if (!cad_tessellate_body(model, bodies[b], &options->tessellation, &one, error)) {
            cad_tessellation_mesh_free(&one);
            return false;
        }
        const int base = cad_tessellation_mesh_vertex_count(out);
        for (size_t i = 0; i < one.positions.len; ++i) array_push(&out->positions, one.positions.items[i]);
        for (size_t i = 0; i < one.normals.len; ++i) array_push(&out->normals, one.normals.items[i]);
        for (size_t i = 0; i < one.indices.len; ++i) array_push(&out->indices, base + one.indices.items[i]);
        for (size_t i = 0; i < one.triangle_face.len; ++i) array_push(&out->triangle_face, one.triangle_face.items[i]);
        cad_tessellation_mesh_free(&one);
    }
    return true;
}

// The face normal, which is what STL stores -- and it stores the
// *triangle's*, not the surface's, because a viewer that trusted a
// smoothed normal on a flat facet would shade a cube like a ball.
static CadVec3 facet_normal(const CadTessellationMesh *mesh, size_t triangle) {
    const CadVec3 a = mesh->positions.items[(size_t)mesh->indices.items[triangle * 3]];
    const CadVec3 b = mesh->positions.items[(size_t)mesh->indices.items[triangle * 3 + 1]];
    const CadVec3 c = mesh->positions.items[(size_t)mesh->indices.items[triangle * 3 + 2]];
    const CadVec3 n = cad_v3_cross(cad_v3_sub(b, a), cad_v3_sub(c, a));
    return cad_v3_length_squared(n) > 0.0 ? cad_v3_normalized(n) : cad_v3(0.0, 0.0, 1.0);
}

static void append_little_endian(Str *out, uint32_t value) {
    for (int i = 0; i < 4; ++i) str_push(out, (char)(unsigned char)((value >> (8 * i)) & 0xFF));
}

static void append_float(Str *out, double value) {
    const float f = (float)value;
    uint32_t bits = 0;
    memcpy(&bits, &f, sizeof(bits));
    append_little_endian(out, bits);
}

static const char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void append_base64(Str *out, const Str *data) {
    const unsigned char *d = (const unsigned char *)str_cstr(data);
    const size_t n = data->len;
    str_reserve(out, out->len + (n + 2) / 3 * 4);
    size_t i = 0;
    while (i + 2 < n) {
        const uint32_t triple = ((uint32_t)d[i] << 16) | ((uint32_t)d[i + 1] << 8) | (uint32_t)d[i + 2];
        str_push(out, kBase64[(triple >> 18) & 0x3F]);
        str_push(out, kBase64[(triple >> 12) & 0x3F]);
        str_push(out, kBase64[(triple >> 6) & 0x3F]);
        str_push(out, kBase64[triple & 0x3F]);
        i += 3;
    }
    if (i + 1 == n) {
        const uint32_t triple = (uint32_t)d[i] << 16;
        str_push(out, kBase64[(triple >> 18) & 0x3F]);
        str_push(out, kBase64[(triple >> 12) & 0x3F]);
        str_append(out, SV_LIT("=="));
    } else if (i + 2 == n) {
        const uint32_t triple = ((uint32_t)d[i] << 16) | ((uint32_t)d[i + 1] << 8);
        str_push(out, kBase64[(triple >> 18) & 0x3F]);
        str_push(out, kBase64[(triple >> 12) & 0x3F]);
        str_push(out, kBase64[(triple >> 6) & 0x3F]);
        str_push(out, '=');
    }
}

static void append_number(Str *out, double v) {
    char buffer[64];
    snprintf(buffer, sizeof(buffer), "%.9g", v);
    str_append_cstr(out, buffer);
}

// " x y z\n" after `prefix`, as the ASCII formats spell a point.
static void append_point_line(Str *out, const char *prefix, CadVec3 p) {
    str_append_cstr(out, prefix);
    append_number(out, p.x);
    str_push(out, ' ');
    append_number(out, p.y);
    str_push(out, ' ');
    append_number(out, p.z);
    str_push(out, '\n');
}

bool cad_write_stl(const CadModel *model, const CadEntityId *bodies, size_t body_count, Str *out, Str *error,
                   const CadMeshExportOptions *options) {
    str_clear(out);
    CadTessellationMesh mesh;
    memset(&mesh, 0, sizeof mesh);
    if (!build_mesh(model, bodies, body_count, options, &mesh, error)) {
        cad_tessellation_mesh_free(&mesh);
        return false;
    }
    const size_t triangles = (size_t)cad_tessellation_mesh_triangle_count(&mesh);

    if (options->ascii_stl) {
        str_append(out, SV_LIT("solid "));
        str_append(out, options->name);
        str_push(out, '\n');
        for (size_t t = 0; t < triangles; ++t) {
            append_point_line(out, "facet normal ", facet_normal(&mesh, t));
            str_append(out, SV_LIT("  outer loop\n"));
            for (size_t k = 0; k < 3; ++k) {
                append_point_line(out, "    vertex ", mesh.positions.items[(size_t)mesh.indices.items[t * 3 + k]]);
            }
            str_append(out, SV_LIT("  endloop\nendfacet\n"));
        }
        str_append(out, SV_LIT("endsolid "));
        str_append(out, options->name);
        str_push(out, '\n');
        cad_tessellation_mesh_free(&mesh);
        return true;
    }

    // Binary: an eighty-byte header that must not begin with "solid",
    // since that is how every reader tells the two apart.
    str_append(out, SV_LIT("mep binary STL: "));
    str_append(out, options->name);
    if (out->len > 80) str_truncate(out, 80);
    while (out->len < 80) str_push(out, ' ');
    append_little_endian(out, (uint32_t)triangles);
    for (size_t t = 0; t < triangles; ++t) {
        const CadVec3 n = facet_normal(&mesh, t);
        append_float(out, n.x);
        append_float(out, n.y);
        append_float(out, n.z);
        for (size_t k = 0; k < 3; ++k) {
            const CadVec3 p = mesh.positions.items[(size_t)mesh.indices.items[t * 3 + k]];
            append_float(out, p.x);
            append_float(out, p.y);
            append_float(out, p.z);
        }
        str_push(out, '\0');
        str_push(out, '\0');
    }
    cad_tessellation_mesh_free(&mesh);
    return true;
}

// The end of the third whitespace-separated run after `p`: as far as
// sscanf("%lf %lf %lf") can look, since a number never spans whitespace.
static char *three_tokens_end(char *p) {
    for (int k = 0; k < 3; ++k) {
        while (*p == ' ' || (*p >= '\t' && *p <= '\r')) ++p;
        while (*p != '\0' && !(*p == ' ' || (*p >= '\t' && *p <= '\r'))) ++p;
    }
    return p;
}

static void push_vertex(CadTessellationMesh *out, CadVec3 p, CadVec3 n) {
    array_push(&out->indices, cad_tessellation_mesh_vertex_count(out));
    array_push(&out->positions, p);
    array_push(&out->normals, n);
}

static uint32_t read_u32(const unsigned char *text, size_t at) {
    uint32_t value = 0;
    for (int i = 0; i < 4; ++i) value |= (uint32_t)text[at + (size_t)i] << (8 * i);
    return value;
}

static double read_float(const unsigned char *text, size_t at) {
    const uint32_t bits = read_u32(text, at);
    float f = 0.0f;
    memcpy(&f, &bits, sizeof(f));
    return (double)f;
}

bool cad_read_stl(StrView text, CadTessellationMesh *out, Str *error) {
    str_clear(error);
    mesh_reset(out);
    const bool ascii = text.len > 5 && memcmp(text.ptr, "solid", 5) == 0 &&
                       sv_find(text, SV_LIT("facet"), 0) != SV_NPOS;
    if (ascii) {
        // sscanf reads up to a NUL, as it did on the std::string's c_str().
        char *copy = (char *)malloc(text.len + 1);
        memcpy(copy, text.ptr, text.len);
        copy[text.len] = '\0';
        bool ok = true;
        size_t pos = 0;
        while ((pos = sv_find(text, SV_LIT("vertex"), pos)) != SV_NPOS) {
            pos += 6;
            // A NUL just past the character that ends what sscanf could
            // read keeps it from measuring the rest of the file on every call.
            char *end = three_tokens_end(copy + pos);
            if (*end != '\0') ++end;
            const char saved = *end;
            *end = '\0';
            CadVec3 p = cad_v3(0.0, 0.0, 0.0);
            const int got = sscanf(copy + pos, "%lf %lf %lf", &p.x, &p.y, &p.z);
            *end = saved;
            if (got != 3) {
                str_set(error, SV_LIT("a vertex line is malformed"));
                ok = false;
                break;
            }
            push_vertex(out, p, cad_v3(0.0, 0.0, 1.0));
        }
        free(copy);
        if (!ok) return false;
        if (out->positions.len % 3 != 0) {
            str_set(error, SV_LIT("the file has a triangle with the wrong number of vertices"));
            return false;
        }
        for (size_t i = 0; i < out->positions.len / 3; ++i) array_push(&out->triangle_face, CAD_NO_ENTITY);
        return true;
    }
    if (text.len < 84) {
        str_set(error, SV_LIT("the file is too short to be a binary STL"));
        return false;
    }
    const unsigned char *bytes = (const unsigned char *)text.ptr;
    const uint32_t count = read_u32(bytes, 80);
    if (text.len < 84 + (size_t)count * 50) {
        str_clear(error);
        str_appendf(error, "the file says it has %u triangles and is not long enough to hold them", count);
        return false;
    }
    for (uint32_t t = 0; t < count; ++t) {
        const size_t at = 84 + (size_t)t * 50;
        for (size_t k = 0; k < 3; ++k) {
            const size_t v = at + 12 + k * 12;
            push_vertex(out, cad_v3(read_float(bytes, v), read_float(bytes, v + 4), read_float(bytes, v + 8)),
                        cad_v3(read_float(bytes, at), read_float(bytes, at + 4), read_float(bytes, at + 8)));
        }
        array_push(&out->triangle_face, CAD_NO_ENTITY);
    }
    return true;
}

bool cad_write_obj(const CadModel *model, const CadEntityId *bodies, size_t body_count, Str *out, Str *error,
                   const CadMeshExportOptions *options) {
    str_clear(out);
    CadTessellationMesh mesh;
    memset(&mesh, 0, sizeof mesh);
    if (!build_mesh(model, bodies, body_count, options, &mesh, error)) {
        cad_tessellation_mesh_free(&mesh);
        return false;
    }
    str_append(out, SV_LIT("# written by mep\no "));
    str_append(out, options->name);
    str_push(out, '\n');
    for (size_t i = 0; i < mesh.positions.len; ++i) append_point_line(out, "v ", mesh.positions.items[i]);
    for (size_t i = 0; i < mesh.normals.len; ++i) append_point_line(out, "vn ", mesh.normals.items[i]);
    // OBJ indexes from one, which is the single most common thing to get
    // wrong about it.
    for (size_t t = 0; t + 2 < mesh.indices.len; t += 3) {
        str_push(out, 'f');
        for (size_t k = 0; k < 3; ++k) {
            const int index = mesh.indices.items[t + k] + 1;
            str_appendf(out, " %d//%d", index, index);
        }
        str_push(out, '\n');
    }
    cad_tessellation_mesh_free(&mesh);
    return true;
}

static void append_corner(Str *out, bool empty, double x, double y, double z) {
    if (empty) {
        str_append(out, SV_LIT("[0,0,0]"));
        return;
    }
    str_push(out, '[');
    append_number(out, x);
    str_push(out, ',');
    append_number(out, y);
    str_push(out, ',');
    append_number(out, z);
    str_push(out, ']');
}

bool cad_write_gltf(const CadModel *model, const CadEntityId *bodies, size_t body_count, Str *out, Str *error,
                    const CadMeshExportOptions *options) {
    str_clear(out);
    CadTessellationMesh mesh;
    memset(&mesh, 0, sizeof mesh);
    if (!build_mesh(model, bodies, body_count, options, &mesh, error)) {
        cad_tessellation_mesh_free(&mesh);
        return false;
    }
    if (mesh.positions.len > 0xFFFFFFFFu) {
        str_set(error, SV_LIT("the mesh has more vertices than glTF can index"));
        cad_tessellation_mesh_free(&mesh);
        return false;
    }

    // One buffer: positions, then normals, then indices. glTF requires
    // each accessor's offset to be a multiple of its component size, and
    // all three here are four bytes, so packing them in order is enough.
    Str buffer = STR_INIT;
    CadBox3 extent = cad_box3_empty();
    for (size_t i = 0; i < mesh.positions.len; ++i) {
        const CadVec3 p = mesh.positions.items[i];
        append_float(&buffer, p.x);
        append_float(&buffer, p.y);
        append_float(&buffer, p.z);
        cad_box3_expand(&extent, p);
    }
    const size_t normals_at = buffer.len;
    for (size_t i = 0; i < mesh.normals.len; ++i) {
        const CadVec3 n = mesh.normals.items[i];
        append_float(&buffer, n.x);
        append_float(&buffer, n.y);
        append_float(&buffer, n.z);
    }
    const size_t indices_at = buffer.len;
    for (size_t i = 0; i < mesh.indices.len; ++i) append_little_endian(&buffer, (uint32_t)mesh.indices.items[i]);

    const size_t vertices = mesh.positions.len;
    const bool empty = cad_box3_is_empty(&extent);
    str_append(out, SV_LIT("{\"asset\":{\"version\":\"2.0\",\"generator\":\"mep\"},"
                           "\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
                           "\"nodes\":[{\"mesh\":0,\"name\":\""));
    str_append(out, options->name);
    str_append(out, SV_LIT("\"}],\"meshes\":[{\"name\":\""));
    str_append(out, options->name);
    str_append(out, SV_LIT("\",\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1},\"indices\":2,\"mode\":4}]}],"
                           "\"buffers\":[{\"byteLength\":"));
    str_appendf(out, "%zu", buffer.len);
    str_append(out, SV_LIT(",\"uri\":\"data:application/octet-stream;base64,"));
    append_base64(out, &buffer);
    str_appendf(out,
                "\"}],"
                "\"bufferViews\":["
                "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":%zu,\"target\":34962},"
                "{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":%zu,\"target\":34962},"
                "{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":%zu,\"target\":34963}],"
                "\"accessors\":["
                "{\"bufferView\":0,\"componentType\":5126,\"count\":%zu,\"type\":\"VEC3\",\"min\":",
                normals_at, normals_at, indices_at - normals_at, indices_at, buffer.len - indices_at, vertices);
    append_corner(out, empty, extent.x.lo, extent.y.lo, extent.z.lo);
    str_append(out, SV_LIT(",\"max\":"));
    append_corner(out, empty, extent.x.hi, extent.y.hi, extent.z.hi);
    str_appendf(out,
                "},"
                "{\"bufferView\":1,\"componentType\":5126,\"count\":%zu,\"type\":\"VEC3\"},"
                "{\"bufferView\":2,\"componentType\":5125,\"count\":%zu,\"type\":\"SCALAR\"}]}",
                vertices, mesh.indices.len);
    str_free(&buffer);
    cad_tessellation_mesh_free(&mesh);
    return true;
}
