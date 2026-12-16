#ifndef MEP_MODEL3D_DOC_H
#define MEP_MODEL3D_DOC_H

// The 3D modeler's document: a Scene of meshes, textures, objects and
// lights, plain CPU-side data usable and testable without a GL context.
// Loading (OBJ/glTF/IQM/VOX/M3D through the gfx importers) and the
// procedural primitives reach into gfx internally as one-shot utilities --
// the vertex arrays are copied out into the structs below and the gfx
// model/mesh unloaded immediately; nothing here stores a GPU handle. The UI
// is the only place a scene's meshes become GPU-resident.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"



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
    Str name;
    Model3DFloats positions;       // 3 floats/vertex
    Model3DFloats normals;         // 3 floats/vertex, or empty
    Model3DFloats texcoords;       // 2 floats/vertex, or empty
    Model3DIndices indices;  // 3 indices per triangle
} Model3DMesh;

typedef struct Model3DVec3 {
    float x /* default: 0.0f */, y /* default: 0.0f */, z /* default: 0.0f */;
} Model3DVec3;

// One point of a lathe profile: distance from the revolve axis and height.
typedef struct Model3DVec2 {
    float radius /* default: 0.0f */, height /* default: 0.0f */;
} Model3DVec2;

// One texture's CPU-side pixels (TextureData in C++), RGBA8, width*height*4.
typedef struct Model3DTexture {
    Str name;
    int width;
    int height;
    Model3DBytes pixels;
} Model3DTexture;

typedef struct Model3DColor {
    float r /* default: 0.0f */, g /* default: 0.0f */, b /* default: 0.0f */, a /* default: 1.0f */;
} Model3DColor;

// One object in the scene (Object3D in C++): a reference to a mesh plus its
// own transform and material. `id` is stable (assigned by
// model3d_scene_add_object, never reused); `mesh_index` is -1 for an empty
// group node; `parent` is another object's id or -1. The texture indices
// index the scene's textures (-1 = none); rotation is Euler XYZ degrees.
typedef struct Model3DObject {
    int id;
    Str name;
    int mesh_index;
    Model3DPrimitiveKind kind;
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
} Model3DObject;

// A scene light (Light in C++): directional (direction) or point
// (position, range). Ids share the scene's object id counter.
typedef struct Model3DLight {
    int id;
    Str name;
    Model3DLightType type;
    Model3DVec3 position;
    Model3DVec3 direction;
    Model3DColor color;
    float intensity;
    float range;
    bool visible;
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
    Model3DMeshList meshes;
    Model3DTextureList textures;
    Model3DObjectList objects;
    Model3DLightList lights;
    int next_object_id;
    Str source_path;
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

#endif  // MEP_MODEL3D_DOC_H
