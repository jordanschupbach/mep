// Inter-Quake Model (.iqm) importer for Stage B8. Hand-written from the
// public IQM format spec (Lee Salzman, used by Sauerbraten/Cube 2 and
// widely as a simple animated-model interchange format) -- a small,
// stable binary format, no vendored parser needed.
//
// Static geometry only: reads position/texcoord/normal vertex arrays and
// triangle indices, one GfxMesh per iqmmesh entry. Skeleton/joints/
// poses/animation frames are deliberately not read -- GfxMesh (and
// model3d_doc.h's Object3D above it) has no rigging/skinning
// representation to import them into; every mesh comes out as a plain
// static bind-pose shape, same scope limitation as the OBJ importer's
// own "geometry only" note.
//
// All multi-byte fields are read via memcpy into a local
// (model_read_u32/model_read_f32), never through a cast-and-dereference
// of a misaligned pointer into the raw file buffer -- avoids both real
// alignment UB and mep's own -Wcast-align.

#include "gfx/model_loaders.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "base/str.h"
#include "gfx/model_read_util.h"
#include "gfx/vecmath.h"

#define IQM_POSITION 0u
#define IQM_TEXCOORD 1u
#define IQM_NORMAL 2u
#define IQM_FLOAT 7u

// One IQM_POSITION/TEXCOORD/NORMAL vertex array descriptor, resolved
// from the file's iqmvertexarray list below.
typedef struct IqmVertexArrayInfo {
    bool present;
    uint32_t format;
    uint32_t size;
    uint32_t offset;
} IqmVertexArrayInfo;

// True if vertices first..first+count-1 of `va` (each `va.size` floats,
// of which the first `need` bytes are read) lie inside a `buf_size`-byte
// file -- no vertex index wraps past 2^32 and no offset past the end.
static bool iqm_vertex_range_ok(IqmVertexArrayInfo va, uint64_t first, uint64_t count, uint64_t need,
                                size_t buf_size) {
    if (count == 0) return true;
    uint64_t stride = (uint64_t)va.size * 4;
    uint64_t last = first + count - 1;
    if (last > UINT32_MAX) return false;
    if (va.offset > buf_size || need > buf_size - va.offset) return false;
    return last <= (buf_size - va.offset - need) / stride;
}

GfxModel gfx_load_iqm_model(const char *file_name) {
    GfxModel model;
    memset(&model, 0, sizeof model);
    Str file = STR_INIT;
    if (!model_read_file(file_name, &file)) {
        fprintf(stderr, "gfx native: IQM import: couldn't open '%s'\n", file_name);
        return model;
    }
    const char *buf = file.ptr;
    const size_t buf_size = file.len;

    // Header layout (124 bytes total): 16-byte magic, then 27 uint32
    // fields. Named offsets rather than a struct overlay -- see this
    // file's own top comment on why.
    const size_t header_size = 124;
    // Compare exactly the 16 bytes of the file's magic field -- the
    // string literal "INTERQUAKEMODEL\0" is itself 17 bytes (16 content
    // bytes plus the compiler's own auto-appended terminator), and byte
    // 16 of the *file* is the start of the version field, not a second
    // null; comparing 17 bytes here compared that against 0 and always
    // failed.
    if (buf_size < header_size || memcmp(buf, "INTERQUAKEMODEL\0", 16) != 0) {
        fprintf(stderr, "gfx native: IQM import: '%s' isn't a valid IQM file\n", file_name);
        str_free(&file);
        return model;
    }
    uint32_t version = model_read_u32(buf, 16);
    if (version != 2) {
        fprintf(stderr, "gfx native: IQM import: '%s' has unsupported version %u (need 2)\n", file_name, version);
        str_free(&file);
        return model;
    }
    uint32_t num_meshes = model_read_u32(buf, 36), ofs_meshes = model_read_u32(buf, 40);
    // num_vertexes (offset 48) isn't needed directly -- per-mesh vertex
    // counts come from each iqmmesh entry below instead.
    uint32_t num_vertexarrays = model_read_u32(buf, 44), ofs_vertexarrays = model_read_u32(buf, 52);
    uint32_t num_triangles = model_read_u32(buf, 56), ofs_triangles = model_read_u32(buf, 60);

    if (num_meshes == 0 || num_triangles == 0) {
        fprintf(stderr, "gfx native: IQM import: '%s' has no meshes/triangles\n", file_name);
        str_free(&file);
        return model;
    }

    // -- Vertex arrays: find POSITION/TEXCOORD/NORMAL among them. -------
    IqmVertexArrayInfo position = {false, 0, 0, 0}, texcoord = {false, 0, 0, 0}, normal = {false, 0, 0, 0};
    for (uint32_t i = 0; i < num_vertexarrays; i++) {
        size_t entry = ofs_vertexarrays + (size_t)i * 20;  // iqmvertexarray is 5 uint32s
        if (entry + 20 > buf_size) break;
        uint32_t type = model_read_u32(buf, entry);
        IqmVertexArrayInfo info = {true, model_read_u32(buf, entry + 8), model_read_u32(buf, entry + 12),
                                   model_read_u32(buf, entry + 16)};
        if (type == IQM_POSITION) position = info;
        else if (type == IQM_TEXCOORD) texcoord = info;
        else if (type == IQM_NORMAL) normal = info;
    }
    if (!position.present || position.format != IQM_FLOAT || position.size < 3) {
        fprintf(stderr, "gfx native: IQM import: '%s' has no float POSITION vertex array\n", file_name);
        str_free(&file);
        return model;
    }
    const bool use_texcoord = texcoord.present && texcoord.format == IQM_FLOAT && texcoord.size >= 2;
    const bool use_normal = normal.present && normal.format == IQM_FLOAT && normal.size >= 3;

    // Every table and vertex range read below must lie inside the file.
    // (The C++ original didn't check: a corrupt or truncated file made it
    // read past the end of its buffer, or allocate a triangle list as
    // large as a garbage count asked for.)
    bool in_range = (uint64_t)ofs_triangles + (uint64_t)num_triangles * 12 <= buf_size &&
                    (uint64_t)ofs_meshes + (uint64_t)num_meshes * 24 <= buf_size;
    for (uint32_t m = 0; in_range && m < num_meshes; m++) {
        size_t entry = ofs_meshes + (size_t)m * 24;
        uint64_t first_vertex = model_read_u32(buf, entry + 8), mesh_num_vertexes = model_read_u32(buf, entry + 12);
        uint64_t first_triangle = model_read_u32(buf, entry + 16), mesh_num_triangles = model_read_u32(buf, entry + 20);
        in_range = first_triangle + mesh_num_triangles <= num_triangles &&
                   iqm_vertex_range_ok(position, first_vertex, mesh_num_vertexes, 12, buf_size) &&
                   (!use_texcoord || iqm_vertex_range_ok(texcoord, first_vertex, mesh_num_vertexes, 8, buf_size)) &&
                   (!use_normal || iqm_vertex_range_ok(normal, first_vertex, mesh_num_vertexes, 12, buf_size));
    }
    if (!in_range) {
        fprintf(stderr, "gfx native: IQM import: '%s' has mesh data outside the file\n", file_name);
        str_free(&file);
        return model;
    }

    // -- Triangles: shared across all meshes, sliced per-mesh below. ----
    uint32_t *tri_indices = (uint32_t *)xmalloc(xmul((size_t)num_triangles * 3, sizeof(uint32_t)));
    for (uint32_t t = 0; t < num_triangles; t++) {
        size_t entry = ofs_triangles + (size_t)t * 12;  // iqmtriangle is 3 uint32s
        tri_indices[(size_t)t * 3 + 0] = model_read_u32(buf, entry);
        tri_indices[(size_t)t * 3 + 1] = model_read_u32(buf, entry + 4);
        tri_indices[(size_t)t * 3 + 2] = model_read_u32(buf, entry + 8);
    }

    GfxMesh *meshes = gfx_meshes_new((int)num_meshes);
    for (uint32_t m = 0; m < num_meshes; m++) {
        // iqmmesh: name, material, first_vertex, num_vertexes, first_triangle,
        // num_triangles -- 6 uint32 fields, 24 bytes.
        size_t entry = ofs_meshes + (size_t)m * 24;
        uint32_t first_vertex = model_read_u32(buf, entry + 8), mesh_num_vertexes = model_read_u32(buf, entry + 12);
        uint32_t first_triangle = model_read_u32(buf, entry + 16), mesh_num_triangles = model_read_u32(buf, entry + 20);
        GfxMesh *mesh = &meshes[m];
        mesh->vertexCount = (int)mesh_num_vertexes;

        float *verts = (float *)xmalloc(xmul((size_t)mesh_num_vertexes * 3, sizeof(float)));
        for (uint32_t v = 0; v < mesh_num_vertexes; v++) {
            size_t src = position.offset + (size_t)(first_vertex + v) * position.size * 4;
            verts[(size_t)v * 3 + 0] = model_read_f32(buf, src);
            verts[(size_t)v * 3 + 1] = model_read_f32(buf, src + 4);
            verts[(size_t)v * 3 + 2] = model_read_f32(buf, src + 8);
        }
        mesh->vertices = verts;

        if (use_texcoord) {
            float *uvs = (float *)xmalloc(xmul((size_t)mesh_num_vertexes * 2, sizeof(float)));
            for (uint32_t v = 0; v < mesh_num_vertexes; v++) {
                size_t src = texcoord.offset + (size_t)(first_vertex + v) * texcoord.size * 4;
                uvs[(size_t)v * 2 + 0] = model_read_f32(buf, src);
                uvs[(size_t)v * 2 + 1] = model_read_f32(buf, src + 4);
            }
            mesh->texcoords = uvs;
        }
        if (use_normal) {
            float *norms = (float *)xmalloc(xmul((size_t)mesh_num_vertexes * 3, sizeof(float)));
            for (uint32_t v = 0; v < mesh_num_vertexes; v++) {
                size_t src = normal.offset + (size_t)(first_vertex + v) * normal.size * 4;
                norms[(size_t)v * 3 + 0] = model_read_f32(buf, src);
                norms[(size_t)v * 3 + 1] = model_read_f32(buf, src + 4);
                norms[(size_t)v * 3 + 2] = model_read_f32(buf, src + 8);
            }
            mesh->normals = norms;
        }

        unsigned int *indices = (unsigned int *)xmalloc(xmul((size_t)mesh_num_triangles * 3, sizeof(unsigned int)));
        for (uint32_t t = 0; t < mesh_num_triangles; t++) {
            size_t src_tri = (size_t)(first_triangle + t) * 3;
            for (size_t k = 0; k < 3; k++) {
                uint32_t global_vi = tri_indices[src_tri + k];
                // No narrowing: GfxMesh::indices is 32-bit, which is the
                // same width IQM itself stores these in, so a mesh with
                // more than 65,536 vertices survives the trip.
                indices[(size_t)t * 3 + k] = global_vi - first_vertex;
            }
        }
        mesh->indices = indices;
        mesh->triangleCount = (int)mesh_num_triangles;
    }
    free(tri_indices);
    str_free(&file);

    model.transform = gfx_matrix_identity();
    model.meshCount = (int)num_meshes;
    model.meshes = meshes;
    return model;
}
