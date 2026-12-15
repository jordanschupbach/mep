#include "nim_format.h"

NimFormatOptions nim_format_defaults(void) {
    return (NimFormatOptions){.width = 100, .indent = 4};
}

NimFormatResult nim_format(StrView source, NimFormatOptions options) {
    (void)options;
    return (NimFormatResult){.ok = true, .text = source};
}
