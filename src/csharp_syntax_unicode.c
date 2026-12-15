// mep's C# syntax facts: a translation of Roslyn's SyntaxFacts -- Syntax/SyntaxKindFacts.cs (in its order),
// then Parser/CharacterInfo.cs, Core's UnicodeCharacterUtilities.cs, and the green-token helpers of
// Syntax/SyntaxFacts.cs -- plus .NET's char.GetUnicodeCategory from a generated table.
//
// Roslyn is MIT-licensed: Copyright (c) .NET Foundation and Contributors
// (https://github.com/dotnet/roslyn/blob/main/License.txt).

#include "csharp_syntax_kind_facts.h"

// ---- Parser/CharacterInfo.cs ------------------------------------------------------------------------------


/// <summary>
/// Returns true if the Unicode character is a hexadecimal digit.
/// </summary>
bool cs_fact_is_hex_digit(char16_t c)
{
    return (c >= u'0' && c <= u'9') ||
           (c >= u'A' && c <= u'F') ||
           (c >= u'a' && c <= u'f');
}

/// <summary>
/// Returns true if the Unicode character is a binary (0-1) digit.
/// </summary>
bool cs_fact_is_binary_digit(char16_t c)
{
    return (c == u'0') | (c == u'1');
}

/// <summary>
/// Returns true if the Unicode character is a decimal digit.
/// </summary>
bool cs_fact_is_dec_digit(char16_t c)
{
    return c >= u'0' && c <= u'9';
}

/// <summary>
/// Returns the value of a hexadecimal Unicode character.
/// </summary>
int cs_fact_hex_value(char16_t c)
{
    // Debug.Assert(cs_fact_is_hex_digit(c));
    return (c >= u'0' && c <= u'9') ? c - u'0' : (c & 0xdf) - u'A' + 10;
}

/// <summary>
/// Returns the value of a binary Unicode character.
/// </summary>
int cs_fact_binary_value(char16_t c)
{
    // Debug.Assert(cs_fact_is_binary_digit(c));
    return c - u'0';
}

/// <summary>
/// Returns the value of a decimal Unicode character.
/// </summary>
int cs_fact_dec_value(char16_t c)
{
    // Debug.Assert(cs_fact_is_dec_digit(c));
    return c - u'0';
}

// UnicodeCategory numbering (System.Globalization.UnicodeCategory), as GetUnicodeCategory returns it.
enum UnicodeCategory {
    UppercaseLetter = 0,
    LowercaseLetter = 1,
    TitlecaseLetter = 2,
    ModifierLetter = 3,
    OtherLetter = 4,
    NonSpacingMark = 5,
    SpacingCombiningMark = 6,
    EnclosingMark = 7,
    DecimalDigitNumber = 8,
    LetterNumber = 9,
    OtherNumber = 10,
    SpaceSeparator = 11,
    LineSeparator = 12,
    ParagraphSeparator = 13,
    Control = 14,
    Format = 15,
    Surrogate = 16,
    PrivateUse = 17,
    ConnectorPunctuation = 18,
};

/// <summary>
/// Returns true if the Unicode character represents a whitespace.
/// </summary>
bool cs_fact_is_whitespace(char16_t ch)
{
    // whitespace:
    //   Any character with Unicode class Zs
    //   Horizontal tab character (U+0009)
    //   Vertical tab character (U+000B)
    //   Form feed character (U+000C)

    // Space and no-break space are the only space separators (Zs) in ASCII range

    return ch == u' '
        || ch == u'\t'
        || ch == u'\v'
        || ch == u'\f'
        || ch == u' ' // NO-BREAK SPACE
        // The native compiler recognized both the byte-order marker '﻿' and ^Z '\u001A' as whitespace
        // (see CharacterInfo.cs).
        || ch == u'﻿'
        || ch == 0x1A
        || (ch > 255 && cs_fact_unicode_category(ch) == SpaceSeparator);
}

/// <summary>
/// Returns true if the Unicode character is a newline character.
/// </summary>
bool cs_fact_is_new_line(char16_t ch)
{
    // new-line-character:
    //   Carriage return character (U+000D)
    //   Line feed character (U+000A)
    //   Next line character (U+0085)
    //   Line separator character (U+2028)
    //   Paragraph separator character (U+2029)

    return ch == u'\r'
        || ch == u'\n'
        || ch == 0x85
        || ch == u' '
        || ch == u' ';
}

/// <summary>
/// Returns true if the two Unicode characters are a CR LF pair (Roslyn's SyntaxFacts.IsNewLine(char, char),
/// in the Workspaces/Core utilities; used by the lexer's trivia scanning).
/// </summary>
bool cs_fact_is_new_line_pair(char16_t ch1, char16_t ch2)
{
    return ch1 == u'\r' && ch2 == u'\n';
}

/// <summary>
/// Returns true if the Unicode character can be the starting character of a C# identifier.
/// </summary>
bool cs_fact_is_identifier_start_character(char16_t ch)
{
    // UnicodeCharacterUtilities.IsIdentifierStartCharacter:
    // identifier-start-character:
    //   letter-character
    //   _ (the underscore character U+005F)

    if (ch < u'a') // 'a'
    {
        if (ch < u'A') // 'A'
        {
            return false;
        }

        return ch <= u'Z'  // 'Z'
            || ch == u'_'; // '_'
    }

    if (ch <= u'z') // 'z'
    {
        return true;
    }

    if (ch <= 0x7F) // max ASCII
    {
        return false;
    }

    return cs_fact_is_letter_char(cs_fact_unicode_category(ch));
}

/// <summary>
/// Returns true if the Unicode character can be a part of a C# identifier.
/// </summary>
bool cs_fact_is_identifier_part_character(char16_t ch)
{
    // UnicodeCharacterUtilities.IsIdentifierPartCharacter:
    // identifier-part-character:
    //   letter-character
    //   decimal-digit-character
    //   connecting-character
    //   combining-character
    //   formatting-character

    if (ch < u'a') // 'a'
    {
        if (ch < u'A') // 'A'
        {
            return ch >= u'0'  // '0'
                && ch <= u'9'; // '9'
        }

        return ch <= u'Z'  // 'Z'
            || ch == u'_'; // '_'
    }

    if (ch <= u'z') // 'z'
    {
        return true;
    }

    if (ch <= 0x7F) // max ASCII
    {
        return false;
    }

    int cat = cs_fact_unicode_category(ch);
    return cs_fact_is_letter_char(cat)
        || cs_fact_is_decimal_digit_char(cat)
        || cs_fact_is_connecting_char(cat)
        || cs_fact_is_combining_char(cat)
        || cs_fact_is_formatting_char_category(cat);
}

/// <summary>
/// Check that the name is a valid identifier.
/// </summary>
bool cs_fact_is_valid_identifier(const char16_t* name, size_t length)
{
    // UnicodeCharacterUtilities.IsValidIdentifier (null and empty are both "empty" here).
    if (!length)
    {
        return false;
    }

    if (!cs_fact_is_identifier_start_character(name[0]))
    {
        return false;
    }

    size_t nameLength = length;
    for (size_t i = 1; i < nameLength; i++) //NB: start at 1
    {
        if (!cs_fact_is_identifier_part_character(name[i]))
        {
            return false;
        }
    }

    return true;
}

/// <summary>
/// Spec section 2.4.2 says that identifiers are compared without regard
/// to leading "@" characters or unicode formatting characters.
/// </summary>
bool cs_fact_contains_dropped_identifier_characters(const char16_t* name, size_t length)
{
    if (!length)
    {
        return false;
    }
    if (name[0] == u'@')
    {
        return true;
    }

    size_t nameLength = length;
    for (size_t i = 0; i < nameLength; i++)
    {
        if (cs_fact_is_formatting_char(name[i]))
        {
            return true;
        }
    }

    return false;
}

bool cs_fact_is_non_ascii_quotation_mark(char16_t ch)
{
    // CONSIDER: There are others:
    // http://en.wikipedia.org/wiki/Quotation_mark_glyphs#Quotation_marks_in_Unicode
    switch (ch)
    {
        case u'‘': //LEFT SINGLE QUOTATION MARK
        case u'’': //RIGHT SINGLE QUOTATION MARK
            return true;
        case u'“': //LEFT DOUBLE QUOTATION MARK
        case u'”': //RIGHT DOUBLE QUOTATION MARK
            return true;
        default:
            return false;
    }
}

// ---- Core's UnicodeCharacterUtilities.cs (the category tests; private there, public here) -----------------

bool cs_fact_is_letter_char(int cat)
{
    // letter-character:
    //   A Unicode character of classes Lu, Ll, Lt, Lm, Lo, or Nl
    //   A Unicode-escape-sequence representing a character of classes Lu, Ll, Lt, Lm, Lo, or Nl

    switch (cat)
    {
        case UppercaseLetter:
        case LowercaseLetter:
        case TitlecaseLetter:
        case ModifierLetter:
        case OtherLetter:
        case LetterNumber:
            return true;
        default:
            break;
    }

    return false;
}

bool cs_fact_is_combining_char(int cat)
{
    // combining-character:
    //   A Unicode character of classes Mn or Mc
    //   A Unicode-escape-sequence representing a character of classes Mn or Mc

    switch (cat)
    {
        case NonSpacingMark:
        case SpacingCombiningMark:
            return true;
        default:
            break;
    }

    return false;
}

bool cs_fact_is_decimal_digit_char(int cat)
{
    // decimal-digit-character:
    //   A Unicode character of the class Nd
    //   A unicode-escape-sequence representing a character of the class Nd

    return cat == DecimalDigitNumber;
}

bool cs_fact_is_connecting_char(int cat)
{
    // connecting-character:
    //   A Unicode character of the class Pc
    //   A unicode-escape-sequence representing a character of the class Pc

    return cat == ConnectorPunctuation;
}

/// <summary>
/// Returns true if the Unicode character is a formatting character (Unicode class Cf).
/// </summary>
bool cs_fact_is_formatting_char(char16_t ch)
{
    // There are no FormattingChars in ASCII range

    return ch > 127 && cs_fact_is_formatting_char_category(cs_fact_unicode_category(ch));
}

/// <summary>
/// Returns true if the Unicode character is a formatting character (Unicode class Cf).
/// </summary>
bool cs_fact_is_formatting_char_category(int cat)
{
    // formatting-character:
    //   A Unicode character of the class Cf
    //   A unicode-escape-sequence representing a character of the class Cf

    return cat == Format;
}

/* The generated ranges cover the UTF-16 code-unit range without gaps. */
static const struct {
    char16_t first;
    char16_t last;
    uint8_t category;
} unicode_ranges[] = {
#include "csharp_unicode.inc"
};

int cs_fact_unicode_category(char16_t ch) {
    size_t left = 0;
    size_t right = sizeof(unicode_ranges) / sizeof(unicode_ranges[0]);
    while (left + 1 < right) {
        const size_t middle = left + (right - left) / 2;
        if (unicode_ranges[middle].first <= ch) left = middle;
        else right = middle;
    }
    return unicode_ranges[left].category;
}
