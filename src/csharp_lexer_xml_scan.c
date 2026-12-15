#include "csharp_lexer_cursor.h"

#include <string.h>

// Roslyn's XmlCharType (Microsoft.CodeAnalysis.XmlCharType, XML 1.0 4th edition name characters):
// IsStartNCNameCharXml4e / IsNCNameCharXml4e, as ranges extracted from the .NET 10 SDK's Microsoft.CodeAnalysis.dll
// by calling the two methods for every UTF-16 unit.
typedef struct {
    char16_t first;
    char16_t last;
} XmlCharRange;

static const XmlCharRange kStartNCNameCharXml4e[] = {
    {0x0041, 0x005A}, {0x005F, 0x005F}, {0x0061, 0x007A}, {0x00C0, 0x00D6}, {0x00D8, 0x00F6}, {0x00F8, 0x0131},
    {0x0134, 0x013E}, {0x0141, 0x0148}, {0x014A, 0x017E}, {0x0180, 0x01C3}, {0x01CD, 0x01F0}, {0x01F4, 0x01F5},
    {0x01FA, 0x0217}, {0x0250, 0x02A8}, {0x02BB, 0x02C1}, {0x0386, 0x0386}, {0x0388, 0x038A}, {0x038C, 0x038C},
    {0x038E, 0x03A1}, {0x03A3, 0x03CE}, {0x03D0, 0x03D6}, {0x03DA, 0x03DA}, {0x03DC, 0x03DC}, {0x03DE, 0x03DE},
    {0x03E0, 0x03E0}, {0x03E2, 0x03F3}, {0x0401, 0x040C}, {0x040E, 0x044F}, {0x0451, 0x045C}, {0x045E, 0x0481},
    {0x0490, 0x04C4}, {0x04C7, 0x04C8}, {0x04CB, 0x04CC}, {0x04D0, 0x04EB}, {0x04EE, 0x04F5}, {0x04F8, 0x04F9},
    {0x0531, 0x0556}, {0x0559, 0x0559}, {0x0561, 0x0586}, {0x05D0, 0x05EA}, {0x05F0, 0x05F2}, {0x0621, 0x063A},
    {0x0641, 0x064A}, {0x0671, 0x06B7}, {0x06BA, 0x06BE}, {0x06C0, 0x06CE}, {0x06D0, 0x06D3}, {0x06D5, 0x06D5},
    {0x06E5, 0x06E6}, {0x0905, 0x0939}, {0x093D, 0x093D}, {0x0958, 0x0961}, {0x0985, 0x098C}, {0x098F, 0x0990},
    {0x0993, 0x09A8}, {0x09AA, 0x09B0}, {0x09B2, 0x09B2}, {0x09B6, 0x09B9}, {0x09DC, 0x09DD}, {0x09DF, 0x09E1},
    {0x09F0, 0x09F1}, {0x0A05, 0x0A0A}, {0x0A0F, 0x0A10}, {0x0A13, 0x0A28}, {0x0A2A, 0x0A30}, {0x0A32, 0x0A33},
    {0x0A35, 0x0A36}, {0x0A38, 0x0A39}, {0x0A59, 0x0A5C}, {0x0A5E, 0x0A5E}, {0x0A72, 0x0A74}, {0x0A85, 0x0A8B},
    {0x0A8D, 0x0A8D}, {0x0A8F, 0x0A91}, {0x0A93, 0x0AA8}, {0x0AAA, 0x0AB0}, {0x0AB2, 0x0AB3}, {0x0AB5, 0x0AB9},
    {0x0ABD, 0x0ABD}, {0x0AE0, 0x0AE0}, {0x0B05, 0x0B0C}, {0x0B0F, 0x0B10}, {0x0B13, 0x0B28}, {0x0B2A, 0x0B30},
    {0x0B32, 0x0B33}, {0x0B36, 0x0B39}, {0x0B3D, 0x0B3D}, {0x0B5C, 0x0B5D}, {0x0B5F, 0x0B61}, {0x0B85, 0x0B8A},
    {0x0B8E, 0x0B90}, {0x0B92, 0x0B95}, {0x0B99, 0x0B9A}, {0x0B9C, 0x0B9C}, {0x0B9E, 0x0B9F}, {0x0BA3, 0x0BA4},
    {0x0BA8, 0x0BAA}, {0x0BAE, 0x0BB5}, {0x0BB7, 0x0BB9}, {0x0C05, 0x0C0C}, {0x0C0E, 0x0C10}, {0x0C12, 0x0C28},
    {0x0C2A, 0x0C33}, {0x0C35, 0x0C39}, {0x0C60, 0x0C61}, {0x0C85, 0x0C8C}, {0x0C8E, 0x0C90}, {0x0C92, 0x0CA8},
    {0x0CAA, 0x0CB3}, {0x0CB5, 0x0CB9}, {0x0CDE, 0x0CDE}, {0x0CE0, 0x0CE1}, {0x0D05, 0x0D0C}, {0x0D0E, 0x0D10},
    {0x0D12, 0x0D28}, {0x0D2A, 0x0D39}, {0x0D60, 0x0D61}, {0x0E01, 0x0E2E}, {0x0E30, 0x0E30}, {0x0E32, 0x0E33},
    {0x0E40, 0x0E45}, {0x0E81, 0x0E82}, {0x0E84, 0x0E84}, {0x0E87, 0x0E88}, {0x0E8A, 0x0E8A}, {0x0E8D, 0x0E8D},
    {0x0E94, 0x0E97}, {0x0E99, 0x0E9F}, {0x0EA1, 0x0EA3}, {0x0EA5, 0x0EA5}, {0x0EA7, 0x0EA7}, {0x0EAA, 0x0EAB},
    {0x0EAD, 0x0EAE}, {0x0EB0, 0x0EB0}, {0x0EB2, 0x0EB3}, {0x0EBD, 0x0EBD}, {0x0EC0, 0x0EC4}, {0x0F40, 0x0F47},
    {0x0F49, 0x0F69}, {0x10A0, 0x10C5}, {0x10D0, 0x10F6}, {0x1100, 0x1100}, {0x1102, 0x1103}, {0x1105, 0x1107},
    {0x1109, 0x1109}, {0x110B, 0x110C}, {0x110E, 0x1112}, {0x113C, 0x113C}, {0x113E, 0x113E}, {0x1140, 0x1140},
    {0x114C, 0x114C}, {0x114E, 0x114E}, {0x1150, 0x1150}, {0x1154, 0x1155}, {0x1159, 0x1159}, {0x115F, 0x1161},
    {0x1163, 0x1163}, {0x1165, 0x1165}, {0x1167, 0x1167}, {0x1169, 0x1169}, {0x116D, 0x116E}, {0x1172, 0x1173},
    {0x1175, 0x1175}, {0x119E, 0x119E}, {0x11A8, 0x11A8}, {0x11AB, 0x11AB}, {0x11AE, 0x11AF}, {0x11B7, 0x11B8},
    {0x11BA, 0x11BA}, {0x11BC, 0x11C2}, {0x11EB, 0x11EB}, {0x11F0, 0x11F0}, {0x11F9, 0x11F9}, {0x1E00, 0x1E9B},
    {0x1EA0, 0x1EF9}, {0x1F00, 0x1F15}, {0x1F18, 0x1F1D}, {0x1F20, 0x1F45}, {0x1F48, 0x1F4D}, {0x1F50, 0x1F57},
    {0x1F59, 0x1F59}, {0x1F5B, 0x1F5B}, {0x1F5D, 0x1F5D}, {0x1F5F, 0x1F7D}, {0x1F80, 0x1FB4}, {0x1FB6, 0x1FBC},
    {0x1FBE, 0x1FBE}, {0x1FC2, 0x1FC4}, {0x1FC6, 0x1FCC}, {0x1FD0, 0x1FD3}, {0x1FD6, 0x1FDB}, {0x1FE0, 0x1FEC},
    {0x1FF2, 0x1FF4}, {0x1FF6, 0x1FFC}, {0x2126, 0x2126}, {0x212A, 0x212B}, {0x212E, 0x212E}, {0x2180, 0x2182},
    {0x3007, 0x3007}, {0x3021, 0x3029}, {0x3041, 0x3094}, {0x30A1, 0x30FA}, {0x3105, 0x312C}, {0x4E00, 0x9FA5},
    {0xAC00, 0xD7A3},
};
static const XmlCharRange kNCNameCharXml4e[] = {
    {0x002D, 0x002E}, {0x0030, 0x0039}, {0x0041, 0x005A}, {0x005F, 0x005F}, {0x0061, 0x007A}, {0x00B7, 0x00B7},
    {0x00C0, 0x00D6}, {0x00D8, 0x00F6}, {0x00F8, 0x0131}, {0x0134, 0x013E}, {0x0141, 0x0148}, {0x014A, 0x017E},
    {0x0180, 0x01C3}, {0x01CD, 0x01F0}, {0x01F4, 0x01F5}, {0x01FA, 0x0217}, {0x0250, 0x02A8}, {0x02BB, 0x02C1},
    {0x02D0, 0x02D1}, {0x0300, 0x0345}, {0x0360, 0x0361}, {0x0386, 0x038A}, {0x038C, 0x038C}, {0x038E, 0x03A1},
    {0x03A3, 0x03CE}, {0x03D0, 0x03D6}, {0x03DA, 0x03DA}, {0x03DC, 0x03DC}, {0x03DE, 0x03DE}, {0x03E0, 0x03E0},
    {0x03E2, 0x03F3}, {0x0401, 0x040C}, {0x040E, 0x044F}, {0x0451, 0x045C}, {0x045E, 0x0481}, {0x0483, 0x0486},
    {0x0490, 0x04C4}, {0x04C7, 0x04C8}, {0x04CB, 0x04CC}, {0x04D0, 0x04EB}, {0x04EE, 0x04F5}, {0x04F8, 0x04F9},
    {0x0531, 0x0556}, {0x0559, 0x0559}, {0x0561, 0x0586}, {0x0591, 0x05A1}, {0x05A3, 0x05B9}, {0x05BB, 0x05BD},
    {0x05BF, 0x05BF}, {0x05C1, 0x05C2}, {0x05C4, 0x05C4}, {0x05D0, 0x05EA}, {0x05F0, 0x05F2}, {0x0621, 0x063A},
    {0x0640, 0x0652}, {0x0660, 0x0669}, {0x0670, 0x06B7}, {0x06BA, 0x06BE}, {0x06C0, 0x06CE}, {0x06D0, 0x06D3},
    {0x06D5, 0x06E8}, {0x06EA, 0x06ED}, {0x06F0, 0x06F9}, {0x0901, 0x0903}, {0x0905, 0x0939}, {0x093C, 0x094D},
    {0x0951, 0x0954}, {0x0958, 0x0963}, {0x0966, 0x096F}, {0x0981, 0x0983}, {0x0985, 0x098C}, {0x098F, 0x0990},
    {0x0993, 0x09A8}, {0x09AA, 0x09B0}, {0x09B2, 0x09B2}, {0x09B6, 0x09B9}, {0x09BC, 0x09BC}, {0x09BE, 0x09C4},
    {0x09C7, 0x09C8}, {0x09CB, 0x09CD}, {0x09D7, 0x09D7}, {0x09DC, 0x09DD}, {0x09DF, 0x09E3}, {0x09E6, 0x09F1},
    {0x0A02, 0x0A02}, {0x0A05, 0x0A0A}, {0x0A0F, 0x0A10}, {0x0A13, 0x0A28}, {0x0A2A, 0x0A30}, {0x0A32, 0x0A33},
    {0x0A35, 0x0A36}, {0x0A38, 0x0A39}, {0x0A3C, 0x0A3C}, {0x0A3E, 0x0A42}, {0x0A47, 0x0A48}, {0x0A4B, 0x0A4D},
    {0x0A59, 0x0A5C}, {0x0A5E, 0x0A5E}, {0x0A66, 0x0A74}, {0x0A81, 0x0A83}, {0x0A85, 0x0A8B}, {0x0A8D, 0x0A8D},
    {0x0A8F, 0x0A91}, {0x0A93, 0x0AA8}, {0x0AAA, 0x0AB0}, {0x0AB2, 0x0AB3}, {0x0AB5, 0x0AB9}, {0x0ABC, 0x0AC5},
    {0x0AC7, 0x0AC9}, {0x0ACB, 0x0ACD}, {0x0AE0, 0x0AE0}, {0x0AE6, 0x0AEF}, {0x0B01, 0x0B03}, {0x0B05, 0x0B0C},
    {0x0B0F, 0x0B10}, {0x0B13, 0x0B28}, {0x0B2A, 0x0B30}, {0x0B32, 0x0B33}, {0x0B36, 0x0B39}, {0x0B3C, 0x0B43},
    {0x0B47, 0x0B48}, {0x0B4B, 0x0B4D}, {0x0B56, 0x0B57}, {0x0B5C, 0x0B5D}, {0x0B5F, 0x0B61}, {0x0B66, 0x0B6F},
    {0x0B82, 0x0B83}, {0x0B85, 0x0B8A}, {0x0B8E, 0x0B90}, {0x0B92, 0x0B95}, {0x0B99, 0x0B9A}, {0x0B9C, 0x0B9C},
    {0x0B9E, 0x0B9F}, {0x0BA3, 0x0BA4}, {0x0BA8, 0x0BAA}, {0x0BAE, 0x0BB5}, {0x0BB7, 0x0BB9}, {0x0BBE, 0x0BC2},
    {0x0BC6, 0x0BC8}, {0x0BCA, 0x0BCD}, {0x0BD7, 0x0BD7}, {0x0BE7, 0x0BEF}, {0x0C01, 0x0C03}, {0x0C05, 0x0C0C},
    {0x0C0E, 0x0C10}, {0x0C12, 0x0C28}, {0x0C2A, 0x0C33}, {0x0C35, 0x0C39}, {0x0C3E, 0x0C44}, {0x0C46, 0x0C48},
    {0x0C4A, 0x0C4D}, {0x0C55, 0x0C56}, {0x0C60, 0x0C61}, {0x0C66, 0x0C6F}, {0x0C82, 0x0C83}, {0x0C85, 0x0C8C},
    {0x0C8E, 0x0C90}, {0x0C92, 0x0CA8}, {0x0CAA, 0x0CB3}, {0x0CB5, 0x0CB9}, {0x0CBE, 0x0CC4}, {0x0CC6, 0x0CC8},
    {0x0CCA, 0x0CCD}, {0x0CD5, 0x0CD6}, {0x0CDE, 0x0CDE}, {0x0CE0, 0x0CE1}, {0x0CE6, 0x0CEF}, {0x0D02, 0x0D03},
    {0x0D05, 0x0D0C}, {0x0D0E, 0x0D10}, {0x0D12, 0x0D28}, {0x0D2A, 0x0D39}, {0x0D3E, 0x0D43}, {0x0D46, 0x0D48},
    {0x0D4A, 0x0D4D}, {0x0D57, 0x0D57}, {0x0D60, 0x0D61}, {0x0D66, 0x0D6F}, {0x0E01, 0x0E2E}, {0x0E30, 0x0E3A},
    {0x0E40, 0x0E4E}, {0x0E50, 0x0E59}, {0x0E81, 0x0E82}, {0x0E84, 0x0E84}, {0x0E87, 0x0E88}, {0x0E8A, 0x0E8A},
    {0x0E8D, 0x0E8D}, {0x0E94, 0x0E97}, {0x0E99, 0x0E9F}, {0x0EA1, 0x0EA3}, {0x0EA5, 0x0EA5}, {0x0EA7, 0x0EA7},
    {0x0EAA, 0x0EAB}, {0x0EAD, 0x0EAE}, {0x0EB0, 0x0EB9}, {0x0EBB, 0x0EBD}, {0x0EC0, 0x0EC4}, {0x0EC6, 0x0EC6},
    {0x0EC8, 0x0ECD}, {0x0ED0, 0x0ED9}, {0x0F18, 0x0F19}, {0x0F20, 0x0F29}, {0x0F35, 0x0F35}, {0x0F37, 0x0F37},
    {0x0F39, 0x0F39}, {0x0F3E, 0x0F47}, {0x0F49, 0x0F69}, {0x0F71, 0x0F84}, {0x0F86, 0x0F8B}, {0x0F90, 0x0F95},
    {0x0F97, 0x0F97}, {0x0F99, 0x0FAD}, {0x0FB1, 0x0FB7}, {0x0FB9, 0x0FB9}, {0x10A0, 0x10C5}, {0x10D0, 0x10F6},
    {0x1100, 0x1100}, {0x1102, 0x1103}, {0x1105, 0x1107}, {0x1109, 0x1109}, {0x110B, 0x110C}, {0x110E, 0x1112},
    {0x113C, 0x113C}, {0x113E, 0x113E}, {0x1140, 0x1140}, {0x114C, 0x114C}, {0x114E, 0x114E}, {0x1150, 0x1150},
    {0x1154, 0x1155}, {0x1159, 0x1159}, {0x115F, 0x1161}, {0x1163, 0x1163}, {0x1165, 0x1165}, {0x1167, 0x1167},
    {0x1169, 0x1169}, {0x116D, 0x116E}, {0x1172, 0x1173}, {0x1175, 0x1175}, {0x119E, 0x119E}, {0x11A8, 0x11A8},
    {0x11AB, 0x11AB}, {0x11AE, 0x11AF}, {0x11B7, 0x11B8}, {0x11BA, 0x11BA}, {0x11BC, 0x11C2}, {0x11EB, 0x11EB},
    {0x11F0, 0x11F0}, {0x11F9, 0x11F9}, {0x1E00, 0x1E9B}, {0x1EA0, 0x1EF9}, {0x1F00, 0x1F15}, {0x1F18, 0x1F1D},
    {0x1F20, 0x1F45}, {0x1F48, 0x1F4D}, {0x1F50, 0x1F57}, {0x1F59, 0x1F59}, {0x1F5B, 0x1F5B}, {0x1F5D, 0x1F5D},
    {0x1F5F, 0x1F7D}, {0x1F80, 0x1FB4}, {0x1FB6, 0x1FBC}, {0x1FBE, 0x1FBE}, {0x1FC2, 0x1FC4}, {0x1FC6, 0x1FCC},
    {0x1FD0, 0x1FD3}, {0x1FD6, 0x1FDB}, {0x1FE0, 0x1FEC}, {0x1FF2, 0x1FF4}, {0x1FF6, 0x1FFC}, {0x20D0, 0x20DC},
    {0x20E1, 0x20E1}, {0x2126, 0x2126}, {0x212A, 0x212B}, {0x212E, 0x212E}, {0x2180, 0x2182}, {0x3005, 0x3005},
    {0x3007, 0x3007}, {0x3021, 0x302F}, {0x3031, 0x3035}, {0x3041, 0x3094}, {0x3099, 0x309A}, {0x309D, 0x309E},
    {0x30A1, 0x30FA}, {0x30FC, 0x30FE}, {0x3105, 0x312C}, {0x4E00, 0x9FA5}, {0xAC00, 0xD7A3},
};

static bool in_ranges(const XmlCharRange* ranges, size_t count, char16_t ch) {
    size_t left = 0;
    size_t right = count;
    while (left < right) {
        const size_t mid = left + (right - left) / 2;
        if (ch < ranges[mid].first) right = mid;
        else left = mid + 1;
    }
    return left > 0 && ch <= ranges[left - 1].last;
}

bool cs_lexer_xml_name_start(char16_t ch) {
    return in_ranges(kStartNCNameCharXml4e, sizeof(kStartNCNameCharXml4e) / sizeof(XmlCharRange), ch);
}

bool cs_lexer_xml_name_part(char16_t ch) {
    return in_ranges(kNCNameCharXml4e, sizeof(kNCNameCharXml4e) / sizeof(XmlCharRange), ch);
}

bool cs_lexer_xml_character(uint32_t point) {
    return point == 9 || point == 10 || point == 13 || (point >= 0x20 && point <= 0xd7ff) ||
           (point >= 0xe000 && point <= 0xfffd) || (point >= 0x10000 && point <= 0x10ffff);
}

static char16_t named_entity(CsFactText name) {
    static const struct { CsFactText text; char16_t ch; } entities[] = {
        {{u"lt", 2}, u'<'}, {{u"gt", 2}, u'>'}, {{u"amp", 3}, u'&'}, {{u"apos", 4}, u'\''}, {{u"quot", 4}, u'"'},
    };
    for (size_t i = 0; i < sizeof(entities) / sizeof(entities[0]); ++i) {
        const CsFactText spelling = entities[i].text;
        if (name.length == spelling.length && memcmp(name.data, spelling.data, name.length * sizeof(char16_t)) == 0) {
            return entities[i].ch;
        }
    }
    return 0;
}

void cs_lexer_scan_xml_entity(CsLexerCursor* cursor, CsLexerXmlEntity* result) {
    *result = (CsLexerXmlEntity){0};
    cs_lexer_advance(cursor, 1);
    const char16_t first = cs_lexer_peek(cursor, 0);
    if (cs_lexer_xml_name_start(first)) {
        const int start = cursor->position;
        do {
            cs_lexer_advance(cursor, 1);
        } while (cs_lexer_xml_name_part(cs_lexer_peek(cursor, 0)));
        result->name = (CsFactText){cursor->text + start, (size_t)(cursor->position - start)};
        const char16_t decoded = named_entity(result->name);
        if (decoded) {
            result->decoded[0] = decoded;
            result->length = 1;
        } else {
            result->issue = CS_LEXER_ENTITY_UNKNOWN;
        }
    } else if (cs_lexer_try_advance(cursor, u'#')) {
        const bool hex = cs_lexer_try_advance(cursor, u'x');
        uint32_t point = 0;
        for (;;) {
            const char16_t digit = cs_lexer_peek(cursor, 0);
            if (!(hex ? cs_fact_is_hex_digit(digit) : cs_fact_is_dec_digit(digit))) break;
            cs_lexer_advance(cursor, 1);
            if (point <= 0x7ffffffu) {
                point = hex ? (point << 4) + (uint32_t)cs_fact_hex_value(digit)
                            : point * 10 + (uint32_t)cs_fact_dec_value(digit);
            }
        }
        if (cs_lexer_peek(cursor, 0) != u';') result->issue = CS_LEXER_ENTITY_INVALID_NUMERIC;
        if (cs_lexer_xml_character(point)) {
            result->decoded[0] = cs_lexer_utf32_to_chars(point, &result->decoded[1]);
            result->length = result->decoded[1] == CS_LEXER_INVALID_CHARACTER ? 1 : 2;
        } else if (result->issue == CS_LEXER_ENTITY_OK) {
            result->issue = CS_LEXER_ENTITY_INVALID_UNICODE;
        }
    } else if (cs_fact_is_whitespace(first) || cs_fact_is_new_line(first)) {
        result->issue = CS_LEXER_ENTITY_SPACE;
    } else {
        result->issue = CS_LEXER_ENTITY_INVALID_TOKEN;
        result->argument = first;
    }

    if (!cs_lexer_try_advance(cursor, u';') && result->issue == CS_LEXER_ENTITY_OK) {
        result->issue = CS_LEXER_ENTITY_INVALID_TOKEN;
        result->argument = cs_lexer_peek(cursor, 0);
    }
}

CsSyntaxKind cs_lexer_scan_xml_tag_start(CsLexerCursor* cursor) {
    if (cs_lexer_advance_if_matches(cursor, u"<!--", 4)) return CS_SYNTAX_KIND_XmlCommentStartToken;
    if (cs_lexer_advance_if_matches(cursor, u"<![CDATA[", 9)) return CS_SYNTAX_KIND_XmlCDataStartToken;
    if (cs_lexer_advance_if_matches(cursor, u"</", 2)) return CS_SYNTAX_KIND_LessThanSlashToken;
    if (cs_lexer_advance_if_matches(cursor, u"<?", 2)) return CS_SYNTAX_KIND_XmlProcessingInstructionStartToken;
    cs_lexer_advance(cursor, 1);
    return CS_SYNTAX_KIND_LessThanToken;
}

static bool xml_cdata_end(const CsLexerCursor* cursor) {
    return cs_lexer_peek(cursor, 0) == u']' && cs_lexer_peek(cursor, 1) == u']' && cs_lexer_peek(cursor, 2) == u'>';
}

bool cs_lexer_scan_xml_text(CsLexerCursor* cursor, CsLexerXmlTextMode mode, bool delimited, char16_t quote) {
    if (mode == CS_LEXER_XML_TEXT && xml_cdata_end(cursor)) {
        // Isolate an unexpected CDATA end so its diagnostic applies to that token.
        cs_lexer_advance(cursor, 3);
        return true;
    }

    while (!cs_lexer_at_end(cursor)) {
        const char16_t ch = cs_lexer_peek(cursor, 0);
        if (cs_fact_is_new_line(ch) || (ch == u'*' && delimited && cs_lexer_peek(cursor, 1) == u'/')) break;
        if ((mode == CS_LEXER_XML_TEXT || mode == CS_LEXER_XML_ATTRIBUTE) && (ch == u'&' || ch == u'<')) break;
        if (mode == CS_LEXER_XML_ATTRIBUTE && ch == quote) break;
        if ((mode == CS_LEXER_XML_TEXT || mode == CS_LEXER_XML_CDATA) && ch == u']' && xml_cdata_end(cursor)) break;
        if (mode == CS_LEXER_XML_COMMENT && ch == u'-' && cs_lexer_peek(cursor, 1) == u'-') break;
        if (mode == CS_LEXER_XML_INSTRUCTION && ch == u'?' && cs_lexer_peek(cursor, 1) == u'>') break;
        cs_lexer_advance(cursor, 1);
    }
    return false;
}

void cs_lexer_scan_xml_name(CsLexerCursor* cursor) {
    while (cs_lexer_xml_name_part(cs_lexer_peek(cursor, 0))) cs_lexer_advance(cursor, 1);
}

CsSyntaxKind cs_lexer_scan_xml_section(CsLexerCursor* cursor, CsLexerXmlTextMode mode, bool end, bool delimited) {
    if (end || cs_lexer_at_end(cursor)) return CS_SYNTAX_KIND_EndOfDocumentationCommentToken;
    if (cs_fact_is_new_line(cs_lexer_peek(cursor, 0))) return CS_SYNTAX_KIND_XmlTextLiteralNewLineToken;

    switch (mode) {
        case CS_LEXER_XML_CDATA:
            if (cs_lexer_advance_if_matches(cursor, u"]]>", 3)) return CS_SYNTAX_KIND_XmlCDataEndToken;
            break;
        case CS_LEXER_XML_COMMENT:
            if (cs_lexer_advance_if_matches(cursor, u"--", 2)) {
                return cs_lexer_try_advance(cursor, u'>') ? CS_SYNTAX_KIND_XmlCommentEndToken
                                                          : CS_SYNTAX_KIND_MinusMinusToken;
            }
            break;
        case CS_LEXER_XML_INSTRUCTION:
            if (cs_lexer_advance_if_matches(cursor, u"?>", 2)) return CS_SYNTAX_KIND_XmlProcessingInstructionEndToken;
            break;
        default:
            break;
    }

    cs_lexer_scan_xml_text(cursor, mode, delimited, 0);
    return CS_SYNTAX_KIND_XmlTextLiteralToken;
}

void cs_lexer_scan_xml_exterior(CsLexerCursor* cursor, CsLexerXmlLocation location, bool delimited,
                                 CsLexerXmlExterior* result) {
    const int start = cursor->position;
    *result = (CsLexerXmlExterior){.location = location, .exterior_end = start};
    if (location == CS_LEXER_XML_START && delimited) {
        if (cs_lexer_peek(cursor, 3) != u'*' && cs_lexer_advance_if_matches(cursor, u"/**", 3)) {
            result->exterior_end = cursor->position;
            result->location = CS_LEXER_XML_INTERIOR;
        }
        return;
    }
    if (location == CS_LEXER_XML_START || location == CS_LEXER_XML_EXTERIOR) {
        cs_lexer_consume_whitespace(cursor);
        if (!delimited) {
            if (cs_lexer_peek(cursor, 3) != u'/' && cs_lexer_advance_if_matches(cursor, u"///", 3)) {
                result->exterior_end = cursor->position;
                result->location = CS_LEXER_XML_INTERIOR;
            } else {
                cursor->position = start;
                result->location = CS_LEXER_XML_END;
            }
            return;
        }

        while (cs_lexer_peek(cursor, 0) == u'*' && cs_lexer_peek(cursor, 1) != u'/') cs_lexer_advance(cursor, 1);
        result->exterior_end = cursor->position;
        result->separate_closing = cs_lexer_advance_if_matches(cursor, u"*/", 2);
        result->location = result->separate_closing ? CS_LEXER_XML_END : CS_LEXER_XML_INTERIOR;
        return;
    }
    if (location != CS_LEXER_XML_END && delimited && cs_lexer_advance_if_matches(cursor, u"*/", 2)) {
        result->exterior_end = cursor->position;
        result->location = CS_LEXER_XML_END;
    }
}

void cs_lexer_scan_xml_leading(const CsLexerCursor* cursor, void* context, bool (*scan_exterior)(void*),
                               void (*emit_whitespace)(void*, bool newline)) {
    while (scan_exterior(context)) {
        const char16_t ch = cs_lexer_peek(cursor, 0);
        if (cs_fact_is_whitespace(ch)) emit_whitespace(context, false);
        else if (cs_fact_is_new_line(ch)) emit_whitespace(context, true);
        else return;
    }
}

static void scan_xml_tag_token(CsLexerCursor* cursor, bool delimited, CsLexerXmlToken* result) {
    const char16_t ch = cs_lexer_peek(cursor, 0);
    switch (ch) {
        case u'<': result->kind = cs_lexer_scan_xml_tag_start(cursor); return;
        case u'>': result->kind = CS_SYNTAX_KIND_GreaterThanToken; break;
        case u'"': result->kind = CS_SYNTAX_KIND_DoubleQuoteToken; break;
        case u'\'': result->kind = CS_SYNTAX_KIND_SingleQuoteToken; break;
        case u'=': result->kind = CS_SYNTAX_KIND_EqualsToken; break;
        case u':': result->kind = CS_SYNTAX_KIND_ColonToken; break;
        case u'/':
            if (cs_lexer_advance_if_matches(cursor, u"/>", 2)) {
                result->kind = CS_SYNTAX_KIND_SlashGreaterThanToken;
                return;
            }
            break;
        default: break;
    }
    if (result->kind != CS_SYNTAX_KIND_None) cs_lexer_advance(cursor, 1);
    else if (cs_lexer_xml_name_start(ch)) {
        cs_lexer_scan_xml_name(cursor);
        result->kind = CS_SYNTAX_KIND_IdentifierToken;
    } else if (!cs_fact_is_whitespace(ch) && !cs_fact_is_new_line(ch) &&
               !(ch == u'*' && delimited && cs_lexer_peek(cursor, 1) == u'/')) {
        cs_lexer_advance(cursor, 1);
        result->invalid_text = true;
    }
}

void cs_lexer_scan_xml_token(CsLexerCursor* cursor, CsLexerXmlTextMode mode, bool end, bool delimited,
                              char16_t quote, CsLexerXmlToken* result) {
    *result = (CsLexerXmlToken){.kind = CS_SYNTAX_KIND_None};
    if (end || cs_lexer_at_end(cursor)) {
        result->kind = CS_SYNTAX_KIND_EndOfDocumentationCommentToken;
        return;
    }
    if (mode == CS_LEXER_XML_TAG) {
        scan_xml_tag_token(cursor, delimited, result);
        return;
    }

    const char16_t ch = cs_lexer_peek(cursor, 0);
    if (ch == u'&') {
        result->kind = CS_SYNTAX_KIND_XmlEntityLiteralToken;
    } else if (ch == u'<') {
        if (mode == CS_LEXER_XML_ATTRIBUTE) {
            result->kind = CS_SYNTAX_KIND_LessThanToken;
            cs_lexer_advance(cursor, 1);
        } else {
            result->kind = cs_lexer_scan_xml_tag_start(cursor);
        }
    } else if (mode == CS_LEXER_XML_ATTRIBUTE && ch == quote) {
        cs_lexer_advance(cursor, 1);
        result->kind = quote == u'"' ? CS_SYNTAX_KIND_DoubleQuoteToken : CS_SYNTAX_KIND_SingleQuoteToken;
    } else if (cs_fact_is_new_line(ch)) {
        result->kind = CS_SYNTAX_KIND_XmlTextLiteralNewLineToken;
    } else {
        result->kind = CS_SYNTAX_KIND_XmlTextLiteralToken;
        result->unexpected_cdata_end = cs_lexer_scan_xml_text(cursor, mode, delimited, quote);
    }
}

bool cs_lexer_xml_match(CsLexerCursor* cursor, char16_t expected) {
    const char16_t ch = cs_lexer_peek(cursor, 0);
    if (ch == expected || (ch == u'{' && expected == u'<') || (ch == u'}' && expected == u'>')) {
        cs_lexer_advance(cursor, 1);
        return true;
    }
    if (ch == u'&') {
        const int start = cursor->position;
        char16_t decoded;
        char16_t surrogate;
        if (cs_lexer_try_xml_entity(cursor, &decoded, &surrogate) &&
            decoded == expected && surrogate == CS_LEXER_INVALID_CHARACTER) return true;
        cursor->position = start;
    }
    return false;
}

static CsSyntaxKind scan_cref_punctuation(CsLexerCursor* cursor, char16_t decoded, bool* extra_dot) {
    *extra_dot = false;
    switch (decoded) {
        case u'(': return CS_SYNTAX_KIND_OpenParenToken;
        case u')': return CS_SYNTAX_KIND_CloseParenToken;
        case u'[': return CS_SYNTAX_KIND_OpenBracketToken;
        case u']': return CS_SYNTAX_KIND_CloseBracketToken;
        case u',': return CS_SYNTAX_KIND_CommaToken;
        case u'?': return CS_SYNTAX_KIND_QuestionToken;
        case u'&': return CS_SYNTAX_KIND_AmpersandToken;
        case u'*': return CS_SYNTAX_KIND_AsteriskToken;
        case u'|': return CS_SYNTAX_KIND_BarToken;
        case u'^': return CS_SYNTAX_KIND_CaretToken;
        case u'%': return CS_SYNTAX_KIND_PercentToken;
        case u'/': return CS_SYNTAX_KIND_SlashToken;
        case u'~': return CS_SYNTAX_KIND_TildeToken;
        case u'{': return CS_SYNTAX_KIND_LessThanToken;
        case u'}': return CS_SYNTAX_KIND_GreaterThanToken;
        case u'.':
            if (!cs_lexer_xml_match(cursor, u'.')) return CS_SYNTAX_KIND_DotToken;
            *extra_dot = cs_lexer_peek(cursor, 0) == u'.';
            return CS_SYNTAX_KIND_DotDotToken;
        case u':':
            return cs_lexer_xml_match(cursor, u':') ? CS_SYNTAX_KIND_ColonColonToken : CS_SYNTAX_KIND_ColonToken;
        case u'=':
            return cs_lexer_xml_match(cursor, u'=') ? CS_SYNTAX_KIND_EqualsEqualsToken : CS_SYNTAX_KIND_EqualsToken;
        case u'!':
            return cs_lexer_xml_match(cursor, u'=') ? CS_SYNTAX_KIND_ExclamationEqualsToken : CS_SYNTAX_KIND_ExclamationToken;
        case u'>':
            return cs_lexer_xml_match(cursor, u'=') ? CS_SYNTAX_KIND_GreaterThanEqualsToken : CS_SYNTAX_KIND_GreaterThanToken;
        case u'<':
            if (cs_lexer_xml_match(cursor, u'=')) return CS_SYNTAX_KIND_LessThanEqualsToken;
            return cs_lexer_xml_match(cursor, u'<') ? CS_SYNTAX_KIND_LessThanLessThanToken : CS_SYNTAX_KIND_LessThanToken;
        case u'+':
            return cs_lexer_xml_match(cursor, u'+') ? CS_SYNTAX_KIND_PlusPlusToken : CS_SYNTAX_KIND_PlusToken;
        case u'-':
            return cs_lexer_xml_match(cursor, u'-') ? CS_SYNTAX_KIND_MinusMinusToken : CS_SYNTAX_KIND_MinusToken;
        default:
            return CS_SYNTAX_KIND_None;
    }
}

void cs_lexer_scan_cref_token(CsLexerCursor* cursor, bool end, char16_t quote, CsLexerCrefToken* result) {
    *result = (CsLexerCrefToken){.kind = CS_SYNTAX_KIND_None};
    if (end) {
        result->kind = CS_SYNTAX_KIND_EndOfDocumentationCommentToken;
        return;
    }

    const int start = cursor->position;
    const char16_t first = cs_lexer_next(cursor);
    result->decoded = first;
    if (first == quote) {
        result->kind = quote == u'"' ? CS_SYNTAX_KIND_DoubleQuoteToken : CS_SYNTAX_KIND_SingleQuoteToken;
        return;
    }
    if (first == u'<') {
        result->literal_less_than = true;
        return;
    }
    if (first == CS_LEXER_INVALID_CHARACTER && cs_lexer_at_end(cursor)) {
        result->kind = CS_SYNTAX_KIND_EndOfDocumentationCommentToken;
        return;
    }
    if (cs_fact_is_new_line(first)) {
        cursor->position = start;
        result->kind = CS_SYNTAX_KIND_XmlTextLiteralNewLineToken;
        return;
    }

    if (first == u'&') {
        char16_t surrogate;
        cursor->position = start;
        if (!cs_lexer_try_xml_entity(cursor, &result->decoded, &surrogate)) {
            cursor->position = start;
            result->kind = CS_SYNTAX_KIND_XmlEntityLiteralToken;
            return;
        }
    } else if (first == u'{') {
        result->decoded = u'<';
    } else if (first == u'}') {
        result->decoded = u'>';
    }
    result->kind = scan_cref_punctuation(cursor, result->decoded, &result->extra_dot);
    result->punctuation = result->kind != CS_SYNTAX_KIND_None;
    if (!result->punctuation) cursor->position = start;
}

CsLexerCrefRecovery cs_lexer_recover_cref_token(CsLexerCursor* cursor, char16_t decoded) {
    if (decoded == u'@') {
        if (cs_lexer_try_advance(cursor, u'@')) return CS_LEXER_CREF_AT;
        return CS_LEXER_CREF_AT_ENTITY;
    }
    if (cs_lexer_peek(cursor, 0) == u'&') return CS_LEXER_CREF_ENTITY;
    return cs_lexer_xml_character(cs_lexer_next(cursor)) ? CS_LEXER_CREF_UNEXPECTED : CS_LEXER_CREF_INVALID_XML;
}

CsSyntaxKind cs_lexer_scan_xml_character(CsLexerCursor* cursor, bool end, char16_t* character) {
    if (end) return CS_SYNTAX_KIND_EndOfDocumentationCommentToken;
    if (cs_lexer_at_end(cursor)) return CS_SYNTAX_KIND_EndOfFileToken;
    if (cs_lexer_peek(cursor, 0) == u'&') return CS_SYNTAX_KIND_XmlEntityLiteralToken;
    *character = cs_lexer_next(cursor);
    return CS_SYNTAX_KIND_XmlTextLiteralToken;
}
