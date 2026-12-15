#ifndef MEP_MODEL3D_DOC_H
#define MEP_MODEL3D_DOC_H

// The 3D modeler's document: a Scene of meshes, textures, objects and
// lights, plain CPU-side data usable and testable without a GL context.
// Loading (OBJ/glTF/IQM/VOX/M3D through the gfx importers) and the
// procedural primitives reach into gfx internally as one-shot utilities --
// the vertex arrays are copied out into the structs below and the gfx
// model/mesh unloaded immediately; nothing here stores a GPU handle. The UI
// is the only place a scene's meshes become GPU-resident.
//
// Shared with C++ as one struct per type (C_MIGRATION_PLAN.md, pattern 2):
// C++ names them MeshData, Vec3f, Vec2f, TextureData, RgbaColorF,
// Object3D, Light and Scene, sees std::string/std::vector-shaped field
// wrappers, value semantics over the C init/copy/free, and the member
// functions it always had (forwarding to the model3d_* functions below).

#include <stdbool.h>
#include <stddef.h>

#include "base/defaults.h"
#include "base/str.h"

#ifdef __cplusplus
#include <string>
#include <vector>

#include "base/cxx_fields.h"
// The enum-class-typed fields stay enum classes for C++ (same int
// representation and values as the C enums C code sees).
enum class PrimitiveKind : int { None, Cube, Sphere, Cylinder, Cone, Plane, Torus, Wedge, Imported };
// Which per-object texture slot a texture is assigned to
// (model.setTextureMap's "kind" param) -- Albedo is the original
// texture_index; Normal/Roughness/Metallic are the PBR maps.
enum class TextureMapKind : int { Albedo, Normal, Roughness, Metallic };
enum class LightType : int { Directional, Point };
#define MEP_MODEL3D_FIELD(cxx, c) cxx
#define MEP_MODEL3D_VALUE_MEMBERS(T) \
    T();                             \
    T(const T &o);                   \
    T(T &&o) noexcept;               \
    T &operator=(const T &o);        \
    T &operator=(T &&o) noexcept;    \
    ~T();
#else
#define MEP_MODEL3D_FIELD(cxx, c) c
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum Model3DPrimitiveKind {
    MODEL3D_PRIM_NONE,
    MODEL3D_PRIM_CUBE,
    MODEL3D_PRIM_SPHERE,
    MODEL3D_PRIM_CYLINDER,
    MODEL3D_PRIM_CONE,
    MODEL3D_PRIM_PLANE,
    MODEL3D_PRIM_TORUS,
    MODEL3D_PRIM_WEDGE,
    MODEL3D_PRIM_IMPORTED
} Model3DPrimitiveKind;

typedef enum Model3DLightType { MODEL3D_LIGHT_DIRECTIONAL, MODEL3D_LIGHT_POINT } Model3DLightType;

typedef struct Model3DFloats {
    float *items;
    size_t len, cap;
} Model3DFloats;

typedef struct Model3DIndices {
    unsigned int *items;
    size_t len, cap;
} Model3DIndices;

typedef struct Model3DInts {
    int *items;
    size_t len, cap;
} Model3DInts;

typedef struct Model3DBytes {
    unsigned char *items;
    size_t len, cap;
} Model3DBytes;

// One mesh's CPU-side geometry (MeshData in C++): parallel arrays indexed
// by vertex, plus a flat triangle index list. `normals`/`texcoords` may be
// empty (some OBJ files, and every procedural primitive with no need for
// UVs) -- the GPU upload generates flat per-triangle normals if `normals`
// is empty, and treats a missing `texcoords` as all-zero.
typedef struct Model3DMesh {
    MEP_MODEL3D_FIELD(mep_cxx::StrField, Str) name;
    MEP_MODEL3D_FIELD(mep_cxx::ListField<float>, Model3DFloats) positions;       // 3 floats/vertex
    MEP_MODEL3D_FIELD(mep_cxx::ListField<float>, Model3DFloats) normals;         // 3 floats/vertex, or empty
    MEP_MODEL3D_FIELD(mep_cxx::ListField<float>, Model3DFloats) texcoords;       // 2 floats/vertex, or empty
    MEP_MODEL3D_FIELD(mep_cxx::ListField<unsigned int>, Model3DIndices) indices;  // 3 indices per triangle
#ifdef __cplusplus
    MEP_MODEL3D_VALUE_MEMBERS(Model3DMesh)
    int VertexCount() const { return static_cast<int>(positions.size() / 3); }
    int TriangleCount() const { return static_cast<int>(indices.size() / 3); }
    void RemoveVertices(const std::vector<int> &vertex_indices);
    void MergeVertices(const std::vector<int> &vertex_indices);
    void RecalculateNormals();
    std::vector<int> SubdivideFaces(const std::vector<int> &vertex_indices);
    std::vector<int> ExtrudeFaces(const std::vector<int> &vertex_indices, float distance);
    bool DissolveVertex(int vertex_index);
    std::vector<int> InsetFaces(const std::vector<int> &vertex_indices, float amount);
    int AddVertex(float x, float y, float z);
    bool MakeFace(const std::vector<int> &vertex_indices);
    int MergeByDistance(float threshold);
    void FlipNormals();
#endif
} Model3DMesh;

typedef struct Model3DVec3 {
    float x MEP_DEFAULT(0.0f), y MEP_DEFAULT(0.0f), z MEP_DEFAULT(0.0f);
} Model3DVec3;

// One point of a lathe profile: distance from the revolve axis and height.
typedef struct Model3DVec2 {
    float radius MEP_DEFAULT(0.0f), height MEP_DEFAULT(0.0f);
} Model3DVec2;

// One texture's CPU-side pixels (TextureData in C++), RGBA8, width*height*4.
typedef struct Model3DTexture {
    MEP_MODEL3D_FIELD(mep_cxx::StrField, Str) name;
    int width;
    int height;
    MEP_MODEL3D_FIELD(mep_cxx::ListField<unsigned char>, Model3DBytes) pixels;
#ifdef __cplusplus
    MEP_MODEL3D_VALUE_MEMBERS(Model3DTexture)
#endif
} Model3DTexture;

typedef struct Model3DColor {
    float r MEP_DEFAULT(0.0f), g MEP_DEFAULT(0.0f), b MEP_DEFAULT(0.0f), a MEP_DEFAULT(1.0f);
} Model3DColor;

// One object in the scene (Object3D in C++): a reference to a mesh plus its
// own transform and material. `id` is stable (assigned by
// model3d_scene_add_object, never reused); `mesh_index` is -1 for an empty
// group node; `parent` is another object's id or -1. The texture indices
// index the scene's textures (-1 = none); rotation is Euler XYZ degrees.
typedef struct Model3DObject {
    int id;
    MEP_MODEL3D_FIELD(mep_cxx::StrField, Str) name;
    int mesh_index;
    MEP_MODEL3D_FIELD(PrimitiveKind, Model3DPrimitiveKind) kind;
    Model3DVec3 position;
    Model3DVec3 rotation_deg;
    Model3DVec3 scale;
    Model3DColor color;
    int texture_index;
    int normal_map_index;
    int roughness_map_index;
    int metallic_map_index;
    float roughness;
    float metallic;
    bool visible;
    int parent;
#ifdef __cplusplus
    MEP_MODEL3D_VALUE_MEMBERS(Model3DObject)
#endif
} Model3DObject;

// A scene light (Light in C++): directional (direction) or point
// (position, range). Ids share the scene's object id counter.
typedef struct Model3DLight {
    int id;
    MEP_MODEL3D_FIELD(mep_cxx::StrField, Str) name;
    MEP_MODEL3D_FIELD(LightType, Model3DLightType) type;
    Model3DVec3 position;
    Model3DVec3 direction;
    Model3DColor color;
    float intensity;
    float range;
    bool visible;
#ifdef __cplusplus
    MEP_MODEL3D_VALUE_MEMBERS(Model3DLight)
#endif
} Model3DLight;

typedef struct Model3DMeshList {
    Model3DMesh *items;
    size_t len, cap;
} Model3DMeshList;

typedef struct Model3DTextureList {
    Model3DTexture *items;
    size_t len, cap;
} Model3DTextureList;

typedef struct Model3DObjectList {
    Model3DObject *items;
    size_t len, cap;
} Model3DObjectList;

typedef struct Model3DLightList {
    Model3DLight *items;
    size_t len, cap;
} Model3DLightList;

typedef struct Model3DVec3List {
    Model3DVec3 *items;
    size_t len, cap;
} Model3DVec3List;

// A whole scene (Scene in C++). Meshes may be shared by several objects;
// `source_path` is where it was imported/opened from ("" for a new one).
typedef struct Model3DScene {
    MEP_MODEL3D_FIELD(mep_cxx::ListField<Model3DMesh>, Model3DMeshList) meshes;
    MEP_MODEL3D_FIELD(mep_cxx::ListField<Model3DTexture>, Model3DTextureList) textures;
    MEP_MODEL3D_FIELD(mep_cxx::ListField<Model3DObject>, Model3DObjectList) objects;
    MEP_MODEL3D_FIELD(mep_cxx::ListField<Model3DLight>, Model3DLightList) lights;
    int next_object_id;
    MEP_MODEL3D_FIELD(mep_cxx::StrField, Str) source_path;
#ifdef __cplusplus
    MEP_MODEL3D_VALUE_MEMBERS(Model3DScene)
    int AddObject(Model3DObject obj);
    Model3DObject *FindObject(int id);
    const Model3DObject *FindObject(int id) const;
    int AddLight(Model3DLight light);
    Model3DLight *FindLight(int id);
    const Model3DLight *FindLight(int id) const;
    bool RemoveLight(int id);
    bool RemoveObject(int id);
    int TotalTriangleCount() const;
    std::vector<int> Descendants(int object_id) const;
    int EnsureUniqueMesh(int object_id);
#endif
} Model3DScene;

// -- Value types --
void model3d_mesh_init(Model3DMesh *m);
void model3d_mesh_free(Model3DMesh *m);
/** @brief A deep copy of `src` into `dst` (initialised here). */
void model3d_mesh_copy(Model3DMesh *dst, const Model3DMesh *src);
void model3d_texture_init(Model3DTexture *t);
void model3d_texture_free(Model3DTexture *t);
void model3d_texture_copy(Model3DTexture *dst, const Model3DTexture *src);
/** @brief The defaults: no mesh, unit scale, light grey, no textures, roughness 0.5, visible, no parent. */
void model3d_object_init(Model3DObject *o);
void model3d_object_free(Model3DObject *o);
void model3d_object_copy(Model3DObject *dst, const Model3DObject *src);
/** @brief The defaults: a white directional light (0.4, 0.8, 0.5), intensity 1, range 10, visible. */
void model3d_light_init(Model3DLight *l);
void model3d_light_free(Model3DLight *l);
void model3d_light_copy(Model3DLight *dst, const Model3DLight *src);
/** @brief An empty scene; ids start at 1. */
void model3d_scene_init(Model3DScene *s);
void model3d_scene_free(Model3DScene *s);
void model3d_scene_copy(Model3DScene *dst, const Model3DScene *src);

// -- Mesh editing (each the C++ MeshData method of the same name) --

// Removes the given vertices (duplicates/out-of-range ignored) along with
// every triangle that referenced any of them -- leaves a hole. Remaining
// vertices and triangles are compacted in their original relative order.
void model3d_mesh_remove_vertices(Model3DMesh *m, const int *vertices, size_t n);
// Welds the given vertices (a no-op with fewer than 2 distinct valid ones)
// into one at their averaged position/normal/texcoord, kept at the lowest
// index; triangles that become degenerate are dropped, then compacted.
void model3d_mesh_merge_vertices(Model3DMesh *m, const int *vertices, size_t n);
// Area-weighted smooth per-vertex normals from the triangles; a vertex no
// triangle uses gets (0,0,1). A no-op for an empty mesh.
void model3d_mesh_recalculate_normals(Model3DMesh *m);
// Splits every triangle whose three corners are all selected into three
// around a new centroid vertex; the centroids' indices go to `*out`.
void model3d_mesh_subdivide_faces(Model3DMesh *m, const int *vertices, size_t n, Model3DInts *out);
// Extrudes the fully-selected triangles along their area-weighted normal
// by `distance`, walling the group's boundary edges; the new cap vertices
// (ascending) go to `*out`, nothing for an empty/degenerate selection.
void model3d_mesh_extrude_faces(Model3DMesh *m, const int *vertices, size_t n, float distance, Model3DInts *out);
// Removes one vertex and fan-retriangulates its ring when it is a clean
// interior vertex (else just removes it); false only when out of range.
bool model3d_mesh_dissolve_vertex(Model3DMesh *m, int vertex);
// Insets the fully-selected triangles toward their group's centroid by
// `amount` (clamped to [0,1]), walling the boundary; new vertices to `*out`.
void model3d_mesh_inset_faces(Model3DMesh *m, const int *vertices, size_t n, float amount, Model3DInts *out);
/** @brief Appends a vertex (normal (0,0,1), texcoord (0,0) where those arrays exist); its index. */
int model3d_mesh_add_vertex(Model3DMesh *m, float x, float y, float z);
/** @brief Fan-triangulates the distinct valid vertices in order; false with fewer than 3. */
bool model3d_mesh_make_face(Model3DMesh *m, const int *vertices, size_t n);
/** @brief Welds every group of vertices within `threshold` (transitively); how many were removed. */
int model3d_mesh_merge_by_distance(Model3DMesh *m, float threshold);
/** @brief Reverses every triangle's winding and negates the normals. */
void model3d_mesh_flip_normals(Model3DMesh *m);

// -- Scene --
/** @brief Takes `obj` (left initialised and empty), giving it the next id; that id. */
int model3d_scene_add_object(Model3DScene *s, Model3DObject *obj);
Model3DObject *model3d_scene_find_object(const Model3DScene *s, int id);
bool model3d_scene_remove_object(Model3DScene *s, int id);
int model3d_scene_add_light(Model3DScene *s, Model3DLight *light);
Model3DLight *model3d_scene_find_light(const Model3DScene *s, int id);
bool model3d_scene_remove_light(Model3DScene *s, int id);
/** @brief Every object under `object_id` (children, then grandchildren...), into `*out`. */
void model3d_scene_descendants(const Model3DScene *s, int object_id, Model3DInts *out);
/** @brief Gives the object a mesh of its own (cloning a shared one); its mesh index, or -1. */
int model3d_scene_ensure_unique_mesh(Model3DScene *s, int object_id);
int model3d_scene_total_triangles(const Model3DScene *s);

// -- Files and builders --
/** @brief Appends `path`'s meshes (one object each) to `out` with their materials/textures and saved lights. */
bool model3d_load_file(StrView path, Model3DScene *out, Str *error);
/** @brief Adds a unit primitive (mesh + object); the object's id, or -1 for None/Imported. */
int model3d_add_primitive(Model3DScene *scene, Model3DPrimitiveKind kind);
/** @brief Revolves `profile` (bottom to top) around Y into a welded mesh; the object's id, or -1. */
int model3d_add_lathe(Model3DScene *scene, const Model3DVec2 *profile, size_t n, int segments, bool cap_top, bool cap_bottom);
/** @brief A mesh from explicit triangles (texcoords optional: 2 per position); the object's id, or -1 if invalid. */
int model3d_add_custom_mesh(Model3DScene *scene, const Model3DVec3 *positions, size_t npositions, const unsigned int *indices,
                            size_t nindices, StrView name, const float *texcoords, size_t ntexcoords);
/** @brief A primitive's pivot and dimensions in words; false for None/Imported. */
bool model3d_describe_primitive(Model3DPrimitiveKind kind, const char **pivot, const char **dimensions);
/** @brief Decodes an image file into a new scene texture; its index, or -1 with *error set. */
int model3d_load_texture(Model3DScene *scene, StrView path, Str *error);
/** @brief Writes the scene as a self-contained .gltf (embedded buffers/PNGs, lights in extras.mep_lights). */
bool model3d_save_gltf(const Model3DScene *scene, StrView path, Str *error);
/** @brief The file holds a JSON glTF document (writing it to `*out`); see model3d_save_gltf. */
void model3d_gltf_text(const Model3DScene *scene, Str *out);
/** @brief Case-insensitive .obj/.gltf/.glb/.iqm/.vox/.m3d extension check. */
bool model3d_is_path(StrView path);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstring>

#include "base/cxx_shim.h"

using MeshData = Model3DMesh;
using Vec3f = Model3DVec3;
using Vec2f = Model3DVec2;
using TextureData = Model3DTexture;
using RgbaColorF = Model3DColor;
using Object3D = Model3DObject;
using Light = Model3DLight;
using Scene = Model3DScene;

static_assert(sizeof(PrimitiveKind) == sizeof(Model3DPrimitiveKind), "PrimitiveKind must match");
static_assert(sizeof(LightType) == sizeof(Model3DLightType), "LightType must match");
static_assert(sizeof(mep_cxx::ListField<float>) == sizeof(Model3DFloats), "ListField must match");
static_assert(sizeof(mep_cxx::ListField<Model3DMesh>) == sizeof(Model3DMeshList), "ListField must match");

#define MEP_MODEL3D_VALUE_DEFS(T, prefix)                                                    \
    inline T::T() { prefix##_init(this); }                                                   \
    inline T::T(const T &o) { prefix##_copy(this, &o); }                                    \
    inline T::T(T &&o) noexcept {                                                            \
        std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof o);     \
        prefix##_init(&o);                                                                   \
    }                                                                                        \
    inline T &T::operator=(const T &o) {                                                     \
        if (this != &o) {                                                                    \
            prefix##_free(this);                                                             \
            prefix##_copy(this, &o);                                                         \
        }                                                                                    \
        return *this;                                                                        \
    }                                                                                        \
    inline T &T::operator=(T &&o) noexcept {                                                 \
        if (this != &o) {                                                                    \
            prefix##_free(this);                                                             \
            std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof o); \
            prefix##_init(&o);                                                               \
        }                                                                                    \
        return *this;                                                                        \
    }                                                                                        \
    inline T::~T() { prefix##_free(this); }
MEP_MODEL3D_VALUE_DEFS(Model3DMesh, model3d_mesh)
MEP_MODEL3D_VALUE_DEFS(Model3DTexture, model3d_texture)
MEP_MODEL3D_VALUE_DEFS(Model3DObject, model3d_object)
MEP_MODEL3D_VALUE_DEFS(Model3DLight, model3d_light)
MEP_MODEL3D_VALUE_DEFS(Model3DScene, model3d_scene)
#undef MEP_MODEL3D_VALUE_DEFS

namespace model3d_shim {
inline std::vector<int> TakeInts(Model3DInts &l) {
    std::vector<int> out(l.items, l.items + l.len);
    std::free(l.items);
    return out;
}
}  // namespace model3d_shim

inline void Model3DMesh::RemoveVertices(const std::vector<int> &v) { model3d_mesh_remove_vertices(this, v.data(), v.size()); }
inline void Model3DMesh::MergeVertices(const std::vector<int> &v) { model3d_mesh_merge_vertices(this, v.data(), v.size()); }
inline void Model3DMesh::RecalculateNormals() { model3d_mesh_recalculate_normals(this); }
inline std::vector<int> Model3DMesh::SubdivideFaces(const std::vector<int> &v) {
    Model3DInts out = {nullptr, 0, 0};
    model3d_mesh_subdivide_faces(this, v.data(), v.size(), &out);
    return model3d_shim::TakeInts(out);
}
inline std::vector<int> Model3DMesh::ExtrudeFaces(const std::vector<int> &v, float distance) {
    Model3DInts out = {nullptr, 0, 0};
    model3d_mesh_extrude_faces(this, v.data(), v.size(), distance, &out);
    return model3d_shim::TakeInts(out);
}
inline bool Model3DMesh::DissolveVertex(int vertex_index) { return model3d_mesh_dissolve_vertex(this, vertex_index); }
inline std::vector<int> Model3DMesh::InsetFaces(const std::vector<int> &v, float amount) {
    Model3DInts out = {nullptr, 0, 0};
    model3d_mesh_inset_faces(this, v.data(), v.size(), amount, &out);
    return model3d_shim::TakeInts(out);
}
inline int Model3DMesh::AddVertex(float x, float y, float z) { return model3d_mesh_add_vertex(this, x, y, z); }
inline bool Model3DMesh::MakeFace(const std::vector<int> &v) { return model3d_mesh_make_face(this, v.data(), v.size()); }
inline int Model3DMesh::MergeByDistance(float threshold) { return model3d_mesh_merge_by_distance(this, threshold); }
inline void Model3DMesh::FlipNormals() { model3d_mesh_flip_normals(this); }

inline int Model3DScene::AddObject(Model3DObject obj) { return model3d_scene_add_object(this, &obj); }
inline Model3DObject *Model3DScene::FindObject(int id) { return model3d_scene_find_object(this, id); }
inline const Model3DObject *Model3DScene::FindObject(int id) const { return model3d_scene_find_object(this, id); }
inline int Model3DScene::AddLight(Model3DLight light) { return model3d_scene_add_light(this, &light); }
inline Model3DLight *Model3DScene::FindLight(int id) { return model3d_scene_find_light(this, id); }
inline const Model3DLight *Model3DScene::FindLight(int id) const { return model3d_scene_find_light(this, id); }
inline bool Model3DScene::RemoveLight(int id) { return model3d_scene_remove_light(this, id); }
inline bool Model3DScene::RemoveObject(int id) { return model3d_scene_remove_object(this, id); }
inline int Model3DScene::TotalTriangleCount() const { return model3d_scene_total_triangles(this); }
inline std::vector<int> Model3DScene::Descendants(int object_id) const {
    Model3DInts out = {nullptr, 0, 0};
    model3d_scene_descendants(this, object_id, &out);
    return model3d_shim::TakeInts(out);
}
inline int Model3DScene::EnsureUniqueMesh(int object_id) { return model3d_scene_ensure_unique_mesh(this, object_id); }

/**
 * @brief Loads an OBJ/glTF/GLB/IQM/VOX/M3D file, appending one object per mesh (with its material) to `out`.
 * @return false (with *error set) if nothing could be loaded.
 */
inline bool LoadModel3DFile(const std::string &path, Scene *out, std::string *error) {
    Str e = STR_INIT;
    const bool ok = model3d_load_file(mepc::sv(path), out, &e);
    if (!ok && error) *error = mepc::to_std(e);
    str_free(&e);
    return ok;
}
inline int AddPrimitiveToScene(Scene *scene, PrimitiveKind kind) {
    return model3d_add_primitive(scene, static_cast<Model3DPrimitiveKind>(kind));
}
inline int AddLatheToScene(Scene *scene, const std::vector<Vec2f> &profile, int segments, bool cap_top, bool cap_bottom) {
    return model3d_add_lathe(scene, profile.data(), profile.size(), segments, cap_top, cap_bottom);
}
inline int AddCustomMeshToScene(Scene *scene, const std::vector<Vec3f> &positions, const std::vector<unsigned int> &indices,
                                const std::string &name, const std::vector<float> &texcoords = {}) {
    return model3d_add_custom_mesh(scene, positions.data(), positions.size(), indices.data(), indices.size(), mepc::sv(name),
                                   texcoords.data(), texcoords.size());
}
inline bool DescribePrimitiveKind(PrimitiveKind kind, std::string *out_pivot, std::string *out_dimensions) {
    const char *pivot = "", *dims = "";
    if (!model3d_describe_primitive(static_cast<Model3DPrimitiveKind>(kind), &pivot, &dims)) return false;
    *out_pivot = pivot;
    *out_dimensions = dims;
    return true;
}
inline int LoadTextureIntoScene(Scene *scene, const std::string &path, std::string *error) {
    Str e = STR_INIT;
    const int index = model3d_load_texture(scene, mepc::sv(path), &e);
    if (index < 0 && error) *error = mepc::to_std(e);
    str_free(&e);
    return index;
}
inline bool SaveModel3DGltf(const Scene &scene, const std::string &path, std::string *error) {
    Str e = STR_INIT;
    const bool ok = model3d_save_gltf(&scene, mepc::sv(path), &e);
    if (!ok && error) *error = mepc::to_std(e);
    str_free(&e);
    return ok;
}
inline bool IsModel3DPath(const std::string &path) { return model3d_is_path(mepc::sv(path)); }
#endif

#endif  // MEP_MODEL3D_DOC_H
