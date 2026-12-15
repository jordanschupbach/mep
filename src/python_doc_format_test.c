#include "python_doc_format.h"

#include <stdio.h>
#include <stdlib.h>

static void Check(bool condition, const char *expr, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at line %d\n", expr, line);
    abort();
}
#define CHECK(condition) Check((condition), #condition, __LINE__)

static bool Has(Str text, const char *part) {
    return sv_find(str_view(&text), sv_from_cstr(part), 0) != SV_NPOS;
}

static void Fits(Str text, int width) {
    int col = 0;
    for (size_t i = 0; i < text.len; ++i) {
        char c = text.ptr[i];
        if (c == '\n') {
            CHECK(col <= width);
            col = 0;
        } else if (((unsigned char)c & 0xc0) != 0x80) {
            ++col;
        }
    }
    CHECK(col <= width);
}

static Str Format(const char *text, int width) {
    Str out = python_doc_format(sv_from_cstr(text), width);
    Str repeated = python_doc_format(str_view(&out), width);
    CHECK(sv_eq(str_view(&repeated), str_view(&out)));
    str_free(&repeated);
    return out;
}

static void CheckOutput(const char *text, int width, const char *expected) {
    Str result = python_doc_format(sv_from_cstr(text), width);
    CHECK(sv_eq_cstr(str_view(&result), expected));
    str_free(&result);
}

int main(void) {
    Str text = Format("A paragraph that was broken\ninto short source lines should flow naturally across the help window.\n\nAnother paragraph stays separate.", 36);
    CHECK(Has(text, "broken into"));
    CHECK(Has(text, "\n\nAnother paragraph"));
    Fits(text, 36);

    str_free(&text);
    text = Format("Items:\n- The first item has enough text to wrap across several lines and retain its hanging indentation.\n  Its source continuation joins the same item.\n  - A nested bullet also wraps and stays under the parent item correctly.\n- A second item remains separate.\n\n10. A numbered item uses an indentation matching the marker on each continuation.\n11. Another item.", 36);
    CHECK(Has(text, "\n  wrap") || Has(text, "\n  text"));
    CHECK(Has(text, "\n  - A nested bullet"));
    CHECK(Has(text, "\n    under") || Has(text, "\n    stays"));
    CHECK(Has(text, "\n- A second item"));
    CHECK(Has(text, "\n    matching") || Has(text, "\n    indentation"));
    Fits(text, 36);

    str_free(&text);
    text = Format("Parameters\n----------\nvalues : array_like\n    Values supplied to the calculation. This description is indented under its parameter name and wraps independently.\naxis : int, optional\n    Axis over which to calculate.\n\nReturns\n-------\nndarray\n    The computed values remain indented beneath the return type.", 36);
    CHECK(Has(text, "Parameters\n----------\nvalues : array_like\n    Values"));
    CHECK(Has(text, "\naxis : int, optional\n    Axis"));
    CHECK(Has(text, "Returns\n-------\nndarray\n    The"));
    Fits(text, 36);

    str_free(&text);
    text = Format("Args:\n    value (int): A long parameter description that should wrap with the Google continuation indentation.\n    other (str): Another parameter.\n\n:param value: This reST parameter description also uses a hanging indent and keeps the next field separate.\n:returns: The result of the operation.", 36);
    CHECK(Has(text, "    value (int): A long"));
    CHECK(Has(text, "\n        description") || Has(text, "\n        parameter"));
    CHECK(Has(text, "\n    other (str):"));
    CHECK(Has(text, "\n    description also") || Has(text, "\n    parameter description"));
    CHECK(Has(text, "\n:returns:"));
    Fits(text, 36);

#define CODE "```python\nvalues = [1, 2, 3, 4, 5, 6, 7, 8, 9, 10]\n\nif values:\n    print(values)\n```"
    str_free(&text);
    text = Format("An example.\n\n"
        CODE
        "\n\nMore explanatory text that wraps as prose after the example.", 30);
    CHECK(Has(text, CODE));
#undef CODE
#define DOCTEST ">>> values = [1, 2, 3, 4, 5, 6, 7, 8, 9]\n>>> for value in values:\n...     print(value)\n[1, 2, 3, 4, 5, 6, 7, 8, 9]"
    str_free(&text);
    text = Format("Examples\n--------\n"
        DOCTEST
        "\n\nThis prose wraps after the doctest.", 30);
    CHECK(Has(text, DOCTEST));
#undef DOCTEST
#define LITERAL "    if ready:\n        print('A long literal line that must stay intact')\n\n\n    print('done')"
    str_free(&text);
    text = Format("Use this example::\n\n"
        LITERAL
        "\n\nBack to ordinary prose after the literal block.", 30);
    CHECK(Has(text, LITERAL));
#undef LITERAL
#define DIRECTIVE ".. code-block:: python\n\n    first = 1\n    second = 2\n    print(first, second)"
    str_free(&text);
    text = Format("A code directive.\n\n"
        DIRECTIVE
        "\n\nProse resumes after the directive.", 30);
    CHECK(Has(text, DIRECTIVE));
#undef DIRECTIVE
#define EXAMPLE_CODE "import math\nvalues = [1, 2, 3]\nprint(values)\nprint(math.pi)"
    str_free(&text);
    text = Format("Examples\n--------\n"
        EXAMPLE_CODE
        "\n\nExplanatory prose after the code.", 30);
    CHECK(Has(text, EXAMPLE_CODE));
#undef EXAMPLE_CODE

    str_free(&text);
    text = Format("def calculate(first: int, values=(1, 2), label='one,two', enabled=True) -> str\n\nCalculate something.", 36);
    CHECK(Has(text, "def calculate(\n    first: int,"));
    CHECK(Has(text, "    values=(1, 2),\n    label='one,two',"));
    CHECK(Has(text, ") -> str\n\nCalculate"));
    Fits(text, 36);

    str_free(&text);
    text = Format("# A heading\n\n- [x] A checked item that needs more than one line and must align beneath its text.\n\n> A quoted paragraph that is long enough to need several continuation lines in the same quote.\n\n| Column | Value |\n| ------ | ----- |\n| x      | 42    |", 36);
    CHECK(Has(text, "\n      than") || Has(text, "\n      more"));
    CHECK(Has(text, "\n> "));
    CHECK(Has(text, "| Column | Value |\n| ------ | ----- |\n| x      | 42    |"));
    Fits(text, 36);

    str_free(&text);
    text = Format("Résumé café naïve — Unicode words must be counted in characters and remain valid after wrapping.\n\nhttps://example.invalid/an/extremely/long/identifier/without/spaces", 20);
    CHECK(Has(text, "Résumé café naïve —"));
    Fits(text, 20);
    CheckOutput("\r\n\r\n", 72, "");
    CheckOutput("", 72, "");
    CheckOutput("one two three", 0, "one two\nthree");
    CHECK(python_doc_columns(72, 0, 0.0f) == 72);
    CHECK(python_doc_columns(72, 1600, 12.0f) == 72);
    CHECK(python_doc_columns(72, 600, 12.0f) == 45);
    CHECK(python_doc_columns(40, 1600, 12.0f) == 40);
    CHECK(python_doc_columns(72, 800, 24.0f) == 30);
    str_free(&text);
    puts("Python doc formatting checks passed");
}
