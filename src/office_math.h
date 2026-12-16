#ifndef MEP_OFFICE_MATH_H
#define MEP_OFFICE_MATH_H

// Office documents' maths read back as TeX: Word's and PowerPoint's OMML
// (<m:oMath>, <m:oMathPara>) and OpenDocument's MathML (a formula object's
// <math>). Both describe maths as structure; mep writes and typesets TeX.
// A MathML <semantics> with a TeX annotation (what mep's own exports
// write) gives that TeX back as it was.

#include "base/str.h"
#include "xml_doc.h"

/** @brief An OMML element (<m:oMath>, or any piece of one) as TeX, trimmed; the caller frees it. */
Str office_omml_to_tex(const XmlNode *n);
/** @brief A MathML element (<math>, or any piece of one) as TeX, trimmed; the caller frees it. */
Str office_mathml_to_tex(const XmlNode *n);

#endif  // MEP_OFFICE_MATH_H
