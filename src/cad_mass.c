#include "cad_mass.h"

#include <math.h>
#include <stdlib.h>

#include "base/array.h"
#include "base/sort.h"

static int imax(int a, int b) { return (a < b) ? b : a; }

// Everything below is one of these: an integral over a face's parameter
// rectangle of some scalar built from the point and the vector area
// element. Collecting them into one accumulator means the quadrature loop
// is written once, and every moment is evaluated from the same samples.
typedef struct Accumulator {
    double volume;
    double area;
    CadVec3 first;          // integral of (x, y, z) dV
    CadVec3 second_square;  // integral of (x^2, y^2, z^2) dV
    CadVec3 second_cross;   // integral of (xy, yz, zx) dV
} Accumulator;

static void accumulate_face(const CadMassFace *face, const CadMassOptions *options, Accumulator *out,
                            CadVec3s *ders) {
    double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
    cad_surface_domain(face->surface, &u_lo, &u_hi, &v_lo, &v_hi);
    const int cells = imax(1, options->subdivisions);
    const int order = imax(1, options->quadrature_order);
    CadDoubles nodes = CAD_DOUBLES_INIT;
    CadDoubles weights = CAD_DOUBLES_INIT;
    cad_gauss_legendre_rule(order, &nodes, &weights);

    const double du = (u_hi - u_lo) / (double)cells;
    const double dv = (v_hi - v_lo) / (double)cells;
    const double sign = face->reversed ? -1.0 : 1.0;

    for (int cu = 0; cu < cells; ++cu) {
        const double u0 = u_lo + du * (double)cu;
        for (int cv = 0; cv < cells; ++cv) {
            const double v0 = v_lo + dv * (double)cv;
            for (size_t i = 0; i < nodes.len; ++i) {
                // Map the reference node onto this cell.
                const double u = u0 + du * 0.5 * (nodes.items[i] + 1.0);
                const double wu = weights.items[i] * du * 0.5;
                for (size_t j = 0; j < nodes.len; ++j) {
                    const double v = v0 + dv * 0.5 * (nodes.items[j] + 1.0);
                    const double weight = wu * weights.items[j] * dv * 0.5;

                    // The 2x2 grid of partials, row-major [k][l].
                    cad_surface_derivatives(face->surface, u, v, 1, ders);
                    const CadVec3 p = ders->items[0];
                    // n dA = (Su x Sv) du dv exactly -- no normalization,
                    // because the magnitude carries the area element.
                    const CadVec3 area_element = cad_v3_scale(cad_v3_cross(ders->items[2], ders->items[1]), sign);

                    out->area += cad_v3_length(area_element) * weight;
                    // V = (1/3) * integral of r . n dA.
                    out->volume += (cad_v3_dot(p, area_element) / 3.0) * weight;
                    // First moments: integral of x dV = integral of
                    // (x^2/2) n_x dA, and likewise for y and z.
                    out->first.x += 0.5 * p.x * p.x * area_element.x * weight;
                    out->first.y += 0.5 * p.y * p.y * area_element.y * weight;
                    out->first.z += 0.5 * p.z * p.z * area_element.z * weight;
                    // Second moments: integral of x^2 dV = integral of
                    // (x^3/3) n_x dA.
                    out->second_square.x += (p.x * p.x * p.x / 3.0) * area_element.x * weight;
                    out->second_square.y += (p.y * p.y * p.y / 3.0) * area_element.y * weight;
                    out->second_square.z += (p.z * p.z * p.z / 3.0) * area_element.z * weight;
                    // Products: integral of xy dV = integral of
                    // (x^2 y / 2) n_x dA.
                    out->second_cross.x += 0.5 * p.x * p.x * p.y * area_element.x * weight;
                    out->second_cross.y += 0.5 * p.y * p.y * p.z * area_element.y * weight;
                    out->second_cross.z += 0.5 * p.z * p.z * p.x * area_element.z * weight;
                }
            }
        }
    }
    array_free(&nodes);
    array_free(&weights);
}

static int double_less(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : (y < x ? 1 : 0);
}

void cad_mass_principal_moments(const CadMassProperties *props, double *out_sorted_three) {
    // Eigenvalues of a symmetric 3x3, by the same closed-form
    // trigonometric solution fem_solve.cpp uses for stress. An inertia
    // tensor is always symmetric and positive semi-definite, so the
    // cubic's roots are real and the formula is well conditioned.
    const CadMat3 *m = &props->inertia_centroid;
    const double p1 = m->m[0][1] * m->m[0][1] + m->m[0][2] * m->m[0][2] + m->m[1][2] * m->m[1][2];
    if (p1 <= 0.0) {
        out_sorted_three[0] = m->m[0][0];
        out_sorted_three[1] = m->m[1][1];
        out_sorted_three[2] = m->m[2][2];
        sort_like_std(out_sorted_three, 3, sizeof(double), double_less, NULL);
        return;
    }
    const double q = (m->m[0][0] + m->m[1][1] + m->m[2][2]) / 3.0;
    const double p2 = (m->m[0][0] - q) * (m->m[0][0] - q) + (m->m[1][1] - q) * (m->m[1][1] - q) +
                      (m->m[2][2] - q) * (m->m[2][2] - q) + 2.0 * p1;
    const double p = sqrt(p2 / 6.0);
    CadMat3 b = *m;
    for (int i = 0; i < 3; ++i) b.m[i][i] -= q;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) b.m[i][j] /= p;
    }
    const double r = cad_clamp(cad_mat3_determinant(&b) * 0.5, -1.0, 1.0);
    const double phi = acos(r) / 3.0;
    out_sorted_three[2] = q + 2.0 * p * cos(phi);
    out_sorted_three[0] = q + 2.0 * p * cos(phi + 2.0 * CAD_PI / 3.0);
    out_sorted_three[1] = 3.0 * q - out_sorted_three[0] - out_sorted_three[2];
    sort_like_std(out_sorted_three, 3, sizeof(double), double_less, NULL);
}

bool cad_compute_mass_properties(const CadMassFace *faces, size_t count, CadMassProperties *out,
                                 const CadMassOptions *options) {
    Accumulator accumulator = {0.0, 0.0, {0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}};
    CadVec3s ders = {NULL, 0, 0};
    for (size_t i = 0; i < count; ++i) {
        if (faces[i].surface == NULL) {
            array_free(&ders);
            return false;
        }
        accumulate_face(&faces[i], options, &accumulator, &ders);
    }
    array_free(&ders);

    out->density = options->density;
    out->volume = accumulator.volume;
    out->area = accumulator.area;
    out->mass = accumulator.volume * options->density;
    if (fabs(accumulator.volume) > 1e-300) {
        out->centroid = cad_v3_div(accumulator.first, accumulator.volume);
    } else {
        out->centroid = cad_v3(0.0, 0.0, 0.0);
    }

    // Inertia about the origin, from the second moments. The diagonal
    // terms pair up the two coordinates *other* than the axis; the
    // off-diagonal products carry a minus sign by the standard definition.
    const double ixx = accumulator.second_square.y + accumulator.second_square.z;
    const double iyy = accumulator.second_square.x + accumulator.second_square.z;
    const double izz = accumulator.second_square.x + accumulator.second_square.y;
    CadMat3 origin = cad_mat3_zero();
    origin.m[0][0] = ixx * options->density;
    origin.m[1][1] = iyy * options->density;
    origin.m[2][2] = izz * options->density;
    origin.m[0][1] = origin.m[1][0] = -accumulator.second_cross.x * options->density;
    origin.m[1][2] = origin.m[2][1] = -accumulator.second_cross.y * options->density;
    origin.m[0][2] = origin.m[2][0] = -accumulator.second_cross.z * options->density;
    out->inertia_origin = origin;

    // Parallel axis theorem, shifting to the centroid.
    const double mass = out->mass;
    const CadVec3 c = out->centroid;
    CadMat3 centroidal = origin;
    centroidal.m[0][0] -= mass * (c.y * c.y + c.z * c.z);
    centroidal.m[1][1] -= mass * (c.x * c.x + c.z * c.z);
    centroidal.m[2][2] -= mass * (c.x * c.x + c.y * c.y);
    centroidal.m[0][1] += mass * c.x * c.y;
    centroidal.m[1][0] += mass * c.x * c.y;
    centroidal.m[1][2] += mass * c.y * c.z;
    centroidal.m[2][1] += mass * c.y * c.z;
    centroidal.m[0][2] += mass * c.x * c.z;
    centroidal.m[2][0] += mass * c.x * c.z;
    out->inertia_centroid = centroidal;
    return true;
}

double cad_compute_area(const CadMassFace *faces, size_t count, const CadMassOptions *options) {
    Accumulator accumulator = {0.0, 0.0, {0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}};
    CadVec3s ders = {NULL, 0, 0};
    for (size_t i = 0; i < count; ++i) {
        if (faces[i].surface == NULL) continue;
        accumulate_face(&faces[i], options, &accumulator, &ders);
    }
    array_free(&ders);
    return accumulator.area;
}
