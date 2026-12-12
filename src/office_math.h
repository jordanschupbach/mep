#ifndef MEP_OFFICE_MATH_H
#define MEP_OFFICE_MATH_H

// Office documents' maths read back as TeX: Word's and PowerPoint's OMML
// (<m:oMath>, <m:oMathPara>) and OpenDocument's MathML (a formula object's
// <math>). Both describe maths as structure; mep writes and typesets TeX.
// A MathML <semantics> with a TeX annotation (what mep's own exports
// write) gives that TeX back as it was.

#include "base/str.h"
#include "xml_doc.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief An OMML element (<m:oMath>, or any piece of one) as TeX, trimmed; the caller frees it. */
Str office_omml_to_tex(const XmlNode *n);
/** @brief A MathML element (<math>, or any piece of one) as TeX, trimmed; the caller frees it. */
Str office_mathml_to_tex(const XmlNode *n);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string>

#include "base/cxx_shim.h"

namespace officemath {

inline std::string OmmlToTex(const xml::xml_node &n) {
    Str s = office_omml_to_tex(n.c_node());
    return mepc::take_std(s);
}
inline std::string MathmlToTex(const xml::xml_node &n) {
    Str s = office_mathml_to_tex(n.c_node());
    return mepc::take_std(s);
}

}  // namespace officemath
#endif

#endif  // MEP_OFFICE_MATH_H
