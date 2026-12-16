#ifndef MEP_BLEND_SCENE_H
#define MEP_BLEND_SCENE_H

// Extracts renderable geometry from a .blend file (see blend_file.h for
// the container/SDNA layer): every mesh object, with its world transform
// baked into the vertices, split into one part per material slot, plus a
// simple material (base colour, roughness, metallic, base-colour image).
//
// Output conventions match what Blender's own glTF exporter produced for
// the old `blender --background` import path: Y-up (Blender's Z-up is
// converted as (x, y, z) -> (x, z, -y)), triangles only, V flipped
// (v' = 1 - v), smooth or flat normals per face as Blender shades them.
//
// Mesh formats understood:
//   * Blender 5.x: Mesh.attribute_storage (AttributeStorage) attributes
//     "position", ".corner_vert", float2 corner UVs, "material_index",
//     "sharp_face", plus Mesh.poly_offset_indices (face offsets).
//   * Blender 3.x/4.x: the same attributes as CustomData layers
//     (vdata/pdata/ldata), and the transitional MVert/MPoly/MLoop/MLoopUV
//     layers of 2.63-3.4.
//   * Blender 2.4x-2.62: tessellated MFace/MTFace.
//
// Not evaluated: modifiers (subdivision, mirror, array, ...), shape
// keys, constraints, drivers and animation, armature deformation,
// collection instances, custom split normals, and node trees beyond
// reading the Principled/Diffuse BSDF input defaults and a directly linked
// Image Texture node.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

typedef struct BlendFloats {
    float *items;
    size_t len, cap;
} BlendFloats;

typedef struct BlendIndices {
    unsigned int *items;
    size_t len, cap;
} BlendIndices;

typedef struct BlendBytes {
    unsigned char *items;
    size_t len, cap;
} BlendBytes;

typedef struct BlendSceneMaterial {
    Str name;
    float color[4];  // default {0.8, 0.8, 0.8, 1}
    float roughness;  // default 0.5
    float metallic;
    // Base-colour image, if one is linked: an on-disk path ("//" relative
    // paths already resolved against the .blend's directory) and/or the
    // packed file bytes when the image is packed into the .blend.
    Str image_name;
    Str image_path;
    BlendBytes image_packed;
} BlendSceneMaterial;

typedef struct BlendScenePart {
    Str name;               // object name, plus ".<material>" when the object has several
    BlendFloats positions;  // 3 per vertex, world space, Y-up
    BlendFloats normals;    // 3 per vertex
    BlendFloats texcoords;  // 2 per vertex, or empty
    BlendIndices indices;   // 3 per triangle
    int material;           // index into BlendScene::materials, or -1
} BlendScenePart;

typedef struct BlendScene {
    int version;      // e.g. 279, 405, 500
    Str compression;  // "", "gzip" or "zstd"
    BlendScenePart *parts;
    size_t nparts, parts_cap;
    BlendSceneMaterial *materials;
    size_t nmaterials, materials_cap;
    StrList warnings;  // things present but not converted (modifiers, ...)
} BlendScene;

void blend_scene_init(BlendScene *s);
void blend_scene_free(BlendScene *s);
/** @brief A default material (grey, roughness 0.5), as the extractor starts one. */
void blend_scene_material_init(BlendSceneMaterial *m);

// Reads `path`, appending to `out`. Returns false and sets *error (when
// not NULL) if the file cannot be parsed or contains no mesh geometry at all.
bool blend_read_scene(const char *path, BlendScene *out, Str *error);

// Same, for file bytes already in memory; `base_dir` resolves "//"
// relative image paths (may be empty).
bool blend_read_scene_from_bytes(StrView bytes, StrView base_dir, BlendScene *out, Str *error);

#endif  // MEP_BLEND_SCENE_H
