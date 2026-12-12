#include "fem_viz.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/sort.h"

// The six faces of a Hex8, each as four local node indices in the order
// that makes the face wind counter-clockwise seen from *outside* the
// element. That orientation is what makes the extracted surface's normals
// point outward without a separate fix-up pass.
static const int kHexFace[6][4] = {
    {0, 3, 2, 1},  // -zeta
    {4, 5, 6, 7},  // +zeta
    {0, 1, 5, 4},  // -eta
    {3, 7, 6, 2},  // +eta
    {0, 4, 7, 3},  // -xi
    {1, 2, 6, 5},  // +xi
};

// Viridis, sampled at 9 stops and interpolated between them. The full
// 256-entry table would be more faithful, but the eye cannot resolve the
// difference in a shaded 3D view and this keeps the constant readable.
static const double kViridis[9][3] = {
    {0.267, 0.005, 0.329}, {0.283, 0.141, 0.458}, {0.254, 0.265, 0.530}, {0.207, 0.372, 0.553},
    {0.164, 0.471, 0.558}, {0.128, 0.567, 0.551}, {0.135, 0.659, 0.518}, {0.267, 0.749, 0.441},
    {0.478, 0.821, 0.318},
};

// std::min / std::max semantics: the first argument unless the second is
// strictly smaller (larger).
static int imin(int a, int b) { return (b < a) ? b : a; }
static double dmin(double a, double b) { return (b < a) ? b : a; }
static double dmax(double a, double b) { return (a < b) ? b : a; }

static unsigned char to_byte(double v) { return (unsigned char)(cad_clamp(v, 0.0, 1.0) * 255.0 + 0.5); }

void fem_map_color(FemColorMap map, double t, unsigned char out_rgba[4]) {
    // A NaN (a field sample that is not a number) would survive the clamp
    // and index the table with whatever the float-to-int conversion makes
    // of it; it reads as the bottom of the ramp instead.
    if (isnan(t)) t = 0.0;
    t = cad_clamp(t, 0.0, 1.0);
    out_rgba[3] = 255;
    switch (map) {
        case FEM_COLOR_MAP_VIRIDIS: {
            const double scaled = t * 8.0;
            const int lower = imin(7, (int)scaled);
            const double frac = scaled - (double)lower;
            for (int c = 0; c < 3; ++c) {
                const double a = kViridis[lower][c];
                const double b = kViridis[lower + 1][c];
                out_rgba[c] = to_byte(a + (b - a) * frac);
            }
            // The last stop is the darkest end of viridis' yellow; push
            // the very top toward it so the maximum reads as a peak.
            if (t > 0.95) {
                const double blend = (t - 0.95) / 0.05;
                out_rgba[0] = to_byte(((double)out_rgba[0] / 255.0) * (1.0 - blend) + 0.993 * blend);
                out_rgba[1] = to_byte(((double)out_rgba[1] / 255.0) * (1.0 - blend) + 0.906 * blend);
                out_rgba[2] = to_byte(((double)out_rgba[2] / 255.0) * (1.0 - blend) + 0.144 * blend);
            }
            return;
        }
        case FEM_COLOR_MAP_BLUE_TO_RED: {
            // Blue -> cyan -> green -> yellow -> red, the familiar one.
            const double x = t * 4.0;
            double r = 0.0, g = 0.0, b = 0.0;
            if (x < 1.0) {
                r = 0.0; g = x; b = 1.0;
            } else if (x < 2.0) {
                r = 0.0; g = 1.0; b = 2.0 - x;
            } else if (x < 3.0) {
                r = x - 2.0; g = 1.0; b = 0.0;
            } else {
                r = 1.0; g = 4.0 - x; b = 0.0;
            }
            out_rgba[0] = to_byte(r);
            out_rgba[1] = to_byte(g);
            out_rgba[2] = to_byte(b);
            return;
        }
        case FEM_COLOR_MAP_GREYSCALE: {
            const unsigned char v = to_byte(0.1 + 0.85 * t);
            out_rgba[0] = out_rgba[1] = out_rgba[2] = v;
            return;
        }
    }
}

void fem_result_mesh_init(FemResultMesh *m) {
    memset(m, 0, sizeof *m);
    m->displacement_scale_used = 1.0;
}

void fem_result_mesh_free(FemResultMesh *m) {
    array_free(&m->positions);
    array_free(&m->normals);
    array_free(&m->colors);
    array_free(&m->indices);
    fem_result_mesh_init(m);
}

// One element face met during surface extraction: its sorted node indices
// (the key two elements sharing it agree on), and the face as the first
// element to meet it listed it.
typedef struct FaceRecord {
    int key[4];
    int face[4];
} FaceRecord;

typedef struct FaceRecords {
    FaceRecord *items;
    size_t len, cap;
} FaceRecords;

typedef struct Faces {
    int (*items)[4];
    size_t len, cap;
} Faces;

static int cmp_int(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

// Lexicographic order on the keys: the order a std::map of them iterates in.
static int cmp_key(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const FaceRecord *x = a, *y = b;
    for (int i = 0; i < 4; ++i) {
        if (x->key[i] != y->key[i]) return x->key[i] < y->key[i] ? -1 : 1;
    }
    return 0;
}

static double field_at(const FemResult *result, const FemResultMeshOptions *options, int node) {
    switch (options->field) {
        case FEM_FIELD_VON_MISES:
            return fem_stress_von_mises(&result->nodal_stress.items[node]);
        case FEM_FIELD_DISPLACEMENT_MAGNITUDE:
            return cad_v3_length(result->displacements.items[node]);
        case FEM_FIELD_MAX_PRINCIPAL_STRESS: {
            double principal[3];
            fem_stress_principal(&result->nodal_stress.items[node], principal);
            return principal[0];
        }
    }
    return 0.0;
}

static CadVec3 position_at(const FemResultMesh *mesh, size_t i) {
    // Explicit widening: the mesh stores float (that is what the GPU
    // takes) while the geometry below is computed in double, and
    // -Wdouble-promotion rightly refuses to do that silently.
    return cad_v3((double)mesh->positions.items[i * 3], (double)mesh->positions.items[i * 3 + 1],
                  (double)mesh->positions.items[i * 3 + 2]);
}

void fem_build_result_mesh(const FemModel *model, const FemResult *result, const FemResultMeshOptions *options_or_null,
                           FemResultMesh *out) {
    static const FemResultMeshOptions kDefaults = FEM_RESULT_MESH_OPTIONS_INIT;
    const FemResultMeshOptions *options = options_or_null ? options_or_null : &kDefaults;
    FemResultMesh mesh;
    fem_result_mesh_init(&mesh);
    FaceRecords records = {NULL, 0, 0};
    Faces surface_faces = {NULL, 0, 0};
    int *remap = NULL;
    FemInts surface_nodes = {NULL, 0, 0};
    if (!result->ok || result->displacements.len != model->nodes.len) goto done;

    // --- Surface extraction -------------------------------------------
    // A face is on the surface exactly when it belongs to one element.
    // Keyed by its sorted node indices, so the two elements sharing an
    // interior face agree on the key regardless of the order each lists
    // it in. Sorting the records by key (stably, so the first element to
    // meet a face comes first) groups each face's occurrences together.
    array_reserve(&records, model->elements.len * 6);
    for (size_t e = 0; e < model->elements.len; ++e) {
        const FemElement *element = &model->elements.items[e];
        for (int f = 0; f < 6; ++f) {
            FaceRecord rec;
            for (int c = 0; c < 4; ++c) rec.face[c] = element->nodes[kHexFace[f][c]];
            memcpy(rec.key, rec.face, sizeof rec.key);
            sort_stable(rec.key, 4, sizeof(int), cmp_int, NULL);
            array_push(&records, rec);
        }
    }
    sort_stable(records.items, records.len, sizeof(FaceRecord), cmp_key, NULL);
    for (size_t i = 0; i < records.len;) {
        size_t j = i + 1;
        while (j < records.len && cmp_key(&records.items[i], &records.items[j], NULL) == 0) ++j;
        if (j - i == 1) {
            array_reserve(&surface_faces, surface_faces.len + 1);
            memcpy(surface_faces.items[surface_faces.len++], records.items[i].face, sizeof(int[4]));
        }
        i = j;
    }
    if (surface_faces.len == 0) goto done;

    // Only the nodes actually on the surface become vertices, remapped to
    // a compact range. An interior node of a solid mesh is never drawn,
    // and for a mesh of any size the interior is most of it.
    remap = malloc((model->nodes.len + 1) * sizeof *remap);
    for (size_t i = 0; i < model->nodes.len; ++i) remap[i] = -1;
    for (size_t f = 0; f < surface_faces.len; ++f) {
        for (int c = 0; c < 4; ++c) {
            const int node = surface_faces.items[f][c];
            if (remap[node] < 0) {
                remap[node] = (int)surface_nodes.len;
                array_push(&surface_nodes, node);
            }
        }
    }

    // --- The scalar field ---------------------------------------------
    double field_min = options->range_min;
    double field_max = options->range_max;
    if (options->auto_range) {
        field_min = field_at(result, options, surface_nodes.items[0]);
        field_max = field_min;
        for (size_t i = 0; i < surface_nodes.len; ++i) {
            const double v = field_at(result, options, surface_nodes.items[i]);
            field_min = dmin(field_min, v);
            field_max = dmax(field_max, v);
        }
    }
    // A constant field would divide by zero; widen it so everything maps
    // to the middle of the ramp rather than to NaN.
    if (!(field_max > field_min)) {
        const double pad = dmax(1e-12, fabs(field_max) * 1e-6);
        field_min -= pad;
        field_max += pad;
    }
    mesh.field_min = field_min;
    mesh.field_max = field_max;

    // --- Displacement scaling -----------------------------------------
    double scale = options->displacement_scale;
    if (options->undeformed) {
        scale = 0.0;
    } else if (options->auto_scale_displacement) {
        const CadBox3 box = fem_model_bounding_box(model);
        const double diagonal = cad_box3_diagonal(&box);
        const double largest = result->max_displacement_magnitude;
        scale = (largest > 0.0 && diagonal > 0.0) ? (options->auto_scale_fraction * diagonal / largest) : 1.0;
    }
    mesh.displacement_scale_used = scale;

    // --- Vertices -------------------------------------------------------
    const size_t vertex_count = surface_nodes.len;
    array_resize(&mesh.positions, vertex_count * 3);
    array_resize(&mesh.normals, vertex_count * 3);
    array_resize(&mesh.colors, vertex_count * 4);
    memset(mesh.colors.items, 255, vertex_count * 4);
    for (size_t v = 0; v < vertex_count; ++v) {
        const int node = surface_nodes.items[v];
        const CadVec3 p =
            cad_v3_add(model->nodes.items[node], cad_v3_scale(result->displacements.items[node], scale));
        mesh.positions.items[v * 3 + 0] = (float)p.x;
        mesh.positions.items[v * 3 + 1] = (float)p.y;
        mesh.positions.items[v * 3 + 2] = (float)p.z;
        const double t = (field_at(result, options, node) - field_min) / (field_max - field_min);
        unsigned char rgba[4];
        fem_map_color(options->color_map, t, rgba);
        for (int c = 0; c < 4; ++c) mesh.colors.items[v * 4 + (size_t)c] = rgba[c];
    }

    // --- Triangles ------------------------------------------------------
    array_reserve(&mesh.indices, surface_faces.len * 6);
    for (size_t f = 0; f < surface_faces.len; ++f) {
        const int *face = surface_faces.items[f];
        const unsigned int a = (unsigned int)remap[face[0]];
        const unsigned int b = (unsigned int)remap[face[1]];
        const unsigned int c = (unsigned int)remap[face[2]];
        const unsigned int d = (unsigned int)remap[face[3]];
        array_push(&mesh.indices, a);
        array_push(&mesh.indices, b);
        array_push(&mesh.indices, c);
        array_push(&mesh.indices, a);
        array_push(&mesh.indices, c);
        array_push(&mesh.indices, d);
    }

    // Smooth normals: the area-weighted sum of each incident triangle's
    // own normal. Computed from the *deformed* positions, so the shading
    // follows the shape actually being drawn.
    for (size_t t = 0; t + 2 < mesh.indices.len; t += 3) {
        const size_t corner[3] = {mesh.indices.items[t], mesh.indices.items[t + 1], mesh.indices.items[t + 2]};
        const CadVec3 p0 = position_at(&mesh, corner[0]);
        const CadVec3 normal =
            cad_v3_cross(cad_v3_sub(position_at(&mesh, corner[1]), p0), cad_v3_sub(position_at(&mesh, corner[2]), p0));
        for (int k = 0; k < 3; ++k) {
            const size_t i = corner[k];
            mesh.normals.items[i * 3 + 0] += (float)normal.x;
            mesh.normals.items[i * 3 + 1] += (float)normal.y;
            mesh.normals.items[i * 3 + 2] += (float)normal.z;
        }
    }
    for (size_t v = 0; v < vertex_count; ++v) {
        const CadVec3 n = cad_v3((double)mesh.normals.items[v * 3], (double)mesh.normals.items[v * 3 + 1],
                                 (double)mesh.normals.items[v * 3 + 2]);
        const CadVec3 unit = cad_v3_normalized(n);
        mesh.normals.items[v * 3 + 0] = (float)unit.x;
        mesh.normals.items[v * 3 + 1] = (float)unit.y;
        mesh.normals.items[v * 3 + 2] = (float)unit.z;
    }

    mesh.surface_vertex_count = (int)vertex_count;
    mesh.surface_triangle_count = (int)(mesh.indices.len / 3);

done:
    array_free(&records);
    array_free(&surface_faces);
    free(remap);
    array_free(&surface_nodes);
    fem_result_mesh_free(out);
    *out = mesh;
}
