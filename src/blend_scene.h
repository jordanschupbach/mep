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

#ifdef __cplusplus
extern "C" {
#endif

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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The C++ value types stay (model3d_blend_import.cpp and the test hold
// them); ReadScene converts to the C scene and back.
#include <string>
#include <vector>

#include "base/cxx_shim.h"
#include "base/mem.h"

namespace blend {

struct SceneMaterial {
    std::string name;
    float color[4] = {0.8f, 0.8f, 0.8f, 1.0f};
    float roughness = 0.5f;
    float metallic = 0.0f;
    std::string image_name;
    std::string image_path;
    std::vector<unsigned char> image_packed;
};

struct ScenePart {
    std::string name;
    std::vector<float> positions;
    std::vector<float> normals;
    std::vector<float> texcoords;
    std::vector<unsigned int> indices;
    int material = -1;
};

struct Scene {
    int version = 0;
    std::string compression;
    std::vector<ScenePart> parts;
    std::vector<SceneMaterial> materials;
    std::vector<std::string> warnings;
};

namespace scene_shim {
template <class A, class T>
inline void ToC(A *a, const std::vector<T> &v) {
    a->items = v.empty() ? nullptr : static_cast<T *>(xmalloc(xmul(v.size(), sizeof(T))));
    for (size_t k = 0; k < v.size(); k++) a->items[k] = v[k];
    a->len = a->cap = v.size();
}
template <class A, class T>
inline void FromC(const A &a, std::vector<T> *v) {
    v->assign(a.items, a.items + a.len);
}
inline BlendScene ToC(const Scene &s) {
    BlendScene c;
    blend_scene_init(&c);
    c.version = s.version;
    str_set(&c.compression, mepc::sv(s.compression));
    c.parts = static_cast<BlendScenePart *>(xcalloc(s.parts.size() + 1, sizeof(BlendScenePart)));
    c.nparts = c.parts_cap = s.parts.size();
    for (size_t k = 0; k < s.parts.size(); k++) {
        BlendScenePart &p = c.parts[k];
        p.name = str_from(mepc::sv(s.parts[k].name));
        ToC(&p.positions, s.parts[k].positions);
        ToC(&p.normals, s.parts[k].normals);
        ToC(&p.texcoords, s.parts[k].texcoords);
        ToC(&p.indices, s.parts[k].indices);
        p.material = s.parts[k].material;
    }
    c.materials = static_cast<BlendSceneMaterial *>(xcalloc(s.materials.size() + 1, sizeof(BlendSceneMaterial)));
    c.nmaterials = c.materials_cap = s.materials.size();
    for (size_t k = 0; k < s.materials.size(); k++) {
        const SceneMaterial &m = s.materials[k];
        BlendSceneMaterial &cm = c.materials[k];
        cm.name = str_from(mepc::sv(m.name));
        for (size_t i = 0; i < 4; i++) cm.color[i] = m.color[i];
        cm.roughness = m.roughness;
        cm.metallic = m.metallic;
        cm.image_name = str_from(mepc::sv(m.image_name));
        cm.image_path = str_from(mepc::sv(m.image_path));
        ToC(&cm.image_packed, m.image_packed);
    }
    for (const std::string &w : s.warnings) strlist_push(&c.warnings, mepc::sv(w));
    return c;
}
inline void FromC(const BlendScene &c, Scene *s) {
    s->version = c.version;
    s->compression = mepc::to_std(c.compression);
    s->parts.clear();
    for (size_t k = 0; k < c.nparts; k++) {
        const BlendScenePart &p = c.parts[k];
        ScenePart o;
        o.name = mepc::to_std(p.name);
        FromC(p.positions, &o.positions);
        FromC(p.normals, &o.normals);
        FromC(p.texcoords, &o.texcoords);
        FromC(p.indices, &o.indices);
        o.material = p.material;
        s->parts.push_back(std::move(o));
    }
    s->materials.clear();
    for (size_t k = 0; k < c.nmaterials; k++) {
        const BlendSceneMaterial &cm = c.materials[k];
        SceneMaterial m;
        m.name = mepc::to_std(cm.name);
        for (size_t i = 0; i < 4; i++) m.color[i] = cm.color[i];
        m.roughness = cm.roughness;
        m.metallic = cm.metallic;
        m.image_name = mepc::to_std(cm.image_name);
        m.image_path = mepc::to_std(cm.image_path);
        FromC(cm.image_packed, &m.image_packed);
        s->materials.push_back(std::move(m));
    }
    s->warnings = mepc::to_std(c.warnings);
}
template <class Read>
inline bool Run(Scene *out, std::string *error, Read read) {
    BlendScene c = ToC(*out);
    Str err = STR_INIT;
    const bool ok = read(&c, error ? &err : nullptr);
    FromC(c, out);
    if (!ok && error) *error = mepc::to_std(err);
    str_free(&err);
    blend_scene_free(&c);
    return ok;
}
}  // namespace scene_shim

inline bool ReadScene(const std::string &path, Scene *out, std::string *error) {
    return scene_shim::Run(out, error, [&](BlendScene *c, Str *e) { return blend_read_scene(path.c_str(), c, e); });
}

inline bool ReadSceneFromBytes(std::string bytes, const std::string &base_dir, Scene *out, std::string *error) {
    return scene_shim::Run(out, error, [&](BlendScene *c, Str *e) {
        return blend_read_scene_from_bytes(mepc::sv(bytes), mepc::sv(base_dir), c, e);
    });
}

}  // namespace blend
#endif

#endif  // MEP_BLEND_SCENE_H
