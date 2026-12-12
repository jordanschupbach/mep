#ifndef MEP_FEM_PLASTIC_H
#define MEP_FEM_PLASTIC_H

#include "fem_study.h"

#include <stdbool.h>

#include "base/str.h"

// Material nonlinearity (plans/CAD_FEM_PLAN.md Part I.7).
//
// J2 plasticity: a metal yields when the *deviatoric* stress reaches a
// limit, and is unaffected by pressure -- squeeze steel from every side
// and it does not yield, which is why a von Mises stress ignores the
// hydrostatic part.
//
// RADIAL RETURN, AND WHY IT IS EXACT RATHER THAN A SCHEME. Take an
// elastic trial step, and if it lands outside the yield surface, pull it
// back. For J2 with isotropic elasticity the pull-back direction is
// exactly radial in deviatoric space -- the trial deviator and the final
// deviator are parallel -- so the correction is one scalar and the
// "iteration" is a single equation. That is a property of the yield
// surface being a cylinder about the hydrostatic axis, not an
// approximation, and it is why J2 is the plasticity model everybody
// implements first.
//
// TWO HARDENING RULES, AND THEY ARE NOT INTERCHANGEABLE. Isotropic
// hardening grows the yield surface, so a bar pulled past yield and then
// pushed needs the *raised* stress to yield again. Kinematic hardening
// moves the surface instead, so the elastic range stays 2*sigma_y wide and
// the bar yields in compression *earlier* than it first did in tension --
// the Bauschinger effect, which is what real metals do and what decides
// the life of anything cycled.
//
// AND THE CONSISTENT ALGORITHMIC TANGENT. The obvious tangent is the
// continuum elastoplastic modulus, which is the derivative of the
// *constitutive law*. What Newton needs is the derivative of the
// *algorithm* -- of the stress the return map actually returns, given the
// strain it was actually handed. They differ by a term in the step size,
// and using the wrong one costs Newton its quadratic convergence: it
// still converges, linearly, which looks like a hard problem rather than
// a wrong derivative. This is the classic way plasticity is got wrong and
// the tests measure the difference rather than asserting it.
#ifdef __cplusplus
extern "C" {
#endif

// fem_j2_material_init gives HEAD's "steel"; fem_j2_material_free releases
// the name. Nothing below reads the name.
typedef struct FemJ2Material {
    Str name;
    double youngs_modulus;  // 210e9
    double poissons_ratio;  // 0.3
    // The stress at which it first yields.
    double yield_stress;  // 250e6
    // Linear hardening, split between the two rules: the surface grows by
    // `isotropic_modulus` per unit plastic strain and moves by
    // `kinematic_modulus`. Setting one to zero gives the pure other.
    double isotropic_modulus;  // 2e9
    double kinematic_modulus;  // 0
} FemJ2Material;

void fem_j2_material_init(FemJ2Material *m);
void fem_j2_material_free(FemJ2Material *m);
double fem_j2_shear_modulus(const FemJ2Material *m);
double fem_j2_bulk_modulus(const FemJ2Material *m);

// What a point remembers between steps. A plastic material has no
// stress-strain curve, only a stress-strain *history*, and this is it.
// Zero-initialised is the virgin state.
typedef struct FemPlasticState {
    // Voigt, with engineering shear -- the same convention the strain
    // arrives in.
    double plastic_strain[6];
    // Where the yield surface has moved to, for kinematic hardening.
    double back_stress[6];
    // The accumulated equivalent plastic strain, which only ever grows and
    // is what isotropic hardening is a function of.
    double accumulated;
} FemPlasticState;

// The return map: given a total strain, update the state and give back the
// stress and the tangent.
//
// `consistent` chooses which tangent: the algorithmic one, or the
// continuum elastoplastic modulus. The option exists so that the cost of
// getting it wrong can be measured rather than described.
void fem_radial_return(const FemJ2Material *material, const double strain[6], FemPlasticState *state,
                       double out_stress[6], double out_tangent[6][6], bool consistent);

// The equivalent (von Mises) stress of a Voigt tensor.
double fem_equivalent_stress(const double stress[6]);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string>

namespace fem {

struct J2Material {
    std::string name = "steel";
    double youngs_modulus = 210e9;
    double poissons_ratio = 0.3;
    double yield_stress = 250e6;
    double isotropic_modulus = 2e9;
    double kinematic_modulus = 0.0;

    // A C view without the name, which the C side never reads: the return
    // map runs at every integration point, and copying a string there for
    // nothing would be the most expensive thing it did.
    FemJ2Material View() const {
        return FemJ2Material{STR_INIT, youngs_modulus, poissons_ratio, yield_stress, isotropic_modulus,
                             kinematic_modulus};
    }
    double ShearModulus() const {
        const FemJ2Material v = View();
        return fem_j2_shear_modulus(&v);
    }
    double BulkModulus() const {
        const FemJ2Material v = View();
        return fem_j2_bulk_modulus(&v);
    }
};

struct PlasticState {
    double plastic_strain[6] = {0, 0, 0, 0, 0, 0};
    double back_stress[6] = {0, 0, 0, 0, 0, 0};
    double accumulated = 0.0;
};
static_assert(sizeof(PlasticState) == sizeof(FemPlasticState), "fem::PlasticState must match");

inline void RadialReturn(const J2Material &material, const double strain[6], PlasticState *state,
                         double out_stress[6], double out_tangent[6][6], bool consistent = true) {
    const FemJ2Material m = material.View();
    fem_radial_return(&m, strain, reinterpret_cast<FemPlasticState *>(state), out_stress, out_tangent, consistent);
}

inline double EquivalentStress(const double stress[6]) { return fem_equivalent_stress(stress); }

}  // namespace fem
#endif

#endif
