// Hand-written fields of struct TexEngine, #included inside the generated
// struct body (src/tex/gen/tex_gen.h): what the engine keeps beside
// tex.web's own globals -- the caller's options and resolver, the strings
// the C makes for help lines, e-TeX's mark classes, pdfTeX's state. The
// routines that use them are declared in tex_engine_routines.h.
// Deliberately no include guard: it is part of a struct.

TexEngineOptions opt;
TexResolver *resolver;        // not owned
// tex_etex.c: the pool strings tex_pool_string made, by text (int32_t)
StrMap pool_string_cache_;
// Mark classes 1..32767 (\marks): top, first, bot, split first, split bot
// for each class, five per class, made on first use.
TexInt32Array class_marks_;
int32_t max_mark_class_;
// pdfTeX (tex_pdf.c, tex_pdf_out.c)
TexPdfState pdf_;
