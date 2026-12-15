#ifndef MEP_MEPML_CONVERT_FORMAT_H
#define MEP_MEPML_CONVERT_FORMAT_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum MepmlConvertFormat {
    MEPML_CONVERT_MEPML,
    MEPML_CONVERT_HTML,
    MEPML_CONVERT_MARKDOWN,
    MEPML_CONVERT_ORG,
    MEPML_CONVERT_RTF,
    MEPML_CONVERT_DOCX,
    MEPML_CONVERT_ODT,
    MEPML_CONVERT_LATEX,
    MEPML_CONVERT_PDF,
    MEPML_CONVERT_TEXT,
    MEPML_CONVERT_PPTX,
    MEPML_CONVERT_ODP,
    MEPML_CONVERT_UNKNOWN
} MepmlConvertFormat;

MepmlConvertFormat mepml_convert_format_from_name(StrView name);
MepmlConvertFormat mepml_convert_format_from_path(StrView path);
const char *mepml_convert_format_extension(MepmlConvertFormat format);
bool mepml_convert_can_import(MepmlConvertFormat format);
bool mepml_convert_can_export(MepmlConvertFormat format);

typedef struct MepmlExportTags {
    const char *items[5];
    size_t count;
} MepmlExportTags;

MepmlExportTags mepml_convert_export_tags(MepmlConvertFormat format, bool presentation, bool beamer);

// The string operations append to out.
struct MepmlDocument;
void mepml_convert_append_notice(MepmlConvertFormat format, const struct MepmlDocument *doc,
                                 StrView source, StrView text, Str *out);
bool mepml_convert_is_notice(StrView line);
void mepml_convert_strip_notice(StrView text, Str *out);

#ifdef __cplusplus
}
#endif

#endif
