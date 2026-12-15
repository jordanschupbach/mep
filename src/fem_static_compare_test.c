// Part H.6: the same model solved by somebody else's solver.
//
// The manufactured-solution study says this solver converges to the right
// answer at the right rate, which is the strongest thing a code can say
// about itself. It cannot say anything about the conventions it shares
// with the rest of the world: an element node ordering, a Voigt ordering,
// a sign on a prescribed displacement. Those are all self-consistent
// here, and a self-consistent convention that nobody else uses is a code
// that produces right answers to models nobody else can read.
//
// So the identical mesh, with the identical loads and constraints, goes to
// CalculiX -- a free solver that reads Abaqus .inp -- and the
// displacements are compared node by node. It needs CalculiX, so it takes
// the path to it as an argument rather than searching: a test that quietly
// skips when a tool is missing is a test that quietly stops testing.

#include "fem_static.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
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

static void check_message(bool ok, const char *what, const char *message, int line) {
    Str text = str_printf("%s: %s", what, message);
    check(ok, text.ptr, line);
    str_free(&text);
}

#define CHECK(x) check((x), #x, __LINE__)
#define CHECK_MESSAGE(x, message) check_message((x), #x, (message), __LINE__)

static const char *directory = ".";
static const char *calculix = "";

static size_t idx(int i) { return (size_t)i; }

static const char *calculix_type(FemElementShape shape) {
    switch (shape) {
        case FEM_SHAPE_HEX8: return "C3D8";
        case FEM_SHAPE_TET4: return "C3D4";
        case FEM_SHAPE_TET10: return "C3D10";
        case FEM_SHAPE_HEX20: return "C3D20";
        case FEM_SHAPE_WEDGE6: return "C3D6";
        case FEM_SHAPE_WEDGE15: return "C3D15";
        default: return NULL;
    }
}

static int compare_cstr(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

// THE NODE ORDERINGS AGREE, AND THAT IS WORTH SAYING RATHER THAN
// ASSUMING. CalculiX's C3D8 is the standard isoparametric hexahedron,
// the same one fem_elem.h documents. Its C3D10 numbers the mid-side
// nodes 5..10 as the middles of edges 1-2, 2-3, 3-1, 1-4, 2-4, 3-4,
// which in zero-based terms is (0,1), (1,2), (2,0), (0,3), (1,3), (2,3)
// -- exactly the order fem_elem.h uses, third edge included. If they had
// not agreed, this test would have been the thing that found out.
static bool write_input(const FemAnalysisModel *model, const char *path, Str *error) {
    FILE *out = fopen(path, "w");
    if (out == NULL) {
        str_clear(error);
        str_appendf(error, "cannot write %s", path);
        return false;
    }
    fprintf(out, "** written by mep for a cross-check\n");
    fprintf(out, "*NODE, NSET=Nall\n");
    for (int node = 0; node < fem_analysis_model_node_count(model); ++node) {
        const CadVec3 p = model->nodes.items[idx(node)];
        fprintf(out, "%d, %.17g, %.17g, %.17g\n", node + 1, p.x, p.y, p.z);
    }
    // Grouped by element type, since one *ELEMENT block carries one type,
    // in the type names' order (what a std::map keyed by them gave).
    ARRAY(const char *) types = ARRAY_INIT;
    for (int e = 0; e < fem_analysis_model_element_count(model); ++e) {
        const char *type = calculix_type(model->elements.items[idx(e)].shape);
        if (type == NULL) {
            str_clear(error);
            str_appendf(error, "CalculiX has no element matching %s",
                        fem_element_shape_name(model->elements.items[idx(e)].shape));
            array_free(&types);
            fclose(out);
            return false;
        }
        bool seen = false;
        for (size_t t = 0; t < types.len; ++t) seen = seen || strcmp(types.items[t], type) == 0;
        if (!seen) array_push(&types, type);
    }
    if (types.len > 1) qsort(types.items, types.len, sizeof *types.items, compare_cstr);
    for (size_t t = 0; t < types.len; ++t) {
        fprintf(out, "*ELEMENT, TYPE=%s, ELSET=E%s\n", types.items[t], types.items[t]);
        for (int e = 0; e < fem_analysis_model_element_count(model); ++e) {
            const FemBoundElement *element = &model->elements.items[idx(e)];
            if (strcmp(calculix_type(element->shape), types.items[t]) != 0) continue;
            fprintf(out, "%d", e + 1);
            for (size_t n = 0; n < element->nodes.len; ++n) fprintf(out, ", %d", element->nodes.items[n] + 1);
            fprintf(out, "\n");
        }
    }
    fprintf(out, "*MATERIAL, NAME=MEPMAT\n*ELASTIC\n");
    fprintf(out, "%.17g, %.17g\n",
            fem_material_curve_at(&model->materials.items[0].youngs_modulus, model->temperature),
            fem_material_curve_at(&model->materials.items[0].poissons_ratio, model->temperature));
    for (size_t t = 0; t < types.len; ++t) {
        fprintf(out, "*SOLID SECTION, ELSET=E%s, MATERIAL=MEPMAT\n", types.items[t]);
    }
    array_free(&types);
    fprintf(out, "*STEP\n*STATIC\n");
    fprintf(out, "*BOUNDARY\n");
    for (size_t c = 0; c < model->constraints.len; ++c) {
        const FemConstraint *constraint = &model->constraints.items[c];
        for (int axis = 0; axis < 3; ++axis) {
            if (!constraint->fixed[axis]) continue;
            fprintf(out, "%d, %d, %d, %.17g\n", constraint->node + 1, axis + 1, axis + 1, constraint->value[axis]);
        }
    }
    if (model->loads.len != 0) {
        fprintf(out, "*CLOAD\n");
        for (size_t l = 0; l < model->loads.len; ++l) {
            const FemNodalLoad *load = &model->loads.items[l];
            const double component[3] = {load->force.x, load->force.y, load->force.z};
            for (int axis = 0; axis < 3; ++axis) {
                if (component[axis] == 0.0) continue;
                fprintf(out, "%d, %d, %.17g\n", load->node + 1, axis + 1, component[axis]);
            }
        }
    }
    // Printed to the .dat rather than written to the .frd: the .dat is
    // line-oriented and this only wants displacements.
    fprintf(out, "*NODE PRINT, NSET=Nall\nU\n*END STEP\n");
    fclose(out);
    return true;
}

// Reads one line of any length into `*line` (without its newline); false at
// the end of the file.
static bool read_line(FILE *in, Str *line) {
    str_clear(line);
    int c = 0;
    bool any = false;
    while ((c = fgetc(in)) != EOF) {
        any = true;
        if (c == '\n') return true;
        str_push(line, (char)c);
    }
    return any;
}

// The displacements out of CalculiX's .dat.
static bool read_displacements(const char *path, int nodes, CadVec3s *out, Str *error) {
    FILE *in = fopen(path, "r");
    if (in == NULL) {
        str_clear(error);
        str_appendf(error, "cannot read %s", path);
        return false;
    }
    array_clear(out);
    array_resize(out, idx(nodes));
    Str line = STR_INIT;
    bool inside = false;
    int seen = 0;
    while (read_line(in, &line)) {
        if (strstr(str_cstr(&line), "displacements") != NULL) {
            inside = true;
            continue;
        }
        if (!inside) continue;
        int node = 0;
        double x = 0.0;
        double y = 0.0;
        double z = 0.0;
        if (sscanf(str_cstr(&line), "%d %lf %lf %lf", &node, &x, &y, &z) != 4) {
            if (seen > 0) inside = false;
            continue;
        }
        if (node < 1 || node > nodes) continue;
        out->items[idx(node - 1)] = cad_v3(x, y, z);
        ++seen;
    }
    str_free(&line);
    fclose(in);
    if (seen != nodes) {
        str_clear(error);
        str_appendf(error, "CalculiX reported %d displacements for %d nodes", seen, nodes);
        return false;
    }
    return true;
}

static bool run_calculix(const FemAnalysisModel *model, const char *name, CadVec3s *out, Str *error) {
    Str path = str_printf("%s/%s.inp", directory, name);
    const bool written = write_input(model, path.ptr, error);
    str_free(&path);
    if (!written) return false;
    Str command = str_printf("cd '%s' && '%s' -i '%s' > '%s.log' 2>&1", directory, calculix, name, name);
    const int status = system(command.ptr);
    str_free(&command);
    if (status != 0) {
        str_clear(error);
        str_appendf(error, "CalculiX would not run; see %s/%s.log", directory, name);
        return false;
    }
    Str dat = str_printf("%s/%s.dat", directory, name);
    const bool ok = read_displacements(dat.ptr, fem_analysis_model_node_count(model), out, error);
    str_free(&dat);
    return ok;
}

// --- The model both solvers get -------------------------------------------

typedef struct EdgeMiddle {
    int u, v, index;
} EdgeMiddle;

static void push_element(FemAnalysisModel *model, FemElementShape shape, const int *nodes, int count) {
    FemBoundElement element = {shape, {NULL, 0, 0}, 0};
    for (int n = 0; n < count; ++n) array_push(&element.nodes, nodes[n]);
    array_push(&model->elements, element);
}

static void cantilever(FemElementShape shape, int m, FemAnalysisModel *model) {
    fem_analysis_model_init(model);
    FemStudyMaterial material;
    fem_study_material_init(&material);
    fem_material_curve_constant(210e9, &material.youngs_modulus);
    fem_material_curve_constant(0.3, &material.poissons_ratio);
    array_push(&model->materials, material);

    const CadVec3 size = {0.4, 0.05, 0.1};
    const int nx = m * 4;
    const int ny = m > 1 ? m : 1;
    const int nz = m * 2 > 1 ? m * 2 : 1;
    for (int k = 0; k <= nz; ++k) {
        for (int j = 0; j <= ny; ++j) {
            for (int i = 0; i <= nx; ++i) {
                array_push(&model->nodes, cad_v3(size.x * i / nx, size.y * j / ny, size.z * k / nz));
            }
        }
    }
#define AT(i, j, k) (((k) * (ny + 1) + (j)) * (nx + 1) + (i))
    for (int k = 0; k < nz; ++k) {
        for (int j = 0; j < ny; ++j) {
            for (int i = 0; i < nx; ++i) {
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
    if (shape == FEM_SHAPE_TET10) {
        static const int edges[6][2] = {{0, 1}, {1, 2}, {0, 2}, {0, 3}, {1, 3}, {2, 3}};
        ARRAY(EdgeMiddle) middles = ARRAY_INIT;
        for (size_t e = 0; e < model->elements.len; ++e) {
            FemBoundElement *element = &model->elements.items[e];
            element->shape = FEM_SHAPE_TET10;
            int corners[4];
            for (int c = 0; c < 4; ++c) corners[c] = element->nodes.items[c];
            for (int g = 0; g < 6; ++g) {
                const int a = corners[edges[g][0]];
                const int b = corners[edges[g][1]];
                const int u = a < b ? a : b;
                const int v = a < b ? b : a;
                int found = -1;
                for (size_t s = 0; s < middles.len && found < 0; ++s) {
                    if (middles.items[s].u == u && middles.items[s].v == v) found = middles.items[s].index;
                }
                if (found >= 0) {
                    array_push(&element->nodes, found);
                    continue;
                }
                const int index = fem_analysis_model_node_count(model);
                const CadVec3 middle =
                    cad_v3_scale(cad_v3_add(model->nodes.items[idx(a)], model->nodes.items[idx(b)]), 0.5);
                array_push(&model->nodes, middle);
                const EdgeMiddle record = {u, v, index};
                array_push(&middles, record);
                array_push(&element->nodes, index);
            }
        }
        array_free(&middles);
    }

    for (int node = 0; node < fem_analysis_model_node_count(model); ++node) {
        if (model->nodes.items[idx(node)].x != 0.0) continue;
        FemConstraint constraint = {node, {true, true, true}, {0.0, 0.0, 0.0}};
        array_push(&model->constraints, constraint);
    }
    FemInts tip = {NULL, 0, 0};
    for (int node = 0; node < fem_analysis_model_node_count(model); ++node) {
        if (model->nodes.items[idx(node)].x == size.x) array_push(&tip, node);
    }
    for (size_t t = 0; t < tip.len; ++t) {
        const FemNodalLoad load = {tip.items[t], cad_v3(0, 0, -1e4 / (double)tip.len)};
        array_push(&model->loads, load);
    }
    array_free(&tip);
}

static void compare(const char *name, FemElementShape shape, int m) {
    FemAnalysisModel model;
    cantilever(shape, m, &model);
    FemStaticResult mine;
    fem_static_result_init(&mine);
    const FemStaticOptions options = FEM_STATIC_OPTIONS_INIT;
    CHECK_MESSAGE(fem_solve_static(&model, NULL, 0, &options, &mine), str_cstr(&mine.error));
    if (!mine.ok) {
        fem_static_result_free(&mine);
        fem_analysis_model_free(&model);
        return;
    }

    CadVec3s theirs = {NULL, 0, 0};
    Str error = STR_INIT;
    if (!run_calculix(&model, name, &theirs, &error)) {
        printf("  %-8s CalculiX: %s\n", name, str_cstr(&error));
        ++failures;
    } else {
        double worst = 0.0;
        double scale = 0.0;
        for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
            worst = fmax(worst, cad_v3_length(cad_v3_sub(mine.displacement.items[idx(node)], theirs.items[idx(node)])));
            scale = fmax(scale, cad_v3_length(theirs.items[idx(node)]));
        }
        printf("  %-8s %5d nodes %6d elements: tip %.6e vs %.6e, worst node differs by %.2e "
               "(%.1e relative)\n",
               name, fem_analysis_model_node_count(&model), fem_analysis_model_element_count(&model),
               mine.max_displacement, scale, worst, scale > 0.0 ? worst / scale : 0.0);

        CHECK(scale > 0.0);
        // TWO SOLVERS, ONE MESH, AND THE SAME ANSWER. Not to round-off -- they
        // order their arithmetic differently and CalculiX prints six digits --
        // but to far closer than any modelling difference would give. A node
        // ordering that disagreed, or a sign on a prescribed displacement,
        // would show here as a large difference and nowhere else.
        CHECK(worst < scale * 1e-4);
        CHECK(fabs(mine.max_displacement - scale) < scale * 1e-4);
    }
    str_free(&error);
    array_free(&theirs);
    fem_static_result_free(&mine);
    fem_analysis_model_free(&model);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        printf("usage: mep-fem-static-compare-test /path/to/ccx [scratch directory]\n");
        return 2;
    }
    calculix = argv[1];
    directory = argc > 2 ? argv[2] : ".";
    printf("the same mesh, solved here and by CalculiX:\n");
    compare("hex8", FEM_SHAPE_HEX8, 2);
    compare("tet4", FEM_SHAPE_TET4, 2);
    compare("tet10", FEM_SHAPE_TET10, 1);
    if (failures != 0) {
        printf("fem_static_compare_test FAILED (%d of %d checks)\n", failures, checks);
        return 1;
    }
    printf("fem_static_compare_test passed (%d checks)\n", checks);
    return 0;
}
