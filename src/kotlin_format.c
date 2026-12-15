#include "kotlin_format.h"

KotlinFormatResult kotlin_format(StrView source, const KotlinFormatOptions *options) {
    (void)options;
    return (KotlinFormatResult){.ok = true, .text = str_from(source)};
}

void kotlin_format_free(KotlinFormatResult *result) {
    str_free(&result->text);
    str_free(&result->error);
    *result = (KotlinFormatResult){0};
}
