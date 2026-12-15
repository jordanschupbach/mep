// Windowless coverage for model3d_doc.h's GL-*independent* half: Scene
// bookkeeping and the glTF JSON exporter. Deliberately does NOT call
// model3d_load_file/model3d_add_primitive -- both go through gfx's
// LoadModel/GenMesh*/UploadMesh, which need a live GL context (an
// initialized window) to actually run, the one thing this binary (like
// mep-html-doc-test) is meant to avoid needing. Meshes here are built by
// hand instead, matching the same Model3DMesh shape those functions would
// produce. Still installs a native gfx backend at startup (no window)
// so this file's own pure-CPU calls (gfx_gen_image_color/gfx_export_image/
// gfx_load_image) have one to dispatch through -- see this repo's
// CMakeLists.txt comment on the mep-model3d-doc-test target for why linking
// the backend at all is unavoidable even though most of it goes unused here.
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE  // mkstemps

#include "model3d_doc.h"
#include "model3d_blend_import.h"

#include "gfx/backend_native.h"
#include "gfx/renderer2d.h"
#include "json.h"

#include <unistd.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/str.h"

#ifndef MEP_SOURCE_DIR
#define MEP_SOURCE_DIR "."
#endif

static void Check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) Check((condition), #condition, __LINE__)

// Array-literal helpers: `F(1, 2)` is a float array and its length,
// `IDX(...)` unsigned indices, `V(...)` a vertex-index list.
#define F(...) (const float[]){__VA_ARGS__}, sizeof((const float[]){__VA_ARGS__}) / sizeof(float)
#define IDX(...) (const unsigned[]){__VA_ARGS__}, sizeof((const unsigned[]){__VA_ARGS__}) / sizeof(unsigned)
#define V(...) (const int[]){__VA_ARGS__}, sizeof((const int[]){__VA_ARGS__}) / sizeof(int)

/** @brief Replaces a float list's contents (what assigning a braced list did). */
static void set_f(Model3DFloats *l, const float *v, size_t n) {
    l->len = 0;
    for (size_t i = 0; i < n; i++) array_push(l, v[i]);
}
static void set_u(Model3DIndices *l, const unsigned *v, size_t n) {
    l->len = 0;
    for (size_t i = 0; i < n; i++) array_push(l, v[i]);
}

static int vcount(const Model3DMesh *m) { return (int)(m->positions.len / 3); }
static int tcount(const Model3DMesh *m) { return (int)(m->indices.len / 3); }

/** @brief A fresh mesh named `name`. */
static void mesh_new(Model3DMesh *m, const char *name) {
    model3d_mesh_init(m);
    if (name) str_set(&m->name, sv_from_cstr(name));
}

/** @brief A fresh object named `name`. */
static void object_new(Model3DObject *o, const char *name) {
    model3d_object_init(o);
    str_set(&o->name, sv_from_cstr(name));
}

/** @brief Scene::AddObject took its object by value: the caller's copy is unaffected (and freed here, unused after). */
static int add_object(Model3DScene *s, Model3DObject *o) {
    const int id = model3d_scene_add_object(s, o);
    model3d_object_free(o);
    return id;
}

static bool str_is(const Str *s, const char *want) { return sv_eq_cstr(str_view(s), want); }

static bool ints_contain(const Model3DInts *l, int v) {
    for (size_t i = 0; i < l->len; i++)
        if (l->items[i] == v) return true;
    return false;
}

static bool ints_are(const Model3DInts *l, const int *want, size_t n) {
    if (l->len != n) return false;
    for (size_t i = 0; i < n; i++)
        if (l->items[i] != want[i]) return false;
    return true;
}

static bool floats_equal(const Model3DFloats *a, const Model3DFloats *b) {
    if (a->len != b->len) return false;
    for (size_t i = 0; i < a->len; i++)
        if (a->items[i] != b->items[i]) return false;
    return true;
}

// Read-only JSON lookups as the C++ Json's get()/items()/as_string() made them.
static const JsonValue *jget(const JsonValue *v, const char *key) {
    static const JsonValue kNull;
    const JsonValue *f = json_object_get(v, sv_from_cstr(key));
    return f ? f : &kNull;
}
static size_t jlen(const JsonValue *v) { return v->type == JSON_ARRAY ? v->len : 0; }
static StrView jstr(const JsonValue *v) { return v->type == JSON_STRING ? str_view(&v->string) : SV_LIT(""); }
static bool jbool(const JsonValue *v, bool fallback) { return v->type == JSON_BOOL ? v->boolean : fallback; }
static bool jcontains(const JsonValue *v, const char *key) { return json_object_get(v, sv_from_cstr(key)) != NULL; }

// A single unit triangle in the XY plane, its own flat normal, and one UV
// per vertex -- the minimal Model3DMesh a real primitive/import would produce.
static void MakeTriangle(Model3DMesh *md) {
    mesh_new(md, "triangle");
    set_f(&md->positions, F(0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f));
    set_f(&md->normals, F(0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f));
    set_f(&md->texcoords, F(0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f));
    set_u(&md->indices, IDX(0, 1, 2));
}

static void push_triangle(Model3DScene *s) {
    Model3DMesh m;
    MakeTriangle(&m);
    array_push(&s->meshes, m);
}

/** @brief A quad in the XY plane, 2 triangles: (0,1,2) and (0,2,3). */
static void make_quad(Model3DMesh *quad) {
    mesh_new(quad, "quad");
    set_f(&quad->positions, F(0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0));
    set_u(&quad->indices, IDX(0, 1, 2, 0, 2, 3));
}

static bool has_triangle(const Model3DMesh *quad, unsigned int ta, unsigned int tb, unsigned int tc) {
    for (size_t t = 0; t + 2 < quad->indices.len; t += 3) {
        if (quad->indices.items[t] == ta && quad->indices.items[t + 1] == tb && quad->indices.items[t + 2] == tc) return true;
    }
    return false;
}

/** @brief Reads a whole file; false when it cannot be opened. */
static bool read_text(const char *path, Str *out) {
    str_clear(out);
    return fs_read_file(path, out);
}

int main(void) {
    {
        const GfxBackends backends = gfx_native_backend_set_backends(gfx_native_backend_set_new());
        gfx_set_backends(&backends);
    }

    // --- Scene bookkeeping ---
    Model3DScene scene;
    model3d_scene_init(&scene);
    int mesh_index = (int)scene.meshes.len;
    push_triangle(&scene);

    Model3DObject a;
    object_new(&a, "A");
    a.mesh_index = mesh_index;
    a.kind = MODEL3D_PRIM_CUBE;
    a.color = (Model3DColor){1.0f, 0.0f, 0.0f, 1.0f};
    int id_a = add_object(&scene, &a);

    Model3DObject b;
    object_new(&b, "B");
    b.mesh_index = mesh_index;
    b.position = (Model3DVec3){2.0f, 0.0f, 0.0f};
    int id_b = add_object(&scene, &b);

    CHECK(id_a != id_b);
    CHECK(scene.objects.len == 2);
    CHECK(model3d_scene_find_object(&scene, id_a) != NULL);
    CHECK(str_is(&model3d_scene_find_object(&scene, id_a)->name, "A"));
    CHECK(model3d_scene_find_object(&scene, id_b)->position.x == 2.0f);
    CHECK(model3d_scene_find_object(&scene, -1) == NULL);
    // One triangle per object referencing the shared mesh -- confirms
    // model3d_scene_total_triangles sums per-*object* references, not per unique mesh.
    CHECK(model3d_scene_total_triangles(&scene) == 2);

    CHECK(model3d_scene_remove_object(&scene, id_a));
    CHECK(model3d_scene_find_object(&scene, id_a) == NULL);
    CHECK(!model3d_scene_remove_object(&scene, id_a));  // already gone -- removing again reports false
    CHECK(scene.objects.len == 1);
    CHECK(model3d_scene_total_triangles(&scene) == 1);

    // --- model3d_mesh_remove_vertices (Phase 3 vertex editing) ---
    {
        // A quad in the XY plane, 2 triangles: (0,1,2) and (0,2,3).
        Model3DMesh quad;
        mesh_new(&quad, "quad");
        set_f(&quad.positions, F(0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0));
        set_f(&quad.normals, F(0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1));
        set_f(&quad.texcoords, F(0, 0, 1, 0, 1, 1, 0, 1));
        set_u(&quad.indices, IDX(0, 1, 2, 0, 2, 3));
        CHECK(vcount(&quad) == 4);
        CHECK(tcount(&quad) == 2);

        // Removing vertex 1 drops the only triangle that referenced it
        // (0,1,2), leaving just (0,2,3) -- remapped to (0,1,2) once
        // vertex 1's gone and the rest compact down by one.
        model3d_mesh_remove_vertices(&quad, V(1));
        CHECK(vcount(&quad) == 3);
        CHECK(tcount(&quad) == 1);
        // Old vertex 2 (1,1,0) is now at new index 1.
        CHECK(quad.positions.items[3] == 1.0f && quad.positions.items[4] == 1.0f && quad.positions.items[5] == 0.0f);
        // Old vertex 3 (0,1,0) is now at new index 2.
        CHECK(quad.positions.items[6] == 0.0f && quad.positions.items[7] == 1.0f && quad.positions.items[8] == 0.0f);
        CHECK(quad.indices.items[0] == 0 && quad.indices.items[1] == 1 && quad.indices.items[2] == 2);
        CHECK(quad.normals.len == 9);    // 3 vertices kept, still parallel to positions
        CHECK(quad.texcoords.len == 6);  // ditto

        // Removing every remaining vertex leaves a valid, empty mesh.
        Model3DMesh all_gone;
        model3d_mesh_copy(&all_gone, &quad);
        model3d_mesh_remove_vertices(&all_gone, V(0, 1, 2));
        CHECK(vcount(&all_gone) == 0);
        CHECK(tcount(&all_gone) == 0);

        // Duplicate and out-of-range indices in the removal list are
        // harmless no-ops rather than corrupting anything.
        Model3DMesh dup_test;
        model3d_mesh_copy(&dup_test, &quad);
        model3d_mesh_remove_vertices(&dup_test, V(0, 0, 99, -1));
        CHECK(vcount(&dup_test) == 2);
        CHECK(tcount(&dup_test) == 0);  // the one remaining triangle referenced vertex 0
        model3d_mesh_free(&dup_test);
        model3d_mesh_free(&all_gone);
        model3d_mesh_free(&quad);
    }

    // --- model3d_mesh_merge_vertices (Phase 3 vertex editing) ---
    {
        // A lone triangle: (0,0,0), (2,0,0), (0,2,0).
        Model3DMesh tri;
        mesh_new(&tri, "tri");
        set_f(&tri.positions, F(0, 0, 0, 2, 0, 0, 0, 2, 0));
        set_f(&tri.normals, F(0, 0, 1, 0, 0, 1, 0, 0, 1));
        set_f(&tri.texcoords, F(0, 0, 1, 0, 0, 1));
        set_u(&tri.indices, IDX(0, 1, 2));

        // Merging two of a triangle's own corners collapses it to a
        // degenerate (zero-area) triangle, which is dropped rather than
        // kept -- the kept vertex lands at the averaged position, and the
        // vertex count drops by exactly one (the merged-away corner).
        Model3DMesh collapsed;
        model3d_mesh_copy(&collapsed, &tri);
        model3d_mesh_merge_vertices(&collapsed, V(0, 1));
        CHECK(vcount(&collapsed) == 2);
        CHECK(tcount(&collapsed) == 0);
        // Kept vertex (lowest index, 0) is now the average of (0,0,0) and (2,0,0).
        CHECK(collapsed.positions.items[0] == 1.0f && collapsed.positions.items[1] == 0.0f && collapsed.positions.items[2] == 0.0f);
        // Old vertex 2 (0,2,0) compacted down to new index 1, untouched.
        CHECK(collapsed.positions.items[3] == 0.0f && collapsed.positions.items[4] == 2.0f && collapsed.positions.items[5] == 0.0f);
        CHECK(collapsed.normals.len == 6);
        CHECK(collapsed.texcoords.len == 4);

        // Two disconnected triangles sharing a duplicated seam vertex pair
        // (vertex 2 and vertex 3 sit at the same position) -- welding them
        // together stitches the seam without destroying either triangle,
        // since the merged vertex still leaves both triangles non-degenerate.
        Model3DMesh seam;
        mesh_new(&seam, "seam");
        set_f(&seam.positions, F(0, 0, 0,  // 0
                                 1, 0, 0,  // 1
                                 1, 1, 0,  // 2 (seam)
                                 1, 1, 0,  // 3 (seam, duplicate of 2)
                                 0, 1, 0   // 4
                                 ));
        set_u(&seam.indices, IDX(0, 1, 2, 3, 4, 0));  // triangle A: 0,1,2 ; triangle B: 3,4,0 -- seam is vertex 2 vs vertex 3
        CHECK(vcount(&seam) == 5);
        CHECK(tcount(&seam) == 2);
        model3d_mesh_merge_vertices(&seam, V(2, 3));
        CHECK(vcount(&seam) == 4);   // one seam vertex welded away
        CHECK(tcount(&seam) == 2);  // both triangles survive, still non-degenerate
        // The kept vertex (index 2) is unchanged since both were at the same position.
        CHECK(seam.positions.items[6] == 1.0f && seam.positions.items[7] == 1.0f && seam.positions.items[8] == 0.0f);

        // Fewer than 2 distinct valid indices is a harmless no-op: a single
        // index, duplicates that collapse to one, and all-out-of-range all
        // leave the mesh completely unchanged.
        Model3DMesh untouched;
        model3d_mesh_copy(&untouched, &tri);
        model3d_mesh_merge_vertices(&untouched, V(0));
        CHECK(vcount(&untouched) == 3 && tcount(&untouched) == 1);
        model3d_mesh_merge_vertices(&untouched, V(1, 1, 1));
        CHECK(vcount(&untouched) == 3 && tcount(&untouched) == 1);
        model3d_mesh_merge_vertices(&untouched, V(99, -1));
        CHECK(vcount(&untouched) == 3 && tcount(&untouched) == 1);
        model3d_mesh_free(&untouched);
        model3d_mesh_free(&seam);
        model3d_mesh_free(&collapsed);
        model3d_mesh_free(&tri);
    }

    // --- model3d_mesh_recalculate_normals (Phase 3 vertex editing) ---
    {
        // A flat quad in the XY plane facing +Z, deliberately seeded with
        // wrong normals -- recalculation should overwrite them with the
        // exact, analytically-known (0,0,1) for every vertex.
        Model3DMesh quad;
        mesh_new(&quad, "quad");
        set_f(&quad.positions, F(0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0));
        set_f(&quad.normals, F(1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0));  // deliberately wrong
        set_u(&quad.indices, IDX(0, 1, 2, 0, 2, 3));
        model3d_mesh_recalculate_normals(&quad);
        CHECK(quad.normals.len == 12);
        for (int v = 0; v < 4; v++) {
            CHECK(quad.normals.items[(size_t)v * 3 + 0] == 0.0f);
            CHECK(quad.normals.items[(size_t)v * 3 + 1] == 0.0f);
            CHECK(quad.normals.items[(size_t)v * 3 + 2] == 1.0f);
        }

        // A "tent": two triangles sharing an edge (vertices 1,2), folded so
        // they're not coplanar -- the shared vertices' recalculated normal
        // should be the (normalized) average of both faces' own normals,
        // not either one alone. Triangle A (0,1,2) lies flat in the XY
        // plane (normal (0,0,1)); triangle B (1,2,3) is tilted up out of
        // that plane by folding vertex 3 upward off to the side.
        Model3DMesh tent;
        mesh_new(&tent, "tent");
        set_f(&tent.positions, F(0, 0, 0,  // 0
                                 1, 0, 0,  // 1 (shared edge)
                                 1, 1, 0,  // 2 (shared edge)
                                 2, 0, 1   // 3 (folded up and out)
                                 ));
        set_u(&tent.indices, IDX(0, 1, 2, 1, 3, 2));
        model3d_mesh_recalculate_normals(&tent);
        CHECK(tent.normals.len == 12);
        // Vertex 0 (only in triangle A) keeps exactly triangle A's own flat normal.
        CHECK(tent.normals.items[0] == 0.0f && tent.normals.items[1] == 0.0f && tent.normals.items[2] == 1.0f);
        // Every normal must come out unit-length.
        for (int v = 0; v < 4; v++) {
            float x = tent.normals.items[(size_t)v * 3 + 0];
            float y = tent.normals.items[(size_t)v * 3 + 1];
            float z = tent.normals.items[(size_t)v * 3 + 2];
            float len = sqrtf(x * x + y * y + z * z);
            CHECK(fabsf(len - 1.0f) < 1e-4f);
        }
        // Vertex 1 is shared between the flat face A and the tilted face B,
        // so its normal must differ from either face's own normal alone --
        // proof it's actually averaging, not just picking one face.
        CHECK(fabsf(tent.normals.items[3] - 0.0f) > 1e-4f || fabsf(tent.normals.items[5] - 1.0f) > 1e-4f);

        // A vertex referenced by zero triangles gets a {0,0,1} fallback
        // instead of NaN or leftover garbage.
        Model3DMesh orphan;
        mesh_new(&orphan, "orphan");
        set_f(&orphan.positions, F(0, 0, 0, 1, 0, 0, 1, 1, 0, 5, 5, 5));  // vertex 3 unreferenced
        set_u(&orphan.indices, IDX(0, 1, 2));
        model3d_mesh_recalculate_normals(&orphan);
        CHECK(orphan.normals.items[9] == 0.0f && orphan.normals.items[10] == 0.0f && orphan.normals.items[11] == 1.0f);

        // No triangles at all is a harmless no-op -- doesn't crash, doesn't
        // fabricate a normals array out of thin air.
        Model3DMesh no_tris;
        mesh_new(&no_tris, "no_tris");
        set_f(&no_tris.positions, F(0, 0, 0, 1, 0, 0));
        model3d_mesh_recalculate_normals(&no_tris);
        CHECK(no_tris.normals.len == 0);
        model3d_mesh_free(&no_tris);
        model3d_mesh_free(&orphan);
        model3d_mesh_free(&tent);
        model3d_mesh_free(&quad);
    }

    // --- model3d_mesh_subdivide_faces (Phase 3 vertex editing) ---
    {
        // Same quad as the remove/merge tests: (0,1,2) and
        // (0,2,3), both in the XY plane (make_quad).

        // All 4 vertices selected -- both triangles are "fully selected
        // faces" and each gets centroid-subdivided into 3.
        Model3DMesh both;
        make_quad(&both);
        Model3DInts centroids = {NULL, 0, 0};
        model3d_mesh_subdivide_faces(&both, V(0, 1, 2, 3), &centroids);
        CHECK(centroids.len == 2);
        CHECK(vcount(&both) == 6);
        CHECK(tcount(&both) == 6);
        // Triangle 0's centroid (index 4): average of (0,0,0),(1,0,0),(1,1,0).
        CHECK(fabsf(both.positions.items[12] - 2.0f / 3.0f) < 1e-5f);
        CHECK(fabsf(both.positions.items[13] - 1.0f / 3.0f) < 1e-5f);
        CHECK(both.positions.items[14] == 0.0f);
        // Triangle 1's centroid (index 5): average of (0,0,0),(1,1,0),(0,1,0).
        CHECK(fabsf(both.positions.items[15] - 1.0f / 3.0f) < 1e-5f);
        CHECK(fabsf(both.positions.items[16] - 2.0f / 3.0f) < 1e-5f);
        CHECK(both.positions.items[17] == 0.0f);

        // Only vertices 0,1,2 selected -- triangle (0,1,2) is fully
        // selected and subdivides, but (0,2,3) isn't (3 is unselected) and
        // is left completely untouched.
        Model3DMesh partial;
        make_quad(&partial);
        Model3DInts one_centroid = {NULL, 0, 0};
        model3d_mesh_subdivide_faces(&partial, V(0, 1, 2), &one_centroid);
        CHECK(one_centroid.len == 1);
        CHECK(vcount(&partial) == 5);
        CHECK(tcount(&partial) == 4);  // 3 new + the 1 untouched original

        // Nothing selected is a harmless no-op.
        Model3DMesh untouched;
        make_quad(&untouched);
        Model3DInts none = {NULL, 0, 0};
        model3d_mesh_subdivide_faces(&untouched, NULL, 0, &none);
        CHECK(none.len == 0);
        CHECK(vcount(&untouched) == 4 && tcount(&untouched) == 2);
        free(none.items);
        model3d_mesh_free(&untouched);
        free(one_centroid.items);
        model3d_mesh_free(&partial);
        free(centroids.items);
        model3d_mesh_free(&both);
    }

    // --- model3d_mesh_extrude_faces (Phase 3 vertex editing) ---
    {
        Model3DMesh quad;
        make_quad(&quad);

        Model3DInts cap = {NULL, 0, 0};
        model3d_mesh_extrude_faces(&quad, V(0, 1, 2, 3), 2.0f, &cap);
        CHECK(cap.len == 4);
        CHECK((ints_are(&cap, V(4, 5, 6, 7))));
        CHECK(vcount(&quad) == 8);
        // 2 cap triangles (remapped to the new ring) + 4 boundary edges * 2
        // wall triangles each = 10; the shared diagonal (0,2)/(2,0) is
        // correctly NOT walled, since it's internal to the selected face.
        CHECK(tcount(&quad) == 10);
        // The 4 duplicated cap vertices sit exactly `distance` along the
        // quad's own +Z normal from their originals.
        for (size_t i = 0; i < 4; i++) {
            CHECK(quad.positions.items[(4 + i) * 3 + 0] == quad.positions.items[i * 3 + 0]);
            CHECK(quad.positions.items[(4 + i) * 3 + 1] == quad.positions.items[i * 3 + 1]);
            CHECK(fabsf(quad.positions.items[(4 + i) * 3 + 2] - 2.0f) < 1e-5f);
        }
        // The cap triangles now reference the new ring, not the original.
        CHECK(quad.indices.items[0] == 4 && quad.indices.items[1] == 5 && quad.indices.items[2] == 6);
        CHECK(quad.indices.items[3] == 4 && quad.indices.items[4] == 6 && quad.indices.items[5] == 7);
        // A wall triangle for the (0,1) boundary edge exists, connecting
        // the untouched original ring to the new one.
        CHECK(has_triangle(&quad, 0, 1, 5));
        CHECK(has_triangle(&quad, 0, 5, 4));
        // The shared diagonal was never walled (would show up as (0,2,6) / (0,6,4) or similar).
        CHECK(!has_triangle(&quad, 0, 2, 6));

        // Nothing selected is a harmless no-op.
        Model3DMesh empty_sel;
        model3d_mesh_copy(&empty_sel, &quad);
        Model3DInts none = {NULL, 0, 0};
        model3d_mesh_extrude_faces(&empty_sel, NULL, 0, 1.0f, &none);
        CHECK(none.len == 0);
        CHECK(vcount(&empty_sel) == 8 && tcount(&empty_sel) == 10);
        free(none.items);
        model3d_mesh_free(&empty_sel);
        free(cap.items);
        model3d_mesh_free(&quad);
    }

    // --- model3d_mesh_dissolve_vertex (Phase 3 vertex editing) ---
    {
        // A flat hexagon fan: center vertex 0, ring vertices 1..6, 6
        // triangles all sharing vertex 0 -- a clean, closed fan around it.
        Model3DMesh fan;
        mesh_new(&fan, "fan");
        set_f(&fan.positions, F(0, 0, 0,             // 0: center
                                1, 0, 0,             // 1
                                0.5f, 0.866f, 0,     // 2
                                -0.5f, 0.866f, 0,    // 3
                                -1, 0, 0,            // 4
                                -0.5f, -0.866f, 0,   // 5
                                0.5f, -0.866f, 0     // 6
                                ));
        set_u(&fan.indices, IDX(0, 1, 2, 0, 2, 3, 0, 3, 4, 0, 4, 5, 0, 5, 6, 0, 6, 1));
        CHECK(vcount(&fan) == 7);
        CHECK(tcount(&fan) == 6);
        CHECK(model3d_mesh_dissolve_vertex(&fan, 0));
        // Center removed and the 6-triangle fan around it replaced with a
        // clean (N-2)=4-triangle fan of the remaining ring -- no hole.
        CHECK(vcount(&fan) == 6);
        CHECK(tcount(&fan) == 4);

        // A quad's corner with only 1 incident triangle can't form a
        // closed ring around it -- falls back to a plain hole-leaving
        // removal instead of a malformed retriangulation.
        Model3DMesh quad;
        make_quad(&quad);
        CHECK(model3d_mesh_dissolve_vertex(&quad, 1));
        CHECK(vcount(&quad) == 3);
        CHECK(tcount(&quad) == 1);  // same result removing vertex 1 alone would give

        // Out-of-range index is a clean no-op, reported as such.
        Model3DMesh untouched;
        model3d_mesh_copy(&untouched, &quad);
        CHECK(!model3d_mesh_dissolve_vertex(&untouched, 99));
        CHECK(!model3d_mesh_dissolve_vertex(&untouched, -1));
        CHECK(vcount(&untouched) == 3 && tcount(&untouched) == 1);
        model3d_mesh_free(&untouched);
        model3d_mesh_free(&quad);
        model3d_mesh_free(&fan);
    }

    // --- model3d_mesh_inset_faces (Phase 3 vertex editing) ---
    {
        Model3DMesh quad;
        make_quad(&quad);

        Model3DMesh half;
        model3d_mesh_copy(&half, &quad);
        Model3DInts cap = {NULL, 0, 0};
        model3d_mesh_inset_faces(&half, V(0, 1, 2, 3), 0.5f, &cap);
        CHECK(cap.len == 4);
        CHECK((ints_are(&cap, V(4, 5, 6, 7))));
        CHECK(vcount(&half) == 8);
        CHECK(tcount(&half) == 10);  // same topology shape as extrude's own quad test
        // Each duplicate sits exactly halfway between its original and the
        // group's centroid (0.5, 0.5, 0).
        CHECK(fabsf(half.positions.items[12] - 0.25f) < 1e-5f && fabsf(half.positions.items[13] - 0.25f) < 1e-5f);
        CHECK(fabsf(half.positions.items[15] - 0.75f) < 1e-5f && fabsf(half.positions.items[16] - 0.25f) < 1e-5f);
        CHECK(fabsf(half.positions.items[18] - 0.75f) < 1e-5f && fabsf(half.positions.items[19] - 0.75f) < 1e-5f);
        CHECK(fabsf(half.positions.items[21] - 0.25f) < 1e-5f && fabsf(half.positions.items[22] - 0.75f) < 1e-5f);
        // Every duplicate stays exactly in-plane (no lift along any normal, unlike extrude).
        for (size_t i = 4; i < 8; i++) CHECK(half.positions.items[i * 3 + 2] == 0.0f);

        // amount=1 fully collapses every duplicate onto the centroid.
        Model3DMesh full;
        model3d_mesh_copy(&full, &quad);
        Model3DInts scratch = {NULL, 0, 0};
        model3d_mesh_inset_faces(&full, V(0, 1, 2, 3), 1.0f, &scratch);
        for (size_t i = 4; i < 8; i++) {
            CHECK(fabsf(full.positions.items[i * 3 + 0] - 0.5f) < 1e-5f);
            CHECK(fabsf(full.positions.items[i * 3 + 1] - 0.5f) < 1e-5f);
        }

        // amount=0 leaves every duplicate exactly where the original was
        // (a degenerate, zero-width inset, but still a valid one).
        Model3DMesh zero;
        model3d_mesh_copy(&zero, &quad);
        scratch.len = 0;
        model3d_mesh_inset_faces(&zero, V(0, 1, 2, 3), 0.0f, &scratch);
        for (int i = 0; i < 4; i++) {
            CHECK(zero.positions.items[(size_t)(4 + i) * 3 + 0] == zero.positions.items[(size_t)i * 3 + 0]);
            CHECK(zero.positions.items[(size_t)(4 + i) * 3 + 1] == zero.positions.items[(size_t)i * 3 + 1]);
        }

        // Out-of-[0,1] amounts are clamped rather than extrapolating past the centroid or the original.
        Model3DMesh clamped_hi;
        model3d_mesh_copy(&clamped_hi, &quad);
        scratch.len = 0;
        model3d_mesh_inset_faces(&clamped_hi, V(0, 1, 2, 3), 1.5f, &scratch);
        CHECK(fabsf(clamped_hi.positions.items[4 * 3 + 0] - 0.5f) < 1e-5f);
        Model3DMesh clamped_lo;
        model3d_mesh_copy(&clamped_lo, &quad);
        scratch.len = 0;
        model3d_mesh_inset_faces(&clamped_lo, V(0, 1, 2, 3), -0.5f, &scratch);
        CHECK(clamped_lo.positions.items[4 * 3 + 0] == clamped_lo.positions.items[0 * 3 + 0]);

        // Nothing selected is a harmless no-op.
        Model3DMesh untouched;
        model3d_mesh_copy(&untouched, &quad);
        scratch.len = 0;
        model3d_mesh_inset_faces(&untouched, NULL, 0, 0.5f, &scratch);
        CHECK(scratch.len == 0);
        CHECK(vcount(&untouched) == 4 && tcount(&untouched) == 2);
        free(scratch.items);
        model3d_mesh_free(&untouched);
        model3d_mesh_free(&clamped_lo);
        model3d_mesh_free(&clamped_hi);
        model3d_mesh_free(&zero);
        model3d_mesh_free(&full);
        free(cap.items);
        model3d_mesh_free(&half);
        model3d_mesh_free(&quad);
    }

    // --- model3d_mesh_add_vertex / model3d_mesh_make_face (Phase 3 vertex editing) ---
    {
        Model3DMesh mesh;
        mesh_new(&mesh, "scratch");
        CHECK(vcount(&mesh) == 0);

        int v0 = model3d_mesh_add_vertex(&mesh, 0, 0, 0);
        int v1 = model3d_mesh_add_vertex(&mesh, 1, 0, 0);
        int v2 = model3d_mesh_add_vertex(&mesh, 1, 1, 0);
        int v3 = model3d_mesh_add_vertex(&mesh, 0, 1, 0);
        CHECK(v0 == 0 && v1 == 1 && v2 == 2 && v3 == 3);
        CHECK(vcount(&mesh) == 4);
        CHECK(tcount(&mesh) == 0);  // isolated -- nothing references them yet
        CHECK(mesh.positions.items[(size_t)v2 * 3 + 0] == 1.0f && mesh.positions.items[(size_t)v2 * 3 + 1] == 1.0f);

        // Fan-triangulates from the first vertex: a quad becomes 2 triangles.
        CHECK(model3d_mesh_make_face(&mesh, V(v0, v1, v2, v3)));
        CHECK(tcount(&mesh) == 2);
        CHECK(mesh.indices.items[0] == 0 && mesh.indices.items[1] == 1 && mesh.indices.items[2] == 2);
        CHECK(mesh.indices.items[3] == 0 && mesh.indices.items[4] == 2 && mesh.indices.items[5] == 3);

        // Fewer than 3 distinct valid vertices is a harmless no-op.
        Model3DMesh too_few;
        model3d_mesh_copy(&too_few, &mesh);
        CHECK(!model3d_mesh_make_face(&too_few, V(v0, v1)));
        CHECK(!model3d_mesh_make_face(&too_few, V(v0, v0, v0, 99, -1)));  // dedupes/filters down to just {v0}
        CHECK(tcount(&too_few) == 2);  // unchanged

        // Duplicate/out-of-range indices are filtered before checking the
        // 3-distinct-vertices minimum, same convention as the other ops.
        Model3DMesh dup_test;
        model3d_mesh_copy(&dup_test, &mesh);
        CHECK(model3d_mesh_make_face(&dup_test, V(v0, v0, v1, 99, v2, -1)));
        CHECK(tcount(&dup_test) == 3);  // one new triangle (v0,v1,v2) appended

        // model3d_mesh_add_vertex keeps normals/texcoords parallel to positions when the
        // mesh already has them -- a default {0,0,1} normal, {0,0} uv.
        Model3DMesh with_attrs;
        mesh_new(&with_attrs, NULL);
        set_f(&with_attrs.positions, F(0, 0, 0));
        set_f(&with_attrs.normals, F(0, 1, 0));
        set_f(&with_attrs.texcoords, F(0.5f, 0.5f));
        int new_v = model3d_mesh_add_vertex(&with_attrs, 5, 5, 5);
        CHECK(new_v == 1);
        CHECK(with_attrs.normals.len == 6);
        CHECK(with_attrs.normals.items[3] == 0.0f && with_attrs.normals.items[4] == 0.0f && with_attrs.normals.items[5] == 1.0f);
        CHECK(with_attrs.texcoords.len == 4);
        CHECK(with_attrs.texcoords.items[2] == 0.0f && with_attrs.texcoords.items[3] == 0.0f);

        // A realistic build-from-scratch workflow: an existing triangle
        // plus one freshly-added vertex, connected into a second triangle
        // that reuses one of the original triangle's own edges.
        Model3DMesh tri;
        mesh_new(&tri, NULL);
        set_f(&tri.positions, F(0, 0, 0, 1, 0, 0, 1, 1, 0));
        set_u(&tri.indices, IDX(0, 1, 2));
        int v3b = model3d_mesh_add_vertex(&tri, 0, 1, 0);
        CHECK(model3d_mesh_make_face(&tri, V(0, 2, v3b)));
        CHECK(vcount(&tri) == 4);
        CHECK(tcount(&tri) == 2);
        model3d_mesh_free(&tri);
        model3d_mesh_free(&with_attrs);
        model3d_mesh_free(&dup_test);
        model3d_mesh_free(&too_few);
        model3d_mesh_free(&mesh);
    }

    // --- model3d_mesh_merge_by_distance (Phase 3 vertex editing) ---
    {
        // 3 exact-duplicate vertices (a cube-corner-style raylib
        // unwelded seam), each used by its own separate triangle, plus 6
        // unrelated, well-separated vertices.
        Model3DMesh mesh;
        mesh_new(&mesh, "seam");
        set_f(&mesh.positions, F(0.5f, 0.5f, 0.5f,  // 0 (dup group)
                                 0.5f, 0.5f, 0.5f,  // 1 (dup group)
                                 0.5f, 0.5f, 0.5f,  // 2 (dup group)
                                 1, 0, 0,           // 3
                                 0, 1, 0,           // 4
                                 2, 0, 0,           // 5
                                 0, 2, 0,           // 6
                                 3, 0, 0,           // 7
                                 0, 3, 0            // 8
                                 ));
        set_u(&mesh.indices, IDX(0, 3, 4, 1, 5, 6, 2, 7, 8));
        CHECK(vcount(&mesh) == 9);
        CHECK(tcount(&mesh) == 3);

        int removed = model3d_mesh_merge_by_distance(&mesh, 0.0f);
        CHECK(removed == 2);
        CHECK(vcount(&mesh) == 7);
        CHECK(tcount(&mesh) == 3);  // none degenerate -- each triangle only touched 1 of the 3 dupes
        // Kept vertex (index 0, the group's lowest) is unchanged since all 3 were identical.
        CHECK(mesh.positions.items[0] == 0.5f && mesh.positions.items[1] == 0.5f && mesh.positions.items[2] == 0.5f);
        CHECK(mesh.indices.items[0] == 0 && mesh.indices.items[3] == 0 && mesh.indices.items[6] == 0);  // all 3 now reference root 0

        // Transitive grouping through a chain: A-B and B-C are each within
        // threshold, but A-C alone isn't -- they should still end up one
        // group, averaged.
        Model3DMesh chain;
        mesh_new(&chain, "chain");
        set_f(&chain.positions, F(5, 0, 0, 5, 0, 0.05f, 5, 0, 0.1f));
        int chain_removed = model3d_mesh_merge_by_distance(&chain, 0.06f);
        CHECK(chain_removed == 2);
        CHECK(vcount(&chain) == 1);
        CHECK(fabsf(chain.positions.items[2] - 0.05f) < 1e-5f);  // average of 0, 0.05, 0.1

        // A merged pair that both belong to the *same* triangle produces a
        // degenerate result, dropped same as merge_vertices.
        Model3DMesh degen;
        mesh_new(&degen, "degen");
        set_f(&degen.positions, F(0, 0, 0, 0, 0, 0, 1, 1, 0));
        set_u(&degen.indices, IDX(0, 1, 2));
        CHECK(model3d_mesh_merge_by_distance(&degen, 0.0f) == 1);
        CHECK(vcount(&degen) == 2);
        CHECK(tcount(&degen) == 0);

        // Nothing within threshold of anything else is a harmless no-op.
        Model3DMesh untouched;
        mesh_new(&untouched, NULL);
        set_f(&untouched.positions, F(0, 0, 0, 10, 0, 0, 0, 10, 0));
        CHECK(model3d_mesh_merge_by_distance(&untouched, 0.5f) == 0);
        CHECK(vcount(&untouched) == 3);
        model3d_mesh_free(&untouched);
        model3d_mesh_free(&degen);
        model3d_mesh_free(&chain);
        model3d_mesh_free(&mesh);
    }

    // --- model3d_mesh_flip_normals (Phase 3 vertex editing) ---
    {
        Model3DMesh tri;
        mesh_new(&tri, "tri");
        set_f(&tri.positions, F(0, 0, 0, 1, 0, 0, 0, 1, 0));
        set_f(&tri.normals, F(0, 0, 1, 0, 0, 1, 0, 0, 1));
        set_u(&tri.indices, IDX(0, 1, 2));
        model3d_mesh_flip_normals(&tri);
        // Winding reversed: 2nd/3rd corners swapped.
        CHECK(tri.indices.items[0] == 0 && tri.indices.items[1] == 2 && tri.indices.items[2] == 1);
        // Every normal negated.
        for (int i = 0; i < 3; i++) {
            CHECK(tri.normals.items[(size_t)i * 3 + 2] == -1.0f);
        }

        // No triangles/normals is a harmless no-op (doesn't crash).
        Model3DMesh empty;
        mesh_new(&empty, NULL);
        model3d_mesh_flip_normals(&empty);
        CHECK(vcount(&empty) == 0 && tcount(&empty) == 0);
        model3d_mesh_free(&empty);
        model3d_mesh_free(&tri);
    }

    // --- model3d_scene_ensure_unique_mesh (Phase 3 vertex editing) ---
    {
        Model3DScene shared;
        model3d_scene_init(&shared);
        int mesh_idx = (int)shared.meshes.len;
        push_triangle(&shared);
        Model3DObject a_obj;
        object_new(&a_obj, "A");
        a_obj.mesh_index = mesh_idx;
        int a_id = add_object(&shared, &a_obj);
        Model3DObject b_obj;
        object_new(&b_obj, "B");
        b_obj.mesh_index = mesh_idx;  // shares A's mesh
        int b_id = add_object(&shared, &b_obj);

        size_t mesh_count_before = shared.meshes.len;
        int a_new_index = model3d_scene_ensure_unique_mesh(&shared, a_id);
        CHECK(a_new_index != mesh_idx);  // A and B still share -- must have cloned
        CHECK(shared.meshes.len == mesh_count_before + 1);
        CHECK(model3d_scene_find_object(&shared, a_id)->mesh_index == a_new_index);
        CHECK(model3d_scene_find_object(&shared, b_id)->mesh_index == mesh_idx);  // B untouched
        CHECK(floats_equal(&shared.meshes.items[(size_t)a_new_index].positions, &shared.meshes.items[(size_t)mesh_idx].positions));

        // Now A is exclusively its own -- a second call is a no-op.
        int a_index_again = model3d_scene_ensure_unique_mesh(&shared, a_id);
        CHECK(a_index_again == a_new_index);
        CHECK(shared.meshes.len == mesh_count_before + 1);  // no new clone

        CHECK(model3d_scene_ensure_unique_mesh(&shared, -1) == -1);  // nonexistent object
        Model3DObject group_obj;
        object_new(&group_obj, "Group");
        group_obj.mesh_index = -1;  // empty group node
        int group_id = add_object(&shared, &group_obj);
        CHECK(model3d_scene_ensure_unique_mesh(&shared, group_id) == -1);  // no mesh to clone
        model3d_scene_free(&shared);
    }

    // --- Descendants (Phase 3 parenting/grouping) ---
    {
        Model3DScene tree;
        model3d_scene_init(&tree);
        Model3DObject root_obj;
        object_new(&root_obj, "root");
        int root = add_object(&tree, &root_obj);
        Model3DObject child1_obj;
        object_new(&child1_obj, "child1");
        child1_obj.parent = root;
        int child1 = add_object(&tree, &child1_obj);
        Model3DObject child2_obj;
        object_new(&child2_obj, "child2");
        child2_obj.parent = root;
        int child2 = add_object(&tree, &child2_obj);
        Model3DObject grandchild_obj;
        object_new(&grandchild_obj, "grandchild");
        grandchild_obj.parent = child1;
        int grandchild = add_object(&tree, &grandchild_obj);
        Model3DObject unrelated_obj;
        object_new(&unrelated_obj, "unrelated");
        int unrelated = add_object(&tree, &unrelated_obj);
        (void)unrelated;

        Model3DInts desc = {NULL, 0, 0};
        model3d_scene_descendants(&tree, root, &desc);
        CHECK(desc.len == 3);
        CHECK(ints_contain(&desc, child1));
        CHECK(ints_contain(&desc, child2));
        CHECK(ints_contain(&desc, grandchild));
        Model3DInts d1 = {NULL, 0, 0}, d2 = {NULL, 0, 0}, d3 = {NULL, 0, 0};
        model3d_scene_descendants(&tree, child1, &d1);
        CHECK(d1.len == 1);  // just grandchild
        model3d_scene_descendants(&tree, grandchild, &d2);
        CHECK(d2.len == 0);  // leaf node
        model3d_scene_descendants(&tree, unrelated, &d3);
        CHECK(d3.len == 0);

        // A corrupted/cyclic parent chain (shouldn't occur via
        // Editor::Model3DSetParent's own cycle check, but descendants
        // itself must not infinite-loop if it ever does) terminates via
        // the visited-set guard instead of hanging.
        Model3DObject *root_ptr = model3d_scene_find_object(&tree, root);
        root_ptr->parent = grandchild;  // root -> ... -> grandchild -> root
        Model3DInts cyclic_desc = {NULL, 0, 0};
        model3d_scene_descendants(&tree, root, &cyclic_desc);
        CHECK(cyclic_desc.len <= 4);  // terminates; exact membership isn't the point here
        free(cyclic_desc.items);
        free(d3.items);
        free(d2.items);
        free(d1.items);
        free(desc.items);
        model3d_scene_free(&tree);
    }

    // --- Extension checks ---
    CHECK(model3d_is_path(SV_LIT("thing.obj")));
    CHECK(model3d_is_path(SV_LIT("thing.GLTF")));
    CHECK(model3d_is_path(SV_LIT("path/to/thing.glb")));
    CHECK(model3d_is_path(SV_LIT("thing.iqm")));
    CHECK(model3d_is_path(SV_LIT("thing.vox")));
    CHECK(model3d_is_path(SV_LIT("thing.m3d")));
    CHECK(!model3d_is_path(SV_LIT("thing.blend")));  // handled by model3d_blend_import.h instead
    CHECK(!model3d_is_path(SV_LIT("thing.png")));
    CHECK(!model3d_is_path(SV_LIT("noextension")));

    // --- glTF export ---
    // Re-add an object so the exported scene has one visible, one hidden.
    Model3DObject c;
    object_new(&c, "Hidden");
    c.mesh_index = mesh_index;
    c.visible = false;
    c.rotation_deg = (Model3DVec3){0.0f, 90.0f, 0.0f};
    add_object(&scene, &c);

    char tmpl[] = "/tmp/mep-model3d-doc-test-XXXXXX.gltf";
    int fd = mkstemps(tmpl, 5);
    CHECK(fd >= 0);
    close(fd);
    const char *path = tmpl;

    Str error = STR_INIT;
    CHECK(model3d_save_gltf(&scene, sv_from_cstr(path), &error));

    Str text = STR_INIT;
    const bool opened = read_text(path, &text);
    CHECK(opened);
    fs_remove(path);

    JsonValue doc;
    json_init(&doc);
    CHECK(json_parse(str_view(&text), &doc));
    CHECK(sv_eq_cstr(jstr(jget(jget(&doc, "asset"), "version")), "2.0"));
    CHECK(jlen(jget(&doc, "nodes")) == 2);  // "B" and "Hidden" -- "A" was removed above
    CHECK(jlen(jget(&doc, "buffers")) == 1);
    StrView uri = jstr(jget(&jget(&doc, "buffers")->items[0], "uri"));
    CHECK(sv_starts_with(uri, SV_LIT("data:application/octet-stream;base64,")));
    // Every node should carry its own name/extras/mesh -- confirms the
    // "one glTF mesh+material per Model3DObject" design (not shared, so hidden
    // vs. visible and each object's own color both survive independently
    // even though both objects reference the same scene.meshes entry).
    bool found_hidden = false, found_b = false;
    const JsonValue *nodes = jget(&doc, "nodes");
    for (size_t i = 0; i < jlen(nodes); i++) {
        const JsonValue *node = &nodes->items[i];
        CHECK(jcontains(node, "mesh"));
        if (sv_eq_cstr(jstr(jget(node, "name")), "Hidden")) {
            found_hidden = true;
            CHECK(!jbool(jget(jget(node, "extras"), "visible"), true));
        } else if (sv_eq_cstr(jstr(jget(node, "name")), "B")) {
            found_b = true;
            CHECK(jbool(jget(jget(node, "extras"), "visible"), false));
        }
    }
    CHECK(found_hidden && found_b);
    // No textured objects in `scene` -- confirms the exporter omits
    // "images"/"textures" entirely rather than emitting empty arrays.
    CHECK(!jcontains(&doc, "images"));
    CHECK(!jcontains(&doc, "textures"));

    // --- Texture loading + glTF embedding (Phase 3 materials/textures) ---
    // gfx_load_image/gfx_export_image/gfx_gen_image_color are pure CPU
    // (image_codec/png_codec, see STB_IMAGE_REMOVAL_PLAN.md) -- no GL context
    // needed, safe in this windowless binary, unlike model3d_load_file/
    // model3d_add_primitive's own GPU-upload-dependent halves.
    {
        const GfxColor red = GFX_RED_INIT;
        GfxImage gen_img = gfx_gen_image_color(4, 4, red);
        char tex_tmpl[] = "/tmp/mep-model3d-doc-test-tex-XXXXXX.png";
        int tex_fd = mkstemps(tex_tmpl, 4);
        CHECK(tex_fd >= 0);
        close(tex_fd);
        CHECK(gfx_export_image(gen_img, tex_tmpl));
        gfx_unload_image(gen_img);

        Model3DScene tex_scene;
        model3d_scene_init(&tex_scene);
        Str tex_error = STR_INIT;
        int tex_index = model3d_load_texture(&tex_scene, sv_from_cstr(tex_tmpl), &tex_error);
        fs_remove(tex_tmpl);
        CHECK(tex_index == 0);
        CHECK(tex_scene.textures.len == 1);
        CHECK(tex_scene.textures.items[0].width == 4);
        CHECK(tex_scene.textures.items[0].height == 4);
        CHECK(tex_scene.textures.items[0].pixels.len == 4 * 4 * 4);
        // A missing file fails cleanly instead of crashing.
        CHECK(model3d_load_texture(&tex_scene, SV_LIT("/no/such/file.png"), &tex_error) == -1);

        push_triangle(&tex_scene);
        Model3DObject tex_obj;
        object_new(&tex_obj, "Textured");
        tex_obj.mesh_index = 0;
        tex_obj.texture_index = tex_index;
        add_object(&tex_scene, &tex_obj);

        char tex_gltf_tmpl[] = "/tmp/mep-model3d-doc-test-tex-XXXXXX.gltf";
        int tex_gltf_fd = mkstemps(tex_gltf_tmpl, 5);
        CHECK(tex_gltf_fd >= 0);
        close(tex_gltf_fd);
        Str tex_gltf_error = STR_INIT;
        CHECK(model3d_save_gltf(&tex_scene, sv_from_cstr(tex_gltf_tmpl), &tex_gltf_error));
        Str tex_text = STR_INIT;
        read_text(tex_gltf_tmpl, &tex_text);
        fs_remove(tex_gltf_tmpl);
        JsonValue tex_doc;
        json_init(&tex_doc);
        CHECK(json_parse(str_view(&tex_text), &tex_doc));
        CHECK(jlen(jget(&tex_doc, "images")) == 1);
        CHECK(jlen(jget(&tex_doc, "textures")) == 1);
        StrView img_uri = jstr(jget(&jget(&tex_doc, "images")->items[0], "uri"));
        CHECK(sv_starts_with(img_uri, SV_LIT("data:image/png;base64,")));
        CHECK(jcontains(jget(&jget(&tex_doc, "materials")->items[0], "pbrMetallicRoughness"), "baseColorTexture"));
        json_free(&tex_doc);
        str_free(&tex_text);
        str_free(&tex_gltf_error);
        str_free(&tex_error);
        model3d_scene_free(&tex_scene);
    }

    // A scene with zero objects should still export a structurally valid
    // (empty) document rather than failing.
    Model3DScene empty_scene;
    model3d_scene_init(&empty_scene);
    const char *empty_path = tmpl;  // reuse the same (now-removed) temp path
    CHECK(model3d_save_gltf(&empty_scene, sv_from_cstr(empty_path), &error));
    Str text2 = STR_INIT;
    read_text(empty_path, &text2);
    JsonValue empty_doc;
    json_init(&empty_doc);
    CHECK(json_parse(str_view(&text2), &empty_doc));
    CHECK(jlen(jget(&empty_doc, "nodes")) == 0);
    fs_remove(empty_path);

    // --- model3d_add_custom_mesh (CHESS_SET_BENCHMARK_PLAN.md Phase 8) ---
    {
        Model3DScene cm_scene;
        model3d_scene_init(&cm_scene);
        // A unit tetrahedron: 4 vertices, 4 CCW-from-outside triangular faces.
        const Model3DVec3 verts[] = {
            {0.0f, 0.0f, 0.0f},
            {1.0f, 0.0f, 0.0f},
            {0.0f, 1.0f, 0.0f},
            {0.0f, 0.0f, 1.0f},
        };
        const unsigned int tris[] = {
            0, 2, 1,  // base (viewed from -Z)
            0, 1, 3, 0, 3, 2, 1, 2, 3,
        };
        int cm_id = model3d_add_custom_mesh(&cm_scene, verts, 4, tris, 12, SV_LIT("Tetra"), NULL, 0);
        CHECK(cm_id >= 0);
        CHECK(cm_scene.objects.len == 1);
        const Model3DObject *cm_obj = model3d_scene_find_object(&cm_scene, cm_id);
        CHECK(cm_obj != NULL);
        CHECK(str_is(&cm_obj->name, "Tetra"));
        CHECK(cm_obj->mesh_index >= 0 && cm_obj->mesh_index < (int)cm_scene.meshes.len);
        const int cm_mesh_index = cm_obj->mesh_index;
        const Model3DMesh *cm_mesh = &cm_scene.meshes.items[(size_t)cm_mesh_index];
        CHECK(vcount(cm_mesh) == 4);
        CHECK(tcount(cm_mesh) == 4);
        // Normals are computed automatically, never left empty for a
        // caller-supplied mesh (recalculate_normals populates one per vertex).
        CHECK((int)cm_mesh->normals.len == vcount(cm_mesh) * 3);
        // Every normal should come out unit-length (recalculate_normals
        // normalizes) -- a cheap sanity check that it actually ran rather
        // than leaving the buffer zeroed.
        for (int v = 0; v < vcount(cm_mesh); v++) {
            float nx = cm_mesh->normals.items[(size_t)v * 3 + 0];
            float ny = cm_mesh->normals.items[(size_t)v * 3 + 1];
            float nz = cm_mesh->normals.items[(size_t)v * 3 + 2];
            float len = sqrtf(nx * nx + ny * ny + nz * nz);
            CHECK(fabsf(len - 1.0f) < 1e-4f);
        }

        // Invalid inputs all rejected with -1, no partial mutation.
        CHECK(model3d_add_custom_mesh(&cm_scene, NULL, 0, tris, 12, SV_LIT("Empty"), NULL, 0) == -1);
        CHECK(model3d_add_custom_mesh(&cm_scene, verts, 4, NULL, 0, SV_LIT("NoTris"), NULL, 0) == -1);
        const unsigned int bad_count[] = {0, 1};  // not a multiple of 3
        CHECK(model3d_add_custom_mesh(&cm_scene, verts, 4, bad_count, 2, SV_LIT("BadCount"), NULL, 0) == -1);
        const unsigned int out_of_range[] = {0, 1, 99};  // 99 >= the vertex count
        CHECK(model3d_add_custom_mesh(&cm_scene, verts, 4, out_of_range, 3, SV_LIT("OutOfRange"), NULL, 0) == -1);

        // Optional texcoords (CHESS_SET_BENCHMARK_PLAN.md Phase 8 follow-up
        // -- added so a custom mesh can sample a wrapped texture, not just
        // a solid material color): flat, 2 floats/vertex, one pair per
        // vertex in `verts`' own order.
        const float uvs[] = {0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.5f, 0.5f};
        int uv_id = model3d_add_custom_mesh(&cm_scene, verts, 4, tris, 12, SV_LIT("TetraUV"), uvs, 8);
        CHECK(uv_id >= 0);
        const Model3DObject *uv_obj = model3d_scene_find_object(&cm_scene, uv_id);
        CHECK(uv_obj != NULL);
        const Model3DMesh *uv_mesh = &cm_scene.meshes.items[(size_t)uv_obj->mesh_index];
        CHECK((int)uv_mesh->texcoords.len == vcount(uv_mesh) * 2);
        CHECK(uv_mesh->texcoords.items[0] == 0.0f && uv_mesh->texcoords.items[1] == 0.0f);
        CHECK(uv_mesh->texcoords.items[2] == 1.0f && uv_mesh->texcoords.items[3] == 0.0f);
        // A mesh built with no texcoords at all still leaves them empty
        // (the pre-UV-support behavior, unchanged for the common no-UV case).
        CHECK(cm_scene.meshes.items[(size_t)cm_mesh_index].texcoords.len == 0);
        // Wrong-length uvs (not exactly 2 floats per vertex) rejected, same
        // as every other malformed-input case above.
        const float bad_uvs[] = {0.0f, 0.0f, 1.0f};  // 3 floats, not a multiple of 2-per-4-verts
        CHECK(model3d_add_custom_mesh(&cm_scene, verts, 4, tris, 12, SV_LIT("BadUV"), bad_uvs, 3) == -1);

        CHECK(cm_scene.objects.len == 2);  // the tetrahedron plus the UV-textured one
        model3d_scene_free(&cm_scene);
    }

    // --- .blend import through the in-house reader (model3d_blend_import.h) ---
    {
        CHECK(model3d_is_blend_path(SV_LIT("scene.BLEND")));
        CHECK(model3d_blend_importer() == MODEL3D_BLEND_BUILTIN);  // the default needs no Blender
        Model3DBlendImporter mode = MODEL3D_BLEND_BUILTIN;
        CHECK(model3d_parse_blend_importer(SV_LIT("auto"), &mode) && mode == MODEL3D_BLEND_AUTO);
        CHECK(!model3d_parse_blend_importer(SV_LIT("bogus"), &mode));
        Model3DScene bs;
        model3d_scene_init(&bs);
        Str blend_error = STR_INIT;
        StrList warnings = STRLIST_INIT;
        Str fixture = str_from_cstr(MEP_SOURCE_DIR "/test/fixtures/blend/mesh_instances_v303_zstd.blend");
        CHECK(model3d_load_blend(str_view(&fixture), &bs, &blend_error, &warnings));
        CHECK(bs.objects.len == 8);
        CHECK(bs.meshes.len == 8);
        CHECK(model3d_scene_total_triangles(&bs) == 8 * 12);
        CHECK(sv_eq(str_view(&bs.source_path), str_view(&fixture)));
        CHECK(warnings.len == 4);  // two Subdivision, two Armature modifiers left unapplied
        bool found_green = false;
        for (size_t i = 0; i < bs.objects.len; i++) {
            const Model3DObject *o = &bs.objects.items[i];
            CHECK(o->kind == MODEL3D_PRIM_IMPORTED);
            const Model3DMesh *md = &bs.meshes.items[(size_t)o->mesh_index];
            CHECK(md->normals.len == md->positions.len);
            CHECK((int)md->texcoords.len == vcount(md) * 2);
            if (str_is(&o->name, "with_object_material")) found_green = o->color.g > 0.7f && o->color.r < 0.1f;
        }
        CHECK(found_green);
        Model3DScene none;
        model3d_scene_init(&none);
        str_clear(&blend_error);  // the C++ shim wrote the error only on failure
        CHECK(!model3d_load_blend(SV_LIT(MEP_SOURCE_DIR "/test/fixtures/zstd/text_l1.zst"), &none, &blend_error, NULL));
        CHECK(blend_error.len != 0);
        model3d_scene_free(&none);
        str_free(&fixture);
        strlist_free(&warnings);
        str_free(&blend_error);
        model3d_scene_free(&bs);
    }

    printf("model3d_doc_test passed\n");
    json_free(&empty_doc);
    str_free(&text2);
    model3d_scene_free(&empty_scene);
    json_free(&doc);
    str_free(&text);
    str_free(&error);
    model3d_scene_free(&scene);
    return 0;
}
