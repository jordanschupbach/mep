// MagicaVoxel .vox importer for Stage B8. Hand-written from the public,
// well-documented VOX chunk format (RIFF-style chunked binary: 4-byte
// magic "VOX ", int32 version, then a MAIN chunk whose children include
// PACK/SIZE/XYZI/RGBA) -- a simple, stable voxel-art interchange format,
// no vendored parser needed.
//
// Reads geometry only, same scope as this file's OBJ/IQM siblings: one
// GfxMesh per SIZE+XYZI model pair. VOX has no UV/texture concept, so
// texcoords are left absent and per-voxel color instead goes through
// GfxMesh's vertex-color channel (see this module's earlier addition
// of vertex color to the mesh pipeline, added specifically for this
// importer). Faces are hidden-face-culled -- only a face touching empty
// space or the 0..255 grid boundary is emitted -- since naively emitting
// all 6 faces of every voxel would blow up vertex counts on any
// non-trivial model. Each mesh is built as flat (non-indexed) triangle
// data, same "skip the index buffer" choice backend_native_model_obj.c
// makes: an indexed unsigned short buffer caps out at 65535 vertices,
// which a moderately large voxel model's visible-face count can exceed;
// glDrawArrays has no such limit.
//
// Coordinate systems: VOX is Z-up (x,y is the footprint, z is height);
// mep's 3D viewport is Y-up, so every voxel corner is remapped
// (vx, vy, vz) -> (vx, vz, vy) on the way out.

#include "gfx/model_loaders.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/str.h"
#include "gfx/model_read_util.h"
#include "gfx/vecmath.h"

typedef struct VoxVoxel {
    uint8_t x, y, z, color_index;
} VoxVoxel;

// One SIZE+XYZI model pair, gathered while scanning MAIN's children.
// SIZE's size_x/y/z are not read: XYZI itself stores each voxel's x/y/z
// as a single byte, so voxel coordinates are already bounded to 0..255
// regardless of what SIZE declares.
typedef struct VoxModel {
    ARRAY(VoxVoxel) voxels;
} VoxModel;

typedef struct VoxRgba {
    uint8_t r, g, b, a;
} VoxRgba;

// MagicaVoxel's built-in default palette, used whenever a .vox file has
// no RGBA chunk of its own. Public, documented part of the file format
// (every VOX reader ships the same table) -- palette[i] applies to
// voxel color byte value (i + 1); a color-index byte of 0 means "no
// voxel" and never appears in a well-formed XYZI entry.
static const VoxRgba vox_default_palette[256] = {
    {0, 0, 0, 0},
    {255, 255, 255, 255}, {255, 255, 204, 255}, {255, 255, 153, 255}, {255, 255, 102, 255}, {255, 255, 51, 255}, {255, 255, 0, 255},
    {255, 204, 255, 255}, {255, 204, 204, 255}, {255, 204, 153, 255}, {255, 204, 102, 255}, {255, 204, 51, 255}, {255, 204, 0, 255},
    {255, 153, 255, 255}, {255, 153, 204, 255}, {255, 153, 153, 255}, {255, 153, 102, 255}, {255, 153, 51, 255}, {255, 153, 0, 255},
    {255, 102, 255, 255}, {255, 102, 204, 255}, {255, 102, 153, 255}, {255, 102, 102, 255}, {255, 102, 51, 255}, {255, 102, 0, 255},
    {255, 51, 255, 255}, {255, 51, 204, 255}, {255, 51, 153, 255}, {255, 51, 102, 255}, {255, 51, 51, 255}, {255, 51, 0, 255},
    {255, 0, 255, 255}, {255, 0, 204, 255}, {255, 0, 153, 255}, {255, 0, 102, 255}, {255, 0, 51, 255}, {255, 0, 0, 255},
    {204, 255, 255, 255}, {204, 255, 204, 255}, {204, 255, 153, 255}, {204, 255, 102, 255}, {204, 255, 51, 255}, {204, 255, 0, 255},
    {204, 204, 255, 255}, {204, 204, 204, 255}, {204, 204, 153, 255}, {204, 204, 102, 255}, {204, 204, 51, 255}, {204, 204, 0, 255},
    {204, 153, 255, 255}, {204, 153, 204, 255}, {204, 153, 153, 255}, {204, 153, 102, 255}, {204, 153, 51, 255}, {204, 153, 0, 255},
    {204, 102, 255, 255}, {204, 102, 204, 255}, {204, 102, 153, 255}, {204, 102, 102, 255}, {204, 102, 51, 255}, {204, 102, 0, 255},
    {204, 51, 255, 255}, {204, 51, 204, 255}, {204, 51, 153, 255}, {204, 51, 102, 255}, {204, 51, 51, 255}, {204, 51, 0, 255},
    {204, 0, 255, 255}, {204, 0, 204, 255}, {204, 0, 153, 255}, {204, 0, 102, 255}, {204, 0, 51, 255}, {204, 0, 0, 255},
    {153, 255, 255, 255}, {153, 255, 204, 255}, {153, 255, 153, 255}, {153, 255, 102, 255}, {153, 255, 51, 255}, {153, 255, 0, 255},
    {153, 204, 255, 255}, {153, 204, 204, 255}, {153, 204, 153, 255}, {153, 204, 102, 255}, {153, 204, 51, 255}, {153, 204, 0, 255},
    {153, 153, 255, 255}, {153, 153, 204, 255}, {153, 153, 153, 255}, {153, 153, 102, 255}, {153, 153, 51, 255}, {153, 153, 0, 255},
    {153, 102, 255, 255}, {153, 102, 204, 255}, {153, 102, 153, 255}, {153, 102, 102, 255}, {153, 102, 51, 255}, {153, 102, 0, 255},
    {153, 51, 255, 255}, {153, 51, 204, 255}, {153, 51, 153, 255}, {153, 51, 102, 255}, {153, 51, 51, 255}, {153, 51, 0, 255},
    {153, 0, 255, 255}, {153, 0, 204, 255}, {153, 0, 153, 255}, {153, 0, 102, 255}, {153, 0, 51, 255}, {153, 0, 0, 255},
    {102, 255, 255, 255}, {102, 255, 204, 255}, {102, 255, 153, 255}, {102, 255, 102, 255}, {102, 255, 51, 255}, {102, 255, 0, 255},
    {102, 204, 255, 255}, {102, 204, 204, 255}, {102, 204, 153, 255}, {102, 204, 102, 255}, {102, 204, 51, 255}, {102, 204, 0, 255},
    {102, 153, 255, 255}, {102, 153, 204, 255}, {102, 153, 153, 255}, {102, 153, 102, 255}, {102, 153, 51, 255}, {102, 153, 0, 255},
    {102, 102, 255, 255}, {102, 102, 204, 255}, {102, 102, 153, 255}, {102, 102, 102, 255}, {102, 102, 51, 255}, {102, 102, 0, 255},
    {102, 51, 255, 255}, {102, 51, 204, 255}, {102, 51, 153, 255}, {102, 51, 102, 255}, {102, 51, 51, 255}, {102, 51, 0, 255},
    {102, 0, 255, 255}, {102, 0, 204, 255}, {102, 0, 153, 255}, {102, 0, 102, 255}, {102, 0, 51, 255}, {102, 0, 0, 255},
    {51, 255, 255, 255}, {51, 255, 204, 255}, {51, 255, 153, 255}, {51, 255, 102, 255}, {51, 255, 51, 255}, {51, 255, 0, 255},
    {51, 204, 255, 255}, {51, 204, 204, 255}, {51, 204, 153, 255}, {51, 204, 102, 255}, {51, 204, 51, 255}, {51, 204, 0, 255},
    {51, 153, 255, 255}, {51, 153, 204, 255}, {51, 153, 153, 255}, {51, 153, 102, 255}, {51, 153, 51, 255}, {51, 153, 0, 255},
    {51, 102, 255, 255}, {51, 102, 204, 255}, {51, 102, 153, 255}, {51, 102, 102, 255}, {51, 102, 51, 255}, {51, 102, 0, 255},
    {51, 51, 255, 255}, {51, 51, 204, 255}, {51, 51, 153, 255}, {51, 51, 102, 255}, {51, 51, 51, 255}, {51, 51, 0, 255},
    {51, 0, 255, 255}, {51, 0, 204, 255}, {51, 0, 153, 255}, {51, 0, 102, 255}, {51, 0, 51, 255}, {51, 0, 0, 255},
    {0, 255, 255, 255}, {0, 255, 204, 255}, {0, 255, 153, 255}, {0, 255, 102, 255}, {0, 255, 51, 255}, {0, 255, 0, 255},
    {0, 204, 255, 255}, {0, 204, 204, 255}, {0, 204, 153, 255}, {0, 204, 102, 255}, {0, 204, 51, 255}, {0, 204, 0, 255},
    {0, 153, 255, 255}, {0, 153, 204, 255}, {0, 153, 153, 255}, {0, 153, 102, 255}, {0, 153, 51, 255}, {0, 153, 0, 255},
    {0, 102, 255, 255}, {0, 102, 204, 255}, {0, 102, 153, 255}, {0, 102, 102, 255}, {0, 102, 51, 255}, {0, 102, 0, 255},
    {0, 51, 255, 255}, {0, 51, 204, 255}, {0, 51, 153, 255}, {0, 51, 102, 255}, {0, 51, 51, 255}, {0, 51, 0, 255},
    {0, 0, 255, 255}, {0, 0, 204, 255}, {0, 0, 153, 255}, {0, 0, 102, 255}, {0, 0, 51, 255},
    {224, 0, 0, 255}, {192, 0, 0, 255}, {160, 0, 0, 255}, {128, 0, 0, 255}, {96, 0, 0, 255}, {64, 0, 0, 255}, {32, 0, 0, 255},
    {0, 224, 0, 255}, {0, 192, 0, 255}, {0, 160, 0, 255}, {0, 128, 0, 255}, {0, 96, 0, 255}, {0, 64, 0, 255}, {0, 32, 0, 255},
    {0, 0, 224, 255}, {0, 0, 192, 255}, {0, 0, 160, 255}, {0, 0, 128, 255}, {0, 0, 96, 255}, {0, 0, 64, 255}, {0, 0, 32, 255},
    {224, 224, 224, 255}, {192, 192, 192, 255}, {160, 160, 160, 255}, {128, 128, 128, 255}, {96, 96, 96, 255}, {64, 64, 64, 255}, {32, 32, 32, 255},
    {0, 0, 0, 255},
};

// Dense 256^3 occupancy grid (one byte per cell -- 16MiB) -- safe as a
// fixed upper bound because XYZI stores each voxel coordinate as a
// single byte, so no voxel can ever fall outside 0..255 regardless of
// what a file's SIZE chunk claims.
#define VOX_GRID_DIM 256

static size_t vox_grid_index(int x, int y, int z) {
    return ((size_t)x * VOX_GRID_DIM + (size_t)y) * VOX_GRID_DIM + (size_t)z;
}

static uint8_t vox_grid_at(const uint8_t *grid, int x, int y, int z) {
    if (x < 0 || x >= VOX_GRID_DIM || y < 0 || y >= VOX_GRID_DIM || z < 0 || z >= VOX_GRID_DIM) return 0;
    return grid[vox_grid_index(x, y, z)];
}

// VOX (Z-up) -> mep (Y-up).
static GfxVector3 vox_to_mep(float x, float y, float z) {
    GfxVector3 v = {x, z, y};
    return v;
}

// One face of a unit voxel cube: 4 corners (as fractional offsets from
// the voxel's minimum corner) in the winding that makes
// cross(c1-c0, c2-c1) point along `normal` -- verified by hand, not
// load-bearing for visibility since the renderer never enables
// GL_CULL_FACE, but correct winding costs nothing extra here.
typedef struct VoxFaceDef {
    int dx, dy, dz;  // neighbor offset that must be empty for this face to be drawn
    float corners[4][3];
} VoxFaceDef;

static const VoxFaceDef vox_faces[6] = {
    {1, 0, 0, {{1, 0, 0}, {1, 1, 0}, {1, 1, 1}, {1, 0, 1}}},   // +X
    {-1, 0, 0, {{0, 0, 0}, {0, 0, 1}, {0, 1, 1}, {0, 1, 0}}},  // -X
    {0, 1, 0, {{0, 1, 0}, {0, 1, 1}, {1, 1, 1}, {1, 1, 0}}},   // +Y
    {0, -1, 0, {{0, 0, 0}, {1, 0, 0}, {1, 0, 1}, {0, 0, 1}}},  // -Y
    {0, 0, 1, {{0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}}},   // +Z
    {0, 0, -1, {{0, 0, 0}, {0, 1, 0}, {1, 1, 0}, {1, 0, 0}}},  // -Z
};

typedef ARRAY(float) VoxFloatArray;
typedef ARRAY(unsigned char) VoxByteArray;

static GfxMesh vox_build_mesh(const VoxModel *vm, const VoxRgba *palette) {
    uint8_t *grid = (uint8_t *)xcalloc((size_t)VOX_GRID_DIM * VOX_GRID_DIM * VOX_GRID_DIM, 1);
    for (size_t i = 0; i < vm->voxels.len; i++) {
        const VoxVoxel v = vm->voxels.items[i];
        if (v.color_index == 0) continue;  // 0 means "no voxel" per format
        grid[vox_grid_index(v.x, v.y, v.z)] = v.color_index;
    }

    VoxFloatArray positions = ARRAY_INIT, normals = ARRAY_INIT;
    VoxByteArray colors = ARRAY_INIT;

    for (size_t vi = 0; vi < vm->voxels.len; vi++) {
        const VoxVoxel v = vm->voxels.items[vi];
        if (v.color_index == 0) continue;
        VoxRgba c = palette[v.color_index - 1];
        for (int f = 0; f < 6; f++) {
            const VoxFaceDef *face = &vox_faces[f];
            if (vox_grid_at(grid, v.x + face->dx, v.y + face->dy, v.z + face->dz) != 0) continue;  // hidden, skip

            GfxVector3 corner[4];
            for (int i = 0; i < 4; i++) {
                corner[i] = vox_to_mep((float)v.x + face->corners[i][0], (float)v.y + face->corners[i][1],
                                       (float)v.z + face->corners[i][2]);
            }
            GfxVector3 normal = vox_to_mep((float)face->dx, (float)face->dy, (float)face->dz);

            // Two triangles, flat (non-indexed): 0,1,2 and 0,2,3.
            static const int tri_order[6] = {0, 1, 2, 0, 2, 3};
            for (int k = 0; k < 6; k++) {
                int idx = tri_order[k];
                array_push(&positions, corner[idx].x);
                array_push(&positions, corner[idx].y);
                array_push(&positions, corner[idx].z);
                array_push(&normals, normal.x);
                array_push(&normals, normal.y);
                array_push(&normals, normal.z);
                array_push(&colors, c.r);
                array_push(&colors, c.g);
                array_push(&colors, c.b);
                array_push(&colors, c.a);
            }
        }
    }
    free(grid);

    GfxMesh mesh;
    memset(&mesh, 0, sizeof mesh);
    int vcount = (int)(positions.len / 3);
    mesh.vertexCount = vcount;
    mesh.triangleCount = vcount / 3;
    if (vcount > 0) {
        // The arrays become the mesh's own (malloc'd, as UnloadMesh frees them).
        mesh.vertices = positions.items;
        mesh.normals = normals.items;
        mesh.colors = colors.items;
    } else {
        array_free(&positions);
        array_free(&normals);
        array_free(&colors);
    }
    return mesh;
}

GfxModel gfx_load_vox_model(const char *file_name) {
    GfxModel model;
    memset(&model, 0, sizeof model);
    Str file = STR_INIT;
    if (!model_read_file(file_name, &file)) {
        fprintf(stderr, "gfx native: VOX import: couldn't open '%s'\n", file_name);
        return model;
    }
    const char *buf = file.ptr;
    const size_t buf_size = file.len;

    if (buf_size < 8 || memcmp(buf, "VOX ", 4) != 0) {
        fprintf(stderr, "gfx native: VOX import: '%s' isn't a valid VOX file\n", file_name);
        str_free(&file);
        return model;
    }
    // buf[4..8) is the format version (int32) -- every version to date
    // uses the same chunk framing read below, so it isn't checked.

    const size_t main_offset = 8;
    if (main_offset + 12 > buf_size || memcmp(buf + main_offset, "MAIN", 4) != 0) {
        fprintf(stderr, "gfx native: VOX import: '%s' has no MAIN chunk\n", file_name);
        str_free(&file);
        return model;
    }
    uint32_t main_content_size = model_read_u32(buf, main_offset + 4);
    uint32_t main_children_size = model_read_u32(buf, main_offset + 8);
    size_t children_start = main_offset + 12 + main_content_size;
    size_t children_end = children_start + main_children_size;
    if (children_end > buf_size) children_end = buf_size;

    ARRAY(VoxModel) vox_models = ARRAY_INIT;
    VoxRgba palette[256];
    memcpy(palette, vox_default_palette, sizeof(palette));

    // MAIN's children are a flat sibling sequence: PACK (model count,
    // unused -- vox_models grows with every SIZE seen regardless), then
    // a SIZE+XYZI pair per model, then an optional trailing RGBA. Newer
    // scene-graph chunks (nTRN/nGRP/nSHP/MATL/LAYR/rOBJ/IMAP/NOTE) can
    // also appear here; this importer has no use for that scene/material
    // metadata (geometry-only scope, matching the OBJ/IQM importers) and
    // skips any chunk it doesn't recognize by its own declared
    // content+children size -- no need to recurse into it.
    size_t pos = children_start;
    bool have_pending = false;  // SIZE seen, waiting for its XYZI (the last model)
    while (pos + 12 <= children_end) {
        char id[5] = {0, 0, 0, 0, 0};
        memcpy(id, buf + pos, 4);
        uint32_t content_size = model_read_u32(buf, pos + 4);
        uint32_t chunk_children_size = model_read_u32(buf, pos + 8);
        size_t content_start = pos + 12;
        if (content_start + content_size > buf_size) break;

        if (strcmp(id, "SIZE") == 0 && content_size >= 12) {
            VoxModel empty = {ARRAY_INIT};
            array_push(&vox_models, empty);
            have_pending = true;
        } else if (strcmp(id, "XYZI") == 0 && content_size >= 4 && have_pending) {
            VoxModel *pending = &array_last(&vox_models);
            uint32_t num_voxels = model_read_u32(buf, content_start);
            size_t vpos = content_start + 4;
            for (uint32_t i = 0; i < num_voxels && vpos + 4 <= content_start + content_size; i++, vpos += 4) {
                VoxVoxel v = {(uint8_t)buf[vpos], (uint8_t)buf[vpos + 1], (uint8_t)buf[vpos + 2], (uint8_t)buf[vpos + 3]};
                array_push(&pending->voxels, v);
            }
            have_pending = false;
        } else if (strcmp(id, "RGBA") == 0 && content_size >= 1024) {
            for (size_t i = 0; i < 256; i++) {
                size_t p = content_start + i * 4;
                VoxRgba c = {(uint8_t)buf[p], (uint8_t)buf[p + 1], (uint8_t)buf[p + 2], (uint8_t)buf[p + 3]};
                palette[i] = c;
            }
        }
        pos = content_start + content_size + chunk_children_size;
    }
    str_free(&file);

    if (vox_models.len == 0) {
        fprintf(stderr, "gfx native: VOX import: '%s' has no SIZE/XYZI model data\n", file_name);
        return model;
    }

    GfxMesh *meshes = gfx_meshes_new((int)vox_models.len);
    int mesh_count = 0;
    for (size_t i = 0; i < vox_models.len; i++) {
        GfxMesh mesh = vox_build_mesh(&vox_models.items[i], palette);
        array_free(&vox_models.items[i].voxels);
        if (mesh.vertexCount == 0) continue;  // empty model (all voxels culled or none present)
        meshes[mesh_count++] = mesh;
    }
    array_free(&vox_models);
    if (mesh_count == 0) {
        free(meshes);
        fprintf(stderr, "gfx native: VOX import: '%s' has no visible geometry\n", file_name);
        return model;
    }

    model.transform = gfx_matrix_identity();
    model.meshCount = mesh_count;
    model.meshes = meshes;
    return model;
}
