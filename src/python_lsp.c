#include "python_lsp.h"

void python_lsp_document_init(PythonLspDocument *document, PythonLspSource source) {
    *document = (PythonLspDocument){.source = source, .parse = python_parse(source.lines, source.count)};
    python_lsp_analyze(&document->analysis, source, document->parse.module);
}

void python_lsp_document_free(PythonLspDocument *document) {
    python_lsp_analysis_free(&document->analysis);
    python_parse_result_free(&document->parse);
    *document = (PythonLspDocument){0};
}
