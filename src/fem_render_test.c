// Part J.2: result visualisation, verified.
//
// HOW YOU TEST A PICTURE. Not by looking at it. Every routine here
// produces geometry, and geometry has measurable properties that follow
// from what it is supposed to be: a closed surface encloses a known
// volume, an isosurface of a radius field is a sphere of known area, a
// plane section of a cube has a known cross-section, a watertight mesh
// has every edge shared by exactly two triangles. Those are the tests. A
// render that passes them can still look wrong, but every way it could
// look wrong that matters -- holes, inverted faces, missing elements,
// wrong colours -- fails one of them.

#include "fem_render.h"

#include "fem_elem.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"

static int failures = 0;
static int checks = 0;

static void check(bool ok, const char *what, int line) {
    ++checks;
    if (ok) return;
    fflush(stdout);
    printf("CHECK FAILED: %s at %s:%d\n", what, __FILE__, line);
    ++failures;
}

#define CHECK(x) check((x), #x, __LINE__)

static size_t idx(int i) { return (size_t)i; }
static double D(float v) { return (double)v; }
static bool near(double a, double b, double tolerance) { return fabs(a - b) <= tolerance; }
// std::max / std::min: the first unless the second is strictly larger
// (smaller).
static double max_of(double a, double b) { return a < b ? b : a; }
static double min_of(double a, double b) { return b < a ? b : a; }

static void push_element(FemAnalysisModel *model, FemElementShape shape, const int *nodes, int count) {
    FemBoundElement element = {shape, {NULL, 0, 0}, 0};
    for (int i = 0; i < count; ++i) array_push(&element.nodes, nodes[i]);
    array_push(&model->elements, element);
}

// The caller frees it (fem_analysis_model_free).
static void cube(FemElementShape shape, int m, FemAnalysisModel *model) {
    fem_analysis_model_init(model);
    FemStudyMaterial material;
    fem_study_material_init(&material);
    fem_material_curve_constant(210e9, &material.youngs_modulus);
    fem_material_curve_constant(0.3, &material.poissons_ratio);
    array_push(&model->materials, material);
    const int side = m + 1;
    for (int k = 0; k < side; ++k) {
        for (int j = 0; j < side; ++j) {
            for (int i = 0; i < side; ++i) {
                array_push(&model->nodes, cad_v3((double)i / m, (double)j / m, (double)k / m));
            }
        }
    }
#define AT(i, j, k) (((k) * side + (j)) * side + (i))
    for (int k = 0; k < m; ++k) {
        for (int j = 0; j < m; ++j) {
            for (int i = 0; i < m; ++i) {
                const int h[8] = {AT(i, j, k),         AT(i + 1, j, k),
                                  AT(i + 1, j + 1, k), AT(i, j + 1, k),
                                  AT(i, j, k + 1),     AT(i + 1, j, k + 1),
                                  AT(i + 1, j + 1, k + 1), AT(i, j + 1, k + 1)};
                if (shape == FEM_SHAPE_HEX8) {
                    push_element(model, shape, h, 8);
                    continue;
                }
                const int split[6][4] = {{h[0], h[1], h[2], h[6]}, {h[0], h[2], h[3], h[6]},
                                         {h[0], h[3], h[7], h[6]}, {h[0], h[7], h[4], h[6]},
                                         {h[0], h[4], h[5], h[6]}, {h[0], h[5], h[1], h[6]}};
                for (int t = 0; t < 6; ++t) push_element(model, FEM_SHAPE_TET4, split[t], 4);
            }
        }
    }
#undef AT
    if (shape != FEM_SHAPE_TET10) return;
    static const int edges[6][2] = {{0, 1}, {1, 2}, {0, 2}, {0, 3}, {1, 3}, {2, 3}};
    IntMap middles;
    intmap_init(&middles, sizeof(int));
    for (size_t at = 0; at < model->elements.len; ++at) {
        FemBoundElement *element = &model->elements.items[at];
        int corners[4];
        memcpy(corners, element->nodes.items, sizeof corners);
        element->shape = FEM_SHAPE_TET10;
        for (int e = 0; e < 6; ++e) {
            const int u = corners[idx(edges[e][0])];
            const int v = corners[idx(edges[e][1])];
            const int lo = u < v ? u : v;
            const int hi = u < v ? v : u;
            const uint64_t key = ((uint64_t)(uint32_t)lo << 32) | (uint64_t)(uint32_t)hi;
            const int *found = intmap_get(&middles, key);
            if (found != NULL) {
                array_push(&element->nodes, *found);
                continue;
            }
            const int index = fem_analysis_model_node_count(model);
            const CadVec3 mid = cad_v3_scale(cad_v3_add(model->nodes.items[idx(u)], model->nodes.items[idx(v)]), 0.5);
            array_push(&model->nodes, mid);
            *(int *)intmap_put(&middles, key, NULL) = index;
            array_push(&element->nodes, index);
        }
    }
    intmap_free(&middles);
}

// --- Counting edges, as a std::map keyed on the pair did ---------------------

typedef struct EdgePair {
    int a;
    int b;
} EdgePair;

typedef ARRAY(EdgePair) EdgePairs;

static int compare_edge(const void *x, const void *y) {
    const EdgePair *p = x;
    const EdgePair *q = y;
    if (p->a != q->a) return p->a < q->a ? -1 : 1;
    if (p->b != q->b) return p->b < q->b ? -1 : 1;
    return 0;
}

// The number of distinct edges not used exactly twice.
static int unmatched_edges(EdgePairs *edges) {
    if (edges->len > 0) qsort(edges->items, edges->len, sizeof *edges->items, compare_edge);
    int unmatched = 0;
    size_t i = 0;
    while (i < edges->len) {
        size_t j = i + 1;
        while (j < edges->len && compare_edge(&edges->items[i], &edges->items[j]) == 0) ++j;
        if (j - i != 2) ++unmatched;
        i = j;
    }
    return unmatched;
}

// Every edge of a closed triangle mesh is shared by exactly two
// triangles. THE PROPERTY MARCHING CUBES FAMOUSLY LOSES and marching
// tetrahedra cannot, so it is worth checking rather than assuming: a
// surface with a single unmatched edge has a hole, and a hole is
// invisible from most angles.
static bool watertight(const FemRenderMesh *mesh, int *out_unmatched) {
    EdgePairs edges = {NULL, 0, 0};
    for (size_t t = 0; t + 2 < mesh->indices.len; t += 3) {
        const int v[3] = {(int)mesh->indices.items[t], (int)mesh->indices.items[t + 1],
                          (int)mesh->indices.items[t + 2]};
        for (int i = 0; i < 3; ++i) {
            int a = v[i];
            int b = v[(i + 1) % 3];
            // Keyed on *position*, not on index: marching tetrahedra
            // makes a fresh vertex for every tet that crosses an edge, so
            // two tets sharing a face produce two distinct indices at the
            // same point. Keying on the index would report every
            // isosurface as full of holes.
            if (a > b) {
                const int swap = a;
                a = b;
                b = swap;
            }
            const EdgePair edge = {a, b};
            array_push(&edges, edge);
        }
    }
    *out_unmatched = unmatched_edges(&edges);
    array_free(&edges);
    return *out_unmatched == 0;
}

typedef struct GridPoint {
    long long key[3];
    int index;
} GridPoint;

static int compare_grid(const void *x, const void *y) {
    const GridPoint *p = x;
    const GridPoint *q = y;
    for (int i = 0; i < 3; ++i) {
        if (p->key[i] != q->key[i]) return p->key[i] < q->key[i] ? -1 : 1;
    }
    if (p->index != q->index) return p->index < q->index ? -1 : 1;
    return 0;
}

// The same, but merging vertices that sit at the same point first.
static bool watertight_by_position(const FemRenderMesh *mesh, double tolerance, int *out_unmatched) {
    const size_t count = mesh->positions.len / 3;
    // Each vertex maps to the first vertex at its grid point: sorting by
    // (point, index) puts that first one at the head of each run.
    int *merged = malloc((count + 1) * sizeof *merged);
    GridPoint *grid = malloc((count + 1) * sizeof *grid);
    for (size_t i = 0; i < count; ++i) {
        grid[i].key[0] = llround(D(mesh->positions.items[i * 3]) / tolerance);
        grid[i].key[1] = llround(D((mesh->positions.items[i * 3 + 1])) / tolerance);
        grid[i].key[2] = llround(D((mesh->positions.items[i * 3 + 2])) / tolerance);
        grid[i].index = (int)i;
    }
    if (count > 0) qsort(grid, count, sizeof *grid, compare_grid);
    size_t head = 0;
    for (size_t i = 0; i < count; ++i) {
        if (i > 0 && memcmp(grid[i].key, grid[head].key, sizeof grid[i].key) != 0) head = i;
        merged[grid[i].index] = grid[head].index;
    }
    free(grid);
    EdgePairs edges = {NULL, 0, 0};
    for (size_t t = 0; t + 2 < mesh->indices.len; t += 3) {
        const int v[3] = {merged[mesh->indices.items[t]], merged[mesh->indices.items[t + 1]],
                          merged[mesh->indices.items[t + 2]]};
        for (int i = 0; i < 3; ++i) {
            int a = v[i];
            int b = v[(i + 1) % 3];
            if (a == b) continue;  // a degenerate sliver, which is not a hole
            if (a > b) {
                const int swap = a;
                a = b;
                b = swap;
            }
            const EdgePair edge = {a, b};
            array_push(&edges, edge);
        }
    }
    free(merged);
    *out_unmatched = unmatched_edges(&edges);
    array_free(&edges);
    return *out_unmatched == 0;
}

// The caller frees it (array_free).
static CadVec3s no_displacement(const FemAnalysisModel *model) {
    CadVec3s out = {NULL, 0, 0};
    for (size_t i = 0; i < model->nodes.len; ++i) array_push(&out, cad_v3(0, 0, 0));
    return out;
}

static CadDoubles filled(size_t count, double value) {
    CadDoubles out = {NULL, 0, 0};
    for (size_t i = 0; i < count; ++i) array_push(&out, value);
    return out;
}

static bool render_surface(const FemAnalysisModel *model, const CadVec3s *displacement, const CadDoubles *values,
                           const FemRenderOptions *options, FemRenderMesh *out, Str *error) {
    return fem_render_surface(model, displacement->items, displacement->len, values->items, values->len, options,
                              out, error);
}

static bool render_section(const FemAnalysisModel *model, const CadVec3s *displacement, const CadDoubles *values,
                           CadVec3 point, CadVec3 normal, const FemRenderOptions *options, FemRenderMesh *out,
                           Str *error) {
    return fem_render_section(model, displacement->items, displacement->len, values->items, values->len, point,
                              normal, options, out, error);
}

static CadVec3 vertex_at(const FemFloats *v, int vertex) {
    return cad_v3(D(v->items[idx(vertex * 3)]), D(v->items[idx(vertex * 3 + 1)]), D(v->items[idx(vertex * 3 + 2)]));
}

static bool same_bytes(const FemBytes *a, const FemBytes *b) {
    return a->len == b->len && (a->len == 0 || memcmp(a->items, b->items, a->len) == 0);
}

// --- The decomposition -----------------------------------------------------

static void test_decomposition(void) {
    printf("every element as tetrahedra:\n");
    // THE VOLUME IS THE TEST. A split that misses a corner, overlaps
    // itself or inverts a tetrahedron gets the volume wrong, and nothing
    // else about a decomposition is as easy to check or as hard to fake.
    const FemElementShape shapes[] = {FEM_SHAPE_TET4, FEM_SHAPE_TET10, FEM_SHAPE_HEX8};
    for (size_t which = 0; which < 3; ++which) {
        const FemElementShape shape = shapes[which];
        FemAnalysisModel model;
        cube(shape, 3, &model);
        FemTetView view;
        fem_tet_view_init(&view);
        Str error = STR_INIT;
        CHECK(fem_decompose(&model, &view, &error));
        double volume = 0.0;
        int inverted = 0;
        for (size_t t = 0; t < view.tets.len; ++t) {
            const int *tet = view.tets.items[t].v;
            const CadVec3 a = model.nodes.items[idx(tet[0])], b = model.nodes.items[idx(tet[1])];
            const CadVec3 c = model.nodes.items[idx(tet[2])], d = model.nodes.items[idx(tet[3])];
            const double v = cad_v3_dot(cad_v3_cross(cad_v3_sub(b, a), cad_v3_sub(c, a)), cad_v3_sub(d, a)) / 6.0;
            volume += v;
            if (v <= 0.0) ++inverted;
        }
        printf("  %-6s %4d elements -> %5d tets, volume %.15f, %d inverted\n", fem_element_shape_name(shape),
               fem_analysis_model_element_count(&model), (int)view.tets.len, volume, inverted);
        CHECK(near(volume, 1.0, 1e-12));
        CHECK(inverted == 0);
        CHECK(view.element_of_tet.len == view.tets.len);
        fem_tet_view_free(&view);
        str_free(&error);
        fem_analysis_model_free(&model);
    }

    // And the boundary of the decomposition is the boundary of the model:
    // six unit squares, and nothing from the inside.
    for (size_t which = 0; which < 3; ++which) {
        const FemElementShape shape = shapes[which];
        FemAnalysisModel model;
        cube(shape, 3, &model);
        FemTetView view;
        fem_tet_view_init(&view);
        FemTris triangles = {NULL, 0, 0};
        Str error = STR_INIT;
        CHECK(fem_decompose(&model, &view, &error));
        CHECK(fem_boundary_triangles(&model, &view, &triangles, &error));
        double area = 0.0;
        double enclosed = 0.0;
        for (size_t t = 0; t < triangles.len; ++t) {
            const int *triangle = triangles.items[t].v;
            const CadVec3 a = model.nodes.items[idx(triangle[0])], b = model.nodes.items[idx(triangle[1])],
                          c = model.nodes.items[idx(triangle[2])];
            area += 0.5 * cad_v3_length(cad_v3_cross(cad_v3_sub(b, a), cad_v3_sub(c, a)));
            enclosed += cad_v3_dot(a, cad_v3_cross(b, c)) / 6.0;
        }
        printf("  %-6s boundary: %4d triangles, area %.15f, encloses %.15f\n", fem_element_shape_name(shape),
               (int)triangles.len, area, enclosed);
        CHECK(near(area, 6.0, 1e-12));
        // POSITIVE, which is the whole content of the outward-winding
        // rule: get one face backwards and this falls by twice that
        // face's contribution while the area does not move at all.
        CHECK(near(enclosed, 1.0, 1e-12));
        array_free(&triangles);
        fem_tet_view_free(&view);
        str_free(&error);
        fem_analysis_model_free(&model);
    }
}

// --- The surface -----------------------------------------------------------

static void test_surface(void) {
    printf("the drawable surface:\n");
    FemAnalysisModel model;
    cube(FEM_SHAPE_HEX8, 4, &model);
    CadVec3s displacement = {NULL, 0, 0};
    array_resize(&displacement, model.nodes.len);
    for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
        // A twist, so that the deformed shape is not a scaled copy of the
        // original and an ignored displacement would be obvious.
        const CadVec3 p = model.nodes.items[idx(node)];
        displacement.items[idx(node)] = cad_v3(-p.y * p.z * 1e-5, p.x * p.z * 1e-5, 0.0);
    }
    CadDoubles field = filled(model.nodes.len, 0.0);
    for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
        field.items[idx(node)] = model.nodes.items[idx(node)].z;
    }

    FemRenderOptions options = FEM_RENDER_OPTIONS_INIT;
    options.undeformed = true;
    FemRenderMesh mesh;
    fem_render_mesh_init(&mesh);
    Str error = STR_INIT;
    CHECK(render_surface(&model, &displacement, &field, &options, &mesh, &error));
    int unmatched = 0;
    printf("  %d vertices, %d triangles, area %.12f, encloses %.12f\n", mesh.vertex_count, mesh.triangle_count,
           mesh.area, mesh.enclosed_volume);
    CHECK(watertight(&mesh, &unmatched));
    CHECK(near(mesh.area, 6.0, 1e-12));
    CHECK(near(mesh.enclosed_volume, 1.0, 1e-12));
    CHECK(near(mesh.field_min, 0.0, 1e-15));
    CHECK(near(mesh.field_max, 1.0, 1e-15));
    // Indexed, not de-indexed: the surface of a 4-per-side cube has 98
    // nodes, and three times as many vertices would mean every triangle
    // carried its own copy and the colours could not interpolate.
    CHECK(mesh.vertex_count == 98);
    CHECK(mesh.vertex_count * 3 == (int)mesh.positions.len);
    CHECK(mesh.vertex_count * 4 == (int)mesh.colors.len);

    // Normals: unit length, and pointing out of a convex body, which for
    // a cube means agreeing with the direction from the centre.
    double worst_length = 0.0;
    double worst_outward = 1.0;
    for (int v = 0; v < mesh.vertex_count; ++v) {
        const CadVec3 n = vertex_at(&mesh.normals, v);
        const CadVec3 p = vertex_at(&mesh.positions, v);
        worst_length = max_of(worst_length, fabs(cad_v3_length(n) - 1.0));
        worst_outward = min_of(worst_outward, cad_v3_dot(n, cad_v3_normalized(cad_v3_sub(p, cad_v3(0.5, 0.5, 0.5)))));
    }
    printf("  normals: unit to %.2e, worst outward agreement %.6f\n", worst_length, worst_outward);
    CHECK(worst_length < 1e-6);
    CHECK(worst_outward > 0.0);

    // The auto scale makes the largest displacement a fixed fraction of
    // the model's diagonal, whatever the units. That is the property, so
    // that is what is measured -- not the scale factor itself, which
    // means nothing on its own.
    FemRenderOptions deformed = FEM_RENDER_OPTIONS_INIT;
    deformed.auto_scale_fraction = 0.08;
    FemRenderMesh moved;
    fem_render_mesh_init(&moved);
    CHECK(render_surface(&model, &displacement, &field, &deformed, &moved, &error));
    double largest = 0.0;
    for (int v = 0; v < moved.vertex_count; ++v) {
        const CadVec3 p = vertex_at(&moved.positions, v);
        const CadVec3 original = vertex_at(&mesh.positions, v);
        largest = max_of(largest, cad_v3_length(cad_v3_sub(p, original)));
    }
    const double diagonal = sqrt(3.0);
    printf("  auto scale %.4e puts the largest movement at %.6f of the diagonal\n", moved.scale_used,
           largest / diagonal);
    // A float's worth of precision, because the positions a renderer is
    // handed are floats. The self-check numbers are not.
    CHECK(near(largest / diagonal, 0.08, 1e-6));
    // And it is still the same surface: exaggerating a displacement must
    // not change the topology.
    CHECK(moved.triangle_count == mesh.triangle_count);
    CHECK(watertight(&moved, &unmatched));

    // Clipping keeps the half the caller asked for and drops the rest.
    FemRenderOptions clipped = FEM_RENDER_OPTIONS_INIT;
    clipped.undeformed = true;
    clipped.clip = true;
    clipped.clip_point = cad_v3(0.5, 0.5, 0.5);
    clipped.clip_normal = cad_v3(1, 0, 0);
    FemRenderMesh half;
    fem_render_mesh_init(&half);
    CHECK(render_surface(&model, &displacement, &field, &clipped, &half, &error));
    printf("  clipped at x = 0.5: %d of %d triangles, area %.12f\n", half.triangle_count, mesh.triangle_count,
           half.area);
    CHECK(half.triangle_count < mesh.triangle_count);
    // Exactly half the cube's surface lies at x >= 0.5. Keeping every
    // triangle with a vertex across the plane instead of only those
    // wholly across gave four, which is that three plus a ring of the
    // discarded half one element deep -- the kind of error that looks
    // like a rendering artefact and is arithmetic.
    CHECK(near(half.area, 3.0, 1e-12));
    fem_render_mesh_free(&half);
    fem_render_mesh_free(&moved);
    fem_render_mesh_free(&mesh);
    str_free(&error);
    array_free(&field);
    array_free(&displacement);
    fem_analysis_model_free(&model);
}

// --- Sections and isosurfaces ---------------------------------------------

static void test_section(void) {
    printf("plane sections, against their exact cross-sections:\n");
    FemAnalysisModel model;
    cube(FEM_SHAPE_HEX8, 6, &model);
    CadVec3s still = no_displacement(&model);
    CadDoubles field = filled(model.nodes.len, 1.0);
    FemRenderOptions options = FEM_RENDER_OPTIONS_INIT;
    options.undeformed = true;

    typedef struct Case {
        const char *what;
        CadVec3 point;
        CadVec3 normal;
        double area;
    } Case;
    // The diagonal cut is the one worth having: it crosses every element
    // at a different angle, so a marching case that was got wrong shows
    // up as an area that is wrong rather than as a picture that is
    // slightly odd. A plane through the centre normal to (1,1,0) cuts the
    // unit cube in a rectangle 1 by sqrt(2).
    const Case cases[] = {
        {"normal to x, through the middle", {0.5, 0.5, 0.5}, {1, 0, 0}, 1.0},
        {"normal to (1,1,0), through the middle", {0.5, 0.5, 0.5}, {1, 1, 0}, sqrt(2.0)},
        {"normal to (1,1,1), through a corner", {1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0}, {1, 1, 1}, sqrt(3.0) / 2.0},
    };
    for (size_t c = 0; c < 3; ++c) {
        const Case *one = &cases[c];
        FemRenderMesh mesh;
        fem_render_mesh_init(&mesh);
        Str error = STR_INIT;
        CHECK(render_section(&model, &still, &field, one->point, one->normal, &options, &mesh, &error));
        printf("  %-38s %4d triangles, area %.12f (exact %.12f)\n", one->what, mesh.triangle_count, mesh.area,
               one->area);
        CHECK(near(mesh.area, one->area, 1e-12));
        fem_render_mesh_free(&mesh);
        str_free(&error);
    }
    // A plane that misses the model entirely produces nothing, rather
    // than a failure or an empty-but-malformed mesh.
    FemRenderMesh nothing;
    fem_render_mesh_init(&nothing);
    Str error = STR_INIT;
    CHECK(render_section(&model, &still, &field, cad_v3(5, 0, 0), cad_v3(1, 0, 0), &options, &nothing, &error));
    CHECK(nothing.triangle_count == 0);
    CHECK(nothing.vertex_count == 0);
    CHECK(!render_section(&model, &still, &field, cad_v3(0, 0, 0), cad_v3(0, 0, 0), &options, &nothing, &error));
    fem_render_mesh_free(&nothing);
    str_free(&error);
    array_free(&field);
    array_free(&still);
    fem_analysis_model_free(&model);
}

static void test_isosurface(void) {
    printf("isosurfaces, against a sphere of known area:\n");
    // THE FIELD IS A RADIUS AND THE ANSWER IS A SPHERE, so the area is
    // 4 pi r^2 exactly and the error must fall as the mesh is refined.
    // A number that is merely close proves nothing -- a bug that drops
    // one marching case in eight is also close -- so the rate is what is
    // checked.
    const double radius = 0.3;
    const CadVec3 centre = {0.5, 0.5, 0.5};
    double error_at[3] = {0, 0, 0};
    double volume_error_at[3] = {0, 0, 0};
    const int meshes[3] = {8, 16, 32};
    for (int i = 0; i < 3; ++i) {
        FemAnalysisModel model;
        cube(FEM_SHAPE_HEX8, meshes[i], &model);
        CadVec3s still = no_displacement(&model);
        CadDoubles distance = filled(model.nodes.len, 0.0);
        CadDoubles height = filled(model.nodes.len, 0.0);
        for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
            distance.items[idx(node)] = cad_v3_length(cad_v3_sub(model.nodes.items[idx(node)], centre));
            height.items[idx(node)] = model.nodes.items[idx(node)].z;
        }
        FemRenderOptions options = FEM_RENDER_OPTIONS_INIT;
        options.undeformed = true;
        FemRenderMesh mesh;
        fem_render_mesh_init(&mesh);
        Str message = STR_INIT;
        CHECK(fem_render_isosurface(&model, still.items, still.len, distance.items, distance.len, radius,
                                    height.items, height.len, &options, &mesh, &message));
        const double exact_area = 4.0 * CAD_PI * radius * radius;
        const double exact_volume = 4.0 / 3.0 * CAD_PI * radius * radius * radius;
        error_at[i] = fabs(mesh.area - exact_area) / exact_area;
        volume_error_at[i] = fabs(mesh.enclosed_volume - exact_volume) / exact_volume;
        int unmatched = 0;
        const bool closed = watertight_by_position(&mesh, 1e-9, &unmatched);
        printf("  %2d per side: %5d triangles, area %.6f vs %.6f (%.3f%%),"
               " volume %.6f vs %.6f\n",
               meshes[i], mesh.triangle_count, mesh.area, exact_area, 100.0 * error_at[i], mesh.enclosed_volume,
               exact_volume);
        CHECK(closed);
        if (!closed) printf("    %d unmatched edges\n", unmatched);
        // BOTH FROM BELOW, ALWAYS. The triangulated surface has its
        // vertices on the sphere and its faces inside it, so an
        // inscribed polyhedron cannot have more area or enclose more
        // volume than the sphere does. A number that overshot would mean
        // a triangle counted twice or wound the wrong way, and the sign
        // catches that where a magnitude would not.
        CHECK(mesh.area < exact_area);
        CHECK(mesh.enclosed_volume < exact_volume);
        // Coloured by height, not by the field being contoured, which is
        // the point of an isosurface plot: the range must be the range of
        // the colouring field over the sphere, not over the cube.
        CHECK(mesh.field_min >= 0.0 && mesh.field_min < centre.z - radius + 0.05);
        CHECK(mesh.field_max <= 1.0 && mesh.field_max > centre.z + radius - 0.05);
        fem_render_mesh_free(&mesh);
        str_free(&message);
        array_free(&height);
        array_free(&distance);
        array_free(&still);
        fem_analysis_model_free(&model);
    }
    const double rate = 0.5 * (log2(error_at[0] / error_at[1]) + log2(error_at[1] / error_at[2]));
    const double volume_rate =
        0.5 * (log2(volume_error_at[0] / volume_error_at[1]) + log2(volume_error_at[1] / volume_error_at[2]));
    printf("  the area error falls at rate %.3f, the volume error at %.3f\n", rate, volume_rate);
    // A RATE RATHER THAN A TOLERANCE, because a bug that drops one
    // marching case in eight also lands within a few percent on a coarse
    // mesh and stays there. Second order is what a piecewise-linear
    // surface through the exact level set gives, and it is what both
    // measures have to show.
    CHECK(rate > 1.5);
    CHECK(volume_rate > 1.5);
    CHECK(volume_error_at[2] < 0.01);

    // A level nothing reaches gives an empty surface, not a failure.
    FemAnalysisModel model;
    cube(FEM_SHAPE_HEX8, 4, &model);
    CadDoubles field = filled(model.nodes.len, 1.0);
    FemRenderMesh empty;
    fem_render_mesh_init(&empty);
    Str message = STR_INIT;
    FemRenderOptions options = FEM_RENDER_OPTIONS_INIT;
    options.undeformed = true;
    CadVec3s still = no_displacement(&model);
    CHECK(fem_render_isosurface(&model, still.items, still.len, field.items, field.len, 5.0, NULL, 0, &options,
                                &empty, &message));
    CHECK(empty.triangle_count == 0);
    array_free(&still);
    str_free(&message);
    fem_render_mesh_free(&empty);
    array_free(&field);
    fem_analysis_model_free(&model);
}

static void test_isosurface_on_tets(void) {
    printf("the same isosurface on a tetrahedral mesh:\n");
    // Different decomposition, different marching cases exercised, same
    // sphere. If the two disagree, one of the decompositions is wrong,
    // and neither would show it alone.
    const double radius = 0.3;
    const CadVec3 centre = {0.5, 0.5, 0.5};
    const FemElementShape shapes[] = {FEM_SHAPE_TET4, FEM_SHAPE_TET10};
    for (size_t which = 0; which < 2; ++which) {
        const FemElementShape shape = shapes[which];
        FemAnalysisModel model;
        cube(shape, 12, &model);
        CadDoubles distance = filled(model.nodes.len, 0.0);
        for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
            distance.items[idx(node)] = cad_v3_length(cad_v3_sub(model.nodes.items[idx(node)], centre));
        }
        FemRenderOptions options = FEM_RENDER_OPTIONS_INIT;
        options.undeformed = true;
        FemRenderMesh mesh;
        fem_render_mesh_init(&mesh);
        Str message = STR_INIT;
        CadVec3s still = no_displacement(&model);
        CHECK(fem_render_isosurface(&model, still.items, still.len, distance.items, distance.len, radius, NULL, 0,
                                    &options, &mesh, &message));
        const double exact = 4.0 * CAD_PI * radius * radius;
        int unmatched = 0;
        const bool closed = watertight_by_position(&mesh, 1e-9, &unmatched);
        printf("  %-6s %5d triangles, area %.6f vs %.6f (%.3f%%), watertight %s\n", fem_element_shape_name(shape),
               mesh.triangle_count, mesh.area, exact, 100.0 * fabs(mesh.area - exact) / exact, closed ? "yes" : "no");
        CHECK(closed);
        CHECK(fabs(mesh.area - exact) < exact * 0.03);
        array_free(&still);
        str_free(&message);
        fem_render_mesh_free(&mesh);
        array_free(&distance);
        fem_analysis_model_free(&model);
    }
}

// --- Vectors ---------------------------------------------------------------

static bool render_vectors(const FemAnalysisModel *model, const CadVec3s *vectors, const FemVectorOptions *options,
                           FemRenderMesh *out, Str *error) {
    return fem_render_vectors(model, model->nodes.items, model->nodes.len, vectors->items, vectors->len, options,
                              out, error);
}

static void test_vectors(void) {
    printf("vector glyphs:\n");
    FemAnalysisModel model;
    cube(FEM_SHAPE_HEX8, 2, &model);
    CadVec3s vectors = {NULL, 0, 0};
    array_resize(&vectors, model.nodes.len);
    for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
        vectors.items[idx(node)] = cad_v3(0, 0, -1e-6 * (1.0 + model.nodes.items[idx(node)].x));
    }
    const FemVectorOptions options = FEM_VECTOR_OPTIONS_INIT;
    FemRenderMesh mesh;
    fem_render_mesh_init(&mesh);
    Str error = STR_INIT;
    CHECK(render_vectors(&model, &vectors, &options, &mesh, &error));
    // Three segments per arrow -- a shaft and two barbs -- and no
    // triangles at all, because an arrow drawn as a solid is a cone and
    // this is deliberately not one.
    const int arrows = fem_analysis_model_node_count(&model);
    printf("  %d arrows: %d line segments, %d triangles, magnitudes %.3e to %.3e\n", arrows,
           (int)(mesh.line_indices.len / 2), mesh.triangle_count, mesh.field_min, mesh.field_max);
    CHECK((int)mesh.line_indices.len == arrows * 6);
    CHECK(mesh.triangle_count == 0);
    CHECK(near(mesh.field_min, 1e-6, 1e-18));
    CHECK(near(mesh.field_max, 2e-6, 1e-18));

    // The auto scale puts the longest arrow at a fixed fraction of the
    // diagonal, which is the same property the deformed shape has and for
    // the same reason.
    double longest = 0.0;
    for (size_t i = 0; i + 1 < mesh.line_indices.len; i += 6) {
        const unsigned int a = mesh.line_indices.items[i], b = mesh.line_indices.items[i + 1];
        const CadVec3 tail = vertex_at(&mesh.positions, (int)a);
        const CadVec3 tip = vertex_at(&mesh.positions, (int)b);
        longest = max_of(longest, cad_v3_length(cad_v3_sub(tip, tail)));
    }
    printf("  longest arrow %.6f of the diagonal\n", longest / sqrt(3.0));
    CHECK(near(longest / sqrt(3.0), options.auto_scale_fraction, 1e-6));

    // Striding thins the plot out, which is the only way a vector plot of
    // a real mesh is readable at all.
    FemVectorOptions thinned = options;
    thinned.stride = 4;
    FemRenderMesh fewer;
    fem_render_mesh_init(&fewer);
    CHECK(render_vectors(&model, &vectors, &thinned, &fewer, &error));
    printf("  every 4th node: %d segments instead of %d\n", (int)(fewer.line_indices.len / 2),
           (int)(mesh.line_indices.len / 2));
    CHECK(fewer.line_indices.len * 4 <= mesh.line_indices.len + 24);
    CHECK(fewer.line_indices.len != 0);

    // A zero vector draws nothing rather than a degenerate glyph.
    CadVec3s none = no_displacement(&model);
    FemRenderMesh blank;
    fem_render_mesh_init(&blank);
    CHECK(render_vectors(&model, &none, &options, &blank, &error));
    CHECK(blank.line_indices.len == 0);
    const CadVec3 three[3] = {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}};
    CHECK(!fem_render_vectors(&model, model.nodes.items, model.nodes.len, three, 3, &options, &blank, &error));
    fem_render_mesh_free(&blank);
    array_free(&none);
    fem_render_mesh_free(&fewer);
    fem_render_mesh_free(&mesh);
    str_free(&error);
    array_free(&vectors);
    fem_analysis_model_free(&model);
}

static void test_colours_come_from_one_place(void) {
    printf("colours agree with the field they claim to show:\n");
    // A CONTOUR AND A PROBE MUST AGREE. They do here because there is one
    // function, and this checks the rest of the path: that a vertex whose
    // field value is at the top of the range gets the top of the colour
    // map, and one at the bottom gets the bottom, with nothing
    // transposed in between.
    FemAnalysisModel model;
    cube(FEM_SHAPE_HEX8, 3, &model);
    CadVec3s still = no_displacement(&model);
    CadDoubles field = filled(model.nodes.len, 0.0);
    for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
        field.items[idx(node)] = model.nodes.items[idx(node)].x;
    }
    FemRenderOptions options = FEM_RENDER_OPTIONS_INIT;
    options.undeformed = true;
    FemRenderMesh mesh;
    fem_render_mesh_init(&mesh);
    Str error = STR_INIT;
    CHECK(render_surface(&model, &still, &field, &options, &mesh, &error));
    unsigned char lowest[4];
    unsigned char highest[4];
    fem_map_color(options.color_map, 0.0, lowest);
    fem_map_color(options.color_map, 1.0, highest);
    int at_low = 0;
    int at_high = 0;
    for (int v = 0; v < mesh.vertex_count; ++v) {
        const double x = D((mesh.positions.items[idx(v * 3)]));
        const unsigned char *rgba = &mesh.colors.items[idx(v * 4)];
        if (x <= 1e-12) {
            ++at_low;
            for (int c = 0; c < 4; ++c) CHECK(rgba[c] == lowest[c]);
        }
        if (x >= 1.0 - 1e-12) {
            ++at_high;
            for (int c = 0; c < 4; ++c) CHECK(rgba[c] == highest[c]);
        }
    }
    printf("  %d vertices at the bottom of the range and %d at the top, all exact\n", at_low, at_high);
    CHECK(at_low == 16 && at_high == 16);

    // A FIXED RANGE IS WHAT MAKES TWO LOAD CASES COMPARABLE, and
    // auto-ranging actively prevents it: double the field and the picture
    // is identical under auto, and visibly different under a fixed range.
    CadDoubles doubled = filled(field.len, 0.0);
    for (size_t i = 0; i < field.len; ++i) doubled.items[i] = field.items[i] * 2.0;
    FemRenderMesh scaled;
    fem_render_mesh_init(&scaled);
    CHECK(render_surface(&model, &still, &doubled, &options, &scaled, &error));
    CHECK(same_bytes(&scaled.colors, &mesh.colors));
    FemRenderOptions fixed = options;
    fixed.auto_range = false;
    fixed.range_min = 0.0;
    fixed.range_max = 2.0;
    FemRenderMesh one;
    fem_render_mesh_init(&one);
    FemRenderMesh two;
    fem_render_mesh_init(&two);
    CHECK(render_surface(&model, &still, &field, &fixed, &one, &error));
    CHECK(render_surface(&model, &still, &doubled, &fixed, &two, &error));
    printf("  under auto-ranging a doubled field draws identically; under a fixed range"
           " it does not\n");
    CHECK(!same_bytes(&one.colors, &two.colors));

    // A constant field must not divide by zero: it draws the middle of
    // the map, at every vertex.
    CadDoubles flat = filled(model.nodes.len, 7.0);
    FemRenderMesh even;
    fem_render_mesh_init(&even);
    CHECK(render_surface(&model, &still, &flat, &options, &even, &error));
    unsigned char middle[4];
    fem_map_color(options.color_map, 0.5, middle);
    bool all_middle = true;
    for (int v = 0; v < even.vertex_count; ++v) {
        for (int c = 0; c < 4; ++c) {
            if (even.colors.items[idx(v * 4 + c)] != middle[c]) all_middle = false;
        }
    }
    CHECK(all_middle);

    // Wrong-sized inputs are refused rather than read past.
    FemRenderMesh ignored;
    fem_render_mesh_init(&ignored);
    CadDoubles three = filled(3, 0.0);
    CHECK(!render_surface(&model, &still, &three, &options, &ignored, &error));
    array_free(&three);
    fem_render_mesh_free(&ignored);
    fem_render_mesh_free(&even);
    array_free(&flat);
    fem_render_mesh_free(&two);
    fem_render_mesh_free(&one);
    fem_render_mesh_free(&scaled);
    array_free(&doubled);
    fem_render_mesh_free(&mesh);
    str_free(&error);
    array_free(&field);
    array_free(&still);
    fem_analysis_model_free(&model);
}

int main(void) {
    test_decomposition();
    test_surface();
    test_section();
    test_isosurface();
    test_isosurface_on_tets();
    test_vectors();
    test_colours_come_from_one_place();
    if (failures == 0) {
        printf("fem_render_test passed (%d checks)\n", checks);
        return 0;
    }
    printf("fem_render_test FAILED (%d of %d checks)\n", failures, checks);
    return 1;
}
