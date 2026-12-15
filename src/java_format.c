#include "java_format.h"

JavaFormatResult java_format(StrView source, const JavaFormatOptions *options) {
    (void)options;
    return (JavaFormatResult){.ok = true, .text = str_from(source)};
}

void java_format_free(JavaFormatResult *result) {
    str_free(&result->text);
    str_free(&result->error);
    *result = (JavaFormatResult){0};
}
