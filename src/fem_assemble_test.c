// Part H.3: assembly.

#include "fem_assemble.h"
#include "fem_solve.h"
#include "num_sparse.h"

#include <math.h>
#include <stdint.h>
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
    printf("CHECK FAILED: %s at %s:%d\n", what, __FILE__, line);
    ++failures;
}

// The expression, then ": " and the message, as one string.
static void check_message(bool ok, const char *expression, StrView message, int line) {
    Str what = str_from_cstr(expression);
    str_append_cstr(&what, ": ");
    str_append(&what, message);
    check(ok, str_cstr(&what), line);
    str_free(&what);
}

#define CHECK(x) check((x), #x, __LINE__)
#define CHECK_MESSAGE(x, message) check_message((x), #x, (message), __LINE__)

static size_t idx(int i) { return (size_t)i; }
// std::max's and std::min's rule: the first unless the second is
// larger (smaller).
static double max_of(double a, double b) { return a < b ? b : a; }
static double min_of(double a, double b) { return b < a ? b : a; }

static int block_at(int nx, int ny, int i, int j, int k) { return (k * (ny + 1) + j) * (nx + 1) + i; }

// A block of hexahedra, built here rather than meshed: a structured mesh
// has no mesher in it, so a failure is unambiguously the assembly's. The
// caller frees it (fem_analysis_model_free).
static void block(CadVec3 size, int nx, int ny, int nz, FemAnalysisModel *model) {
    fem_analysis_model_init(model);
    FemStudyMaterial steel;
    fem_study_material_init(&steel);
    str_set(&steel.name, SV_LIT("steel"));
    array_push(&model->materials, steel);
    for (int k = 0; k <= nz; ++k) {
        for (int j = 0; j <= ny; ++j) {
            for (int i = 0; i <= nx; ++i) {
                array_push(&model->nodes, cad_v3(size.x * i / nx, size.y * j / ny, size.z * k / nz));
            }
        }
    }
    for (int k = 0; k < nz; ++k) {
        for (int j = 0; j < ny; ++j) {
            for (int i = 0; i < nx; ++i) {
                FemBoundElement element;
                memset(&element, 0, sizeof element);
                element.shape = FEM_SHAPE_HEX8;
                element.material = 0;
                const int h[8] = {block_at(nx, ny, i, j, k),         block_at(nx, ny, i + 1, j, k),
                                  block_at(nx, ny, i + 1, j + 1, k), block_at(nx, ny, i, j + 1, k),
                                  block_at(nx, ny, i, j, k + 1),     block_at(nx, ny, i + 1, j, k + 1),
                                  block_at(nx, ny, i + 1, j + 1, k + 1), block_at(nx, ny, i, j + 1, k + 1)};
                for (int q = 0; q < 8; ++q) array_push(&element.nodes, h[q]);
                array_push(&model->elements, element);
            }
        }
    }
}

static void push_constraint(FemAnalysisModel *model, int node, bool x, bool y, bool z) {
    const FemConstraint c = {node, {x, y, z}, {0.0, 0.0, 0.0}};
    array_push(&model->constraints, c);
}

static void push_load(FemAnalysisModel *model, int node, CadVec3 force) {
    const FemNodalLoad l = {node, force};
    array_push(&model->loads, l);
}

// Rigid motion `mode` (three translations, then rotations about x, y, z)
// at `p`.
static CadVec3 rigid_motion(int mode, CadVec3 p) {
    if (mode < 3) {
        double component[3] = {0, 0, 0};
        component[mode] = 1.0;
        return cad_v3(component[0], component[1], component[2]);
    }
    const CadVec3 about = mode == 3 ? cad_v3(1, 0, 0) : (mode == 4 ? cad_v3(0, 1, 0) : cad_v3(0, 0, 1));
    return cad_v3_cross(about, p);
}

static bool build_system(const FemAnalysisModel *model, const FemMultiPointConstraints *constraints,
                         const FemAssemblyOptions *options, FemSystem *out, Str *error) {
    memset(out, 0, sizeof *out);
    return fem_build_system(model, constraints != NULL ? constraints->items : NULL,
                            constraints != NULL ? constraints->len : 0, options, out, error);
}

static bool ldlt_solve(const NumLdlt *f, const CadDoubles *b, CadDoubles *x) {
    NumDoubles out = {NULL, 0, 0};
    const bool ok = num_ldlt_solve(f, b->items, b->len, &out);
    // As the C++ wrapper did: the output is replaced only on success.
    if (ok) {
        array_free(x);
        x->items = out.items;
        x->len = out.len;
        x->cap = out.cap;
    } else {
        array_free(&out);
    }
    return ok;
}

static void expand(const FemSystem *system, const CadDoubles *reduced, CadDoubles *full) {
    array_free(full);
    fem_system_expand(system, reduced->items, reduced->len, full);
}

// --- The pattern against the fill -----------------------------------------

static void test_pattern(void) {
    printf("the sparsity pattern:\n");
    FemAnalysisModel model;
    block(cad_v3(3, 2, 2), 3, 2, 2, &model);
    FemSparsityPattern pattern;
    memset(&pattern, 0, sizeof pattern);
    Str error = STR_INIT;
    CHECK_MESSAGE(fem_sparsity_pattern_build(&pattern, &model, &error), str_view(&error));
    CHECK(pattern.dofs == fem_analysis_model_node_count(&model) * 3);

    NumCsr k = NUM_CSR_INIT;
    CHECK_MESSAGE(fem_assemble_stiffness_pattern(&model, &pattern, &k, &error), str_view(&error));
    const int dofs = pattern.dofs;
    const int non_zeros = fem_sparsity_pattern_non_zeros(&pattern);
    printf("  %d dofs, %d non-zeros, %.1f%% dense\n", dofs, non_zeros,
           100.0 * non_zeros / ((double)dofs * dofs));

    // THE PATTERN AND THE FILL ARE TWO DERIVATIONS OF THE SAME POSITIONS.
    // The pattern comes from connectivity -- two degrees of freedom share
    // an entry when an element holds them both -- and the fill comes from
    // the element stiffness matrices. They must agree exactly, and an
    // element stiffness that is structurally zero where connectivity says
    // it should not be is the one direction this allows: a zero entry
    // that the pattern reserved.
    bool *from_connectivity = calloc(idx(dofs * dofs), sizeof *from_connectivity);
    for (size_t e = 0; e < model.elements.len; ++e) {
        const FemBoundElement *element = &model.elements.items[e];
        for (size_t p = 0; p < element->nodes.len; ++p) {
            const int a = element->nodes.items[p];
            for (size_t q = 0; q < element->nodes.len; ++q) {
                const int b = element->nodes.items[q];
                for (int i = 0; i < 3; ++i) {
                    for (int j = 0; j < 3; ++j) {
                        from_connectivity[idx((a * 3 + i) * dofs + b * 3 + j)] = true;
                    }
                }
            }
        }
    }
    for (int row = 0; row < dofs; ++row) from_connectivity[idx(row * dofs + row)] = true;
    int connected = 0;
    for (int entry = 0; entry < dofs * dofs; ++entry) connected += from_connectivity[entry] ? 1 : 0;
    CHECK(connected == fem_sparsity_pattern_non_zeros(&pattern));
    for (int row = 0; row < dofs; ++row) {
        for (int col = 0; col < dofs; ++col) {
            if (!from_connectivity[idx(row * dofs + col)]) continue;
            CHECK(fem_sparsity_pattern_find(&pattern, row, col) >= 0);
        }
    }
    // And nothing outside it: an entry the pattern has that connectivity
    // does not would be a fill that could go somewhere it should not.
    const int *row_start = pattern.row_start.items;
    const int *col_index = pattern.col_index.items;
    for (int row = 0; row < dofs; ++row) {
        for (int at = row_start[row]; at < row_start[row + 1]; ++at) {
            CHECK(from_connectivity[idx(row * dofs + col_index[at])] == true);
        }
    }
    // Sorted within each row, which Find depends on and a binary search
    // would silently get wrong on unsorted data.
    for (int row = 0; row < dofs; ++row) {
        for (int at = row_start[row] + 1; at < row_start[row + 1]; ++at) {
            CHECK(col_index[at] > col_index[at - 1]);
        }
    }
    free(from_connectivity);

    // FILLING THE SAME PATTERN TWICE GIVES THE SAME NUMBERS, BIT FOR BIT.
    // That is the property a nonlinear solve depends on: the pattern is
    // built once and filled every iteration, so a fill that depended on
    // anything but the model would drift.
    NumCsr again = NUM_CSR_INIT;
    CHECK_MESSAGE(fem_assemble_stiffness_pattern(&model, &pattern, &again, &error), str_view(&error));
    CHECK(again.nnz == k.nnz);
    for (int i = 0; i < k.nnz; ++i) {
        CHECK(again.values[i] == k.values[i]);
    }
    num_csr_free(&again);

    // Symmetric, and annihilating the six rigid motions -- the global
    // form of the element rank check, and what says the element matrices
    // were scattered to the right places. A mis-indexed assembly gives a
    // symmetric matrix too, so symmetry alone would not catch it.
    CHECK(num_csr_is_symmetric(&k, 1e-9));
    double largest = 0.0;
    for (int i = 0; i < k.nnz; ++i) largest = max_of(largest, fabs(k.values[i]));
    double *u = malloc(idx(dofs) * sizeof *u);
    for (int mode = 0; mode < 6; ++mode) {
        for (int i = 0; i < dofs; ++i) u[i] = 0.0;
        for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
            const CadVec3 motion = rigid_motion(mode, model.nodes.items[idx(node)]);
            u[idx(node * 3 + 0)] = motion.x;
            u[idx(node * 3 + 1)] = motion.y;
            u[idx(node * 3 + 2)] = motion.z;
        }
        NumDoubles force = {NULL, 0, 0};
        num_csr_multiply(&k, u, idx(dofs), &force);
        double worst = 0.0;
        for (size_t i = 0; i < force.len; ++i) worst = max_of(worst, fabs(force.items[i]));
        CHECK(worst < largest * 1e-9);
        array_free(&force);
    }
    free(u);
    num_csr_free(&k);
    str_free(&error);
    fem_sparsity_pattern_free(&pattern);
    fem_analysis_model_free(&model);
}

// --- Elimination, against an answer that can be written down --------------

static void test_bar_in_tension(void) {
    printf("a bar pulled along its length:\n");
    // A prism held at one end and pulled at the other. Uniform stress, so
    // the extension is exactly PL/AE whatever the mesh -- the one elastic
    // problem a first-order mesh gets exactly right, which makes it the
    // right first test of the assembly rather than of the elements.
    const double length = 4.0;
    const double width = 1.0;
    const double height = 2.0;
    const double pull = 1e6;
    FemAnalysisModel model;
    block(cad_v3(length, width, height), 4, 2, 2, &model);
    const double e = fem_material_curve_at(&model.materials.items[0].youngs_modulus, 20.0);

    FemInts held = {NULL, 0, 0};
    FemInts pulled = {NULL, 0, 0};
    for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
        if (model.nodes.items[idx(node)].x == 0.0) array_push(&held, node);
        if (model.nodes.items[idx(node)].x == length) array_push(&pulled, node);
    }
    for (size_t h = 0; h < held.len; ++h) {
        const int node = held.items[h];
        // Held against sliding along the bar, and against rigid motion by
        // one corner only -- so the cross-section is free to contract,
        // which is what makes the answer exactly PL/AE rather than
        // something stiffer.
        push_constraint(&model, node, true, model.nodes.items[idx(node)].y == 0.0,
                        model.nodes.items[idx(node)].z == 0.0);
    }
    // THE LOAD IS SPREAD BY TRIBUTARY AREA, NOT DIVIDED EQUALLY. Equal
    // shares are a non-uniform traction -- a corner node gets four times
    // the traction an interior one does -- so the stress is not uniform
    // and the extension is not PL/AE. It came out five percent soft and
    // the end bulged by a quarter of the mean, which is Part H.2's point
    // about consistent loads arriving from the other direction. For a
    // structured grid the consistent share of a uniform traction is
    // exactly the tributary area, which is what this is.
    for (size_t q = 0; q < pulled.len; ++q) {
        const int node = pulled.items[q];
        const CadVec3 p = model.nodes.items[idx(node)];
        const double share_y = (p.y == 0.0 || p.y == width) ? 0.5 : 1.0;
        const double share_z = (p.z == 0.0 || p.z == height) ? 0.5 : 1.0;
        const double area = (width / 2) * (height / 2) * share_y * share_z;
        push_load(&model, node, cad_v3(pull * area / (width * height), 0, 0));
    }

    FemSystem system;
    Str error = STR_INIT;
    const FemAssemblyOptions defaults = FEM_ASSEMBLY_OPTIONS_INIT;
    CHECK_MESSAGE(build_system(&model, NULL, &defaults, &system, &error), str_view(&error));
    CHECK(system.multipliers == 0);
    NumLdlt *factor = num_ldlt_new();
    CHECK_MESSAGE(num_ldlt_factorize(factor, &system.matrix, NUM_ORDERING_APPROXIMATE_MINIMUM_DEGREE, 1e-13),
                  num_ldlt_error(factor));
    CadDoubles reduced = CAD_DOUBLES_INIT;
    CHECK(ldlt_solve(factor, &system.rhs, &reduced));
    CadDoubles displacement = CAD_DOUBLES_INIT;
    expand(&system, &reduced, &displacement);

    double tip = 0.0;
    for (size_t q = 0; q < pulled.len; ++q) tip += displacement.items[idx(pulled.items[q] * 3)];
    tip /= (double)pulled.len;
    const double exact = pull * length / (width * height * e);
    printf("  extension %.6e, exactly %.6e\n", tip, exact);
    CHECK(fabs(tip - exact) < exact * 1e-9);

    // THE REACTIONS BALANCE THE LOAD. The cheapest global check there is
    // that a solve was right, and it tests the assembly rather than the
    // solver: a mis-scattered element matrix gives a solution that
    // satisfies its own equations and does not balance.
    CadVec3s reactions = {NULL, 0, 0};
    FemSparsityPattern pattern;
    memset(&pattern, 0, sizeof pattern);
    CHECK_MESSAGE(fem_sparsity_pattern_build(&pattern, &model, &error), str_view(&error));
    CHECK_MESSAGE(fem_reactions(&model, &pattern, displacement.items, displacement.len, &reactions, &error),
                  str_view(&error));
    CadVec3 total = cad_v3(0, 0, 0);
    for (size_t r = 0; r < reactions.len; ++r) total = cad_v3_add(total, reactions.items[r]);
    printf("  reactions sum to (%.3e, %.3e, %.3e) against a load of %.3e\n", total.x, total.y, total.z, pull);
    // They BALANCE the load rather than vanish: at a free degree of
    // freedom K*u - f is zero, and at a held one it is the force the
    // support supplied, so the sum is the applied load negated.
    CHECK(cad_v3_length(cad_v3_add(total, cad_v3(pull, 0, 0))) < pull * 1e-9);

    array_free(&reactions);
    fem_sparsity_pattern_free(&pattern);
    array_free(&displacement);
    array_free(&reduced);
    num_ldlt_free(factor);
    fem_system_free(&system);
    str_free(&error);
    array_free(&pulled);
    array_free(&held);
    fem_analysis_model_free(&model);
}

// --- Multi-point constraints ----------------------------------------------

static const double kMpcLength = 4.0;
static const double kMpcPull = 1e6;

// The same bar, but the far end is required to stay flat: every node
// on it moves by the same amount in x. That is what a rigid platen
// pressing on it does, and it cannot be said with single-point
// constraints, because the amount is not known in advance.
static void build_mpc_bar(FemAnalysisModel *model, FemInts *far) {
    block(cad_v3(kMpcLength, 1, 2), 4, 2, 2, model);
    for (int node = 0; node < fem_analysis_model_node_count(model); ++node) {
        const CadVec3 p = model->nodes.items[idx(node)];
        if (p.x != 0.0) continue;
        push_constraint(model, node, true, p.y == 0.0, p.z == 0.0);
    }
    array_clear(far);
    for (int node = 0; node < fem_analysis_model_node_count(model); ++node) {
        if (model->nodes.items[idx(node)].x == kMpcLength) array_push(far, node);
    }
    for (size_t q = 0; q < far->len; ++q) {
        push_load(model, far->items[q], cad_v3(kMpcPull / (double)far->len, 0, 0));
    }
}

// The mean x displacement of the far end, and its spread.
static double solve_mpc(FemMpcMethod method, const FemMultiPointConstraints *constraints, double *out_spread) {
    FemAnalysisModel model;
    FemInts far = {NULL, 0, 0};
    build_mpc_bar(&model, &far);
    FemSystem system;
    Str error = STR_INIT;
    FemAssemblyOptions options = FEM_ASSEMBLY_OPTIONS_INIT;
    options.mpc = method;
    NumLdlt *factor = num_ldlt_new();
    CadDoubles reduced = CAD_DOUBLES_INIT;
    CadDoubles displacement = CAD_DOUBLES_INIT;
    double mean = 0.0;
    if (!build_system(&model, constraints, &options, &system, &error)) {
        printf("    %s\n", str_cstr(&error));
        ++failures;
    } else if (!num_ldlt_factorize(factor, &system.matrix,
                                   system.multipliers > 0 ? NUM_ORDERING_NATURAL : NUM_ORDERING_MINIMUM_DEGREE,
                                   1e-13)) {
        const StrView e = num_ldlt_error(factor);
        printf("    factorization failed: %.*s\n", (int)e.len, e.ptr);
        ++failures;
    } else if (!ldlt_solve(factor, &system.rhs, &reduced)) {
        ++failures;
    } else {
        expand(&system, &reduced, &displacement);
        double lowest = 1e30;
        double highest = -1e30;
        for (size_t q = 0; q < far.len; ++q) {
            const double value = displacement.items[idx(far.items[q] * 3)];
            lowest = min_of(lowest, value);
            highest = max_of(highest, value);
            mean += value;
        }
        mean /= (double)far.len;
        *out_spread = highest - lowest;
    }
    array_free(&displacement);
    array_free(&reduced);
    num_ldlt_free(factor);
    fem_system_free(&system);
    str_free(&error);
    array_free(&far);
    fem_analysis_model_free(&model);
    return mean;
}

static void test_multi_point(void) {
    printf("multi-point constraints, three ways:\n");

    // The constraint rows: every far node tied to the first of them.
    FemAnalysisModel model;
    FemInts far = {NULL, 0, 0};
    build_mpc_bar(&model, &far);
    FemMultiPointConstraints tied = {NULL, 0, 0};
    for (size_t i = 1; i < far.len; ++i) {
        FemMultiPointConstraint row;
        fem_mpc_init(&row);
        str_set(&row.label, SV_LIT("the far end stays flat"));
        const FemConstraintTerm a = {far.items[i], 0, 1.0};
        const FemConstraintTerm b = {far.items[0], 0, -1.0};
        array_push(&row.terms, a);
        array_push(&row.terms, b);
        array_push(&tied, row);
    }

    double free_spread = 0.0;
    double lagrange_spread = 0.0;
    double penalty_spread = 0.0;
    const double unconstrained = solve_mpc(FEM_MPC_LAGRANGE, NULL, &free_spread);
    const double lagrange = solve_mpc(FEM_MPC_LAGRANGE, &tied, &lagrange_spread);
    const double penalty = solve_mpc(FEM_MPC_PENALTY, &tied, &penalty_spread);
    printf("  %-24s mean %.6e, spread across the end %.2e\n", "unconstrained", unconstrained, free_spread);
    printf("  %-24s mean %.6e, spread across the end %.2e\n", "Lagrange multipliers", lagrange, lagrange_spread);
    printf("  %-24s mean %.6e, spread across the end %.2e\n", "penalty", penalty, penalty_spread);

    // The unconstrained end is not flat: a bar pulled by nodal forces
    // bulges, so there is something for the constraint to do. Without
    // this the rest of the test would pass on a constraint that did
    // nothing at all.
    CHECK(free_spread > fabs(unconstrained) * 1e-3);
    // THE CONSTRAINT IS SATISFIED EXACTLY BY LAGRANGE AND NEARLY BY
    // PENALTY, and the difference between the two is exactly what the
    // choice between them costs.
    CHECK(lagrange_spread < fabs(lagrange) * 1e-12);
    CHECK(penalty_spread < fabs(penalty) * 1e-6);
    CHECK(penalty_spread > lagrange_spread);
    // And they agree on the answer, which is the check that neither is
    // merely self-consistent.
    CHECK(fabs(lagrange - penalty) < fabs(lagrange) * 1e-6);
    // Holding the end flat is a restraint, so the bar cannot extend
    // quite as far as it did.
    CHECK(lagrange < unconstrained);

    // A CONSTRAINT THAT CANNOT BE MET IS REFUSED. Two prescribed degrees
    // of freedom tied to each other with different values is not a
    // constraint, it is a contradiction, and a penalty method would
    // happily return the average.
    FemMultiPointConstraints impossible = {NULL, 0, 0};
    FemMultiPointConstraint row;
    fem_mpc_init(&row);
    str_set(&row.label, SV_LIT("impossible"));
    const FemConstraintTerm term = {model.constraints.items[0].node, 0, 1.0};
    array_push(&row.terms, term);
    row.value = 1.0;
    array_push(&impossible, row);
    FemSystem system;
    Str error = STR_INIT;
    const FemAssemblyOptions defaults = FEM_ASSEMBLY_OPTIONS_INIT;
    CHECK(!build_system(&model, &impossible, &defaults, &system, &error));
    CHECK(sv_find(str_view(&error), SV_LIT("over-constrained"), 0) != SV_NPOS);
    printf("  %s\n", str_cstr(&error));
    fem_system_free(&system);
    str_free(&error);
    fem_mpcs_free(&impossible);
    fem_mpcs_free(&tied);
    array_free(&far);
    fem_analysis_model_free(&model);
}

// --- Rigid links ----------------------------------------------------------

static void test_rigid_link(void) {
    printf("a rigid link:\n");
    FemAnalysisModel model;
    block(cad_v3(4, 1, 2), 4, 1, 2, &model);
    for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
        if (model.nodes.items[idx(node)].x != 0.0) continue;
        push_constraint(&model, node, true, true, true);
    }
    FemInts far = {NULL, 0, 0};
    for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
        if (model.nodes.items[idx(node)].x == 4.0) array_push(&far, node);
    }
    // The whole load on one node of the far face, with the rest of the
    // face rigidly linked to it -- which is how a bolt or a bearing is
    // modelled, and spreads the load without inventing a stress
    // concentration at the one node it was applied to.
    push_load(&model, far.items[0], cad_v3(0, 0, -1e5));

    FemRigidLink link;
    link.label = str_from_cstr("the far face moves with its centre");
    link.controlling = far.items[0];
    link.dependent = (FemInts){NULL, 0, 0};
    for (size_t i = 1; i < far.len; ++i) array_push(&link.dependent, far.items[i]);
    FemMultiPointConstraints rows = {NULL, 0, 0};
    Str error = STR_INIT;
    CHECK_MESSAGE(fem_expand_rigid_link(&model, &link, &rows, &error), str_view(&error));
    CHECK((int)rows.len == 3 * ((int)far.len - 1));

    FemSystem system;
    const FemAssemblyOptions defaults = FEM_ASSEMBLY_OPTIONS_INIT;
    CHECK_MESSAGE(build_system(&model, &rows, &defaults, &system, &error), str_view(&error));
    NumLdlt *factor = num_ldlt_new();
    CHECK_MESSAGE(num_ldlt_factorize(factor, &system.matrix, NUM_ORDERING_NATURAL, 1e-13), num_ldlt_error(factor));
    CadDoubles reduced = CAD_DOUBLES_INIT;
    CHECK(ldlt_solve(factor, &system.rhs, &reduced));
    CadDoubles displacement = CAD_DOUBLES_INIT;
    expand(&system, &reduced, &displacement);

    // THE LINKED FACE MOVED AS ONE. Every node of it has the same
    // displacement, in all three directions, which is what the link says
    // and is not what a face loaded at one node does on its own.
    const double *d = displacement.items;
    const CadVec3 first = cad_v3(d[idx(far.items[0] * 3)], d[idx(far.items[0] * 3 + 1)], d[idx(far.items[0] * 3 + 2)]);
    double worst = 0.0;
    for (size_t q = 0; q < far.len; ++q) {
        const int node = far.items[q];
        const CadVec3 at = cad_v3(d[idx(node * 3)], d[idx(node * 3 + 1)], d[idx(node * 3 + 2)]);
        worst = max_of(worst, cad_v3_length(cad_v3_sub(at, first)));
    }
    printf("  the far face deflected %.6e, and moved as one to within %.2e\n", -first.z, worst);
    CHECK(first.z < 0.0);
    CHECK(worst < cad_v3_length(first) * 1e-12);

    // A link naming a node that is not there is refused rather than
    // silently skipped.
    FemRigidLink broken;
    broken.label = str_from(str_view(&link.label));
    broken.controlling = link.controlling;
    broken.dependent = (FemInts){NULL, 0, 0};
    for (size_t i = 0; i < link.dependent.len; ++i) array_push(&broken.dependent, link.dependent.items[i]);
    array_push(&broken.dependent, 999999);
    fem_mpcs_free(&rows);
    rows = (FemMultiPointConstraints){NULL, 0, 0};
    CHECK(!fem_expand_rigid_link(&model, &broken, &rows, &error));

    fem_mpcs_free(&rows);
    str_free(&broken.label);
    array_free(&broken.dependent);
    str_free(&link.label);
    array_free(&link.dependent);
    array_free(&displacement);
    array_free(&reduced);
    num_ldlt_free(factor);
    fem_system_free(&system);
    str_free(&error);
    array_free(&far);
    fem_analysis_model_free(&model);
}

// --- The old solver, now on the element library ----------------------------

static double unit(uint64_t h, int shift) { return (double)((h >> shift) & 0xFFFF) / 65535.0 - 0.5; }

static void test_hex8_agrees_with_the_library(void) {
    printf("the Part 0.6 solver against the element library:\n");
    // fem_solve.c had its own copy of Hex8's shape functions. They are
    // gone; fem_hex8_stiffness now calls the library. Checking that the
    // numbers did not move is the whole of what that change had to
    // preserve, and it is checked on a *distorted* element, because an
    // undistorted one agrees under almost any mistake.
    FemModel old;
    fem_model_init(&old);
    old.material.youngs_modulus = 210e9;
    old.material.poissons_ratio = 0.3;
    const CadVec3 reference[8] = {{-1, -1, -1}, {1, -1, -1}, {1, 1, -1}, {-1, 1, -1},
                                  {-1, -1, 1},  {1, -1, 1},  {1, 1, 1},  {-1, 1, 1}};
    CadVec3 nodes[8];
    for (int i = 0; i < 8; ++i) {
        const uint64_t h = (uint64_t)(i + 1) * UINT64_C(0x9E3779B97F4A7C15);
        nodes[i] = cad_v3_add(reference[i], cad_v3_scale(cad_v3(unit(h, 0), unit(h, 16), unit(h, 32)), 0.2));
        array_push(&old.nodes, nodes[i]);
    }
    FemElement element;
    element.type = FEM_ELEMENT_HEX8;
    for (int i = 0; i < 8; ++i) element.nodes[i] = i;
    array_push(&old.elements, element);

    static double theirs[24][24];
    fem_hex8_stiffness(&old, &element, theirs);
    CadDoubles ours = CAD_DOUBLES_INIT;
    Str error = STR_INIT;
    const FemElementOptions options = FEM_ELEMENT_OPTIONS_INIT;
    CHECK_MESSAGE(fem_element_stiffness(FEM_SHAPE_HEX8, nodes, 8, &old.material, &options, &ours, &error),
                  str_view(&error));
    double worst = 0.0;
    double largest = 0.0;
    for (int i = 0; i < 24; ++i) {
        for (int j = 0; j < 24; ++j) {
            worst = max_of(worst, fabs(theirs[i][j] - ours.items[idx(i * 24 + j)]));
            largest = max_of(largest, fabs(theirs[i][j]));
        }
    }
    printf("  worst disagreement %.2e of %.3g\n", worst, largest);
    CHECK(worst < largest * 1e-12);
    array_free(&ours);
    str_free(&error);
    fem_model_free(&old);
}

// --- Solving one iteratively (Part H.5) -----------------------------------

static void test_iterative_solve(void) {
    printf("the same model, factored and iterated:\n");
    // THE NEAR-NULL SPACE IS THE WHOLE DIFFERENCE for elasticity.
    // Multigrid works by representing, on a coarse level, the error the
    // smoother cannot reduce; for an elliptic operator that error looks
    // locally like the operator's near-null space, which for elasticity
    // is the six rigid-body modes and not the constant vector. Handing it
    // the constant alone is the standard way to build an algebraic
    // multigrid for a structural problem that does not converge and to
    // conclude that multigrid does not work here.
    printf("  %-14s %-9s %-9s %-11s %-11s\n", "elements", "dofs", "direct", "cg + ic(0)", "cg + amg");
    int cholesky_counts[4];
    int amg_counts[4];
    const int sizes[4] = {4, 6, 8, 10};
    for (int s = 0; s < 4; ++s) {
        const int m = sizes[s];
        FemAnalysisModel model;
        block(cad_v3(4, 2, 2), m * 2, m, m, &model);
        for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
            if (model.nodes.items[idx(node)].x != 0.0) continue;
            push_constraint(&model, node, true, true, true);
        }
        for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
            if (model.nodes.items[idx(node)].x != 4.0) continue;
            push_load(&model, node, cad_v3(0, 0, -1e3));
        }
        FemSystem system;
        Str error = STR_INIT;
        const FemAssemblyOptions defaults = FEM_ASSEMBLY_OPTIONS_INIT;
        CHECK_MESSAGE(build_system(&model, NULL, &defaults, &system, &error), str_view(&error));

        NumLdlt *factor = num_ldlt_new();
        CHECK_MESSAGE(num_ldlt_factorize(factor, &system.matrix, NUM_ORDERING_APPROXIMATE_MINIMUM_DEGREE, 1e-13),
                      num_ldlt_error(factor));
        CadDoubles direct = CAD_DOUBLES_INIT;
        CHECK(ldlt_solve(factor, &system.rhs, &direct));

        // The six rigid-body modes, restricted to the degrees of freedom
        // the system actually carries.
        const size_t rows = system.dof_of_row.len;
        double *rigid[6];
        NumVecView views[6];
        double *full = malloc(idx(fem_analysis_model_node_count(&model) * 3) * sizeof *full);
        for (int mode = 0; mode < 6; ++mode) {
            for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
                const CadVec3 motion = rigid_motion(mode, model.nodes.items[idx(node)]);
                full[idx(node * 3 + 0)] = motion.x;
                full[idx(node * 3 + 1)] = motion.y;
                full[idx(node * 3 + 2)] = motion.z;
            }
            rigid[mode] = calloc(rows + 1, sizeof *rigid[mode]);
            for (size_t row = 0; row < rows; ++row) {
                if (system.dof_of_row.items[row] < 0) continue;
                rigid[mode][row] = full[idx(system.dof_of_row.items[row])];
            }
            views[mode].data = rigid[mode];
            views[mode].len = rows;
        }
        free(full);

        int counts[2] = {0, 0};
        NumDoubles iterative = {NULL, 0, 0};
        for (int which = 0; which < 2; ++which) {
            NumIterativeOptions options = NUM_ITERATIVE_OPTIONS_INIT;
            options.preconditioner =
                which == 0 ? NUM_PRECONDITIONER_INCOMPLETE_CHOLESKY : NUM_PRECONDITIONER_ALGEBRAIC_MULTIGRID;
            options.multigrid.near_null_space = views;
            options.multigrid.near_null_count = 6;
            options.multigrid.block_size = 3;
            // A HIERARCHY OF THE SAME DEPTH AT EVERY SIZE, which the
            // default coarse limit does not give at these sizes and which
            // the comparison needs. With two levels the "coarse solve" is
            // a direct factorization of a quarter-sized problem, so the
            // preconditioner is very nearly exact and the iteration count
            // flatters it; the count then jumps when a third level
            // appears, and the jump looks like a failure of mesh
            // independence when it is a change of method. Forcing three
            // levels throughout compares like with like.
            options.multigrid.coarse_limit = 60;
            options.tolerance = 1e-10;
            options.max_iterations = 5000;
            NumDoubles x = {NULL, 0, 0};
            NumIterativeResult result = {false, 0, 0.0, STR_INIT};
            num_conjugate_gradient(&system.matrix, system.rhs.items, system.rhs.len, &x, &options, &result);
            CHECK_MESSAGE(result.converged, str_view(&result.message));
            counts[which] = result.iterations;
            num_iterative_result_free(&result);
            if (which == 1) {
                iterative = x;
            } else {
                array_free(&x);
            }
        }

        // AND THEY AGREE. Two solvers with nothing in common but the
        // matrix: one factors it exactly, the other never forms a factor
        // at all. A preconditioner that is subtly wrong slows convergence
        // and does not change the answer, so this checks the solver
        // rather than the preconditioner -- which is why both are here.
        double worst = 0.0;
        double scale = 0.0;
        for (size_t i = 0; i < direct.len; ++i) {
            worst = max_of(worst, fabs(direct.items[i] - iterative.items[i]));
            scale = max_of(scale, fabs(direct.items[i]));
        }
        printf("  %-14d %-9d %-9s %-11d %-11d  (agree to %.1e of %.1e)\n", fem_analysis_model_element_count(&model),
               fem_system_size(&system), "exact", counts[0], counts[1], worst, scale);
        CHECK(worst < scale * 1e-6);
        cholesky_counts[s] = counts[0];
        amg_counts[s] = counts[1];
        array_free(&iterative);
        for (int mode = 0; mode < 6; ++mode) free(rigid[mode]);
        array_free(&direct);
        num_ldlt_free(factor);
        fem_system_free(&system);
        str_free(&error);
        fem_analysis_model_free(&model);
    }
    // The same statement as on the Laplacian, on the problem it is for:
    // the local preconditioner's count grows with the mesh and
    // multigrid's flattens once the hierarchy is genuinely multilevel.
    printf("  ic(0) went %d -> %d as the mesh refined; amg went %d -> %d\n", cholesky_counts[0], cholesky_counts[3],
           amg_counts[0], amg_counts[3]);
    CHECK(cholesky_counts[3] > cholesky_counts[0] * 3 / 2);
    CHECK(amg_counts[3] < cholesky_counts[3]);
    // Flat across the last two refinements, where incomplete Cholesky is
    // still climbing. Asserted on the tail rather than on the whole range
    // because the smallest problem here has barely enough unknowns for
    // three levels, and a method for large problems should not be judged
    // on the smallest one it will accept.
    const size_t last = 3;
    CHECK(amg_counts[last] < amg_counts[last - 1] * 6 / 5);
    CHECK(cholesky_counts[last] > cholesky_counts[last - 1] * 11 / 10);
}

int main(void) {
    test_pattern();
    test_bar_in_tension();
    test_multi_point();
    test_rigid_link();
    test_hex8_agrees_with_the_library();
    test_iterative_solve();
    if (failures != 0) {
        printf("fem_assemble_test FAILED (%d of %d checks)\n", failures, checks);
        return 1;
    }
    printf("fem_assemble_test passed (%d checks)\n", checks);
    return 0;
}
