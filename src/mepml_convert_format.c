#include "mepml_convert_format.h"

typedef struct FormatInfo {
    const char *extension;
    const char *alias;
    bool can_import;
} FormatInfo;

static const FormatInfo formats[MEPML_CONVERT_UNKNOWN] = {
    [MEPML_CONVERT_MEPML] = {"mepml", NULL, false},
    [MEPML_CONVERT_HTML] = {"html", "htm", true},
    [MEPML_CONVERT_MARKDOWN] = {"md", "markdown", true},
    [MEPML_CONVERT_ORG] = {"org", NULL, true},
    [MEPML_CONVERT_RTF] = {"rtf", NULL, true},
    [MEPML_CONVERT_DOCX] = {"docx", "word", true},
    [MEPML_CONVERT_ODT] = {"odt", NULL, true},
    [MEPML_CONVERT_LATEX] = {"tex", "latex", false},
    [MEPML_CONVERT_PDF] = {"pdf", NULL, false},
    [MEPML_CONVERT_TEXT] = {"txt", "text", true},
    [MEPML_CONVERT_PPTX] = {"pptx", "powerpoint", false},
    [MEPML_CONVERT_ODP] = {"odp", "impress", false},
};

MepmlConvertFormat mepml_convert_format_from_name(StrView name) {
    for (size_t i = 0; i < sizeof(formats) / sizeof(formats[0]); ++i) {
        if (sv_eq_ignore_ascii_case(name, sv_from_cstr(formats[i].extension)) ||
            (formats[i].alias && sv_eq_ignore_ascii_case(name, sv_from_cstr(formats[i].alias))))
            return (MepmlConvertFormat)i;
    }
    return MEPML_CONVERT_UNKNOWN;
}

MepmlConvertFormat mepml_convert_format_from_path(StrView path) {
    // Include dotfiles and interpret '/' the same on every platform.
    const size_t dot = sv_rfind_char(path, '.');
    const size_t slash = sv_rfind_char(path, '/');
    if (dot == SV_NPOS || (slash != SV_NPOS && dot < slash)) return MEPML_CONVERT_UNKNOWN;
    return mepml_convert_format_from_name(sv_sub(path, dot + 1, path.len - dot - 1));
}

const char *mepml_convert_format_extension(MepmlConvertFormat format) {
    return (unsigned)format < MEPML_CONVERT_UNKNOWN ? formats[format].extension : "";
}

bool mepml_convert_can_import(MepmlConvertFormat format) {
    return (unsigned)format < MEPML_CONVERT_UNKNOWN && formats[format].can_import;
}

bool mepml_convert_can_export(MepmlConvertFormat format) {
    return format != MEPML_CONVERT_UNKNOWN && format != MEPML_CONVERT_MEPML;
}

MepmlExportTags mepml_convert_export_tags(MepmlConvertFormat f, bool presentation, bool beamer) {
    const bool deck = beamer || presentation;
    switch (f) {
        case MEPML_CONVERT_HTML:
            return presentation && !beamer ? (MepmlExportTags){{"html", "slides"}, 2}
                                           : (MepmlExportTags){{"html"}, 1};
        case MEPML_CONVERT_LATEX:
            return deck ? (MepmlExportTags){{"beamer", "tex", "latex", "slides"}, 4}
                        : (MepmlExportTags){{"tex", "latex"}, 2};
        case MEPML_CONVERT_PDF:
            return deck ? (MepmlExportTags){{"pdf", "beamer", "tex", "latex", "slides"}, 5}
                        : (MepmlExportTags){{"pdf", "tex", "latex"}, 3};
        case MEPML_CONVERT_MARKDOWN: return (MepmlExportTags){{"md", "markdown"}, 2};
        case MEPML_CONVERT_ORG: return (MepmlExportTags){{"org"}, 1};
        case MEPML_CONVERT_RTF: return (MepmlExportTags){{"rtf"}, 1};
        case MEPML_CONVERT_DOCX: return (MepmlExportTags){{"docx", "word", "office"}, 3};
        case MEPML_CONVERT_ODT: return (MepmlExportTags){{"odt", "office"}, 2};
        case MEPML_CONVERT_TEXT: return (MepmlExportTags){{"txt", "text"}, 2};
        case MEPML_CONVERT_PPTX: return (MepmlExportTags){{"pptx", "powerpoint", "office", "slides"}, 4};
        case MEPML_CONVERT_ODP: return (MepmlExportTags){{"odp", "impress", "office", "slides"}, 4};
        case MEPML_CONVERT_MEPML:
        case MEPML_CONVERT_UNKNOWN: break;
    }
    return (MepmlExportTags){0};
}
